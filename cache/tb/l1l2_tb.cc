#include "l1l2_tb.h"

#include <cstdio>
#include <iostream>

#include "beat_fmt.h"

namespace cache {
namespace {

std::string dec(uint64_t v) { return std::to_string(v); }
std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}

// 跨 link 紧凑图：一行一拍。**七列**（上游 a/b/c/d/e + 下游 a/d 各 valid+ready）。
// 少一列就会丢掉一条时序线索：Probe 与 GrantAck 的相对位置正是 coherence recall
// 能否收敛的判据，而下游那两列决定"这一拍到底是谁在等谁"。
std::string wave_line(uint64_t cycle, const L1Cache &l1, const L2Cache &l2,
                      const tl::TlSlave &dram) {
  char b[192];
  std::snprintf(b, sizeof b,
                "  %6llu  up:a%d%d b%d%d c%d%d d%d%d e%d%d | dn:a%d%d d%d%d",
                static_cast<unsigned long long>(cycle),
                l1.A.is_valid() ? 1 : 0, l2.up_a.is_ready() ? 1 : 0,
                l2.up_b.is_valid() ? 1 : 0, l1.B.is_ready() ? 1 : 0,
                l1.C.is_valid() ? 1 : 0, l2.up_c.is_ready() ? 1 : 0,
                l2.up_d.is_valid() ? 1 : 0, l1.D.is_ready() ? 1 : 0,
                l1.E.is_valid() ? 1 : 0, l2.up_e.is_ready() ? 1 : 0,
                l2.dn_a.is_valid() ? 1 : 0, dram.A.is_ready() ? 1 : 0,
                dram.D.is_valid() ? 1 : 0, l2.dn_d.is_ready() ? 1 : 0);
  return b;
}

std::vector<tl::WaveSection> sections(const tl::WaveLog &compact,
                                      const tl::TlMonitor &up,
                                      const tl::TlMonitor &dn) {
  return {
      {"跨 link 紧凑图（一行一拍）", compact.all()},
      {"上游 link（L1 <-> L2，TL-C）", up.waveform_full()},
      {"下游 link（L2 <-> DRAM，TL-UL）", dn.waveform_full()},
  };
}

} // namespace

void L1L2Tb::build(const L1L2TbConfig &cfg) {
  cfg_ = cfg;
  cfg_.cache.check();
  up_ = up_link_params(cfg_.o, cfg_.i);
  down_ = down_link_params(cfg_.o);

  l1_ = std::make_unique<L1Cache>(up_, cfg_.cache.l1);
  l2_ = std::make_unique<L2Cache>(up_, down_, cfg_.cache);
  dram_ = std::make_unique<tl::TlSlave>(down_, cfg_.cache.dram_base,
                                        cfg_.cache.dram_bytes,
                                        cfg_.cache.dram_latency, cfg_.dram_depth);

  // 上游五通道 + 下游两通道。方向按"谁驱动"：A/C/E 由 L1 驱动，B/D 由 L2 驱动。
  bind(l1_->A, l2_->up_a);
  bind(l2_->up_d, l1_->D);
  bind(l2_->up_b, l1_->B);
  bind(l1_->C, l2_->up_c);
  bind(l1_->E, l2_->up_e);
  bind(l2_->dn_a, dram_->A);
  bind(dram_->D, l2_->dn_d);

  mon_up_ = std::make_unique<tl::TlMonitor>(up_, cfg_.w);
  mon_up_->attach(l1_->A, l2_->up_d);
  mon_up_->attach_c(l2_->up_b, l1_->C, l1_->E);
  mon_dn_ = std::make_unique<tl::TlMonitor>(down_, cfg_.w);
  mon_dn_->attach(l2_->dn_a, dram_->D);

  // coh checker：R1 没有 xbar，于是**同一条 link 同时是"上游 link 0"与"下游 link"**。
  // 两个视图查的是不同的东西（上游 = per-master 权限迁移，下游 = manager 的 §9.2
  // 序列化），对一条物理链路把同一组端口挂两次是这个退化拓扑的正确形态；
  // R2 加 xbar 之后两者自然分开。attach_down 不是可选的（它的 sample() 有 assert）。
  coh_ = std::make_unique<tl::TlCohChecker>(cfg_.cache.n_l1);
  coh_->attach_up(0, l1_->A, l1_->C, l1_->E, l2_->up_b, l2_->up_d);
  coh_->attach_down(l1_->A, l1_->C, l1_->E, l2_->up_b, l2_->up_d);

  ref_ = std::make_unique<CacheRefModel>(cfg_.cache);
  chk_ = std::make_unique<CacheChecker>(cfg_.cache, ref_.get(), up_, down_, cfg_.w);
  chk_->attach_up(l1_->A, l2_->up_d, l2_->up_b, l1_->C, l1_->E);
  chk_->attach_down(l2_->dn_a, dram_->D);

  sb_ = std::make_unique<tl::TlScoreboard>(up_, cfg_.cache.dram_base,
                                          cfg_.cache.dram_bytes);

  cycle_ = 0;
  next_idx_ = 0;
  checked_ = 0;
  idx_to_done_.clear();
  wave_.clear();

  // 崩溃波形：assert / 段错误让进程当场死，gtest 不调 TearDown()。注册在 build()
  // 末尾、注销在 TearDown() 开头（wave_log.h 头注）。
  tl::wave_arm_crash_dump([this] {
    return sections(wave_, *mon_up_, *mon_dn_);
  });
}

