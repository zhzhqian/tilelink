// TlStubXbar 自身单元：默认透传零违规、每个注入开关的信号级效果、端口层对端
// 义务的履行。「注入 -> checker 报哪条规则」的配对在 test/test_xbar_checker.cc。
//
// 注意 stub master 的 drive_a 是**保持性**的：beat 被接受后必须显式撤回
// （drive_a(..., false)），否则 xbar 会反复接受同一个 beat。

#include <gtest/gtest.h>

#include "multi_tb.h"

using namespace tl;

class StubXbarTest : public StubXbarTb {
 protected:
  // drive -> 当拍被接受 -> 撤回。stub xbar 固定优先级、每拍至多接受一条，
  // 单 link 驱动时第 0 拍必然成交。
  void drive_one(uint32_t link, const ChanA& sig) {
    drive_a(link, sig, true);
    run(1);
    drive_a(link, ChanA{}, false);
  }
};

TEST_F(StubXbarTest, DefaultPassthroughIsLegal) {
  build(/*n_masters=*/2);
  const ChanA g = legal_get(0x1000, 3, /*src=*/1);
  const ChanA p = legal_put_full(0x1040, 3, 0x1122334455667788ull, /*src=*/2);
  drive_a(0, g, true);
  drive_a(1, p, true);
  run(1);                       // cycle 0：link0 被接受（固定优先级）
  drive_a(0, ChanA{}, false);
  run(1);                       // cycle 1：link1 被接受
  drive_a(1, ChanA{}, false);
  run(30);

  // 下游看到映射后的 source
  ASSERT_EQ(s_->accepted().size(), 2u);
  EXPECT_EQ(s_->accepted()[0].source, (0u << 4) | 1u);
  EXPECT_EQ(s_->accepted()[1].source, (1u << 4) | 2u);
  EXPECT_EQ(s_->accepted()[0].opcode, OpA::Get);
  EXPECT_EQ(s_->accepted()[1].data, 0x1122334455667788ull);

  // 上游收到还原后的 source 与 Table 15 配对
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  ASSERT_EQ(m_[1]->captured().size(), 1u);
  EXPECT_EQ(m_[0]->captured()[0].source, 1u);
  EXPECT_EQ(m_[0]->captured()[0].opcode, OpD::AccessAckData);
  EXPECT_EQ(m_[1]->captured()[0].source, 2u);
  EXPECT_EQ(m_[1]->captured()[0].opcode, OpD::AccessAck);

  // TearDown 断言 monitors + checker 零违规
}

TEST_F(StubXbarTest, DropAReachesNoDownstream) {
  build();
  xbar_->inj.drop_a = true;
  drive_one(0, legal_get(0x1000, 3, /*src=*/1));
  run(20);
  EXPECT_TRUE(s_->accepted().empty());
  expect_violations_ = true;  // checker 的 NO_DROP 要看门狗周期，此处只验信号级
}

TEST_F(StubXbarTest, DuplicateAForwardedTwice) {
  build();
  xbar_->inj.duplicate_a = true;
  drive_one(0, legal_get(0x1000, 3, /*src=*/1));
  run(20);
  ASSERT_EQ(s_->accepted().size(), 2u);
  EXPECT_EQ(s_->accepted()[0].source, s_->accepted()[1].source);
  expect_violations_ = true;
}

TEST_F(StubXbarTest, InventDProducesResponseWithoutRequest) {
  build();
  xbar_->inj.invent_d = true;
  drive_one(0, legal_get(0x1000, 3, /*src=*/1));
  run(20);
  EXPECT_TRUE(s_->accepted().empty());       // 请求从未下游
  ASSERT_EQ(m_[0]->captured().size(), 1u);   // 响应凭空出现在上游
  EXPECT_EQ(m_[0]->captured()[0].source, 1u);
  expect_violations_ = true;
}

TEST_F(StubXbarTest, TamperAAndDPayloadsAlterWireFields) {
  // 相位 1：下游 A 的 data/address 被改写
  build();
  xbar_->inj.tamper_a_payload = true;
  drive_one(0, legal_put_full(0x1000, 3, 0x1111111111111111ull, 1));
  run(20);
  ASSERT_EQ(s_->accepted().size(), 1u);
  EXPECT_EQ(s_->accepted()[0].data,
            0x1111111111111111ull ^ 0xDEADBEEFCAFEBABEull);
  EXPECT_EQ(s_->accepted()[0].address, 0x1000u ^ 0x100u);
  expect_violations_ = true;

  // 相位 2：上游 D 的 denied/size 被改写
  build();
  xbar_->inj.tamper_d_payload = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(20);
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  EXPECT_TRUE(m_[0]->captured()[0].denied);      // false -> true
  EXPECT_EQ(m_[0]->captured()[0].size, 4u);      // 3 -> 4
}

