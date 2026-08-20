#include "multi_c_tb.h"

#include <cassert>
#include <cstdio>
#include <iostream>

namespace tl {

namespace {

uint32_t ceil_log2_local(uint32_t v) {
  assert(v >= 1);
  uint32_t s = 0;
  uint32_t x = 1;
  while (x < v) {
    x <<= 1;
    ++s;
  }
  return s;
}

std::string dec(uint64_t v) { return std::to_string(v); }

// C 链路的跨 link 紧凑图：每条 link 五通道的 valid/ready 缩写 + 下游一组。
// 与 multi_tb.cc 的 wave_line（A/D 两通道）刻意并存：C 链路少一列都会丢掉
// Probe/GrantAck 的时序线索，而 UL/UH 那张图加列只是噪音（段构成随 fixture
// 而异的既有约定）。
template <class Masters, class Xbar, class Slave>
std::string wave_line_c(uint64_t cycle, const Masters& ms, Xbar& xbar,
                        Slave& sl) {
  std::string line = "  " + dec(cycle) + "  ";
  const uint32_t n = static_cast<uint32_t>(ms.size());
  for (uint32_t i = 0; i < n; ++i) {
    char col[96];
    std::snprintf(col, sizeof col, "L%u:a%d%d b%d%d c%d%d d%d%d e%d%d ", i,
                  ms[i]->A.is_valid() ? 1 : 0, xbar.up_a(i).is_ready() ? 1 : 0,
                  xbar.up_b(i).is_valid() ? 1 : 0, ms[i]->B.is_ready() ? 1 : 0,
                  ms[i]->C.is_valid() ? 1 : 0, xbar.up_c(i).is_ready() ? 1 : 0,
                  xbar.up_d(i).is_valid() ? 1 : 0, ms[i]->D.is_ready() ? 1 : 0,
                  ms[i]->E.is_valid() ? 1 : 0, xbar.up_e(i).is_ready() ? 1 : 0);
    line += col;
  }
  char col[128];
  std::snprintf(col, sizeof col, "| dn:a%d%d b%d%d c%d%d d%d%d e%d%d",
                xbar.A.is_valid() ? 1 : 0, sl.A.is_ready() ? 1 : 0,
                sl.B.is_valid() ? 1 : 0, xbar.B.is_ready() ? 1 : 0,
                xbar.C.is_valid() ? 1 : 0, sl.C.is_ready() ? 1 : 0,
                sl.D.is_valid() ? 1 : 0, xbar.D.is_ready() ? 1 : 0,
                xbar.E.is_valid() ? 1 : 0, sl.E.is_ready() ? 1 : 0);
  line += col;
  return line;
}

const char* kWaveHeaderC =
    "--- 跨 link 紧凑图（L{i}/dn:a b c d e 五通道各 valid ready）---\n";

const char* kWaveTitleC =
    "跨 link 紧凑图（L{i}/dn：a/b/c/d/e 五通道各 valid ready）";

std::vector<WaveSection> c_sections(
    const WaveLog& compact,
    const std::vector<std::unique_ptr<TlMonitor>>& mon_up,
    const TlMonitor& mon_dn) {
  std::vector<WaveSection> secs{{kWaveTitleC, compact.all()}};
  const uint32_t n = static_cast<uint32_t>(mon_up.size());
  for (uint32_t i = 0; i < n; ++i) {
    secs.push_back({"L" + dec(i) + " 完整信号图", mon_up[i]->waveform_full()});
  }
  secs.push_back({"dn 完整信号图", mon_dn.waveform_full()});
  return secs;
}

bool is_acquire(OpA op) {
  return op == OpA::AcquireBlock || op == OpA::AcquirePerm;
}

}  // namespace

// ===================================================================
// MultiCTb
// ===================================================================

void MultiCTb::build(const MultiCTbConfig& cfg) {
  cfg_  = cfg;
  up_   = cfg.up;
  up_.level = Level::C;   // 本 fixture 只服务 C 链路，强制以免配错
  down_ = up_;
  down_.o = cfg.down_o != 0 ? cfg.down_o
                            : up_.o + ceil_log2_local(cfg.n_masters);

  masters_.clear();
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    masters_.push_back(
        std::make_unique<TlMaster>(up_, cfg.d_buf_depth, cfg.cap_lines));
  }
  xbar_ = std::make_unique<TlXbar>(up_, down_, cfg.n_masters,
                                   cfg.xbar_a_buf_depth, cfg.xbar_d_buf_depth,
                                   cfg.xbar_b_buf_depth);
  // 末参数是 up_.o —— 义务 9 的 source 拆分点。manager 拿到的是 down_，
  // down_.o 已经加宽，从它推不出拆分点（见 TlSlave 构造注释）。
  slave_ = std::make_unique<TlSlave>(down_, cfg.base, cfg.bytes,
                                     cfg.latency_n, cfg.depth, up_.o);

  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    bind(masters_[i]->A, xbar_->up_a(i));   // A: master -> xbar
    bind(xbar_->up_d(i), masters_[i]->D);   // D: xbar -> master
    bind(xbar_->up_b(i), masters_[i]->B);   // B: xbar -> master
    bind(masters_[i]->C, xbar_->up_c(i));   // C: master -> xbar
    bind(masters_[i]->E, xbar_->up_e(i));   // E: master -> xbar
  }
  bind(xbar_->A, slave_->A);
  bind(slave_->D, xbar_->D);
  bind(slave_->B, xbar_->B);
  bind(xbar_->C, slave_->C);
  bind(xbar_->E, slave_->E);

  // 上游 monitor 禁用 A_STALL（同 MultiMasterTb，设计文档 §5.4）。
  WatchdogLimits w_up = cfg.w;
  w_up.a_stall_limit  = 0;
  mon_up_.clear();
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    mon_up_.push_back(std::make_unique<TlMonitor>(up_, w_up));
    mon_up_[i]->attach(masters_[i]->A, xbar_->up_d(i));
    mon_up_[i]->attach_c(xbar_->up_b(i), masters_[i]->C, masters_[i]->E);
  }
  mon_dn_ = std::make_unique<TlMonitor>(down_, cfg.w);
  mon_dn_->attach(xbar_->A, slave_->D);
  mon_dn_->attach_c(slave_->B, xbar_->C, xbar_->E);

  chk_ = std::make_unique<TlXbarChecker>(up_, down_, cfg.n_masters, cfg.w);
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    chk_->attach_up(i, masters_[i]->A, xbar_->up_d(i));
    chk_->attach_up_c(i, masters_[i]->C, masters_[i]->E, xbar_->up_b(i));
  }
  chk_->attach_down(xbar_->A, slave_->D);
  chk_->attach_down_c(slave_->B, xbar_->C, xbar_->E);

  coh_ = std::make_unique<TlCohChecker>(cfg.n_masters);
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    coh_->attach_up(i, masters_[i]->A, masters_[i]->C, masters_[i]->E,
                    xbar_->up_b(i), xbar_->up_d(i));
  }
  coh_->attach_down(xbar_->A, xbar_->C, xbar_->E, slave_->B, slave_->D);

  sb_ = std::make_unique<TlScoreboard>(up_, cfg.base, cfg.bytes);

  push_fifo_.clear();
  src_to_idx_.clear();
  txn_by_idx_.clear();
  next_idx_.clear();
  checked_.clear();
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    push_fifo_.emplace_back();
    src_to_idx_.emplace_back();
    txn_by_idx_.emplace_back();
    next_idx_.push_back(0);
    checked_.push_back(0);
  }
  wave_.clear();
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this] { return c_sections(wave_, mon_up_, *mon_dn_); });
}

