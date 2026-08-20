#include "multi_tb.h"

#include <cassert>
#include <cstdio>
#include <iostream>

namespace tl {

namespace {

// tb 自己那份 ceil_log2（设计文档 §6.1 的共享禁令只约束 checker 与 DUT 之间；
// 这里是 fixture 推导 down.o 用，TlXbar 构造断言会交叉验证两者一致）。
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

// 跨 link 紧凑图的单行快照。三个 fixture 的 master/xbar/slave 是真/stub 的不同
// 组合（类型各异），但这四个端口的名字一致，用模板收敛成一份实现——同一个格式
// 抄三遍，日后必然各自漂移。
template <class Masters, class Xbar, class Slave>
std::string wave_line(uint64_t cycle, const Masters& ms, Xbar& xbar, Slave& sl) {
  std::string line = "  " + dec(cycle) + "  ";
  const uint32_t n = static_cast<uint32_t>(ms.size());
  for (uint32_t i = 0; i < n; ++i) {
    char col[64];
    std::snprintf(col, sizeof col, "L%u:%d%d/%d%d ", i,
                  ms[i]->A.is_valid() ? 1 : 0, xbar.up_a(i).is_ready() ? 1 : 0,
                  xbar.up_d(i).is_valid() ? 1 : 0, ms[i]->D.is_ready() ? 1 : 0);
    line += col;
    if (ms[i]->A.is_valid()) line += "a" + dec(ms[i]->A.get_signal().source) + " ";
    if (xbar.up_d(i).is_valid()) line += "d" + dec(xbar.up_d(i).get_signal().source) + " ";
  }
  char col[96];
  std::snprintf(col, sizeof col, "| dn:%d%d/%d%d ", xbar.A.is_valid() ? 1 : 0,
                sl.A.is_ready() ? 1 : 0, sl.D.is_valid() ? 1 : 0, xbar.D.is_ready() ? 1 : 0);
  line += col;
  if (xbar.A.is_valid()) line += "a" + dec(xbar.A.get_signal().source) + " ";
  if (sl.D.is_valid()) line += "d" + dec(sl.D.get_signal().source) + " ";
  return line;
}

const char* kWaveHeader =
    "--- 跨 link 紧凑图（L{i}:a_valid a_ready/d_valid d_ready）---\n";

// 段标题用的纯标题。**不要**改 kWaveHeader 去拼这一行——那个字面量里
// `d_ready）---` 之间没有空格，重新拼装极易多写一个，而终端输出必须与改动前
// 逐字节一致（完成判据第 2 条，且是人工核对）。两个常量，零风险。
// 图例必须带在标题里：文件是给人事后翻阅、diff、贴进 issue 的那份产物，是**最**
// 需要自解释的。终端那份的图例在 kWaveHeader 里，文件段只有标题这一行可用；不带
// 图例的话读者看到 `L0:01/01 | dn:01/01` 无从知道哪一位是 valid 哪一位是 ready。
// 后缀 a<src>/d<src> 也必须解释：上游 a<src> 与下游 dn 那份 a<src> 的对照，正是
// XBAR_A_SOURCE_MAP / XBAR_D_SOURCE_UNMAP 盯的 source ID 重映射，是这张图里最有
// 诊断价值的一对 token。kWaveTitle 只走文件那一路（终端用 kWaveHeader），改它不
// 影响终端逐字节一致。
const char* kWaveTitle =
    "跨 link 紧凑图（L{i}:a_valid a_ready/d_valid d_ready；"
    "a<src>/d<src> = 该 beat 的 source）";

// 3 个 multi fixture 的段构成完全相同，收敛成一份：紧凑图看全局定位到「第几拍开始
// 不对」，再按 link 翻完整信号图看 opcode / addr / source。段序先全局后细节。
std::vector<WaveSection> multi_sections(
    const WaveLog& compact,
    const std::vector<std::unique_ptr<TlMonitor>>& mon_up,
    const TlMonitor& mon_dn) {
  std::vector<WaveSection> secs{{kWaveTitle, compact.all()}};
  const uint32_t n = static_cast<uint32_t>(mon_up.size());
  for (uint32_t i = 0; i < n; ++i) {
    secs.push_back({"L" + dec(i) + " 完整信号图", mon_up[i]->waveform_full()});
  }
  secs.push_back({"dn 完整信号图", mon_dn.waveform_full()});
  return secs;
}

}  // namespace

// ===================================================================
// MultiMasterTb
// ===================================================================

void MultiMasterTb::build(const MultiTbConfig& cfg) {
  cfg_  = cfg;
  up_   = cfg.up;
  down_ = up_;
  down_.o = cfg.down_o != 0 ? cfg.down_o
                            : up_.o + ceil_log2_local(cfg.n_masters);

  masters_.clear();
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    masters_.push_back(std::make_unique<TlMaster>(up_, cfg.d_buf_depth));
  }
  xbar_ = std::make_unique<TlXbar>(up_, down_, cfg.n_masters,
                                   cfg.xbar_a_buf_depth, cfg.xbar_d_buf_depth);
  // 末参数是 up_.o —— 义务 9 的 source 拆分点。slave 拿到的是 down_，
  // down_.o 已经加宽，从它推不出拆分点（见 TlSlave 构造注释）。
  slave_ = std::make_unique<TlSlave>(down_, cfg.base, cfg.bytes,
                                     cfg.latency_n, cfg.depth, up_.o);

  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    bind(masters_[i]->A, xbar_->up_a(i));   // A: master -> xbar
    bind(xbar_->up_d(i), masters_[i]->D);   // D: xbar -> master
  }
  bind(xbar_->A, slave_->A);                // A: xbar -> slave
  bind(slave_->D, xbar_->D);                // D: slave -> xbar

  // 上游 monitor 禁用 A_STALL（a_stall_limit = 0 哨兵，设计文档 §5.4）：
  // 正确的豁免判据是「xbar 在下游有未答复消息」，上游 monitor 看不见下游。
  WatchdogLimits w_up = cfg.w;
  w_up.a_stall_limit  = 0;
  mon_up_.clear();
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    mon_up_.push_back(std::make_unique<TlMonitor>(up_, w_up));
    mon_up_[i]->attach(masters_[i]->A, xbar_->up_d(i));
  }
  // 下游 monitor 照常启用：xbar 是发送方、slave 是接收方，现有豁免判据
  // （slave 在途表非空）正是 §5.2 的原意。
  mon_dn_ = std::make_unique<TlMonitor>(down_, cfg.w);
  mon_dn_->attach(xbar_->A, slave_->D);

  chk_ = std::make_unique<TlXbarChecker>(up_, down_, cfg.n_masters, cfg.w);
  for (uint32_t i = 0; i < cfg.n_masters; ++i) {
    chk_->attach_up(i, masters_[i]->A, xbar_->up_d(i));
  }
  chk_->attach_down(xbar_->A, slave_->D);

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
  wave_arm_crash_dump([this] { return multi_sections(wave_, mon_up_, *mon_dn_); });
}

