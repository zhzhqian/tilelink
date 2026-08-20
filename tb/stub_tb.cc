#include "stub_tb.h"

#include <cstring>
#include <iostream>

#include "op_info.h"
#include "wave_log.h"

namespace tl {

void StubTb::build(const LinkParams& p, WatchdogLimits w) {
  p_  = p;
  m_  = std::make_unique<TlStubMaster>(p);
  s_  = std::make_unique<TlStubSlave>(p);
  bind(m_->A, s_->A);   // A: master -> slave
  bind(s_->D, m_->D);   // D: slave  -> master
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this]() -> std::vector<WaveSection> {
    return {{"完整信号图", mon_->waveform_full()}};
  });
}

void StubTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    // 与 TlTb::run 完全相同的顺序：master 是寄存侧、slave 是组合侧，
    // monitor 在两者之后采样。
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool violations_contain(const std::vector<Violation>& v, const char* rule) {
  for (const Violation& x : v) {
    // 指针相等只是快路径；判据是文本比较。理由见 stub_tb.h 中的说明。
    if (x.rule == rule || std::strcmp(x.rule, rule) == 0) return true;
  }
  return false;
}

bool StubTb::has_rule(const char* r) const {
  return violations_contain(mon_->violations(), r);
}

std::string StubTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

ChanA StubTb::legal_get(uint64_t addr, uint8_t size, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Get;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_put_full(uint64_t addr, uint8_t size, data_t data,
                             uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::PutFullData;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                                uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::PutPartialData;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = mask;
  return a;
}

ChanA StubTb::legal_arith(uint64_t addr, uint8_t size, uint8_t param,
                          data_t data, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = param;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  // Table 22：a_size / a_address / a_mask 必须相互对应，且 HIGH 位自然对齐
  // 且连续 -> 精确等于 active_mask，与 Get / PutFullData 同规则。
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_logic(uint64_t addr, uint8_t size, uint8_t param,
                          data_t data, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::LogicalData;
  a.param   = param;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  a.mask    = active_mask(p_, addr, size);   // Table 24，同上
  return a;
}

ChanA StubTb::legal_intent(uint64_t addr, uint8_t size, uint8_t param,
                           uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Intent;
  a.param   = param;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);   // Table 26
  // a_data 是 don't-care（Table 26 "Ignored; can be any value"），驱动 0
  // 使波形可复现。a_corrupt 保持默认 false —— Table 26 规定它是保留位。
  a.data    = 0;
  return a;
}

ChanD StubTb::ack_for(const ChanA& a) const {
  ChanD d;
  // Table 15/21 的强制配对从 op_info 表取，不再硬编码。
  // 加了 Atomic 与 Intent 之后，硬编码的 `Get ? AccessAckData : AccessAck`
  // 会把 Intent 应答成 AccessAck 从而触发 kDPairing —— 错在 helper，不在被测者。
  const uint8_t op = static_cast<uint8_t>(a.opcode);
  d.opcode = (op <= 7) ? kAInfo[op].response : OpD::AccessAck;
  d.size   = a.size;     // §7.2.4/5 回声
  d.source = a.source;   // §6.4 回声
  d.param  = 0;          // Table 19/20/28 恒 0
  return d;
}

void StubTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (!expect_violations_ && mon_) {
  EXPECT_TRUE(mon_->violations().empty()) << report();
  }
// 本用例只要失败过就补一份周期轨迹，且只补一次。理由同 TlTb::TearDown：
  // 波形有 33 行，若让 report() 内嵌，一个串了两次 report() 的用例会打两份。
  if (mon_ && ::testing::Test::HasFailure()) {
    std::cout << "\n--- 最近 " << TlMonitor::kWaveTail << " 个周期 ---\n"
              << mon_->waveform();
  }

  // 独立的第二个 if，**不能**并进上面那条：TL_WAVE=all 的全部意义就是把跑绿的
  // 测试也导出来当 diff 基线，而上面那条带着 HasFailure()，并进去等于静默废掉 all。
  //
  // 单 link 只出一个段：跨 link 精简图在单 link 下是全量信号图的真子集，加了是噪音。
  if (mon_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave({{"完整信号图", mon_->waveform_full()}});
  }
}

// ---- RealMasterStubSlaveTb ----