size_t MultiCTb::push(uint32_t master_id, const Txn& t) {
  assert(master_id < cfg_.n_masters);
  std::string why;
  if (!validate_txn(up_, t, &why)) {
    ADD_FAILURE() << "master " << master_id << " txn (rejected, not issued): "
                  << why;
    return kRejectedTxn;
  }
  const size_t idx = next_idx_[master_id]++;
  push_fifo_[master_id].push_back(idx);
  txn_by_idx_[master_id][idx] = t;
  masters_[master_id]->push(t);
  return idx;
}

void MultiCTb::run(uint64_t cycles) {
  for (uint64_t k = 0; k < cycles; ++k) {
    // 顺序固定为 link_id 升序（设计文档 §3.2），保证波形可复现。
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) masters_[i]->tick();
    xbar_->tick();
    slave_->tick();

    // ---- 上游 A 握手归档（同 MultiMasterTb，§7.3）----
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      if (!masters_[i]->A.has_fired()) continue;
      if (push_fifo_[i].empty()) continue;
      const size_t idx = push_fifo_[i].front();
      push_fifo_[i].pop_front();
      src_to_idx_[i][masters_[i]->A.get_signal().source] = idx;
    }

    // ---- 下游 A 握手：scoreboard 的串行化点（§7.2）----
    // Acquire 不进 scoreboard：它没有立即的内存副作用，GrantData 的数据
    // 新鲜度由 coh checker 的 COH_GRANT_FRESH 判定。
    if (xbar_->A.has_fired()) {
      const uint32_t ds   = xbar_->A.get_signal().source;
      const uint32_t link = TlXbarChecker::decode_link(up_, ds);
      const uint32_t src  = TlXbarChecker::decode_source(up_, ds);
      if (link < cfg_.n_masters) {
        auto it = src_to_idx_[link].find(src);
        if (it != src_to_idx_[link].end()) {
          const size_t idx = it->second;
          src_to_idx_[link].erase(it);
          if (!is_acquire(txn_by_idx_[link][idx].opcode)) {
            sb_->apply(link, idx, txn_by_idx_[link][idx]);
          }
        }
      }
    }

    // ---- 下游 C 握手：脏 line 写回参考内存（设计文档 §7.5）----
    if (xbar_->C.has_fired() &&
        (xbar_->C.get_signal().opcode == OpC::ProbeAckData ||
         xbar_->C.get_signal().opcode == OpC::ReleaseData)) {
      sb_->apply_writeback(xbar_->C.get_signal().address, xbar_->C.get_signal().data);
    }

    for (uint32_t i = 0; i < cfg_.n_masters; ++i) mon_up_[i]->sample(cycle_);
    mon_dn_->sample(cycle_);
    chk_->sample(cycle_);
    coh_->sample(cycle_);
    snap_wave();
    ++cycle_;

    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      const std::vector<Rsp>& d = masters_[i]->done();
      while (checked_[i] < d.size()) {
        const Rsp& r = d[checked_[i]++];
        auto it = txn_by_idx_[i].find(r.txn_index);
        // Acquire 的 retire 不进 scoreboard（理由同上）；查不到 txn 的
        // retire 交给 checker 报，不 crash。
        if (it != txn_by_idx_[i].end() && !is_acquire(it->second.opcode)) {
          sb_->check(i, r);
        }
      }
    }
  }
}

