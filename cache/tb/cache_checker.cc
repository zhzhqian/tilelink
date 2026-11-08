#include "cache_checker.h"

#include <cassert>
#include <cstdio>

namespace cache {
namespace {

std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}
std::string dec(uint64_t v) { return std::to_string(v); }

bool is_acquire(tl::OpA op) {
  return op == tl::OpA::AcquireBlock || op == tl::OpA::AcquirePerm;
}
bool is_grant(tl::OpD op) {
  return op == tl::OpD::Grant || op == tl::OpD::GrantData;
}
bool c_carries_data(tl::OpC op) {
  return op == tl::OpC::ProbeAckData || op == tl::OpC::ReleaseData;
}
// OutPort 的握手：本周期 valid 且对侧 ready（采样发生在全部 tick 之后）。
template <typename C> bool fired(const OutPort<C> *p) {
  return p != nullptr && p->is_valid() && p->is_ready();
}

} // namespace

CacheChecker::CacheChecker(const CacheParams &cfg, CacheRefModel *ref,
                           const tl::LinkParams &up, const tl::LinkParams &down,
                           tl::WatchdogLimits w)
    : cfg_(cfg), ref_(ref), up_(up), down_(down), w_(w) {
  cfg_.check();
  assert(ref_ != nullptr && "CacheChecker needs the reference model");
}

void CacheChecker::attach_up(const OutPort<ChanA> &l1_a,
                             const OutPort<ChanD> &l2_d,
                             const OutPort<ChanB> &l2_b,
                             const OutPort<ChanC> &l1_c,
                             const OutPort<ChanE> &l1_e) {
  up_a_ = &l1_a;
  up_d_ = &l2_d;
  up_b_ = &l2_b;
  up_c_ = &l1_c;
  up_e_ = &l1_e;
}

void CacheChecker::attach_down(const OutPort<ChanA> &l2_a,
                               const OutPort<ChanD> &dram_d) {
  dn_a_ = &l2_a;
  dn_d_ = &dram_d;
}

void CacheChecker::fail(uint64_t cycle, const char *rule, std::string detail) {
  v_.push_back(tl::Violation{cycle, rule, std::move(detail)});
}

void CacheChecker::on_accept(const AccessPlan &plan) {
  plans_[plan.txn_index] = plan;
  // 分配 MSHR 的那条请求（不是并入的）才是"该发什么下游消息"的权威。
  if (plan.l1_acquire)
    alloc_plan_[plan.line] = plan;
}

void CacheChecker::sample(uint64_t cycle) {
  // 处理顺序是 load-bearing：先让“改状态”的事件落地（C 通道的权限收缩、E 通道的
  // GrantAck），再处理 Grant 的安装判决。
  if (fired(up_c_))
    handle_up_c(cycle, up_c_->get_signal());
  if (fired(up_e_))
    handle_up_e(cycle, up_e_->get_signal());
  if (fired(dn_d_))
    handle_dn_d(cycle, dn_d_->get_signal());
  if (fired(dn_a_))
    handle_dn_a(cycle, dn_a_->get_signal());
  if (fired(up_b_))
    handle_up_b(cycle, up_b_->get_signal());
  if (fired(up_a_))
    handle_up_a(cycle, up_a_->get_signal());
  if (up_a_ != nullptr && up_a_->is_valid()) {
    const auto &a = up_a_->get_signal();
    if (is_acquire(a.opcode)) {
      if (!up_a_->is_ready())
        ref_->on_contention(line_of(a.address));
      ref_->on_l1_acquire_present(line_of(a.address));
    }
  }
  if (fired(up_d_))
    handle_up_d(cycle, up_d_->get_signal());
}

// ---------------- 上游 A：L1 的 Acquire ----------------

