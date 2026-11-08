#include "coh_checker.h"

#include <cassert>
#include <cstdio>

#include "beat_fmt.h"

namespace tl {

namespace {
std::string dec(uint64_t v) { return std::to_string(v); }
std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}
// 同名重载而不是新名字：调用点写的是 hex(s.data)，而 s.data 的类型在 R0 之后
// 变成了 Beat。精确匹配优先于 Beat(uint64_t) 的隐式转换，所以 hex(addr) 仍走
// 上面那支。
//
// 印的是「首 8 字节 + 全拍指纹」而不是 64 个字节：这条诊断（COH_GRANT_FRESH）
// 要回答的是"新鲜度对不对"，128 个十六进制字符会把违规消息本身埋掉；而指纹对
// **任何**字节的变化都敏感，所以"两边不同"这件事不会被首 8 字节的巧合相同掩盖。
std::string hex(const Beat& x) { return beat_wave_field(x, Beat::kBytes); }
}  // namespace

TlCohChecker::TlCohChecker(uint32_t n_masters) : n_(n_masters) {
  assert(n_masters >= 1);
}

void TlCohChecker::poke(uint64_t line_addr, Beat data) {
  assert((line_addr & 7) == 0 && "poke must be line aligned (D3)");
  mem_[line_addr] = MemEnt{data, true};
}

void TlCohChecker::attach_up(uint32_t i, const OutPort<ChanA>& master_a,
                             const OutPort<ChanC>& master_c,
                             const OutPort<ChanE>& master_e,
                             const OutPort<ChanB>& xbar_b,
                             const OutPort<ChanD>& xbar_d) {
  assert(i < n_);
  ups_[i] = UpPorts{&master_a, &master_c, &master_e, &xbar_b, &xbar_d};
}

void TlCohChecker::attach_down(const OutPort<ChanA>& xbar_a,
                               const OutPort<ChanC>& xbar_c,
                               const OutPort<ChanE>& xbar_e,
                               const OutPort<ChanB>& slave_b,
                               const OutPort<ChanD>& slave_d) {
  dn_ = DnPorts{&xbar_a, &xbar_c, &xbar_e, &slave_b, &slave_d};
}

TlCohChecker::Perm TlCohChecker::perm_of(uint32_t master, uint64_t line) const {
  auto it = lines_.find(line);
  if (it == lines_.end()) return Perm::N;
  return it->second.perm[master];
}

TlCohChecker::LineState& TlCohChecker::line(uint64_t addr) {
  auto it = lines_.find(addr);
  if (it == lines_.end()) {
    LineState ls;
    ls.perm.assign(n_, Perm::N);
    it = lines_.emplace(addr, std::move(ls)).first;
  }
  return it->second;
}

bool TlCohChecker::decode_shrink(uint8_t param, Perm& from, Perm& to) {
  switch (param) {
    case 0: from = Perm::T; to = Perm::B; return true;   // TtoB
    case 1: from = Perm::T; to = Perm::N; return true;   // TtoN
    case 2: from = Perm::B; to = Perm::N; return true;   // BtoN
    case 3: from = Perm::T; to = Perm::T; return true;   // TtoT
    case 4: from = Perm::B; to = Perm::B; return true;   // BtoB
    case 5: from = Perm::N; to = Perm::N; return true;   // NtoN
    default: return false;
  }
}

TlCohChecker::Perm TlCohChecker::cap_to_perm(uint8_t cap) {
  switch (cap) {
    case 0: return Perm::T;
    case 1: return Perm::B;
    default: return Perm::N;
  }
}

const char* TlCohChecker::perm_name(Perm p) {
  switch (p) {
    case Perm::N: return "N";
    case Perm::B: return "B";
    case Perm::T: return "T";
  }
  return "?";
}

void TlCohChecker::fail(uint64_t cycle, const char* rule, std::string detail) {
  v_.push_back(Violation{cycle, rule, std::move(detail)});
}