bool MultiCTb::run_until_idle(uint64_t budget, bool expect_timeout) {
  for (uint64_t i = 0; i < budget; ++i) {
    run(1);
    bool all_idle = xbar_->idle();
    for (auto& m : masters_) all_idle = all_idle && m->idle();
    if (all_idle) return true;
  }
  if (expect_timeout) {
    std::cout << "\n(预期内的超时)\n" << deadlock_report();
  } else {
    ADD_FAILURE() << deadlock_report();
  }
  return false;
}

void MultiCTb::poke(uint64_t addr, const uint8_t* src, size_t n) {
  slave_->poke(addr, src, n);
  sb_->poke(addr, src, n);
}

void MultiCTb::poke_line(uint64_t line_addr, data_t data) {
  coh_->poke(line_addr, data);
  poke(line_addr, reinterpret_cast<const uint8_t*>(&data), 8);
}

void MultiCTb::snap_wave() {
  wave_.push(wave_line_c(cycle_, masters_, *xbar_, *slave_));
}

std::string MultiCTb::waveform() const {
  return std::string(kWaveHeaderC) + wave_.tail(TlMonitor::kWaveTail);
}

std::string MultiCTb::waveform(uint32_t link_id) const {
  if (link_id == cfg_.n_masters) return mon_dn_->waveform();
  assert(link_id < cfg_.n_masters);
  return mon_up_[link_id]->waveform();
}