size_t MultiMasterTb::push(uint32_t master_id, const Txn& t) {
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

void MultiMasterTb::run(uint64_t cycles) {
  for (uint64_t k = 0; k < cycles; ++k) {
    // 顺序固定为 link_id 升序（设计文档 §3.2），保证波形可复现。
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) masters_[i]->tick();
    xbar_->tick();
    slave_->tick();

    // ---- 上游 A 握手归档：xbar 本拍 fire() 落了锁，master 下一拍才清 ----
    // 「link i 上第 k 次 A 握手 == master i 的第 k 条 push」（§7.3）：master
    // 按 push 顺序 FIFO 发出，故弹自身 FIFO 即得 txn_index。
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      if (!masters_[i]->A.has_fired()) continue;
      if (push_fifo_[i].empty()) continue;  // 事务层无对应条目：tb 直驱端口才会
      const size_t idx = push_fifo_[i].front();
      push_fifo_[i].pop_front();
      src_to_idx_[i][masters_[i]->A.get_signal().source] = idx;
    }

    // ---- 下游 A 握手：scoreboard 的串行化点（§7.2）----
    if (xbar_->A.has_fired()) {
      const uint32_t ds   = xbar_->A.get_signal().source;
      const uint32_t link = TlXbarChecker::decode_link(up_, ds);
      const uint32_t src  = TlXbarChecker::decode_source(up_, ds);
      if (link < cfg_.n_masters) {
        auto it = src_to_idx_[link].find(src);
        if (it != src_to_idx_[link].end()) {
          const size_t idx = it->second;
          src_to_idx_[link].erase(it);
          sb_->apply(link, idx, txn_by_idx_[link][idx]);
        }
        // 查不到 = DUT 凭空造/篡改了 source：不 crash，让 checker 报
        // XBAR_A_NO_INVENT / XBAR_A_SOURCE_MAP。
      }
    }

    for (uint32_t i = 0; i < cfg_.n_masters; ++i) mon_up_[i]->sample(cycle_);
    mon_dn_->sample(cycle_);
    chk_->sample(cycle_);
    snap_wave();
    ++cycle_;

    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      const std::vector<Rsp>& d = masters_[i]->done();
      while (checked_[i] < d.size()) sb_->check(i, d[checked_[i]++]);
    }
  }
}