void CacheChecker::handle_up_a(uint64_t cycle, const ChanA &s) {
  if (!is_acquire(s.opcode))
    return; // §9.4 的直通路径（只有 stub L1 会发），cache 层无判据
  const uint64_t line = line_of(s.address);

  if (acq_lines_.count(line) != 0) {
    fail(cycle, rule::kMshrNoDup,
         "second Acquire on line " + hex(line) + " while one is outstanding");
  }
  // 参考模型没有在等这条 line 的填充 ⟹ 这条 Acquire 无人索要：要么该并入一个已有
  // MSHR（MSHR_MERGE），要么该直接命中。两种都归 MSHR_MERGE：它们的共同点是
  // 「L1 发了一条本不该发的下游请求」。
  if (!ref_->mshr_active(line)) {
    fail(cycle, rule::kMshrMerge,
         "Acquire on line " + hex(line) +
             " but the reference model has no pending fill for it (a merged or "
             "hitting request must not go downstream)");
  } else {
    auto it = alloc_plan_.find(line);
    if (it != alloc_plan_.end() && s.param != static_cast<uint8_t>(ref_->plan(it->second.txn_index).l1_grow)) {
      fail(cycle, rule::kPlanMismatch,
           "Acquire on line " + hex(line) + " has a_param=" + dec(s.param) +
               " but the reference model expects Grow=" +
               dec(static_cast<uint8_t>(ref_->plan(it->second.txn_index).l1_grow)));
    }
  }
  AcqOut a;
  a.line = line;
  a.cycle = cycle;
  a.grow = static_cast<tl::Grow>(s.param);
  acq_[s.source] = a;
  acq_lines_.insert(line);
}

// ---------------- 上游 D：L2 的 Grant / ReleaseAck ----------------

void CacheChecker::handle_up_d(uint64_t cycle, const ChanD &s) {
  if (s.opcode == tl::OpD::ReleaseAck) {
    rel_.erase(s.source);
    return;
  }
  if (!is_grant(s.opcode))
    return;

  auto ait = acq_.find(s.source);
  if (ait == acq_.end())
    return; // 无对应 Acquire —— 线级违规，归 monitor 的 D_SOURCE_ECHO
  const uint64_t line = ait->second.line;
  acq_.erase(ait);
  acq_lines_.erase(line);

  auto pit = pend_install_.find(line);

  if (s.denied) {
    // §9.3.7：denied 的 Grant 不改权限。DENIED_NO_ALLOC 的可观测面是"没有为它
    // 驱逐、没有为它回写。
    if (pit != pend_install_.end()) {
      if (pit->second.wb_seen || pit->second.orphan_evict) {
        fail(cycle, rule::kDeniedNoAlloc,
             "denied fetch on line " + hex(line) +
                 " still triggered an eviction/writeback even though nothing may "
                 "be allocated for it");
      }
      pend_install_.erase(pit);
    }
    // Complete the MSHR without a fill. Otherwise every later denied access
    // to this line would merge into a phantom outstanding miss.
    if (ref_->mshr_active(line))
      ref_->on_l1_denied(line);
    return;
  }

  if (pit != pend_install_.end()) {
    const PendInstall &pi = pit->second;
    if (pi.has_victim && pi.victim_dirty)
      ref_->on_contention(line);
    if (pi.has_victim && pi.victim_dirty && !pi.wb_seen) {
      fail(cycle, rule::kWbNoLoss,
           "L2 dropped dirty victim " + hex(pi.victim_line) +
               " while installing " + hex(line) + " (no PutFullData observed)");
    }
    ref_->on_l2_fill(line, cycle + 1);
    pend_install_.erase(pit);
  } else if (ref_->l2_holds(line)) {
    // A demand hit (including a permission upgrade of resident data) refreshes
    // L2 LRU; an L1-local hit never reaches this wire event.
    ref_->on_l2_fill(line, cycle + 1);
  }

  // L2_LINE_SERIAL：同一 line 的第二条 Grant 不得在第一条的 GrantAck 之前出现。
  if (grant_pending_lines_.count(line) != 0) {
    fail(cycle, rule::kL2LineSerial,
         "second Grant on line " + hex(line) + " before the first GrantAck");
  }
  grant_ack_[s.sink] = line;
  grant_pending_lines_.insert(line);

  // 权限落地：d_param 是 Cap（Table 34/35）。填充发生在 L1 的寄存输入拍（cycle+1）。
  //
  // **必须先问参考模型在不在等这次填充。** 直接调 on_l1_fill 会在"没有对应 MSHR"时
  // 撞它的 assert —— 而这里的输入来自线上，stub 可以驱动任意组合。checker 撞死在
  // 非法输入上，等于把测试基础设施本身变成故障源（同 slave.h 义务 11 的取向：
  // 接收侧不做过度防御，报违规，不崩）。
  if (!ref_->mshr_active(line)) {
    fail(cycle, rule::kMshrMerge,
         "Grant on line " + hex(line) +
             " but the reference model has no pending fill for it (a Grant "
             "nobody asked for)");
  } else {
    ref_->on_l1_fill(line, tl::get_cap_perm(static_cast<tl::Cap>(s.param)),
                     cycle + 1);
  }
}