// ---------------------------------------------------------------- 上游事件

void TlCohChecker::on_acquire(uint64_t cycle, uint32_t m, const ChanA& s) {
  const ML lkey{m, s.address};
  const Perm cur = line(s.address).perm[m];

  // Grow 参数语义（Table 32/33）：NtoB/NtoT 要求当前 N，BtoT 要求当前 B。
  // param 越界（>2）由 monitor 的 A_PARAM_GROW 报，这里跳过避免级联。
  if (s.param <= 2) {
    const bool legal =
        (s.param == 0 && cur == Perm::N) ||   // NtoB
        (s.param == 1 && cur == Perm::N) ||   // NtoT
        (s.param == 2 && cur == Perm::B);     // BtoT
    if (!legal) {
      fail(cycle, rule::kCohGrowLegal,
           "master " + dec(m) + " Acquire(grow=" + dec(s.param) + ") on line " +
               hex(s.address) + " with current perm " + perm_name(cur));
    }
  }

  if (acq_line_.count(lkey)) {
    fail(cycle, rule::kCohAcqSerial,
         "master " + dec(m) + " issues a second Acquire on line " +
             hex(s.address) + " before the first is Granted");
  }
  if (grant_unacked_.count(lkey)) {
    fail(cycle, rule::kCohAcqSerial,
         "master " + dec(m) + " issues Acquire on line " + hex(s.address) +
             " with a Grant still pending GrantAck");
  }
  if (rel_out_.count(lkey)) {
    fail(cycle, rule::kCohReleaseBlock,
         "master " + dec(m) + " issues Acquire on line " + hex(s.address) +
             " while a voluntary Release is unanswered");
  }
  acq_src_[{m, s.source}] = AcqOut{s.opcode, s.param, s.address};
  acq_line_[lkey] = true;
}

void TlCohChecker::on_probe(uint64_t cycle, uint32_t m, const ChanB& s) {
  (void)cycle;
  // Probe 发出不改权限表，只记在途 cap；权限在 ProbeAck 握手时落。
  probe_pend_[{m, s.address}] = s.param;
}

void TlCohChecker::on_probeack(uint64_t cycle, uint32_t m, const ChanC& s) {
  const ML key{m, s.address};

  if (rel_out_.count(key)) {
    fail(cycle, rule::kCohReleaseBlock,
         "master " + dec(m) + " sends ProbeAck on line " + hex(s.address) +
             " while a voluntary Release is unanswered (must wait for "
             "ReleaseAck, §9.2)");
  }

  Perm from, to;
  if (!decode_shrink(s.param, from, to)) return;  // monitor 已报 param 越界

  LineState& ls = line(s.address);
  if (from != ls.perm[m]) {
    fail(cycle, rule::kCohPermLegal,
         "master " + dec(m) + " ProbeAck param from=" + perm_name(from) +
             " but reference perm is " + perm_name(ls.perm[m]) + " on line " +
             hex(s.address));
  }

  auto pit = probe_pend_.find(key);
  if (pit != probe_pend_.end()) {
    // to 必须 <= cap（over-shrink 合法：cap 是上限不是精确目标）。
    if (static_cast<uint8_t>(to) > static_cast<uint8_t>(cap_to_perm(pit->second))) {
      fail(cycle, rule::kCohPermLegal,
           "master " + dec(m) + " ProbeAck to=" + perm_name(to) +
               " exceeds the Probe's cap on line " + hex(s.address));
    }
    probe_pend_.erase(pit);
  }

  if (s.opcode == OpC::ProbeAckData) {
    // 只有 Tip 持有者才可能有脏数据（from==T 才合法）。数据内容本身线上
    // 不可核对（本地写不可见）；正确性由 mem_ 写回链 + COH_GRANT_FRESH 覆盖。
    if (from != Perm::T) {
      fail(cycle, rule::kCohDirtyData,
           "master " + dec(m) + " sends ProbeAckData on line " +
               hex(s.address) + " with from=" + perm_name(from) +
               " (only a Tip holder can hold dirty data)");
    }
    mem_[s.address] = MemEnt{s.data, true};
  }
  ls.perm[m] = to;
}