// ---------------- 请求构造 ----------------

tl::Txn L1L2Tb::make_read(uint64_t addr, uint8_t size) const {
  tl::Txn t;
  t.opcode = tl::OpA::Get;
  t.address = addr;
  t.size = size;
  return t;
}

tl::Txn L1L2Tb::make_write(uint64_t addr, uint64_t value, uint8_t size) const {
  tl::Txn t;
  t.opcode = tl::OpA::PutFullData;
  t.address = addr;
  t.size = size;
  // **数据必须按线上位置就位**（§4.5：lane = addr & (w-1)）。w = 64 之后这一步
  // 不能省：写 0x10008 的 8 字节坐在 lane 8..15，写 lane 0 的话 scoreboard 比对
  // active lane 时看到 0，现象是"数据错"而原因是没就位。
  const uint32_t off = static_cast<uint32_t>(addr & (up_.w - 1));
  tl::beat_set_u64(t.data, off, 1u << size, value);
  return t;
}

tl::Txn L1L2Tb::make_atomic(uint64_t addr, tl::AriOp op, uint64_t operand,
                            uint8_t size) const {
  tl::Txn t = make_write(addr, operand, size);
  t.opcode = tl::OpA::ArithmeticData;
  t.param = static_cast<uint8_t>(op);
  return t;
}

// ---------------- 下发 ----------------

bool L1L2Tb::can_push() const { return l1_ && l1_->can_accept(); }

size_t L1L2Tb::push(const tl::Txn &t) {
  if (!can_push())
    return kRejectedTxn;
  const size_t idx = next_idx_++;
  // 三处必须同一拍登记，且**都以 accept 拍为原点**：
  //   参考模型 —— 命中级别 / 牺牲者 / 退休拍的预测
  //   cache checker —— 拿 plan 判 Grow 参数与三条等式
  //   scoreboard —— 数据期望在此刻冻结（apply 点 = accept，spec §7.3）
  const AccessPlan p = ref_->on_accept(idx, t, cycle_);
  chk_->on_accept(p);
  sb_->apply(0, idx, t);
  l1_->push(t);
  // CPU has one accept per cycle. Older callers issue adjacent push() calls;
  // completing this cycle here keeps those streams legal without adding a
  // queue to the DUT or changing the recorded accept cycle.
  run(1);
  return idx;
}

size_t L1L2Tb::push_when_ready(const tl::Txn &t, uint64_t budget) {
  for (uint64_t k = 0; k < budget; ++k) {
    const size_t idx = push(t);
    if (idx != kRejectedTxn)
      return idx;
    run(1);
  }
  ADD_FAILURE() << "push_when_ready: L1 never accepted within " << budget
                << " cycles (MSHR stuck?)\n" << deadlock_report();
  return kRejectedTxn;
}

