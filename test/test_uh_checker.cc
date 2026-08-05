#include <gtest/gtest.h>

#include <string>

#include "stub_tb.h"

using namespace tl;

// UH 负向自检：默认打开 expect_violations_，因为多数用例刻意制造违规。
// 正向对照用例会显式关掉它。
//
// 比对一律走 has_rule()（内部是 violations_contain() 的**文本**比较）。
// 不要写 EXPECT_EQ(last().rule, rule::kX)：rule::kX 是 inline constexpr
// const char*，字面量不保证跨 TU 合并，指针比较会恒空绿（见 CLAUDE.md）。
class UhCheckerTest : public StubTb {
 protected:
  void SetUp() override {
    build(LinkParams{8, 4, Level::UH});
    expect_violations_ = true;
  }

  // 切到 UL 链路重建。level 门控的用例需要它。
  // build() 不动 expect_violations_，故 SetUp 的设置得以保留。
  void rebuild_ul() { build(LinkParams{8, 4, Level::UL}); }

  // 注入一个 A beat 让它完成一次握手，随后撤回（避免下一拍重复 fire）。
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

TEST_F(UhCheckerTest, LegalUhTrafficProducesNoViolations) {
  // 全 param × 三种 UH opcode 走一遍，一条违规都不该有。
  // 缺了这条对照，一个"把所有 UH opcode 都判非法"的实现能让下面 26 条全绿。
  expect_violations_ = false;
  s_->set_auto_respond(1);
  uint32_t src = 0;   // 每条用不同 source（o=4 -> 16 个够用）
  for (uint8_t param = 0; param <= 4; ++param) {   // Table 23
    m_->drive_a(legal_arith(0x1000, 2, param, 0x11223344ull, src++), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  for (uint8_t param = 0; param <= 3; ++param) {   // Table 25
    m_->drive_a(legal_logic(0x1008, 3, param, 0xDEADBEEFull, src++), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  for (uint8_t param = 0; param <= 1; ++param) {   // Table 27
    m_->drive_a(legal_intent(0x1004, 2, param, src++), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(UhCheckerTest, AtomicWithCorruptIsLegal) {
  // a_corrupt 的规则不对称：Atomic **带数据**，故 corrupt=1 合法（§4.4）；
  // 只有不带数据的 Get / Intent 把它保留为 0。这条对照防止 corrupt 检查
  // 被写成无条件的 `if (s.corrupt)`。
  expect_violations_ = false;
  ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0);
  a.corrupt = true;
  inject_a(a);
  ChanA l = legal_logic(0x1000, 2, static_cast<uint8_t>(LogOp::XOR), 0x22, 1);
  l.corrupt = true;
  inject_a(l);
  EXPECT_EQ(nviol(), 0u) << report();
}

// ================= A 侧：level 门控 =================

TEST_F(UhCheckerTest, UlLinkRejectsArithmeticData) {
  rebuild_ul();
  inject_a(legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0));
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(UhCheckerTest, UlLinkRejectsLogicalData) {
  rebuild_ul();
  inject_a(legal_logic(0x1000, 2, static_cast<uint8_t>(LogOp::SWAP), 0x11, 0));
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(UhCheckerTest, UlLinkRejectsIntent) {
  rebuild_ul();
  inject_a(legal_intent(0x1000, 2,
                        static_cast<uint8_t>(HintOp::PrefetchRead), 0));
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(UhCheckerTest, UhLinkStillRejectsTlcOpcode) {
  // level 门控是 <=，不是"只要不是 None 就放行"。TL-C 在 UH 下仍非法。
  ChanA a = legal_get(0x1000, 2, 0);
  a.opcode = static_cast<OpA>(6);      // AcquireBlock
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

// ================= A 侧：param 范围 =================

TEST_F(UhCheckerTest, ArithmeticParamAboveMaxIsReported) {
  ChanA a = legal_arith(0x1000, 2, /*param=*/5, 0x11, 0);   // Table 23 只到 4
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParamRange)) << report();
}

TEST_F(UhCheckerTest, LogicalParamAboveMaxIsReported) {
  ChanA a = legal_logic(0x1000, 2, /*param=*/4, 0x11, 0);   // Table 25 只到 3
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParamRange)) << report();
}

TEST_F(UhCheckerTest, IntentParamAboveMaxIsReported) {
  ChanA a = legal_intent(0x1000, 2, /*param=*/2, 0);        // Table 27 只到 1
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParamRange)) << report();
}

// ================= A 侧：corrupt 与 mask =================

TEST_F(UhCheckerTest, IntentWithCorruptIsReported) {
  ChanA a = legal_intent(0x1000, 2,
                         static_cast<uint8_t>(HintOp::PrefetchRead), 0);
  a.corrupt = true;                    // Table 26："Reserved; must be 0"
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kACorruptIntent)) << report();
}

TEST_F(UhCheckerTest, AtomicMaskSubsetIsReported) {
  // 附录 B-i：Table 22 要求 a_size/a_address/a_mask 相互对应且 HIGH 位自然
  // 对齐连续 -> 唯一解就是 active_mask，真子集非法（与 PutPartialData 不同）。
  ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0);
  a.mask = 0x07;                       // active 是 0x0F，少一个 lane
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAMaskExact)) << report();
}