void TlCohChecker::on_release(uint64_t cycle, uint32_t m, const ChanC& s) {
  const ML key{m, s.address};

  if (rel_out_.count(key)) {
    fail(cycle, rule::kCohReleaseBlock,
         "master " + dec(m) + " issues a second Release on line " +
             hex(s.address) + " before the first ReleaseAck");
  }

  Perm from, to;
  if (!decode_shrink(s.param, from, to)) return;

  LineState& ls = line(s.address);
  if (from != ls.perm[m]) {
    fail(cycle, rule::kCohPermLegal,
         "master " + dec(m) + " Release param from=" + perm_name(from) +
             " but reference perm is " + perm_name(ls.perm[m]) + " on line " +
             hex(s.address));
  }

  if (s.opcode == OpC::ReleaseData) {
    if (from != Perm::T) {
      fail(cycle, rule::kCohDirtyData,
           "master " + dec(m) + " sends ReleaseData on line " +
               hex(s.address) + " with from=" + perm_name(from) +
               " (only a Tip holder can hold dirty data)");
    }
    mem_[s.address] = MemEnt{s.data, true};
  }
  ls.perm[m] = to;
  rel_out_[key] = true;
  rel_src_[{m, s.source}] = s.address;
}

void TlCohChecker::on_grant(uint64_t cycle, uint32_t m, const ChanD& s) {
  // D 无 address：经 (m, d_source) 找到对应的在途 Acquire，取回 line。
  auto sit = acq_src_.find({m, s.source});
  if (sit == acq_src_.end()) {
    // monitor 的 D_SOURCE_ECHO 也会报（无在途请求）；这里报权限语义层。
    fail(cycle, rule::kCohGrantMatch,
         "master " + dec(m) + " receives Grant (d_source=" + dec(s.source) +
             ") with no outstanding Acquire");
    return;
  }
  const OpA    acq_op = sit->second.opcode;
  const uint64_t addr = sit->second.line;
  acq_src_.erase(sit);
  const ML key{m, addr};
  acq_line_.erase(key);
  LineState& ls = line(addr);

  // AcquirePerm 恒配 Grant（§9.3.2："no data will ever be returned in
  // response to this message"）；AcquireBlock 两者皆可（Table 30）。
  if (acq_op == OpA::AcquirePerm && s.opcode == OpD::GrantData) {
    fail(cycle, rule::kCohGrantMatch,
         "master " + dec(m) + " sent AcquirePerm but received GrantData on "
         "line " + hex(addr));
  }

  if (s.denied) {
    // denied：权限不变（§9.3.7）。denied 的 Grant 同样要求 GrantAck
    // （master 义务 13），序列化状态照样登记。
    grant_unacked_[key] = true;
    return;
  }

  if (s.param > 2) return;  // monitor 的 D_PARAM_CAP 已报
  const Perm np = cap_to_perm(s.param);
  ls.perm[m] = np;
  if (s.opcode == OpD::GrantData) {
    // §9.2（Figure 29）：GrantData 必须携带该 line 最新值。manager 在收齐
    // ProbeAck 后才发 Grant，此时全部写回已落 mem_，故判据就是 mem_。
    auto mit = mem_.find(addr);
    if (mit != mem_.end() && mit->second.known && mit->second.data != s.data) {
      fail(cycle, rule::kCohGrantFresh,
           "GrantData data=" + hex(s.data) + " but freshest reference is " +
               hex(mit->second.data) + " on line " + hex(addr));
    }
  }

  // Grant 落权限的时刻是 settled 态（§9.2 保证 ProbeAck 已收齐）：
  // 在此严格判定 INV-P1 / INV-P2。
  uint32_t t_holders = 0;
  for (uint32_t j = 0; j < n_; ++j) {
    if (ls.perm[j] == Perm::T) ++t_holders;
  }
  if (t_holders > 1) {
    fail(cycle, rule::kCohWriteUnique,
         dec(t_holders) + " masters hold Tip on line " + hex(addr));
  }
  if (np == Perm::T) {
    for (uint32_t j = 0; j < n_; ++j) {
      if (j != m && ls.perm[j] != Perm::N) {
        fail(cycle, rule::kCohRwExcl,
             "master " + dec(m) + " granted Tip on line " + hex(addr) +
                 " while master " + dec(j) + " holds " +
                 perm_name(ls.perm[j]));
      }
    }
  }
  grant_unacked_[key] = true;
}

