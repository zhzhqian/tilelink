// TlXbarChecker 的负向自检：spec §5.2 的 11 条规则各一对——
// 合法激励**不**报出 + 注入后**报出**。未经负向验证的 checker 等于没有：
// 若某条规则写反了，正向测试全绿也发现不了。
//
// 三个边界折叠进合法相（spec §3.3 / §8.3）：
//   * N == 1 映射退化（down_source == up_source）     -> ASourceMapLegal
//   * down.o == up.o + ceil_log2(N) 恰好够            -> DRouteLegal
//   * 上游 source 池打满（16 个 ID 全在途）           -> ANoDropLegal
//
// 注入相一律 expect_violations_ = true：注入常连带触发 monitor 规则
// （如 corrupt_route 让上游 monitor 报 D_SOURCE_ECHO），那是预期噪音，
// 只断言目标规则出现在 checker 清单里。

#include <gtest/gtest.h>

#include "multi_tb.h"

using namespace tl;

class XbarCheckerTest : public StubXbarTb {
 protected:
  void drive_one(uint32_t link, const ChanA& sig) {
    drive_a(link, sig, true);
    run(1);
    drive_a(link, ChanA{}, false);
  }
};

// ---------------------------------------------------------------------------
// XBAR_A_PAYLOAD
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, APayloadLegalNotReported) {
  build();
  drive_one(0, legal_put_full(0x1000, 3, 0x0123456789ABCDEFull, 1));
  drive_one(1, legal_get(0x1040, 2, 2));
  run(30);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, APayloadInjectedReported) {
  build();
  xbar_->inj.tamper_a_payload = true;
  drive_one(0, legal_put_full(0x1000, 3, 0x0123456789ABCDEFull, 1));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarAPayload)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_A_SOURCE_MAP —— 合法相用 N == 1 退化：映射是恒等，down == up
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, ASourceMapLegalNotReportedN1Degenerate) {
  build(/*n_masters=*/1);  // down.o = up.o + ceil_log2(1) = up.o，恒等映射
  drive_one(0, legal_get(0x1000, 3, /*src=*/7));
  run(30);
  ASSERT_EQ(s_->accepted().size(), 1u);
  EXPECT_EQ(s_->accepted()[0].source, 7u);  // 1 << 0 / >> 0 边界
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, ASourceMapInjectedReported) {
  build();
  xbar_->inj.bad_source_map = true;
  // link == 0 时错误公式退化成正确值，必须用 link >= 1
  drive_one(1, legal_get(0x1000, 3, /*src=*/3));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarASourceMap)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_A_NO_INVENT
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, ANoInventLegalNotReported) {
  build();
  drive_one(0, legal_get(0x1000, 3, 1));
  drive_one(1, legal_get(0x1040, 3, 1));
  run(30);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, ANoInventInjectedReported) {
  build();
  xbar_->inj.duplicate_a = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarANoInvent)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_A_NO_DROP —— 合法相打满上游 source 池：16 个 ID 全在途
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, ANoDropLegalNotReportedSourcePoolSaturated) {
  // slave 响应拉长到 50 拍，使 16 条请求同时在途（up.o = 4 的全部 ID）。
  build(/*n_masters=*/2, /*up=*/{}, /*slave_latency=*/50);
  for (uint32_t src = 0; src < 16; ++src) {
    drive_one(0, legal_get(0x1000 + 8ull * src, 3, src));
  }
  run(200);
  ASSERT_EQ(m_[0]->captured().size(), 16u);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, ANoDropInjectedReported) {
  WatchdogLimits w;
  w.xbar_a_forward_limit = 16;
  build(/*n_masters=*/2, /*up=*/{}, /*slave_latency=*/1, w);
  xbar_->inj.drop_a = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(30);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarANoDrop)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_A_STALL
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, AStallLegalNotReported) {
  build();
  drive_one(0, legal_get(0x1000, 3, 1));
  run(30);  // 默认透传当拍接受，不存在停滞
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, AStallInjectedReported) {
  WatchdogLimits w;
  w.xbar_a_stall_limit = 16;
  build(/*n_masters=*/2, /*up=*/{}, /*slave_latency=*/1, w);
  xbar_->inj.stall_a_forever = true;
  drive_a(0, legal_get(0x1000, 3, 1), true);  // 持续 present，不撤回
  run(30);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarAStall)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_D_ROUTE —— 合法相即 down.o 恰好够的边界（N=2: down.o = up.o + 1）
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, DRouteLegalNotReportedExactSourceFit) {
  build();  // down.o = 4 + ceil_log2(2) = 5，恰好够，无冗余位
  ASSERT_EQ(down_.o, up_.o + 1u);
  drive_one(0, legal_get(0x1000, 3, 1));
  drive_one(1, legal_get(0x1040, 3, 2));
  run(30);
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  ASSERT_EQ(m_[1]->captured().size(), 1u);
  EXPECT_EQ(m_[0]->captured()[0].source, 1u);
  EXPECT_EQ(m_[1]->captured()[0].source, 2u);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, DRouteInjectedReported) {
  build();
  xbar_->inj.corrupt_route = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarDRoute)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_D_PAYLOAD
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, DPayloadLegalNotReported) {
  build();
  drive_one(0, legal_get(0x1000, 3, 1));
  run(30);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, DPayloadInjectedReported) {
  build();
  xbar_->inj.tamper_d_payload = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarDPayload)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_D_SOURCE_UNMAP
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, DSourceUnmapLegalNotReported) {
  build();
  drive_one(0, legal_get(0x1000, 3, /*src=*/5));
  run(30);
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  EXPECT_EQ(m_[0]->captured()[0].source, 5u);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, DSourceUnmapInjectedReported) {
  build();
  xbar_->inj.bad_source_unmap = true;
  drive_one(0, legal_get(0x1000, 3, /*src=*/5));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarDSourceUnmap)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_D_NO_INVENT
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, DNoInventLegalNotReported) {
  build();
  drive_one(1, legal_put_full(0x1000, 3, 0xCAFEF00Dull, 3));
  run(30);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, DNoInventInjectedReported) {
  build();
  xbar_->inj.invent_d = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarDNoInvent)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_D_NO_DROP
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, DNoDropLegalNotReported) {
  build();
  drive_one(0, legal_get(0x1000, 3, 1));
  run(30);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, DNoDropInjectedReported) {
  WatchdogLimits w;
  w.xbar_d_forward_limit = 16;
  build(/*n_masters=*/2, /*up=*/{}, /*slave_latency=*/1, w);
  xbar_->inj.drop_d = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(30);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarDNoDrop)) << report();
  expect_violations_ = true;
}

// ---------------------------------------------------------------------------
// XBAR_LATENCY_MIN
// ---------------------------------------------------------------------------

TEST_F(XbarCheckerTest, LatencyMinLegalNotReported) {
  build();
  drive_one(0, legal_get(0x1000, 3, 1));
  drive_one(1, legal_get(0x1040, 3, 1));
  run(30);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarCheckerTest, LatencyMinInjectedReported) {
  build();
  xbar_->inj.fast_forward_d = true;
  drive_one(0, legal_get(0x1000, 3, 1));
  run(10);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarLatencyMin)) << report();
  expect_violations_ = true;
}
