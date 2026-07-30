#include <gtest/gtest.h>

#include "ready_pattern.h"
#include "stub_tb.h"

using namespace tl;

// 负向自检：默认打开 expect_violations_，因为每个用例都刻意制造违规。
// 正向对照用例会显式关掉它。
class CheckerTest : public StubTb {
 protected:
  void SetUp() override {
    build();
    expect_violations_ = true;
  }

  // 注入一个 A beat 让它完成一次握手，随后撤回（避免下一拍重复 fire）。
  // 默认 a_ready 恒高，故 run(1) 之内就会握手成立并被 monitor 采样到。
  void inject_a(const ChanA& a) {
    m_->drive_a(a, true);
    run(1);
    m_->drive_a(ChanA{}, false);
  }

  // 注入一个 D beat 让它完成一次握手，随后撤回。
  // drive_d 会关掉自动应答，故这里注入的值原样上线，包括非法值。
  void inject_d(const ChanD& d) {
    s_->drive_d(d, true);
    run(1);
    s_->drive_d(ChanD{}, false);
  }
};

// ================= 正向对照 =================

TEST_F(CheckerTest, LegalTrafficProducesNoViolations) {
  expect_violations_ = false;
  s_->set_auto_respond(1);
  for (uint32_t src = 0; src < 4; ++src) {
    m_->drive_a(legal_get(0x1000 + src * 8, 3, src), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(CheckerTest, CorruptOnPutsIsLegal) {
  // a_corrupt 的规则不对称：Table 17/18 让它对 Put 有意义，只有 Table 16 把它
  // 对 Get 保留为 0。这条对照防止 A_CORRUPT_GET 被写成无条件检查。
  expect_violations_ = false;
  ChanA a = legal_put_full(0x1000, 3, 0x1122334455667788ull, 0);
  a.corrupt = true;
  inject_a(a);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(CheckerTest, DeniedAccessAckWithoutCorruptIsLegal) {
  // 被拒的**写**响应形态是 {denied=1, corrupt=0}（Table 19 的 d_corrupt 恒 0
  // 是无条件的）。这条对照防止 denied => corrupt 被写成通用规则。
  expect_violations_ = false;
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/0);
  inject_a(a);
  ChanD d  = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  inject_d(d);
  EXPECT_EQ(nviol(), 0u) << report();
}

// ================= A 侧：每类规则一个代表 =================

TEST_F(CheckerTest, DetectsMisalignedAddress) {
  // 构造非法 beat 的正确手法：先建合法的，再覆写目标字段。
  // 直接写 legal_get(0x1002, 2) 会在 helper 内的 active_mask assert 处 abort。
  ChanA a = legal_get(0x1000, 2);
  a.address = 0x1002;                 // size=2 需 4 字节对齐
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
}

TEST_F(CheckerTest, DetectsSizeExceedingBusWidth) {
  ChanA a = legal_get(0x1000, 3);
  a.size = 4;                         // w=8 -> max_size=3
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kASize)) << report();
}

TEST_F(CheckerTest, DetectsReservedFieldViolation) {
  ChanA a = legal_get(0x1000, 3);
  a.param = 1;                        // Table 16-18：保留，必须为 0
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParam)) << report();
}

TEST_F(CheckerTest, DetectsOpcodeFromHigherConformanceLevel) {
  ChanA a = legal_get(0x1000, 3);
  a.opcode = static_cast<OpA>(6);     // AcquireBlock，属 TL-C
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(CheckerTest, DetectsCorruptOnGet) {
  ChanA a = legal_get(0x1000, 3);
  a.corrupt = true;                   // Table 16：Get 的 a_corrupt 恒 0
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kACorruptGet)) << report();
}

TEST_F(CheckerTest, DetectsExactMaskViolation) {
  ChanA a = legal_get(0x1000, 2);     // active = 0x0F
  a.mask = 0x07;                      // 少一个 lane
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAMaskExact)) << report();
}

TEST_F(CheckerTest, DetectsSubsetMaskViolation) {
  // size=1 @ 0x1000 -> active = 0x03；0x04 越界
  inject_a(legal_put_partial(0x1000, 1, 0x07, 0));
  EXPECT_TRUE(has_rule(rule::kAMaskSubset)) << report();
}