TEST_F(StubXbarTest, BadSourceMappingObservedOnWires) {
  // 相位 1：错误映射公式（link 位多移一位）。link == 0 时退化成正确值，
  // 故用 link 1。
  build();
  xbar_->inj.bad_source_map = true;
  drive_one(1, legal_get(0x1000, 3, /*src=*/3));
  run(20);
  ASSERT_EQ(s_->accepted().size(), 1u);
  EXPECT_EQ(s_->accepted()[0].source, (1u << 5) | 3u);   // 错误公式
  EXPECT_NE(s_->accepted()[0].source, (1u << 4) | 3u);   // 正确公式
  expect_violations_ = true;

  // 相位 2：上游 d_source 反映射错一位
  build();
  xbar_->inj.bad_source_unmap = true;
  drive_one(0, legal_get(0x1000, 3, /*src=*/5));
  run(20);
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  EXPECT_EQ(m_[0]->captured()[0].source, 5u ^ 1u);
}

TEST_F(StubXbarTest, StallAForeverKeepsReadyLow) {
  build();
  xbar_->inj.stall_a_forever = true;
  drive_a(0, legal_get(0x1000, 3, 1), true);
  for (int i = 0; i < 10; ++i) {
    run(1);
    EXPECT_FALSE(xbar_->up_a(0).is_ready()) << "cycle " << cycle();
  }
  EXPECT_TRUE(s_->accepted().empty());
  expect_violations_ = true;
}

TEST_F(StubXbarTest, PortLayerFiredObligations) {
  // (a) A 侧锁存：xbar 调 up_a(i).fire() 落锁，stub master 下一拍
  // has_fired() 轮询到 —— 发送侧义务履行。
  build();
  drive_one(0, legal_get(0x1000, 3, 1));
  run(1);
  EXPECT_TRUE(m_[0]->a_fired_last_cycle());

  // (b) D 侧重新 present：master 的 d_ready 第一拍必拒（EveryK offset=1），
  // xbar 必须保持 up_d.is_valid() 直到被接受（§5 rule 2 的 tb 侧镜像）。
  build();
  ReadyPattern rp;
  rp.kind   = ReadyPattern::EveryK;
  rp.k      = 3;
  rp.offset = 1;  // ready 高在 (cycle+1)%3==0：响应到达拍必然先被拒
  m_[0]->set_d_ready_pattern(rp);
  drive_one(0, legal_get(0x1000, 3, 1));

  bool saw_reject = false;
  for (int i = 0; i < 30 && m_[0]->captured().empty(); ++i) {
    run(1);
    if (xbar_->up_d(0).is_valid() && !m_[0]->D.is_ready()) saw_reject = true;
  }
  EXPECT_TRUE(saw_reject) << "第一拍拒收未发生，重新 present 路径未被走到";
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  EXPECT_EQ(m_[0]->captured()[0].source, 1u);
}

// 与 TbSelfTest.WaveformIsRecordedAndBounded 配对的 multi 侧守卫。本轮把
// wave_lines_ 从 32 条上限的 deque 换成全量 WaveLog，终端那一路必须仍只打尾部
// kWaveTail 拍——漏改 waveform() 就会把几百行糊到屏幕上，而那一步的判据本来
// 只有人工核对。
TEST_F(StubXbarTest, TerminalWaveformStaysBounded) {
  build(2);
  run(100);
  const std::string w = waveform();
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, TlMonitor::kWaveTail + 1);  // 表头 1 行 + 尾部 32 行

  // 与「终端有界」配对的另一半：wave_ 自身必须是全量。只测终端行数的话，有人
  // 在 snap_wave() 或 WaveLog 里重新加一个 32 上限，这条测试照样绿，而文件那
  // 一路会静默丢掉历史——单 link 侧早有 WaveformFullRetainsEveryCycle 守这个。
  EXPECT_EQ(wave_.size(), 100u);
}