void L1L2Tb::poke(uint64_t addr, const uint8_t *src, size_t n) {
  dram_->poke(addr, src, n);
  sb_->poke(addr, src, n);
  // coh checker 的 GrantData 新鲜度基准按 line 记；只在整 line 预置时喂它。
  if ((addr % kLineBytes) == 0 && n == kLineBytes) {
    tl::Beat b;
    for (uint32_t i = 0; i < kLineBytes; ++i)
      b[i] = src[i];
    coh_->poke(addr, b);
  }
}

void L1L2Tb::poke_u64(uint64_t addr, uint64_t value) {
  uint8_t buf[8];
  for (uint32_t i = 0; i < 8; ++i)
    buf[i] = static_cast<uint8_t>(value >> (8u * i));
  poke(addr, buf, 8);
}

// ---------------- 推进 ----------------

void L1L2Tb::snap_wave() { wave_.push(wave_line(cycle_, *l1_, *l2_, *dram_)); }

void L1L2Tb::collect_done() {
  const std::vector<tl::Rsp> &d = l1_->done();
  while (checked_ < d.size()) {
    const tl::Rsp &r = d[checked_];
    idx_to_done_[r.txn_index] = checked_;
    ++checked_;
    chk_->on_retire(r);
    sb_->check(0, r);
  }
}

void L1L2Tb::run(uint64_t cycles) {
  for (uint64_t k = 0; k < cycles; ++k) {
    l1_->tick();
    l2_->tick();
    dram_->tick();
    mon_up_->sample(cycle_);
    mon_dn_->sample(cycle_);
    coh_->sample(cycle_);
    chk_->sample(cycle_);
    collect_done();
    snap_wave();
    ++cycle_;
  }
}

bool L1L2Tb::run_until_idle(uint64_t budget, bool expect_timeout) {
  for (uint64_t k = 0; k < budget; ++k) {
    if (l1_->idle() && l2_->idle())
      return true;
    run(1);
  }
  if (l1_->idle() && l2_->idle())
    return true;
  if (!expect_timeout) {
    ADD_FAILURE() << "run_until_idle exceeded " << budget << " cycles\n"
                  << deadlock_report() << "\n" << waveform();
  }
  return false;
}

const tl::Rsp *L1L2Tb::rsp_of(size_t txn_index) const {
  auto it = idx_to_done_.find(txn_index);
  if (it == idx_to_done_.end())
    return nullptr;
  return &l1_->done()[it->second];
}

// ---------------- 报告 ----------------

uint64_t L1L2Tb::value_of(size_t txn_index, uint64_t addr, uint8_t size) const {
  const tl::Rsp *r = rsp_of(txn_index);
  if (r == nullptr) {
    ADD_FAILURE() << "txn " << txn_index << " has not retired";
    return 0;
  }
  const uint32_t off = static_cast<uint32_t>(addr & (up_.w - 1));
  return tl::beat_get_u64(r->data, off, 1u << size);
}

std::string L1L2Tb::l1_dump(uint64_t addr) const {
  return "L1 " + ref_->l1().dump_set(ref_->l1().set_of(addr));
}
std::string L1L2Tb::l2_dump(uint64_t addr) const {
  return "L2 " + ref_->l2().dump_set(ref_->l2().set_of(addr));
}

std::string L1L2Tb::waveform() const {
  std::string s = "\n--- 跨 link 紧凑图（尾部 32 拍）---\n";
  s += wave_.tail(32);
  s += "\n--- 上游 link ---\n";
  s += mon_up_->waveform();
  s += "\n--- 下游 link ---\n";
  s += mon_dn_->waveform();
  return s;
}

std::string L1L2Tb::violations_report() const {
  std::string s;
  auto dump = [&s](const char *who, const std::vector<tl::Violation> &v) {
    for (const auto &x : v) {
      s += std::string(who) + " cycle " + dec(x.cycle) + ": " + x.rule + "\n    " +
           x.detail + "\n";
    }
  };
  dump("[up monitor]", mon_up_->violations());
  dump("[dn monitor]", mon_dn_->violations());
  dump("[coh]", coh_->violations());
  dump("[cache]", chk_->violations());
  return s.empty() ? "(no violations)" : s;
}