std::string MultiCTb::deadlock_report() const {
  std::string s = "DEADLOCK/LIVELOCK: not idle after " + dec(cycle_) +
                  " cycles\n";
  for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
    s += "  master " + dec(i) + ": registered=" + dec(next_idx_[i]) +
         " completed=" + dec(masters_[i]->done().size()) +
         " idle=" + dec(masters_[i]->idle() ? 1 : 0) + "\n";
  }
  s += "  xbar idle=" + dec(xbar_->idle() ? 1 : 0) +
       " scoreboard_pending=" + dec(sb_->pending()) + "\n";
  return s;
}

std::string MultiCTb::violations_report() const {
  std::string s;
  for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
    for (const Violation& v : mon_up_[i]->violations()) {
      s += "  [L" + dec(i) + "] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
      if (!v.detail.empty()) s += "      " + v.detail + "\n";
    }
  }
  for (const Violation& v : mon_dn_->violations()) {
    s += "  [dn] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  for (const Violation& v : chk_->violations()) {
    s += "  [xbar] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  for (const Violation& v : coh_->violations()) {
    s += "  [coh] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

std::string MultiCTb::mismatches_report() const {
  std::string s = "DATA MISMATCHES (" + dec(sb_->mismatches().size()) + "):\n";
  for (const auto& m : sb_->mismatches()) s += "  " + m + "\n";
  return s;
}

void MultiCTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (!masters_.empty() && !expect_violations_) {
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      EXPECT_TRUE(mon_up_[i]->violations().empty())
          << "upstream link " << i << " violations:\n" << violations_report();
    }
    EXPECT_TRUE(mon_dn_->violations().empty())
        << "downstream violations:\n" << violations_report();
    EXPECT_TRUE(chk_->violations().empty())
        << "xbar checker violations:\n" << violations_report();
    EXPECT_TRUE(coh_->violations().empty())
        << "coh checker violations:\n" << violations_report();
    EXPECT_TRUE(sb_->mismatches().empty()) << mismatches_report();
    EXPECT_EQ(sb_->pending(), 0u) << "some transactions never completed";
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      EXPECT_TRUE(masters_[i]->idle())
          << "master " << i << " not idle\n" << deadlock_report();
    }
    EXPECT_TRUE(xbar_->idle()) << "xbar not idle\n" << deadlock_report();
  }
  if (!masters_.empty() && ::testing::Test::HasFailure()) {
    std::cout << "\n" << waveform();
  }
  // 守卫按真正被解引用的 mon_dn_ 判（三个既有 fixture 的同一条注释）。
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(c_sections(wave_, mon_up_, *mon_dn_));
  }
}

// ===================================================================
// StubCTb
// ===================================================================

void StubCTb::build(uint32_t n_masters, WatchdogLimits w) {
  up_   = {};
  up_.level = Level::C;
  down_ = up_;
  down_.o = up_.o + ceil_log2_local(n_masters);

  m_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    m_.push_back(std::make_unique<TlStubMaster>(up_));
  }
  xbar_ = std::make_unique<TlStubXbar>(up_, down_, n_masters);
  s_    = std::make_unique<TlStubSlave>(down_);
  // 不开 auto_respond：manager 行为全部由 drive_b/drive_d 逐拍脚本化
  // （stub_slave.h：确定性撞车需要逐拍脚本，auto 反而把时序藏起来）。

  for (uint32_t i = 0; i < n_masters; ++i) {
    bind(m_[i]->A, xbar_->up_a(i));
    bind(xbar_->up_d(i), m_[i]->D);
    bind(xbar_->up_b(i), m_[i]->B);
    bind(m_[i]->C, xbar_->up_c(i));
    bind(m_[i]->E, xbar_->up_e(i));
  }
  bind(xbar_->A, s_->A);
  bind(s_->D, xbar_->D);
  bind(s_->B, xbar_->B);
  bind(xbar_->C, s_->C);
  bind(xbar_->E, s_->E);

  WatchdogLimits w_up = w;
  w_up.a_stall_limit  = 0;
  mon_up_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    mon_up_.push_back(std::make_unique<TlMonitor>(up_, w_up));
    mon_up_[i]->attach(m_[i]->A, xbar_->up_d(i));
    mon_up_[i]->attach_c(xbar_->up_b(i), m_[i]->C, m_[i]->E);
  }
  mon_dn_ = std::make_unique<TlMonitor>(down_, w);
  mon_dn_->attach(xbar_->A, s_->D);
  mon_dn_->attach_c(s_->B, xbar_->C, xbar_->E);

  chk_ = std::make_unique<TlXbarChecker>(up_, down_, n_masters, w);
  for (uint32_t i = 0; i < n_masters; ++i) {
    chk_->attach_up(i, m_[i]->A, xbar_->up_d(i));
    chk_->attach_up_c(i, m_[i]->C, m_[i]->E, xbar_->up_b(i));
  }
  chk_->attach_down(xbar_->A, s_->D);
  chk_->attach_down_c(s_->B, xbar_->C, xbar_->E);

  coh_ = std::make_unique<TlCohChecker>(n_masters);
  for (uint32_t i = 0; i < n_masters; ++i) {
    coh_->attach_up(i, m_[i]->A, m_[i]->C, m_[i]->E, xbar_->up_b(i),
                    xbar_->up_d(i));
  }
  coh_->attach_down(xbar_->A, xbar_->C, xbar_->E, s_->B, s_->D);

  wave_.clear();
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this] { return c_sections(wave_, mon_up_, *mon_dn_); });
}

