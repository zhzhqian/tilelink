#include <gtest/gtest.h>

#include <memory>

#include "ready_pattern.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "stub_tb.h"
#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

// stub slave 单独测：手工扮演 master 侧的端口，逐周期驱动。
class StubSlaveTest : public ::testing::Test {
 protected:
  LinkParams p_;
  OutPort<ChanA> a_out_;                 // 扮演 master 的 A 输出
  InPort<ChanD>  d_in_;                  // 扮演 master 的 D 输入
  std::unique_ptr<TlStubSlave> s_;

  void SetUp() override {
    s_ = std::make_unique<TlStubSlave>(p_);
    bind(a_out_, s_->A);
    bind(s_->D, d_in_);
    d_in_.set_ready();                  // 默认永远收得下
  }

  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  ChanA legal_put(uint64_t addr, uint8_t size, uint64_t data,
                  uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::PutFullData;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.data    = data;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  // 推进一周期。stub slave 是组合侧，所以调用前 A 侧信号必须已就位。
  void tick() { s_->tick(); }
};

TEST_F(StubSlaveTest, AReadyFollowsThePattern) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 3;
  s_->set_a_ready_pattern(p);

  a_out_.unset_valid();
  for (int i = 0; i < 9; ++i) {
    tick();
    EXPECT_EQ(s_->A.is_ready(), (i % 3) == 0) << "cycle " << i;
  }
}

TEST_F(StubSlaveTest, NeverReadyMeansAReadyStaysLow) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(p);
  a_out_.set_signal(legal_get(0x1000, 3));
  a_out_.set_valid();
  for (int i = 0; i < 20; ++i) {
    tick();
    EXPECT_FALSE(s_->A.is_ready());
  }
  EXPECT_TRUE(s_->accepted().empty());
}

TEST_F(StubSlaveTest, AcceptedRequestsAreRecorded) {
  a_out_.set_signal(legal_get(0x1000, 3, /*src=*/5));
  a_out_.set_valid();
  tick();
  ASSERT_EQ(s_->accepted().size(), 1u);
  EXPECT_EQ(s_->accepted()[0].source, 5u);
  EXPECT_EQ(s_->accepted()[0].address, 0x1000ull);
}

TEST_F(StubSlaveTest, RejectedRequestsAreNotRecorded) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(p);
  a_out_.set_signal(legal_get(0x1000, 3));
  a_out_.set_valid();
  tick();
  EXPECT_TRUE(s_->accepted().empty());
}

TEST_F(StubSlaveTest, AutoRespondZeroLatencyAnswersInTheSameCycle) {
  // §4.2："a TL-UL-conforming slave interface may have connected d_valid and
  // d_ready to a_valid and a_ready respectively"
  s_->set_auto_respond(0);
  a_out_.set_signal(legal_get(0x1000, 3, /*src=*/2));
  a_out_.set_valid();
  tick();
  EXPECT_TRUE(s_->A.is_ready());
  ASSERT_TRUE(s_->D.is_valid()) << "N=0 时响应必须与请求同周期出现";
  EXPECT_EQ(s_->D.get_signal().opcode, OpD::AccessAckData);
  EXPECT_EQ(s_->D.get_signal().source, 2u);
  EXPECT_EQ(s_->D.get_signal().size, 3);
}

TEST_F(StubSlaveTest, AutoRespondHonoursLatency) {
  for (uint32_t n : {0u, 1u, 2u, 5u}) {
    SetUp();  // 重建
    s_->set_auto_respond(n);
    a_out_.set_signal(legal_get(0x1000, 3, /*src=*/0));
    a_out_.set_valid();
    tick();                       // 周期 0：请求被接受
    a_out_.unset_valid();
    SCOPED_TRACE("latency_n=" + std::to_string(n));
    for (uint32_t i = 0; i < n; ++i) {
      EXPECT_FALSE(s_->D.is_valid()) << "响应早于 latency_n 出现（第 " << i << " 拍）";
      tick();
    }
    EXPECT_TRUE(s_->D.is_valid());
  }
}