bool MultiMasterTb::run_until_idle(uint64_t budget, bool expect_timeout) {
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

void MultiMasterTb::poke(uint64_t addr, const uint8_t* src, size_t n) {
  slave_->poke(addr, src, n);
  sb_->poke(addr, src, n);
}

void MultiMasterTb::snap_wave() {
  // 紧凑图：每周期一行，每条 link 的 a/d valid/ready + 下游一组。
  // N+1 份完整 33 行波形直接拼起来会把真正有用的几行埋掉（设计文档 §8.2）——
  // 这只约束**终端**；文件那一路刻意拼全量，见 multi_sections。
  wave_.push(wave_line(cycle_, masters_, *xbar_, *slave_));
}

std::string MultiMasterTb::waveform() const {
  return std::string(kWaveHeader) + wave_.tail(TlMonitor::kWaveTail);
}

std::string MultiMasterTb::waveform(uint32_t link_id) const {
  if (link_id == cfg_.n_masters) return mon_dn_->waveform();
  assert(link_id < cfg_.n_masters);
  return mon_up_[link_id]->waveform();
}

std::string MultiMasterTb::deadlock_report() const {
  std::string s = "DEADLOCK/LIVELOCK: not idle after " + dec(cycle_) +
                  " cycles\n";
  for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
    s += "  master " + dec(i) + ": registered=" + dec(next_idx_[i]) +
         " completed=" + dec(masters_[i]->done().size()) +
         " idle=" + dec(masters_[i]->idle() ? 1 : 0) + "\n";
  }
  s += "  xbar idle=" + dec(xbar_->idle() ? 1 : 0) +
       " scoreboard_pending=" + dec(sb_->pending()) + "\n";
  for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
    s += "  L" + dec(i) + " A: valid=" + dec(masters_[i]->A.is_valid() ? 1 : 0) +
         " ready=" + dec(xbar_->up_a(i).is_ready() ? 1 : 0) +
         "  D: valid=" + dec(xbar_->up_d(i).is_valid() ? 1 : 0) +
         " ready=" + dec(masters_[i]->D.is_ready() ? 1 : 0) + "\n";
  }
  s += "  dn A: valid=" + dec(xbar_->A.is_valid() ? 1 : 0) +
       " ready=" + dec(slave_->A.is_ready() ? 1 : 0) +
       "  D: valid=" + dec(slave_->D.is_valid() ? 1 : 0) +
       " ready=" + dec(xbar_->D.is_ready() ? 1 : 0) + "\n";
  return s;
}