// ---------------- 上游 B：L2 的 Probe ----------------

void CacheChecker::handle_up_b(uint64_t cycle, const ChanB &s) {
  // Probe 的 opcode/param/echo 与 §9.2 序列化由 TlMonitor/TlCohChecker 检查。
  // cache checker 不再把“L2 data victim 仍被 L1 持有”当成 Probe 触发条件：
  // data non-inclusive 下这种替换本来就是合法的。
  (void)cycle;
  (void)s;
}

// ---------------- 上游 C：L1 的 ProbeAck / Release ----------------

void CacheChecker::handle_up_c(uint64_t cycle, const ChanC &s) {
  const uint64_t line = line_of(s.address);
  const tl::Perm remaining = tl::get_prune_report_perm(s.param);

  // data non-inclusive 下，上游带回的数据可能需要重新分配 L2 data way。与 DRAM
  // fill 一样，若选中脏 victim 就必须先把它放进 writeback buffer 并最终发出
  // PutFullData；否则 ReleaseData 自己反而会造成另一条脏数据静默丢失。
  if (c_carries_data(s.opcode) && !ref_->l2_holds(line)) {
    const uint32_t victim_way = ref_->l2().victim(line);
    if (victim_way != RefArray::kNoWay) {
      const RefArray::Entry &victim =
          ref_->l2().at(ref_->l2().set_of(line), victim_way);
      if (victim.valid && victim.dirty) {
        const uint64_t victim_line =
            cfg_.l2.geom.addr_of(victim.tag, ref_->l2().set_of(line));
        upstream_install_wb_[victim_line] = line;
      }
    }
  }
  const bool dirty_before = ref_->l1_dirty(line);
  const bool shrinks = remaining != ref_->l1_perm(line);

  // WB_NO_LOSS：脏副本收缩时必须把数据一起交回，否则那份修改就消失了。
  if (dirty_before && shrinks && !c_carries_data(s.opcode)) {
    fail(cycle, rule::kWbNoLoss,
         "L1 shrank dirty line " + hex(line) + " with " +
             (s.opcode == tl::OpC::Release ? "Release" : "ProbeAck") +
             " (no data); the modification would be lost");
  }

  if (s.opcode == tl::OpC::Release || s.opcode == tl::OpC::ReleaseData) {
    rel_[s.source] = line;
    ref_->on_l1_release(line, remaining, c_carries_data(s.opcode));
  } else {
    ref_->on_l1_probe_ack(line, remaining, c_carries_data(s.opcode));
  }
}

void CacheChecker::handle_up_e(uint64_t cycle, const ChanE &s) {
  (void)cycle;
  auto it = grant_ack_.find(s.sink);
  if (it == grant_ack_.end())
    return; // sink 不匹配 —— 线级违规，归 monitor 的 E_SINK_ECHO
  grant_pending_lines_.erase(it->second);
  grant_ack_.erase(it);
}

// ---------------- 下游 A：L2 的 Get / PutFullData ----------------

