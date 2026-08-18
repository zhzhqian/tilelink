#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ready_pattern.h"
#include "stub_tb.h"
#include "tb.h"

using namespace tl;

// ================= A 侧有机背压：真 master + 真 slave =================
// 背压来自 slave 的 latency_n / depth，不是人为旋钮 —— spec §3 的决定：
// 激励不属于 DUT，DUT 的行为完全由构造参数决定。

class OrganicBackpressureTest
    : public TlTb,
      public ::testing::WithParamInterface<std::pair<uint32_t, uint32_t>> {};

TEST_P(OrganicBackpressureTest, AllTransactionsCompleteUnderOrganicBackpressure) {
  const uint32_t latency_n = GetParam().first;
  const uint32_t depth     = GetParam().second;
  SCOPED_TRACE("latency_n=" + std::to_string(latency_n) +
               " depth=" + std::to_string(depth));
  build(LinkParams{}, latency_n, depth);

  constexpr uint32_t kN = 32;
  for (uint32_t i = 0; i < kN; ++i) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    t.data    = 0xB000000000000000ull + i;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));
  ASSERT_EQ(master_->done().size(), kN);

  for (uint32_t i = 0; i < kN; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));
  ASSERT_EQ(master_->done().size(), 2u * kN);

  for (uint32_t i = 0; i < kN; ++i) {
    EXPECT_EQ(master_->done()[kN + i].data, 0xB000000000000000ull + i)
        << "第 " << i << " 个读回的数据不对";
  }
}

INSTANTIATE_TEST_SUITE_P(
    LatencyAndDepth, OrganicBackpressureTest,
    ::testing::Values(std::make_pair(0u, 1u), std::make_pair(0u, 4u),
                      std::make_pair(1u, 1u), std::make_pair(1u, 4u),
                      std::make_pair(2u, 1u), std::make_pair(5u, 1u),
                      std::make_pair(5u, 4u)));

// ================= A 侧任意 pattern：真 master + stub slave =================

class MasterUnderAStallTest
    : public RealMasterStubSlaveTb,
      public ::testing::WithParamInterface<uint32_t> {};

TEST_P(MasterUnderAStallTest, MasterRetriesUntilAcceptedEveryKCycles) {
  const uint32_t k = GetParam();
  SCOPED_TRACE("every_k=" + std::to_string(k));
  build();
  ReadyPattern p;
  p.kind   = ReadyPattern::EveryK;
  p.k      = k;
  // offset=1 是**必需的**：EveryK 判的是 (cycle + offset) % k == 0，offset=0 时
  // 第 0 周期就是高，于是 master 的第一个 beat 一露面就被接受，这条用例名字里的
  // "retries" 路径一次都不会走到——k=2/3/8 全都会静默变成空测。
  p.offset = (k > 1) ? 1 : 0;
  s_->set_a_ready_pattern(p);
  s_->set_auto_respond(1);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  m_->push(t);

  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(m_->done().size(), 1u) << report();
  EXPECT_EQ(m_->done()[0].opcode, OpD::AccessAckData);

  // 证明"被拒过"而不只是"最终完成了"：offset=1 让第 0 周期 a_ready 为低，
  // 所以请求不可能在第 0 周期握手成功。少了这条，本用例在 offset 被改回 0 时
  // 会重新变成空测而无人知晓。
  if (k > 1) {
    EXPECT_GT(m_->done()[0].a_cycle, 0u)
        << "请求在第 0 周期就被接受了，说明 a_ready 并未拉低过\n" << report();
  }
}

INSTANTIATE_TEST_SUITE_P(EveryK, MasterUnderAStallTest,
                         ::testing::Values(1u, 2u, 3u, 8u));

// 非参数化的用例必须用**独立**的 fixture：在继承了 WithParamInterface 的类上写
// TEST_F，GetParam() 的参数从未被设置，是个隐患。
class MasterDStallTest : public RealMasterStubSlaveTb {};

class MasterUnderRandomAStallTest
    : public RealMasterStubSlaveTb,
      public ::testing::WithParamInterface<std::pair<uint32_t, uint32_t>> {};