TEST_F(StubSlaveTest, AutoRespondPairsOpcodesPerTable15) {
  s_->set_auto_respond(0);
  a_out_.set_signal(legal_put(0x1000, 3, 0x1122334455667788ull, 1));
  a_out_.set_valid();
  tick();
  ASSERT_TRUE(s_->D.is_valid());
  EXPECT_EQ(s_->D.get_signal().opcode, OpD::AccessAck);  // Put* -> AccessAck
}

// auto_respond 之前硬编码 `Get ? AccessAckData : AccessAck`，那会把一条 Intent
// 应答成 AccessAck 从而触发 kDPairing —— 而错在 stub，不在被测者。这与
// 「stub_master 手写 valid && ready 打死 StubMasterRealSlaveTb」是同一类事故。
TEST_F(StubSlaveTest, AutoRespondPairsAtomicWithAccessAckData) {
  s_->set_auto_respond(0);
  ChanA a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = static_cast<uint8_t>(AriOp::ADD);
  a.address = 0x1000;
  a.size    = 2;
  a.source  = 5;
  a.data    = 1;
  a.mask    = active_mask(p_, 0x1000, 2);
  a_out_.set_signal(a);
  a_out_.set_valid();
  tick();
  ASSERT_TRUE(s_->D.is_valid());
  EXPECT_EQ(s_->D.get_signal().opcode, OpD::AccessAckData);  // Table 21
  EXPECT_EQ(s_->D.get_signal().size,   2);
  EXPECT_EQ(s_->D.get_signal().source, 5u);
}

TEST_F(StubSlaveTest, AutoRespondPairsIntentWithHintAck) {
  s_->set_auto_respond(0);
  ChanA a;
  a.opcode  = OpA::Intent;
  a.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
  a.address = 0x1008;
  a.size    = 3;
  a.source  = 6;
  a.mask    = active_mask(p_, 0x1008, 3);
  a_out_.set_signal(a);
  a_out_.set_valid();
  tick();
  ASSERT_TRUE(s_->D.is_valid());
  EXPECT_EQ(s_->D.get_signal().opcode, OpD::HintAck);  // Table 21：Intent -> HintAck
  EXPECT_EQ(s_->D.get_signal().size,   3);             // Table 28 回声
  EXPECT_EQ(s_->D.get_signal().source, 6u);
  EXPECT_EQ(s_->D.get_signal().param,  0);             // Table 28 恒 0
}

TEST_F(StubSlaveTest, AutoRespondEchoesSourceAndSize) {
  s_->set_auto_respond(1);
  a_out_.set_signal(legal_get(0x1004, 2, /*src=*/9));
  a_out_.set_valid();
  tick();
  a_out_.unset_valid();
  tick();
  ASSERT_TRUE(s_->D.is_valid());
  EXPECT_EQ(s_->D.get_signal().source, 9u);  // §6.4 回声
  EXPECT_EQ(s_->D.get_signal().size, 2);     // §7.2.4/5 回声
  EXPECT_EQ(s_->D.get_signal().param, 0);    // Table 19/20 恒 0
}

TEST_F(StubSlaveTest, AutoRespondHoldsDBeatUntilAccepted) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  s_->set_auto_respond(0);
  d_in_.unset_ready();                // master 拒收
  a_out_.set_signal(legal_get(0x1000, 3));
  a_out_.set_valid();
  tick();
  a_out_.unset_valid();
  ASSERT_TRUE(s_->D.is_valid());
  const ChanD held = s_->D.get_signal();
  for (int i = 0; i < 10; ++i) {
    tick();
    EXPECT_TRUE(s_->D.is_valid()) << "被拒后必须继续 present";
    EXPECT_EQ(s_->D.get_signal().source, held.source);
    EXPECT_EQ(s_->D.get_signal().opcode, held.opcode);
  }
  // 接受的那一拍，d_valid 必须**仍然为高**——握手要求两者同拍同高，而 monitor
  // 正是在 slave.tick() 之后以 `d_valid && *d_ready` 判定握手的。
  // 若这里断言 EXPECT_FALSE，就把"pop 早一拍"的 bug 固化成了规格：那种实现下
  // monitor 永远观测不到 D 握手。
  d_in_.set_ready();
  tick();
  EXPECT_TRUE(s_->D.is_valid()) << "被接受的那一拍 d_valid 必须仍为高";

  // 下一拍才落下（队列已空）。
  tick();
  EXPECT_FALSE(s_->D.is_valid()) << "被接受之后的下一拍应当撤下";
}