std::string MultiMasterTb::violations_report() const {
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
  return s;
}

std::string MultiMasterTb::mismatches_report() const {
  std::string s = "DATA MISMATCHES (" + dec(sb_->mismatches().size()) + "):\n";
  for (const auto& m : sb_->mismatches()) s += "  " + m + "\n";
  return s;
}

void MultiMasterTb::TearDown() {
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
    EXPECT_TRUE(sb_->mismatches().empty()) << mismatches_report();
    EXPECT_EQ(sb_->pending(), 0u) << "some transactions never completed";
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      EXPECT_TRUE(masters_[i]->idle())
          << "master " << i << " not idle\n" << deadlock_report();
    }
    EXPECT_TRUE(xbar_->idle()) << "xbar not idle\n" << deadlock_report();
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      EXPECT_FALSE(masters_[i]->A.is_valid()) << "L" << i << " a_valid still high";
      EXPECT_FALSE(xbar_->up_d(i).is_valid()) << "L" << i << " d_valid still high";
    }
    EXPECT_FALSE(xbar_->A.is_valid()) << "downstream a_valid still high";
    EXPECT_FALSE(slave_->D.is_valid()) << "downstream d_valid still high";
  }
  if (::testing::Test::HasFailure()) {
    std::cout << "\n" << waveform();
  }
  // 守卫必须是 mon_dn_ 而不是 !masters_.empty()：*mon_dn_ 是这里真正被解引用的
  // 指针，build() 之前它是空 unique_ptr，而实参在调用前就会求值。上面那行终端转储
  // 不带守卫只是因为 waveform() 不碰任何指针，纯属巧合。两条会撞上来的路径：
  // TL_WAVE=all 让 wave_should_write(false) 对**每个**测试为真，于是任何跳过
  // build() 的测试都会段错误；默认策略下，在 build() **之前**就失败的测试会在
  // TearDown 里段错误，把刚失败那个测试的报告一起毁掉。
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(multi_sections(wave_, mon_up_, *mon_dn_));
  }
}

// ===================================================================
// StubXbarTb
// ===================================================================

void StubXbarTb::build(uint32_t n_masters, const LinkParams& up,
                       uint32_t slave_latency, WatchdogLimits w) {
  up_   = up;
  down_ = up_;
  down_.o = up_.o + ceil_log2_local(n_masters);

  m_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    m_.push_back(std::make_unique<TlStubMaster>(up_));
  }
  xbar_ = std::make_unique<TlStubXbar>(up_, down_, n_masters);
  s_    = std::make_unique<TlStubSlave>(down_);
  s_->set_auto_respond(slave_latency);

  for (uint32_t i = 0; i < n_masters; ++i) {
    bind(m_[i]->A, xbar_->up_a(i));
    bind(xbar_->up_d(i), m_[i]->D);
  }
  bind(xbar_->A, s_->A);
  bind(s_->D, xbar_->D);

  WatchdogLimits w_up = w;
  w_up.a_stall_limit  = 0;  // 同 MultiMasterTb：上游 monitor 看不见下游
  mon_up_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    mon_up_.push_back(std::make_unique<TlMonitor>(up_, w_up));
    mon_up_[i]->attach(m_[i]->A, xbar_->up_d(i));
  }
  mon_dn_ = std::make_unique<TlMonitor>(down_, w);
  mon_dn_->attach(xbar_->A, s_->D);

  chk_ = std::make_unique<TlXbarChecker>(up_, down_, n_masters, w);
  for (uint32_t i = 0; i < n_masters; ++i) {
    chk_->attach_up(i, m_[i]->A, xbar_->up_d(i));
  }
  chk_->attach_down(xbar_->A, s_->D);

  wave_.clear();
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this] { return multi_sections(wave_, mon_up_, *mon_dn_); });
}