TEST_P(MasterUnderRandomAStallTest, AllTransactionsCompleteUnderRandomStall) {
  const uint32_t seed    = GetParam().first;
  const uint32_t percent = GetParam().second;
  SCOPED_TRACE("seed=" + std::to_string(seed) +
               " percent=" + std::to_string(percent));
  // a_stall_limit 必须放宽：percent=10 时出现连续 64 拍 a_ready 低是可能的
  // （每段停滞约 0.1%），那会让 A_STALL 看门狗误报。它对固定 seed 是确定性的，
  // 不会 flaky，但仍是一个潜在的假阳性。
  build(LinkParams{}, /*d_buf_depth=*/1,
        WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/50000,
                       /*a_stall_limit=*/50000});
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = seed;
  p.percent = percent;
  s_->set_a_ready_pattern(p);
  s_->set_auto_respond(2);

  constexpr uint32_t kN = 16;
  for (uint32_t i = 0; i < kN; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    m_->push(t);
  }
  // percent=10 时最坏情况很慢，预算给足；超预算说明真死锁而非慢。
  ASSERT_TRUE(run_until_idle(50000)) << report();
  EXPECT_EQ(m_->done().size(), kN) << report();
}

INSTANTIATE_TEST_SUITE_P(
    SeedAndPercent, MasterUnderRandomAStallTest,
    ::testing::Values(std::make_pair(1u, 10u), std::make_pair(1u, 50u),
                      std::make_pair(1u, 90u), std::make_pair(7u, 10u),
                      std::make_pair(42u, 50u), std::make_pair(1337u, 90u)));

TEST_F(MasterDStallTest, NeverReadyIsDetectedAsForwardProgressViolation) {
  // 这条既测 master 不会卡死在内部状态，也测 A_STALL 看门狗真的会响。
  // 调小阈值以缩短耗时。
  build(LinkParams{}, /*d_buf_depth=*/1,
        WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/50,
                       /*a_stall_limit=*/8});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  m_->push(t);

  EXPECT_FALSE(run_until_idle(200, /*expect_timeout=*/true))
      << "a_ready 恒低，不可能完成";
  EXPECT_TRUE(has_rule(rule::kAStall)) << report();
}

// ================= D 侧背压：stub master + 真 slave =================

class SlaveUnderDStallTest
    : public StubMasterRealSlaveTb,
      public ::testing::WithParamInterface<uint32_t> {};

TEST_P(SlaveUnderDStallTest, SlaveRePresentsUntilTheMasterAccepts) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  // 这是唯一能验证真 slave 这条义务的搭法。
  const uint32_t k = GetParam();
  SCOPED_TRACE("d_ready every_k=" + std::to_string(k));
  build(LinkParams{}, /*base=*/0x1000, /*bytes=*/0x1000, /*latency_n=*/1,
        /*depth=*/1);
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = k;
  m_->set_d_ready_pattern(p);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);

  // 显式统计"被拒但仍在 present"的周期数。只断言最终收到是不够的——beat 从未
  // 被拒时同样成立，那样 §5 rule 2 的重新 present 路径根本没被走到。
  // k=1 是 always-ready 对照实例，本就不会被拒，故不作要求。
  int rejected_cycles = 0;
  for (uint32_t i = 0; i < 4 * k + 20; ++i) {
    run(1);
    if (s_->D.is_valid() && !m_->D.is_ready()) ++rejected_cycles;
  }
  if (k > 1) {
    EXPECT_GT(rejected_cycles, 0)
        << "D beat 从未被拒，本用例没有测到重新 present 的路径\n" << report();
  }

  ASSERT_EQ(m_->captured().size(), 1u) << report();
  EXPECT_EQ(m_->captured()[0].source, 0u);
  EXPECT_EQ(m_->captured()[0].opcode, OpD::AccessAckData);
  EXPECT_EQ(nviol(), 0u) << report();
}

INSTANTIATE_TEST_SUITE_P(EveryK, SlaveUnderDStallTest,
                         ::testing::Values(1u, 2u, 4u, 8u));

// ================= master 必须最终接受 D =================

TEST_F(MasterDStallTest, MasterEventuallyAcceptsAPresentedDBeat) {
  // §5 rule 3：master 在 TL-UL 中的 D 接收侧没有更高优先级通道（E 仅 TL-C
  // 存在），故无豁免可用，必须无条件最终接受。
  build(LinkParams{}, /*d_buf_depth=*/1,
        WatchdogLimits{/*d_stall_limit=*/32, /*outstanding_limit=*/1000,
                       /*a_stall_limit=*/64});
  s_->set_auto_respond(0);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  m_->push(t);
  ASSERT_TRUE(run_until_idle(500)) << report();

  // 必须先断言事务真的完成了。只写 EXPECT_FALSE(has_rule(kDStall)) 是空断言：
  // 一个什么都不发的 master 同样满足"没有 D_STALL 违规"——本用例正是因此
  // 在骨架下就"通过"了，而它本该是红的。
  ASSERT_EQ(m_->done().size(), 1u)
      << "事务未完成，下面关于 D_STALL 的断言因此说明不了任何问题\n" << report();

  EXPECT_FALSE(has_rule(rule::kDStall))
      << "master 拉低 d_ready 超过了容忍上限\n" << report();
}