std::string L1L2Tb::mismatches_report() const {
  if (sb_->mismatches().empty())
    return "(no data mismatches)";
  std::string s = "scoreboard mismatches:\n";
  for (const auto &m : sb_->mismatches())
    s += "  " + m + "\n";
  return s;
}

std::string L1L2Tb::deadlock_report() const {
  std::string s = "cycle " + dec(cycle_) + "\n";
  s += "  L1 idle=" + dec(l1_->idle() ? 1 : 0) +
       " can_accept=" + dec(l1_->can_accept() ? 1 : 0) +
       " done=" + dec(l1_->done().size()) + "/" + dec(next_idx_) + "\n";
  s += "  L2 idle=" + dec(l2_->idle() ? 1 : 0) + "\n";
  s += "  up: a.valid=" + dec(l1_->A.is_valid() ? 1 : 0) +
       " a.ready=" + dec(l2_->up_a.is_ready() ? 1 : 0) +
       "  d.valid=" + dec(l2_->up_d.is_valid() ? 1 : 0) +
       " d.ready=" + dec(l1_->D.is_ready() ? 1 : 0) +
       "  b.valid=" + dec(l2_->up_b.is_valid() ? 1 : 0) +
       " b.ready=" + dec(l1_->B.is_ready() ? 1 : 0) +
       "  c.valid=" + dec(l1_->C.is_valid() ? 1 : 0) +
       " c.ready=" + dec(l2_->up_c.is_ready() ? 1 : 0) +
       "  e.valid=" + dec(l1_->E.is_valid() ? 1 : 0) +
       " e.ready=" + dec(l2_->up_e.is_ready() ? 1 : 0) + "\n";
  s += "  dn: a.valid=" + dec(l2_->dn_a.is_valid() ? 1 : 0) +
       " a.ready=" + dec(dram_->A.is_ready() ? 1 : 0) +
       "  d.valid=" + dec(dram_->D.is_valid() ? 1 : 0) +
       " d.ready=" + dec(l2_->dn_d.is_ready() ? 1 : 0) + "\n";
  // 未退休的请求：死锁时最想知道的就是"哪几条还在飞"。
  for (size_t i = 0; i < next_idx_; ++i) {
    if (idx_to_done_.count(i) != 0)
      continue;
    const AccessPlan &p = ref_->plan(i);
    s += "  in flight: txn " + dec(i) + " line " + hex(p.line) + " " +
         to_string(p.level) + " accepted@" + dec(p.accept_cycle) +
         " expected retire@" + dec(p.retire_cycle) + "\n";
  }
  return s;
}

void L1L2Tb::TearDown() {
  // 崩溃路径到此为止：解除注册，免得 producer 捕获的 this 在析构后悬空。
  tl::wave_disarm_crash_dump();

  if (l1_ && !expect_violations_) {
    EXPECT_TRUE(mon_up_->violations().empty())
        << "upstream link violations:\n" << violations_report();
    EXPECT_TRUE(mon_dn_->violations().empty())
        << "downstream link violations:\n" << violations_report();
    EXPECT_TRUE(coh_->violations().empty())
        << "coh checker violations:\n" << violations_report();
    EXPECT_TRUE(chk_->violations().empty())
        << "cache checker violations:\n" << violations_report();
    EXPECT_TRUE(sb_->mismatches().empty()) << mismatches_report();
    EXPECT_TRUE(l1_->idle()) << "L1 not idle\n" << deadlock_report();
    EXPECT_TRUE(l2_->idle()) << "L2 not idle\n" << deadlock_report();
    // quiescent 扫描要在 idle 断言之后：那两条失败时这里的报告只会重复同一件事。
    if (l1_->idle() && l2_->idle()) {
      chk_->check_quiescent(cycle_);
      EXPECT_TRUE(chk_->violations().empty())
          << "quiescent violations:\n" << violations_report();
    }
  }
  if (l1_ && ::testing::Test::HasFailure())
    std::cout << "\n" << waveform();
  if (mon_dn_ && tl::wave_should_write(::testing::Test::HasFailure()))
    tl::dump_wave(sections(wave_, *mon_up_, *mon_dn_));
}

} // namespace cache