void StubCTb::run(uint64_t cycles) {
  for (uint64_t k = 0; k < cycles; ++k) {
    for (auto& m : m_) m->tick();
    xbar_->tick();
    s_->tick();
    for (auto& mon : mon_up_) mon->sample(cycle_);
    mon_dn_->sample(cycle_);
    chk_->sample(cycle_);
    coh_->sample(cycle_);
    snap_wave();
    ++cycle_;
  }
}

void StubCTb::drive_a(uint32_t link, const ChanA& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_a(sig, valid);
}
void StubCTb::drive_c(uint32_t link, const ChanC& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_c(sig, valid);
}
void StubCTb::drive_e(uint32_t link, const ChanE& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_e(sig, valid);
}
void StubCTb::drive_b(const ChanB& sig, bool valid) { s_->drive_b(sig, valid); }
void StubCTb::drive_d(const ChanD& sig, bool valid) { s_->drive_d(sig, valid); }

ChanA StubCTb::legal_acquire(uint64_t line, Grow g, uint32_t src) const {
  ChanA s;
  s.opcode  = OpA::AcquireBlock;
  s.param   = static_cast<uint8_t>(g);
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  s.mask    = static_cast<mask_t>((1u << up_.w) - 1u);
  return s;
}

ChanB StubCTb::legal_probe(uint64_t line, Cap cap, uint32_t src) const {
  ChanB s;
  s.opcode  = OpB::ProbeBlock;
  s.param   = static_cast<uint8_t>(cap);
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  s.mask    = static_cast<mask_t>((1u << up_.w) - 1u);
  return s;
}

ChanC StubCTb::legal_probeack(uint64_t line, uint8_t shrink,
                              uint32_t src) const {
  ChanC s;
  s.opcode  = OpC::ProbeAck;
  s.param   = shrink;
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  return s;
}

ChanC StubCTb::legal_release(uint64_t line, uint8_t shrink,
                             uint32_t src) const {
  ChanC s;
  s.opcode  = OpC::Release;
  s.param   = shrink;
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  return s;
}

ChanD StubCTb::legal_grant(uint64_t line, Cap cap, uint32_t src,
                           uint32_t sink) const {
  ChanD s;
  s.opcode = OpD::Grant;
  s.param  = static_cast<uint8_t>(cap);
  s.size   = up_.max_size();
  s.source = src;
  s.sink   = sink;
  (void)line;  // D 无 address（Table 9）；line 只用于文档化调用点
  return s;
}

bool StubCTb::mon_has_rule(uint32_t link, const char* r) const {
  assert(link < mon_up_.size());
  return violations_contain(mon_up_[link]->violations(), r);
}
bool StubCTb::mon_dn_has_rule(const char* r) const {
  return violations_contain(mon_dn_->violations(), r);
}
bool StubCTb::xbar_has_rule(const char* r) const {
  return violations_contain(chk_->violations(), r);
}
bool StubCTb::coh_has_rule(const char* r) const {
  return violations_contain(coh_->violations(), r);
}