void RealMasterStubSlaveTb::build(const LinkParams& p, uint32_t d_buf_depth,
                                  WatchdogLimits w) {
  p_ = p;
  m_ = std::make_unique<TlMaster>(p, d_buf_depth);
  s_ = std::make_unique<TlStubSlave>(p);
  bind(m_->A, s_->A);
  bind(s_->D, m_->D);
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this]() -> std::vector<WaveSection> {
    return {{"完整信号图", mon_->waveform_full()}};
  });
}

void RealMasterStubSlaveTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool RealMasterStubSlaveTb::run_until_idle(uint64_t budget, bool expect_timeout) {
  for (uint64_t i = 0; i < budget; ++i) {
    run(1);
    if (m_->idle()) return true;
  }
  const std::string why = "master still busy after " + std::to_string(cycle_) +
                          " cycles\n" + report();
  if (expect_timeout) {
    std::cout << "\n(预期内的超时)\n" << why;
  } else {
    ADD_FAILURE() << why;
  }
  return false;
}

bool RealMasterStubSlaveTb::has_rule(const char* r) const {
  return violations_contain(mon_->violations(), r);
}

std::string RealMasterStubSlaveTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

void RealMasterStubSlaveTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (!expect_violations_ && mon_) {
  EXPECT_TRUE(mon_->violations().empty()) << report();
  // 与 TlTb::TearDown 对齐：只查"无违规"会让一个中途卡死的测试悄悄通过。
  EXPECT_TRUE(m_->idle()) << "测试结束时 master 仍有未完成事务\n" << report();
  EXPECT_FALSE(m_->A.is_valid()) << "测试结束时 a_valid 仍悬着";
  }
// 本用例只要失败过就补一份周期轨迹，且只补一次。理由同 TlTb::TearDown：
  // 波形有 33 行，若让 report() 内嵌，一个串了两次 report() 的用例会打两份。
  if (mon_ && ::testing::Test::HasFailure()) {
    std::cout << "\n--- 最近 " << TlMonitor::kWaveTail << " 个周期 ---\n"
              << mon_->waveform();
  }

  // 独立的第二个 if，**不能**并进上面那条：TL_WAVE=all 的全部意义就是把跑绿的
  // 测试也导出来当 diff 基线，而上面那条带着 HasFailure()，并进去等于静默废掉 all。
  //
  // 单 link 只出一个段：跨 link 精简图在单 link 下是全量信号图的真子集，加了是噪音。
  if (mon_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave({{"完整信号图", mon_->waveform_full()}});
  }
}

// ---- StubMasterRealSlaveTb ----

void StubMasterRealSlaveTb::build(const LinkParams& p, uint64_t base,
                                  uint64_t bytes, uint32_t latency_n,
                                  uint32_t depth, WatchdogLimits w) {
  p_ = p;
  m_ = std::make_unique<TlStubMaster>(p);
  s_ = std::make_unique<TlSlave>(p, base, bytes, latency_n, depth);
  bind(m_->A, s_->A);
  bind(s_->D, m_->D);
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this]() -> std::vector<WaveSection> {
    return {{"完整信号图", mon_->waveform_full()}};
  });
}

void StubMasterRealSlaveTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool StubMasterRealSlaveTb::has_rule(const char* r) const {
  return violations_contain(mon_->violations(), r);
}

std::string StubMasterRealSlaveTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

ChanA StubMasterRealSlaveTb::legal_get(uint64_t addr, uint8_t size,
                                       uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Get;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

void StubMasterRealSlaveTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (!expect_violations_ && mon_) {
  EXPECT_TRUE(mon_->violations().empty()) << report();
  }
// 本用例只要失败过就补一份周期轨迹，且只补一次。理由同 TlTb::TearDown：
  // 波形有 33 行，若让 report() 内嵌，一个串了两次 report() 的用例会打两份。
  if (mon_ && ::testing::Test::HasFailure()) {
    std::cout << "\n--- 最近 " << TlMonitor::kWaveTail << " 个周期 ---\n"
              << mon_->waveform();
  }

  // 独立的第二个 if，**不能**并进上面那条：TL_WAVE=all 的全部意义就是把跑绿的
  // 测试也导出来当 diff 基线，而上面那条带着 HasFailure()，并进去等于静默废掉 all。
  //
  // 单 link 只出一个段：跨 link 精简图在单 link 下是全量信号图的真子集，加了是噪音。
  if (mon_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave({{"完整信号图", mon_->waveform_full()}});
  }
}

}  // namespace tl