void CacheChecker::handle_dn_a(uint64_t cycle, const ChanA &s) {
  const uint64_t line = line_of(s.address);
  const bool is_write = s.opcode == tl::OpA::PutFullData ||
                        s.opcode == tl::OpA::PutPartialData;

  // 义务 4：下游一律整 line。抄上游那条请求的 a_size 是本轮最容易犯的错
  // （slave.cc 的 Probe 就犯过一次：b_size 被发成 2）。
  if (s.size != down_.max_size() || s.address != line) {
    fail(cycle, rule::kPlanMismatch,
         "downstream request must be a whole line: a_address=" +
             hex(s.address) + " a_size=" + dec(s.size) + " expected address=" +
             hex(line) + " size=" + dec(down_.max_size()));
  }

  dn_out_[s.source] = line;
  dn_is_write_[s.source] = is_write;

  if (!is_write)
    return;

  // ---- 回写 ----
  // WB_SINGLE_OWNER：只有 L1 的副本已经被 CPU 修改（dirty）时，L2 的 data
  // copy 才确定是旧的。clean Tip/Branch holder 与 L2 writeback 可以并存；把“持 T”
  // 直接当成“数据已脏”会误报合法的 non-inclusive 替换。
  if (ref_->l1_dirty(line)) {
    fail(cycle, rule::kWbSingleOwner,
         "L2 wrote line " + hex(line) +
             " back to DRAM while L1 owns the dirty freshest copy");
  }
  bool claimed = false;
  auto uit = upstream_install_wb_.find(line);
  if (uit != upstream_install_wb_.end()) {
    upstream_install_wb_.erase(uit);
    claimed = true;
  }
  for (auto &kv : pend_install_) {
    PendInstall &pi = kv.second;
    if (pi.has_victim && pi.victim_line == line) {
      pi.wb_seen = true;
      claimed = true;
    }
  }
  // 没人认领而又有 denied 窗口开着 ⟹ 记在那个窗口头上（见 PendInstall::orphan_evict
  // 的头注：归属法是这条规则唯一可用的判据）。
  if (!claimed) {
    for (auto &kv : pend_install_)
      if (kv.second.denied)
        kv.second.orphan_evict = true;
  }
  ref_->on_l2_evict(line);
}

// ---------------- 下游 D：DRAM 的响应 ----------------

void CacheChecker::handle_dn_d(uint64_t cycle, const ChanD &s) {
  auto it = dn_out_.find(s.source);
  if (it == dn_out_.end())
    return; // 无对应请求 —— 归 monitor
  const uint64_t line = it->second;
  const bool was_write = dn_is_write_[s.source];
  dn_out_.erase(it);
  dn_is_write_.erase(s.source);
  if (was_write)
    return; // 回写的 AccessAck，没有 cache 层判据

  if (s.denied) {
    // 越界取数：记一个 denied 窗口，Grant 那一拍再判 DENIED_NO_ALLOC。
    PendInstall pi;
    pi.line = line;
    pi.fetch_cycle = cycle;
    pi.denied = true;
    pend_install_[line] = pi;
    return;
  }

  // allocate-on-fill（spec §6.2 义务 10）：**此刻**才定牺牲者。窗口一直开到 Grant，
  // 期间 L2 必须完成脏 victim 的回写；干净 victim 可直接替换。
  PendInstall pi;
  pi.line = line;
  pi.fetch_cycle = cycle;
  const uint32_t vw = ref_->l2().victim(line);
  if (vw != RefArray::kNoWay) {
    const RefArray::Entry &e = ref_->l2().at(ref_->l2().set_of(line), vw);
    if (e.valid) {
      pi.has_victim = true;
      pi.victim_line = cfg_.l2.geom.addr_of(e.tag, ref_->l2().set_of(line));
      pi.victim_dirty = e.dirty;
    }
  }
  pend_install_[line] = pi;
}

// ---------------- 退休 ----------------