std::string StubCTb::report() const {
  std::string s;
  for (uint32_t i = 0; i < mon_up_.size(); ++i) {
    for (const Violation& v : mon_up_[i]->violations()) {
      s += "  [L" + dec(i) + "] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
      if (!v.detail.empty()) s += "      " + v.detail + "\n";
    }
  }
  for (const Violation& v : mon_dn_->violations()) {
    s += "  [dn] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  for (const Violation& v : chk_->violations()) {
    s += "  [xbar] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  for (const Violation& v : coh_->violations()) {
    s += "  [coh] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

void StubCTb::snap_wave() {
  wave_.push(wave_line_c(cycle_, m_, *xbar_, *s_));
}

void StubCTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (!m_.empty() && !expect_violations_) {
    for (uint32_t i = 0; i < mon_up_.size(); ++i) {
      EXPECT_TRUE(mon_up_[i]->violations().empty()) << report();
    }
    EXPECT_TRUE(mon_dn_->violations().empty()) << report();
    EXPECT_TRUE(chk_->violations().empty()) << report();
    EXPECT_TRUE(coh_->violations().empty()) << report();
  }
  if (!m_.empty() && ::testing::Test::HasFailure()) {
    std::cout << "\n" << std::string(kWaveHeaderC) +
                             wave_.tail(TlMonitor::kWaveTail);
  }
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(c_sections(wave_, mon_up_, *mon_dn_));
  }
}

// ===================================================================
// RealXbarStubCTb
// ===================================================================

void RealXbarStubCTb::build(uint32_t n_masters, WatchdogLimits w,
                            uint32_t xbar_a_buf_depth,
                            uint32_t xbar_d_buf_depth,
                            uint32_t xbar_b_buf_depth) {
  up_   = {};
  up_.level = Level::C;
  down_ = up_;
  down_.o = up_.o + ceil_log2_local(n_masters);

  m_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    m_.push_back(std::make_unique<TlStubMaster>(up_));
  }
  xbar_ = std::make_unique<TlXbar>(up_, down_, n_masters, xbar_a_buf_depth,
                                   xbar_d_buf_depth, xbar_b_buf_depth);
  s_    = std::make_unique<TlStubSlave>(down_);

  for (uint32_t i = 0; i < n_masters; ++i) {
    bind(m_[i]->A, xbar_->up_a(i));
    bind(xbar_->up_d(i), m_[i]->D);
    bind(xbar_->up_b(i), m_[i]->B);
    bind(m_[i]->C, xbar_->up_c(i));
    bind(m_[i]->E, xbar_->up_e(i));
  }
  bind(xbar_->A, s_->A);
  bind(s_->D, xbar_->D);
  bind(s_->B, xbar_->B);
  bind(xbar_->C, s_->C);
  bind(xbar_->E, s_->E);

  WatchdogLimits w_up = w;
  w_up.a_stall_limit  = 0;
  mon_up_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    mon_up_.push_back(std::make_unique<TlMonitor>(up_, w_up));
    mon_up_[i]->attach(m_[i]->A, xbar_->up_d(i));
    mon_up_[i]->attach_c(xbar_->up_b(i), m_[i]->C, m_[i]->E);
  }
  mon_dn_ = std::make_unique<TlMonitor>(down_, w);
  mon_dn_->attach(xbar_->A, s_->D);
  mon_dn_->attach_c(s_->B, xbar_->C, xbar_->E);

  chk_ = std::make_unique<TlXbarChecker>(up_, down_, n_masters, w);
  for (uint32_t i = 0; i < n_masters; ++i) {
    chk_->attach_up(i, m_[i]->A, xbar_->up_d(i));
    chk_->attach_up_c(i, m_[i]->C, m_[i]->E, xbar_->up_b(i));
  }
  chk_->attach_down(xbar_->A, s_->D);
  chk_->attach_down_c(s_->B, xbar_->C, xbar_->E);

  // 不挂 coh checker：本 fixture 用脚本化的片段流（单独压 B 背压等），
  // 不构成完整事务，权限参考表必然误报——它的战场在 MultiCTb / StubCTb。

  wave_.clear();
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this] { return c_sections(wave_, mon_up_, *mon_dn_); });
}