TEST_F(UhCheckerTest, IntentMaskSubsetIsReported) {
  ChanA a = legal_intent(0x1000, 2,
                         static_cast<uint8_t>(HintOp::PrefetchRead), 0);
  a.mask = 0x07;                       // Table 26，同上
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAMaskExact)) << report();
}

TEST_F(UhCheckerTest, AtomicMisalignedAddressIsReported) {
  ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0);
  a.address = 0x1002;                  // size=2 需 4 字节对齐（§4.5）
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
}

// ================= D 侧：opcode 与 level =================

TEST_F(UhCheckerTest, UlLinkRejectsHintAck) {
  rebuild_ul();
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::HintAck;             // UH 才有的编码
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

TEST_F(UhCheckerTest, UnassignedDOpcodeThreeIsReported) {
  // Table 13：D 通道只有 0,1,2,4,5,6。3 与 7 在**任何**级别都未分配。
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(3);
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

TEST_F(UhCheckerTest, UnassignedDOpcodeSevenIsReported) {
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(7);
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

// ================= D 侧：Table 15 强制配对 =================

TEST_F(UhCheckerTest, AtomicAnsweredWithAccessAckIsReported) {
  const ChanA a =
      legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;           // Table 21：必须是 AccessAckData
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, AtomicAnsweredWithHintAckIsReported) {
  const ChanA a =
      legal_logic(0x1000, 2, static_cast<uint8_t>(LogOp::OR), 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::HintAck;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, IntentAnsweredWithAccessAckIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;           // Table 21：必须是 HintAck
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, IntentAnsweredWithAccessAckDataIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAckData;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, GetAnsweredWithHintAckIsReported) {
  // 反向也要钉：新增 HintAck 之后，一条 Get 被回 HintAck 同样必须报。
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::HintAck;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

// ================= D 侧：corrupt / denied / size / param =================

TEST_F(UhCheckerTest, HintAckWithCorruptIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;                    // Table 28："Reserved; must be 0"
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDCorruptHintAck)) << report();
}

TEST_F(UhCheckerTest, HintAckWithCorruptAndDeniedIsReported) {
  // **denied 不是豁免。** Table 28 的 d_corrupt 恒 0 是无条件的，与
  // AccessAckData 的「denied ⟹ 必须 corrupt」恰好相反。三条 D 消息的
  // corrupt 规则两两不同，这是本轮最值得负向自检的一处。
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDCorruptHintAck)) << report();
}

TEST_F(UhCheckerTest, AtomicDeniedWithoutCorruptIsReported) {
  // 对照上一条：AccessAckData **带数据**，被 denied 时必须整条标 corrupt
  // （§7.2.5 / §4.4）。
  const ChanA a =
      legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDDeniedNeedsCorrupt)) << report();
}

TEST_F(UhCheckerTest, HintAckSizeMismatchIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.size = 3;                          // Table 28：回声 a_size
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDSize)) << report();
}

TEST_F(UhCheckerTest, HintAckWithNonZeroParamIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.param = 1;                         // Table 28：d_param 恒 0
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDParam)) << report();
}

TEST_F(UhCheckerTest, HintAckWithGarbageDataAndSinkIsLegal) {
  // Table 28：d_data 与 d_sink 都是 ignored。monitor **不得**因它们报违规。
  // 这条防止有人给 HintAck 加一条"d_data 必须为 0"的臆想规则。
  expect_violations_ = false;
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.data = 0xDEADBEEFCAFEBABEull;
  d.sink = 0xFF;
  inject_d(d);
  EXPECT_EQ(nviol(), 0u) << report();
}