void CacheChecker::on_retire(const tl::Rsp &r) {
  auto it = plans_.find(r.txn_index);
  if (it == plans_.end()) {
    fail(r.retire_cycle, rule::kPlanMismatch,
         "retired txn_index " + dec(r.txn_index) +
             " was never registered via on_accept()");
    return;
  }
  const AccessPlan &p = ref_->has_plan(r.txn_index)
                            ? ref_->plan(r.txn_index) : it->second;

  // denied 必须与预测一致：一条越界访问必须回 denied，一条区间内的不许被拒。
  if ((p.level == HitLevel::Denied) != r.denied) {
    fail(r.retire_cycle, rule::kDeniedNoAlloc,
         "txn " + dec(r.txn_index) + " on line " + hex(p.line) +
             (r.denied ? " was denied but is within the DRAM range"
                       : " is out of range but was not denied"));
  }

  // ORD_SAME_ADDR：并入同一次 MSHR 分配的请求必须按 push 序退休。
  if (p.mshr_episode != 0) {
    auto lit = last_retired_in_episode_.find(p.mshr_episode);
    if (lit != last_retired_in_episode_.end() && r.txn_index < lit->second) {
      fail(r.retire_cycle, rule::kOrdSameAddr,
           "txn " + dec(r.txn_index) + " retired after txn " +
               dec(lit->second) + " in the same MSHR episode on line " +
               hex(p.line));
    }
    last_retired_in_episode_[p.mshr_episode] = r.txn_index;
  }

  ref_->on_retire(r.txn_index);

  // 三条时序等式。只在开环预测有效时断言等号（背压一开就退化成下界）。
  const char *rule_id = nullptr;
  switch (p.level) {
  case HitLevel::L1Hit:
    rule_id = rule::kTimeE1;
    break;
  case HitLevel::L1Upgrade:
  case HitLevel::L2Hit:
    rule_id = rule::kTimeE2;
    break;
  case HitLevel::DramMiss:
  case HitLevel::Denied:
    rule_id = rule::kTimeE3;
    break;
  case HitLevel::L1Merge:
    rule_id = nullptr; // 并入请求的退休拍由队列位置决定，不是三条等式之一
    break;
  }
  if (p.timing_exact && rule_id != nullptr &&
      r.retire_cycle != p.retire_cycle) {
    fail(r.retire_cycle, rule_id,
         "txn " + dec(r.txn_index) + " (" + to_string(p.level) + ") on line " +
             hex(p.line) + " retired at " + dec(r.retire_cycle) +
             " but the equation gives " + dec(p.retire_cycle) +
             " (accept=" + dec(p.accept_cycle) + ")");
  } else if (r.retire_cycle < p.retire_cycle) {
    // 背压只能让它更晚。**更早**说明 DUT 抄了近路（例如跳过了一次填充）。
    fail(r.retire_cycle, rule_id != nullptr ? rule_id : rule::kPlanMismatch,
         "txn " + dec(r.txn_index) + " retired at " + dec(r.retire_cycle) +
             ", earlier than the lower bound " + dec(p.retire_cycle));
  }
}

// ---------------- quiescent ----------------

void CacheChecker::check_quiescent(uint64_t cycle) {
  for (const auto &kv : acq_) {
    fail(cycle, rule::kMshrNoDup,
         "quiescent with an outstanding Acquire (source " + dec(kv.first) +
             ", line " + hex(kv.second.line) + ")");
  }
  for (const auto &kv : pend_install_) {
    fail(cycle, rule::kPlanMismatch,
         "quiescent with an unfinished L2 install window on line " +
             hex(kv.first));
  }
  for (const auto &kv : upstream_install_wb_) {
    fail(cycle, rule::kWbNoLoss,
         "upstream data installed line " + hex(kv.second) +
             " over dirty L2 victim " + hex(kv.first) +
             " without PutFullData writeback");
  }
  for (const auto &kv : grant_ack_) {
    fail(cycle, rule::kL2LineSerial,
         "quiescent with a Grant awaiting GrantAck (sink " + dec(kv.first) +
             ", line " + hex(kv.second) + ")");
  }
  for (const auto &kv : rel_) {
    fail(cycle, rule::kWbNoLoss,
         "quiescent with a Release awaiting ReleaseAck (source " +
             dec(kv.first) + ", line " + hex(kv.second) + ")");
  }
}

} // namespace cache