TEST_F(StubSlaveTest, DHandshakeIsObservableToAMonitorUnderBackpressure) {
  // 这条守的是上面那个"pop 早一拍"的 bug：它在无背压时完全隐形，只有让 d_ready
  // 延后拉高才暴露。断言的是握手能被**外部观测者**看到——即某一拍上
  // d_valid 与 d_ready 同时为高，这正是 TlMonitor 的判据。
  s_->set_auto_respond(0);
  d_in_.unset_ready();
  a_out_.set_signal(legal_get(0x1000, 3));
  a_out_.set_valid();
  tick();
  a_out_.unset_valid();

  int handshakes = 0;
  for (int i = 0; i < 6; ++i) {
    if (i == 3) d_in_.set_ready();      // 第 3 拍才收
    tick();
    if (s_->D.is_valid() && d_in_.is_ready()) ++handshakes;
  }
  EXPECT_EQ(handshakes, 1) << "背压下 D 握手必须恰好被观测到一次";
}

TEST_F(StubSlaveTest, ManualDriveDInjectsArbitraryValues) {
  // checker D 侧负向自检的基础：必须能注入**非法**响应。
  ChanD bad;
  bad.opcode = static_cast<OpD>(4);  // Grant，属 TL-C，TL-UL 非法
  bad.param  = 3;                    // 非零，非法
  bad.source = 7;
  bad.size   = 1;
  s_->drive_d(bad, true);
  tick();
  ASSERT_TRUE(s_->D.is_valid());
  EXPECT_EQ(static_cast<uint8_t>(s_->D.get_signal().opcode), 4);
  EXPECT_EQ(s_->D.get_signal().param, 3);
  EXPECT_EQ(s_->D.get_signal().source, 7u);
}

TEST_F(StubSlaveTest, ManualDriveDCanBeRetracted) {
  // §4.1：被拒后下一周期撤回 valid 是合法的
  s_->drive_d(ChanD{}, true);
  tick();
  EXPECT_TRUE(s_->D.is_valid());
  s_->drive_d(ChanD{}, false);
  tick();
  EXPECT_FALSE(s_->D.is_valid());
}

TEST_F(StubSlaveTest, AReadyCanBeMadeToDependOnAValid) {
  // §4.1："It is acceptable for a receiver to drive ready in response to valid"
  s_->set_a_ready_only_when_valid(true);
  a_out_.unset_valid();
  tick();
  EXPECT_FALSE(s_->A.is_ready()) << "无请求时不应拉高 ready";
  a_out_.set_signal(legal_get(0x1000, 3));
  a_out_.set_valid();
  tick();
  EXPECT_TRUE(s_->A.is_ready());
}

// ---- stub master 单独测：手工扮演 slave 侧的端口 ----

class StubMasterTest : public ::testing::Test {
 protected:
  LinkParams p_;
  InPort<ChanA>  a_in_;                  // 扮演 slave 的 A 输入
  OutPort<ChanD> d_out_;                 // 扮演 slave 的 D 输出
  std::unique_ptr<TlStubMaster> m_;