void StubXbarTb::run(uint64_t cycles) {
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

void StubXbarTb::snap_wave() {
  wave_.push(wave_line(cycle_, m_, *xbar_, *s_));
}

std::string StubXbarTb::waveform() const {
  return std::string(kWaveHeader) + wave_.tail(TlMonitor::kWaveTail);
}

std::string StubXbarTb::waveform(uint32_t link_id) const {
  if (link_id == m_.size()) return mon_dn_->waveform();
  assert(link_id < m_.size());
  return mon_up_[link_id]->waveform();
}

void StubXbarTb::drive_a(uint32_t link, const ChanA& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_a(sig, valid);
}

ChanA StubXbarTb::legal_get(uint64_t addr, uint8_t size, uint32_t src) const {
  ChanA s;
  s.opcode  = OpA::Get;
  s.address = addr;
  s.size    = size;
  s.source  = src;
  s.mask    = active_mask(up_, addr, size);
  return s;
}

ChanA StubXbarTb::legal_put_full(uint64_t addr, uint8_t size, data_t data,
                                 uint32_t src) const {
  ChanA s;
  s.opcode  = OpA::PutFullData;
  s.address = addr;
  s.size    = size;
  s.source  = src;
  s.data    = data;
  s.mask    = active_mask(up_, addr, size);
  return s;
}

bool StubXbarTb::xbar_has_rule(const char* r) const {
  return violations_contain(chk_->violations(), r);
}

std::string StubXbarTb::report() const {
  std::string s = "XBAR CHECKER VIOLATIONS (" + dec(chk_->violations().size()) +
                  "):\n";
  for (const Violation& v : chk_->violations()) {
    s += "  cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  s += "MONITOR VIOLATIONS:";
  for (uint32_t i = 0; i < mon_up_.size(); ++i) {
    for (const Violation& v : mon_up_[i]->violations()) {
      s += "\n  [L" + dec(i) + "] cycle " + dec(v.cycle) + ": " + v.rule;
    }
  }
  for (const Violation& v : mon_dn_->violations()) {
    s += "\n  [dn] cycle " + dec(v.cycle) + ": " + v.rule;
  }
  s += "\n";
  return s;
}

void StubXbarTb::TearDown() {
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
    std::cout << "\n" << waveform();
  }
  // 守卫用 mon_dn_ 而不是 !m_.empty()：*mon_dn_ 是这里真正被解引用的那个指针，
  // 按它判直接成立；m_ 只是代理，还得额外论证它与 monitor 在 build() 里的先后。
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(multi_sections(wave_, mon_up_, *mon_dn_));
  }
}

// ===================================================================
// RealXbarStubTb
// ===================================================================

void RealXbarStubTb::build(uint32_t n_masters, const LinkParams& up,
                           uint32_t slave_latency, WatchdogLimits w,
                           uint32_t xbar_a_buf_depth,
                           uint32_t xbar_d_buf_depth) {
  up_   = up;
  down_ = up_;
  down_.o = up_.o + ceil_log2_local(n_masters);

  m_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    m_.push_back(std::make_unique<TlStubMaster>(up_));
  }
  xbar_ = std::make_unique<TlXbar>(up_, down_, n_masters, xbar_a_buf_depth,
                                   xbar_d_buf_depth);
  s_    = std::make_unique<TlStubSlave>(down_);
  s_->set_auto_respond(slave_latency);

  for (uint32_t i = 0; i < n_masters; ++i) {
    bind(m_[i]->A, xbar_->up_a(i));
    bind(xbar_->up_d(i), m_[i]->D);
  }
  bind(xbar_->A, s_->A);
  bind(s_->D, xbar_->D);

  WatchdogLimits w_up = w;
  w_up.a_stall_limit  = 0;
  mon_up_.clear();
  for (uint32_t i = 0; i < n_masters; ++i) {
    mon_up_.push_back(std::make_unique<TlMonitor>(up_, w_up));
    mon_up_[i]->attach(m_[i]->A, xbar_->up_d(i));
  }
  mon_dn_ = std::make_unique<TlMonitor>(down_, w);
  mon_dn_->attach(xbar_->A, s_->D);

  chk_ = std::make_unique<TlXbarChecker>(up_, down_, n_masters, w);
  for (uint32_t i = 0; i < n_masters; ++i) {
    chk_->attach_up(i, m_[i]->A, xbar_->up_d(i));
  }
  chk_->attach_down(xbar_->A, s_->D);

  wave_.clear();
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this] { return multi_sections(wave_, mon_up_, *mon_dn_); });
}