void RealXbarStubCTb::run(uint64_t cycles) {
  for (uint64_t k = 0; k < cycles; ++k) {
    for (auto& m : m_) m->tick();
    xbar_->tick();
    s_->tick();
    for (auto& mon : mon_up_) mon->sample(cycle_);
    mon_dn_->sample(cycle_);
    chk_->sample(cycle_);
    snap_wave();
    ++cycle_;
  }
}

void RealXbarStubCTb::drive_a(uint32_t link, const ChanA& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_a(sig, valid);
}
void RealXbarStubCTb::drive_c(uint32_t link, const ChanC& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_c(sig, valid);
}
void RealXbarStubCTb::drive_e(uint32_t link, const ChanE& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_e(sig, valid);
}
void RealXbarStubCTb::drive_b(const ChanB& sig, bool valid) {
  s_->drive_b(sig, valid);
}
void RealXbarStubCTb::set_b_ready_pattern(uint32_t link, ReadyPattern p) {
  assert(link < m_.size());
  m_[link]->set_b_ready_pattern(p);
}
void RealXbarStubCTb::set_c_ready_pattern(ReadyPattern p) {
  s_->set_c_ready_pattern(p);
}
void RealXbarStubCTb::set_e_ready_pattern(ReadyPattern p) {
  s_->set_e_ready_pattern(p);
}

ChanA RealXbarStubCTb::legal_acquire(uint64_t line, Grow g,
                                     uint32_t src) const {
  ChanA s;
  s.opcode  = OpA::AcquireBlock;
  s.param   = static_cast<uint8_t>(g);
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  s.mask    = static_cast<mask_t>((1u << up_.w) - 1u);
  return s;
}

ChanB RealXbarStubCTb::legal_probe(uint64_t line, Cap cap,
                                   uint32_t src) const {
  ChanB s;
  s.opcode  = OpB::ProbeBlock;
  s.param   = static_cast<uint8_t>(cap);
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  s.mask    = static_cast<mask_t>((1u << up_.w) - 1u);
  return s;
}

ChanC RealXbarStubCTb::legal_probeack(uint64_t line, uint8_t shrink,
                                      uint32_t src) const {
  ChanC s;
  s.opcode  = OpC::ProbeAck;
  s.param   = shrink;
  s.address = line;
  s.size    = up_.max_size();
  s.source  = src;
  return s;
}

ChanE RealXbarStubCTb::legal_grantack(uint32_t sink) const {
  ChanE s;
  s.sink = sink;
  return s;
}

bool RealXbarStubCTb::mon_has_rule(uint32_t link, const char* r) const {
  assert(link < mon_up_.size());
  return violations_contain(mon_up_[link]->violations(), r);
}
bool RealXbarStubCTb::xbar_has_rule(const char* r) const {
  return violations_contain(chk_->violations(), r);
}

std::string RealXbarStubCTb::report() const {
  std::string s;
  for (uint32_t i = 0; i < mon_up_.size(); ++i) {
    for (const Violation& v : mon_up_[i]->violations()) {
      s += "  [L" + dec(i) + "] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
      if (!v.detail.empty()) s += "      " + v.detail + "\n";
    }
  }
  for (const Violation& v : mon_dn_->violations()) {
    s += "  [dn] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  for (const Violation& v : chk_->violations()) {
    s += "  [xbar] cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

void RealXbarStubCTb::snap_wave() {
  wave_.push(wave_line_c(cycle_, m_, *xbar_, *s_));
}

void RealXbarStubCTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (!m_.empty() && !expect_violations_) {
    for (uint32_t i = 0; i < mon_up_.size(); ++i) {
      EXPECT_TRUE(mon_up_[i]->violations().empty()) << report();
    }
    EXPECT_TRUE(mon_dn_->violations().empty()) << report();
    EXPECT_TRUE(chk_->violations().empty()) << report();
  }
  if (!m_.empty() && ::testing::Test::HasFailure()) {
    std::cout << "\n" << std::string(kWaveHeaderC) +
                             wave_.tail(TlMonitor::kWaveTail);
  }
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(c_sections(wave_, mon_up_, *mon_dn_));
  }
}

}  // namespace tl