TEST_F(CheckerTest, DetectsSourceOutOfRange) {
  inject_a(legal_get(0x1000, 3, /*src=*/16));   // o=4 -> [0,16)
  EXPECT_TRUE(has_rule(rule::kASource)) << report();
}

TEST_F(CheckerTest, DetectsSourceReuseWhileOutstanding) {
  inject_a(legal_get(0x1000, 3, /*src=*/5));    // 无响应，仍在途
  inject_a(legal_get(0x1008, 3, /*src=*/5));    // 复用
  EXPECT_TRUE(has_rule(rule::kASourceUnique)) << report();
}

// ================= D 侧：每类规则一个代表 =================

TEST_F(CheckerTest, DetectsResponseWithoutRequest) {
  // §5.1："it is illegal to receive a response without receiving the request"
  ChanD d;
  d.opcode = OpD::AccessAckData;
  d.size   = 3;
  d.source = 6;
  d.data   = 0xdeadbeef;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDSourceEcho)) << report();
}

TEST_F(CheckerTest, DetectsWrongPairing) {
  // Table 15："The listed responses are the only ones possible."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;          // Get 应得 AccessAckData
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(CheckerTest, DetectsSizeMismatch) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.size = 2;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDSize)) << report();
}

TEST_F(CheckerTest, DetectsReservedDFieldViolation) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.param = 1;                        // Table 19/20：保留，必须为 0（2-bit 域）
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDParam)) << report();
}

TEST_F(CheckerTest, DetectsDOpcodeFromHigherConformanceLevel) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(4);     // Grant，属 TL-C
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

TEST_F(CheckerTest, DetectsCorruptOnAccessAck) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;                   // Table 19：保留，必须为 0
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDCorruptAccessAck)) << report();
}

TEST_F(CheckerTest, DetectsDeniedDataResponseWithoutCorrupt) {
  // §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDDeniedNeedsCorrupt)) << report();
}

// ================= 三个看门狗：全部覆盖 =================
// 这三条依赖跨周期的 valid/ready 模式，ReadyPattern 是产生它的自然手段。

TEST_F(CheckerTest, DetectsSlaveStallingAReadyWithNothingOutstanding) {
  // §5 rule 3i。在途表为空时 slave 没有豁免可用，必须最终接受。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/64,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/4});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(10);
  EXPECT_TRUE(has_rule(rule::kAStall)) << report();
}

TEST_F(CheckerTest, SlaveMayRejectAIndefinitelyWhileSomethingIsOutstanding) {
  // §5.2 "Very slow arbiter (conforming)"：D 优先级高于 A，slave 手上有未应答的
  // 请求时无限期拒绝新 A 请求是**合规**的。这条对照防止上面那条被写成无条件检查。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/64,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/4});
  expect_violations_ = false;
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);                                    // 制造一个在途请求
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  m_->drive_a(legal_get(0x1008, 3, /*src=*/1), true);
  run(50);
  EXPECT_FALSE(has_rule(rule::kAStall)) << report();
}

TEST_F(CheckerTest, DetectsMasterStallingDReady) {
  // §5 rule 3：master 在 TL-UL 中没有更高优先级通道，故无豁免，必须最终接受。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/4,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/64});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  m_->set_d_ready_pattern(never);
  s_->set_auto_respond(0);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(10);                                   // slave 一直 present，master 一直拒
  EXPECT_TRUE(has_rule(rule::kDStall)) << report();
}

TEST_F(CheckerTest, DetectsUnansweredRequest) {
  // §5 forward progress
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/64,
                                     /*outstanding_limit=*/10,
                                     /*a_stall_limit=*/64});
  expect_violations_ = true;
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(20);                                   // 从不应答
  EXPECT_TRUE(has_rule(rule::kNoProgress)) << report();
}

TEST_F(CheckerTest, EachWatchdogReportsOnlyOncePerEpisode) {
  // 看门狗每次停滞只报一次，否则日志会被淹没。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/2,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/2});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(60);
  EXPECT_EQ(nviol(), 1u) << report();
}