void RealXbarStubTb::run(uint64_t cycles) {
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

void RealXbarStubTb::snap_wave() {
  wave_.push(wave_line(cycle_, m_, *xbar_, *s_));
}

std::string RealXbarStubTb::waveform() const {
  return std::string(kWaveHeader) + wave_.tail(TlMonitor::kWaveTail);
}

std::string RealXbarStubTb::waveform(uint32_t link_id) const {
  if (link_id == m_.size()) return mon_dn_->waveform();
  assert(link_id < m_.size());
  return mon_up_[link_id]->waveform();
}

void RealXbarStubTb::drive_a(uint32_t link, const ChanA& sig, bool valid) {
  assert(link < m_.size());
  m_[link]->drive_a(sig, valid);
}

ChanA RealXbarStubTb::legal_get(uint64_t addr, uint8_t size,
                                uint32_t src) const {
  ChanA s;
  s.opcode  = OpA::Get;
  s.address = addr;
  s.size    = size;
  s.source  = src;
  s.mask    = active_mask(up_, addr, size);
  return s;
}

ChanA RealXbarStubTb::legal_put_full(uint64_t addr, uint8_t size, data_t data,
                                     uint32_t src) const {
  ChanA s;
  s.opcode  = OpA::PutFullData;
  s.address = addr;
  s.size    = size;
  s.source  = src;
  s.data    = data;
  s.mask    = active_mask(up_, addr, size);
  return s;
}

bool RealXbarStubTb::xbar_has_rule(const char* r) const {
  return violations_contain(chk_->violations(), r);
}

std::string RealXbarStubTb::report() const {
  std::string s = "XBAR CHECKER VIOLATIONS (" + dec(chk_->violations().size()) +
                  "):\n";
  for (const Violation& v : chk_->violations()) {
    s += "  cycle " + dec(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  // monitor violations 同样列出（同 StubXbarTb::report）：真 xbar 违反的可能是
  // 单 link 的协议规则而非 xbar 专属规则，只报 checker 会漏掉一半线索。
  s += "MONITOR VIOLATIONS:";
  for (uint32_t i = 0; i < mon_up_.size(); ++i) {
    for (const Violation& v : mon_up_[i]->violations()) {
      s += "\n  [L" + dec(i) + "] cycle " + dec(v.cycle) + ": " + v.rule;
      if (!v.detail.empty()) s += "\n      " + v.detail;
    }
  }
  for (const Violation& v : mon_dn_->violations()) {
    s += "\n  [dn] cycle " + dec(v.cycle) + ": " + v.rule;
    if (!v.detail.empty()) s += "\n      " + v.detail;
  }
  s += "\n";
  return s;
}

void RealXbarStubTb::TearDown() {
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
    std::cout << "\n" << waveform();
  }
  // 同 StubXbarTb::TearDown：守卫按真正被解引用的 mon_dn_ 判，三个 fixture 一致。
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(multi_sections(wave_, mon_up_, *mon_dn_));
  }
}

}  // namespace tl