void TlCohChecker::on_releaseack(uint64_t cycle, uint32_t m, const ChanD& s) {
  (void)cycle;
  auto it = rel_src_.find({m, s.source});
  if (it == rel_src_.end()) return;  // monitor 的 D_ECHO_RELEASEACK 已报
  rel_out_.erase({m, it->second});
  rel_src_.erase(it);
}

void TlCohChecker::on_grantack(uint64_t cycle, uint32_t m, const ChanE& s) {
  (void)cycle;
  (void)s;
  // E 只有 sink，没有 address：grant_unacked_ 按 (m, line) keyed，而
  // COH_ACQ_SERIAL 的场景里同 master 同 line 至多一个在途 Grant，直接清。
  // 更精确的 sink<->line 对应由 monitor 的 E_ECHO_SINK 与下游 dn_grant_out_
  // 保证，这里不需要第二份。
  for (auto it = grant_unacked_.begin(); it != grant_unacked_.end();) {
    if (it->first.first == m) it = grant_unacked_.erase(it);
    else ++it;
  }
}

// ---------------------------------------------------------------- 下游事件

void TlCohChecker::on_dn_acquire(uint64_t cycle, const ChanA& s) {
  (void)cycle;
  // manager 事务起点：登记 d_source -> line，Grant 到达时取回（D 无 address）。
  dn_acq_src_[s.source] = s.address;
}

void TlCohChecker::on_dn_probe(uint64_t cycle, const ChanB& s) {
  // §9.2 Probe 条：有 pending GrantAck 不得发 Probe；有未收齐的 ProbeAck
  // 不得再发同 line Probe。
  if (dn_grant_out_.count(s.address)) {
    fail(cycle, rule::kCohProbeSerial,
         "manager issues Probe on line " + hex(s.address) +
             " while a Grant is still awaiting GrantAck");
  }
  if (dn_probe_out_[s.address] > 0) {
    fail(cycle, rule::kCohProbeSerial,
         "manager issues a second Probe on line " + hex(s.address) +
             " before collecting the first ProbeAck");
  }
  dn_probe_out_[s.address] += 1;
}

void TlCohChecker::on_dn_probeack(uint64_t cycle, const ChanC& s) {
  (void)cycle;
  auto it = dn_probe_out_.find(s.address);
  if (it != dn_probe_out_.end() && it->second > 0) {
    if (--it->second == 0) dn_probe_out_.erase(it);
  }
}

void TlCohChecker::on_dn_grant(uint64_t cycle, const ChanD& s) {
  // D 无 address：经 dn_acq_src_ 取回 line（d_source echo a_source，§6.4）。
  auto ait = dn_acq_src_.find(s.source);
  if (ait == dn_acq_src_.end()) return;  // monitor 的 D_SOURCE_ECHO 已报
  const uint64_t addr = ait->second;
  dn_acq_src_.erase(ait);

  // §9.2 Grant 条：有 pending ProbeAck 不得发 Grant。
  if (dn_probe_out_[addr] > 0) {
    fail(cycle, rule::kCohProbeSerial,
         "manager issues Grant on line " + hex(addr) +
             " while ProbeAcks are still pending");
  }
  dn_grant_out_[addr] = true;
  dn_sink2line_[s.sink] = addr;
}