  void SetUp() override {
    m_ = std::make_unique<TlStubMaster>(p_);
    bind(m_->A, a_in_);
    bind(d_out_, m_->D);
    a_in_.set_ready();
  }

  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  // a_in_ / d_out_ 扮演的是 slave，必须像真 slave 那样履行 port.h 的锁存式握手
  // 义务，否则 stub master 的 has_fired() 永远读不到东西：
  //   - 顺序上 slave 在 master 之后 tick（组合侧）
  //   - A 上它是接收侧，要 fire() 落锁
  //   - D 上它是发送侧，要轮询 has_fired() 并 clear_fire() 退休 beat
  // 只设 ready / valid 而不调这几个方法，是"半个对端"，会把协议卡死。
  void tick() {
    m_->tick();
    a_in_.fire();
    if (d_out_.has_fired()) d_out_.clear_fire();
  }
};

TEST_F(StubMasterTest, DriveATakesEffectOnTheNextTick) {
  EXPECT_FALSE(m_->A.is_valid());
  m_->drive_a(legal_get(0x1000, 3, /*src=*/4), true);
  EXPECT_FALSE(m_->A.is_valid()) << "drive_a 不应立即改变端口";
  tick();
  EXPECT_TRUE(m_->A.is_valid());
  EXPECT_EQ(m_->A.get_signal().source, 4u);
  EXPECT_EQ(m_->A.get_signal().address, 0x1000ull);
}

TEST_F(StubMasterTest, DrivenBeatPersistsUntilChanged) {
  // 不再调用 drive_a 时 beat 保持——用于测 slave 在背压下的行为
  m_->drive_a(legal_get(0x1000, 3), true);
  for (int i = 0; i < 5; ++i) {
    tick();
    EXPECT_TRUE(m_->A.is_valid());
    EXPECT_EQ(m_->A.get_signal().address, 0x1000ull);
  }
}

TEST_F(StubMasterTest, ValidCanBeRetracted) {
  // §4.1：TileLink 的 valid **不是** irrevocable，被拒后下一周期可撤回
  m_->drive_a(legal_get(0x1000, 3), true);
  tick();
  EXPECT_TRUE(m_->A.is_valid());
  m_->drive_a(ChanA{}, false);
  tick();
  EXPECT_FALSE(m_->A.is_valid());
}

TEST_F(StubMasterTest, AFiredLastCycleReflectsTheHandshake) {
  m_->drive_a(legal_get(0x1000, 3), true);
  a_in_.set_ready();
  tick();                                 // 本拍才开始驱动 valid
  EXPECT_FALSE(m_->a_fired_last_cycle()) << "上一拍还没驱动 valid";
  tick();
  EXPECT_TRUE(m_->a_fired_last_cycle());
}

TEST_F(StubMasterTest, AFiredIsFalseWhenRejected) {
  m_->drive_a(legal_get(0x1000, 3), true);
  a_in_.unset_ready();
  tick();
  tick();
  EXPECT_FALSE(m_->a_fired_last_cycle());
}

TEST_F(StubMasterTest, DReadyFollowsThePattern) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 4;
  m_->set_d_ready_pattern(p);
  for (int i = 0; i < 12; ++i) {
    tick();
    EXPECT_EQ(m_->D.is_ready(), (i % 4) == 0) << "cycle " << i;
  }
}

TEST_F(StubMasterTest, CapturedRecordsAcceptedResponses) {
  ChanD r;
  r.opcode = OpD::AccessAckData;
  r.source = 6;
  r.size   = 3;
  r.data   = 0xfeedfacecafebeefull;
  d_out_.set_signal(r);
  d_out_.set_valid();
  tick();                       // 本拍 m_ 把 D.ready 拉高
  ASSERT_TRUE(m_->D.is_ready());
  tick();                       // 下一拍开头检测到上周期的握手
  ASSERT_EQ(m_->captured().size(), 1u);
  EXPECT_EQ(m_->captured()[0].source, 6u);
  EXPECT_EQ(m_->captured()[0].data, 0xfeedfacecafebeefull);
}