void TlCohChecker::on_dn_grantack(uint64_t cycle, const ChanE& s) {
  (void)cycle;
  // E 只有 sink：经 dn_sink2line_ 找到 line，清 GrantAck 等待。
  auto it = dn_sink2line_.find(s.sink);
  if (it == dn_sink2line_.end()) return;  // monitor 的 E_ECHO_SINK 已报
  dn_grant_out_.erase(it->second);
  dn_sink2line_.erase(it);
}

// ---------------------------------------------------------------- sample

void TlCohChecker::sample(uint64_t cycle) {
  assert(dn_.a != nullptr && "TlCohChecker::sample() before attach_down()");
  assert((!have_last_cycle_ || cycle >= last_cycle_) &&
         "TlCohChecker::sample() called with a decreasing cycle");
  have_last_cycle_ = true;
  last_cycle_      = cycle;

  // 上游：权限事件。顺序 A -> B -> C -> D -> E（与 monitor 的 load-bearing
  // 顺序同理：同周期事件报在正确的规则上；合规 DUT 由寄存化规则保证跨通道
  // 至少隔一拍）。
  for (uint32_t i = 0; i < n_; ++i) {
    const UpPorts& up = ups_[i];
    assert(up.a != nullptr && "TlCohChecker::sample() before attach_up()");
    if (up.a->is_valid() && up.a->is_ready() &&
        (up.a->get_signal().opcode == OpA::AcquireBlock ||
         up.a->get_signal().opcode == OpA::AcquirePerm)) {
      on_acquire(cycle, i, up.a->get_signal());
    }
    if (up.b->is_valid() && up.b->is_ready()) on_probe(cycle, i, up.b->get_signal());
    if (up.c->is_valid() && up.c->is_ready()) {
      if (up.c->get_signal().opcode == OpC::ProbeAck ||
          up.c->get_signal().opcode == OpC::ProbeAckData) {
        on_probeack(cycle, i, up.c->get_signal());
      } else {
        on_release(cycle, i, up.c->get_signal());
      }
    }
    if (up.d->is_valid() && up.d->is_ready()) {
      if (up.d->get_signal().opcode == OpD::Grant ||
          up.d->get_signal().opcode == OpD::GrantData) {
        on_grant(cycle, i, up.d->get_signal());
      } else if (up.d->get_signal().opcode == OpD::ReleaseAck) {
        on_releaseack(cycle, i, up.d->get_signal());
      }
    }
    if (up.e->is_valid() && up.e->is_ready()) on_grantack(cycle, i, up.e->get_signal());
  }

  // 下游：manager 序列化规则。
  if (dn_.a->is_valid() && dn_.a->is_ready() &&
      (dn_.a->get_signal().opcode == OpA::AcquireBlock ||
       dn_.a->get_signal().opcode == OpA::AcquirePerm)) {
    on_dn_acquire(cycle, dn_.a->get_signal());
  }
  if (dn_.b->is_valid() && dn_.b->is_ready()) on_dn_probe(cycle, dn_.b->get_signal());
  if (dn_.c->is_valid() && dn_.c->is_ready() &&
      (dn_.c->get_signal().opcode == OpC::ProbeAck ||
       dn_.c->get_signal().opcode == OpC::ProbeAckData)) {
    on_dn_probeack(cycle, dn_.c->get_signal());
  }
  if (dn_.d->is_valid() && dn_.d->is_ready() &&
      (dn_.d->get_signal().opcode == OpD::Grant ||
       dn_.d->get_signal().opcode == OpD::GrantData)) {
    on_dn_grant(cycle, dn_.d->get_signal());
  }
  if (dn_.e->is_valid() && dn_.e->is_ready()) on_dn_grantack(cycle, dn_.e->get_signal());
}

}  // namespace tl