TEST_F(StubMasterTest, RejectedResponsesAreNotCaptured) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  m_->set_d_ready_pattern(p);
  d_out_.signal().opcode = OpD::AccessAck;
  d_out_.set_valid();
  for (int i = 0; i < 10; ++i) tick();
  EXPECT_TRUE(m_->captured().empty());
}

TEST_F(StubMasterTest, DReadyNeverDependsOnAValid) {
  // §4.2 (p.21) 点名 "holds d_ready LOW while a_valid is HIGH" 是死锁源。
  // stub 的 d_ready 只由 pattern 决定，与 A 侧无关——这条守的是别把它写歪。
  m_->drive_a(legal_get(0x1000, 3), true);
  tick();
  ASSERT_TRUE(m_->A.is_valid());
  EXPECT_TRUE(m_->D.is_ready()) << "d_ready 不得因 a_valid 为高而拉低";
}

// ---- StubTb：两个 stub 对接 + monitor ----

class StubTbSelfTest : public StubTb {};

TEST_F(StubTbSelfTest, BuildWiresBothDirections) {
  build();
  ASSERT_TRUE(s_->A.is_bound());
  ASSERT_TRUE(m_->A.is_bound());
  ASSERT_TRUE(m_->D.is_bound());
  ASSERT_TRUE(s_->D.is_bound());
}

TEST_F(StubTbSelfTest, LegalTrafficProducesNoViolations) {
  build();
  s_->set_auto_respond(1);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(10);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(StubTbSelfTest, ZeroLatencyRequestAndResponseRetireInTheSameCycle) {
  // 名字里的"同周期"必须被真正断言。
  //
    // 只写 EXPECT_EQ(nviol(), 0u) 是不够的：把 run() 里 m_->tick() 与 s_->tick()
  // 的顺序对调后，零延迟响应会推迟到下一拍——§4.2 的性质被破坏了，但轨迹依然
  // "合法只是慢一点"，violations 仍为 0，测试照绿（变异实测存活）。
  //
  // 改用在途表作判据：正确顺序下 slave 在同一拍就接受请求并给出响应，monitor
  // 于本拍先 check_a 登记、再 check_d 退休，故 run(1) 之后表必为空。顺序对调时
  // slave 先 tick，看到的 a_valid 还是低，请求不会被接受，条目就留在表里。
  build();
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);

  EXPECT_TRUE(mon_->outstanding().empty())
      << "零延迟请求未在同一拍被应答——tick 顺序可能被改动了\n" << report();

  m_->drive_a(ChanA{}, false);
  run(5);
  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_EQ(m_->captured().size(), 1u) << report();
}

TEST_F(StubTbSelfTest, HasRuleFindsAReportedViolation) {
  build();
  expect_violations_ = true;
  ChanA bad = legal_get(0x1000, 2);
  bad.address = 0x1002;             // size=2 需 4 字节对齐
  m_->drive_a(bad, true);
  run(2);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
  EXPECT_FALSE(has_rule(rule::kDPairing));
}

TEST_F(StubTbSelfTest, CycleCounterAdvances) {
  build();
  EXPECT_EQ(cycle(), 0u);
  run(7);
  EXPECT_EQ(cycle(), 7u);
}

TEST_F(StubTbSelfTest, ReportListsViolationsAndWaveformIsAvailableSeparately) {
  // report() 只列违规清单，**不再**内嵌波形：波形改由 TearDown 在用例失败时
  // 统一补一份。否则一个串了两次 report() 的用例会打出两份 33 行的表。
  build();
  run(3);
  EXPECT_NE(report().find("VIOLATIONS"), std::string::npos) << report();
  EXPECT_EQ(report().find("a_val a_rdy"), std::string::npos)
      << "report() 不该再内嵌波形\n" << report();

  // 波形本身仍可单独取用
  EXPECT_NE(mon_->waveform().find("cycle"), std::string::npos);
  EXPECT_NE(mon_->waveform().find("a_data"), std::string::npos);
}

// ---- TL-UH：StubTb 的 legal_* helper ----

// 这些 helper 是构造**非法** beat 的前提：一律先建合法的再手工覆写目标字段。
// 直接给 helper 传非法参数会在其内部 active_mask 的 assert 里 abort，
// 根本走不到 monitor。
class StubUhHelperTest : public StubTb {};

TEST_F(StubUhHelperTest, LegalArithHasExactMaskAndParam) {
  build(LinkParams{8, 4, Level::UH});
  const ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD),
                              0x11223344ull, /*src=*/1);
  EXPECT_EQ(a.opcode, OpA::ArithmeticData);
  EXPECT_EQ(a.param,  static_cast<uint8_t>(AriOp::ADD));
  EXPECT_EQ(a.size,   2);
  EXPECT_EQ(a.source, 1u);
  EXPECT_EQ(a.data,   0x11223344ull);
  // Table 22：mask 与 size/address 对应且自然对齐连续 -> 精确等于 active_mask
  EXPECT_EQ(a.mask,   active_mask(p_, 0x1000, 2));
  EXPECT_FALSE(a.corrupt);
}

TEST_F(StubUhHelperTest, LegalLogicHasExactMaskAndParam) {
  build(LinkParams{8, 4, Level::UH});
  const ChanA a = legal_logic(0x1008, 3, static_cast<uint8_t>(LogOp::SWAP),
                              0xDEADBEEFull, /*src=*/2);
  EXPECT_EQ(a.opcode, OpA::LogicalData);
  EXPECT_EQ(a.param,  static_cast<uint8_t>(LogOp::SWAP));
  EXPECT_EQ(a.mask,   active_mask(p_, 0x1008, 3));
  EXPECT_FALSE(a.corrupt);
}

TEST_F(StubUhHelperTest, LegalIntentHasZeroCorruptAndExactMask) {
  build(LinkParams{8, 4, Level::UH});
  const ChanA a = legal_intent(0x1000, 2,
                               static_cast<uint8_t>(HintOp::PrefetchWrite),
                               /*src=*/3);
  EXPECT_EQ(a.opcode, OpA::Intent);
  EXPECT_EQ(a.param,  static_cast<uint8_t>(HintOp::PrefetchWrite));
  EXPECT_EQ(a.mask,   active_mask(p_, 0x1000, 2));
  // Table 26："a_corrupt is Reserved; must be 0"
  EXPECT_FALSE(a.corrupt);
}

TEST_F(StubUhHelperTest, AckForCoversUhPairings) {
  build(LinkParams{8, 4, Level::UH});
  // Table 15/21：Atomic -> AccessAckData，Intent -> HintAck
  EXPECT_EQ(ack_for(legal_arith(0x1000, 2, 4, 0, 0)).opcode,
            OpD::AccessAckData);
  EXPECT_EQ(ack_for(legal_logic(0x1000, 2, 3, 0, 0)).opcode,
            OpD::AccessAckData);
  EXPECT_EQ(ack_for(legal_intent(0x1000, 2, 0, 0)).opcode, OpD::HintAck);
  // UL 的三条不能被改坏
  EXPECT_EQ(ack_for(legal_get(0x1000, 2, 0)).opcode,       OpD::AccessAckData);
  EXPECT_EQ(ack_for(legal_put_full(0x1000, 2, 0, 0)).opcode, OpD::AccessAck);
  EXPECT_EQ(ack_for(legal_put_partial(0x1000, 2, 0x0F, 0)).opcode,
            OpD::AccessAck);
  // size 与 source 必须回声（§6.4 / §7.2.4-5）
  const ChanA a = legal_intent(0x1008, 3, 1, /*src=*/7);
  EXPECT_EQ(ack_for(a).size,   3);
  EXPECT_EQ(ack_for(a).source, 7u);
  EXPECT_EQ(ack_for(a).param,  0);
}
