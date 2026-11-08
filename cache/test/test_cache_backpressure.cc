// 红组 9/9：背压与前进性（12 条）。载体 `RealL2StubTb`（stub L1 + 真 L2 + stub DRAM）。
//
// 这一族与其他八族严格互补：`L1L2Tb` 三个部件都是真的，于是背压只有"有机"的那一种
// （DRAM 延迟 + 容量），**逼不出协议要求的几条前进性义务**。这里把 L2 的两侧都换成
// 可脚本化的 stub：
//   * 上游 D.ready 任意拉低 -> §5 rule 2「被拒的 beat 必须最终重新 present」
//   * 下游 A.ready 任意拉低 -> L2 的下游 present 必须能等
//   * 下游零延迟应答        -> L2 的 dn_d 输入缓冲（义务 6）
//
// 判据只有三样（fixture 头注解释了为什么这里不挂参考模型）：两个 monitor 的线级
// 规则与看门狗、用例自己的显式断言、以及"能收敛"。

#include <gtest/gtest.h>

#include "real_l2_stub_tb.h"

namespace cache {
namespace {

RealL2StubTbConfig bp_cfg() {
  RealL2StubTbConfig c;
  c.cache.l1.geom = {2, 2};
  c.cache.l2.geom = {4, 2};
  return c;
}

// EveryK 的 offset 必须是 1 才能制造"第一拍就被拒"。offset=0 时 beat 一出现就被
// 接受，被拒/重新 present 的路径根本走不到，用例会绿得毫无意义
// （`ready_pattern.h` 的 offset 头注记着这个坑）。
tl::ReadyPattern every(uint32_t k) {
  tl::ReadyPattern p;
  p.kind = tl::ReadyPattern::EveryK;
  p.k = k;
  p.offset = 1;
  return p;
}

tl::ReadyPattern random_ready(uint32_t seed, uint32_t percent) {
  tl::ReadyPattern p;
  p.kind = tl::ReadyPattern::Random;
  p.seed = seed;
  p.percent = percent;
  return p;
}

} // namespace

class CacheBackpressureTest : public RealL2StubTb {
protected:
  uint64_t base() const { return cfg_.cache.dram_base; }
  uint64_t line(uint32_t k) const { return base() + k * kLineBytes; }
};

// ---------------- §5 rule 2：D beat 被拒后重新 present ----------------

TEST_F(CacheBackpressureTest, L2RePresentsAGrantUntilItIsAccepted) {
  RealL2StubTbConfig c = bp_cfg();
  c.up_d_ready = every(8); // 每 8 拍才收一次，且第 0 拍是低
  build(c);

  issue_acquire(line(0), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(400)) << deadlock_report();
  ASSERT_EQ(captured_d().size(), 1u) << "Grant 最终必须送达";
  // **关键判据**：那个 beat 被 present 了多拍才握手成功。只数握手次数分不出
  // "它一直在坚持"与"它把 beat 丢了又重发"——后者同样只有一次握手。
  EXPECT_GT(max_d_present_streak(), 1u)
      << "D beat 一出现就被接受了 ⟹ 这条用例没有测到重新 present" << waveform();
}

TEST_F(CacheBackpressureTest, GrantSurvivesAVeryLongRejectionWindow) {
  RealL2StubTbConfig c = bp_cfg();
  c.up_d_ready = every(32);
  c.w.d_stall_limit = 64; // 32 拍的停滞在容忍范围内
  build(c);
  issue_acquire(line(0), tl::Grow::NtoT);
  ASSERT_TRUE(run_until_idle(600)) << deadlock_report();
  EXPECT_EQ(captured_d().size(), 1u);
  EXPECT_GE(max_d_present_streak(), 8u) << waveform();
}

TEST_F(CacheBackpressureTest, RePresentedGrantKeepsItsSourceAndSink) {
  // §4.1 允许被拒后改 payload，但那条消息最终仍要送达，且它必须还是**同一条**
  // 消息：d_source 要回声发起方的 a_source（§6.4），d_sink 要能被 GrantAck 配对。
  RealL2StubTbConfig c = bp_cfg();
  c.up_d_ready = every(6);
  build(c);
  const uint32_t src = issue_acquire(line(0), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(400)) << deadlock_report();
  ASSERT_EQ(captured_d().size(), 1u);
  EXPECT_EQ(captured_d()[0].source, src) << waveform();
  EXPECT_TRUE(captured_d()[0].opcode == tl::OpD::Grant ||
              captured_d()[0].opcode == tl::OpD::GrantData);
}

TEST_F(CacheBackpressureTest, TwoQueuedGrantsBothArriveUnderDBackpressure) {
  RealL2StubTbConfig c = bp_cfg();
  c.up_d_ready = every(5);
  build(c);
  issue_acquire(line(0), tl::Grow::NtoB);
  run(1);
  ASSERT_TRUE(run_until_idle(200));
  issue_acquire(line(1), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(400)) << deadlock_report();
  EXPECT_EQ(captured_d().size(), 2u) << waveform();
}

// ---------------- L2 tag 判定与下游请求的精确时序 ----------------

TEST_F(CacheBackpressureTest, MissPresentsDownstreamGetAfterTagLatency) {
  // L2 在上游 A 的 accept 拍 T 开始查 tag；T + tag_latency 才知道 miss，
  // 下游 Get 最早在下一拍 T + tag_latency + 1 present（spec §3.3/§4.2）。
  for (uint32_t tag_latency : {0u, 1u, 3u}) {
    RealL2StubTbConfig c = bp_cfg();
    c.cache.l2.tag_latency = tag_latency;
    c.cache.l2.hit_latency = tag_latency + 1;
    build(c);

    issue_acquire(line(0), tl::Grow::NtoB);
    run(1);
    ASSERT_TRUE(l1_->A.has_fired()) << "upstream A was not accepted" << waveform();
    const uint64_t accept = cycle() - 1;
    EXPECT_TRUE(dn_accepted().empty()) << waveform();
    EXPECT_FALSE(l2_->dn_a.is_valid()) << waveform();

    for (uint32_t k = 0; k < tag_latency; ++k) {
      run(1);
      EXPECT_TRUE(dn_accepted().empty()) << "tag_latency=" << tag_latency
                                         << " cycle=" << cycle() - 1 << waveform();
      EXPECT_FALSE(l2_->dn_a.is_valid()) << waveform();
    }
    run(1);
    EXPECT_EQ(cycle() - 1, accept + tag_latency + 1);
    ASSERT_EQ(dn_accepted().size(), 1u) << "tag_latency=" << tag_latency
                                         << waveform();
    EXPECT_EQ(dn_accepted()[0].opcode, tl::OpA::Get);
    EXPECT_EQ(dn_accepted()[0].address, line(0));
    ASSERT_TRUE(run_until_idle(200)) << waveform();
  }
}

// ---------------- 下游背压 ----------------

TEST_F(CacheBackpressureTest, SlowDownstreamAReadyStillCompletes) {
  RealL2StubTbConfig c = bp_cfg();
  c.dn_a_ready = every(7);
  build(c);
  issue_acquire(line(0), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(400)) << deadlock_report();
  EXPECT_EQ(captured_d().size(), 1u);
  EXPECT_GE(dn_accepted().size(), 1u) << "下游取数最终必须发出去" << waveform();
}

TEST_F(CacheBackpressureTest, ZeroLatencyDownstreamIsAbsorbed) {
  // 义务 6：L2 必须在还看不见本周期 dn_d.valid 的时候就把 dn_d.ready 定下来
  // （"先承诺、后知道"），所以零延迟应答必须有一级输入缓冲接住。
  // §4.2 明示零延迟 slave 合规，这一档专门压它。
  RealL2StubTbConfig c = bp_cfg();
  c.dn_latency = 0;
  build(c);
  issue_acquire(line(0), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  EXPECT_EQ(captured_d().size(), 1u) << waveform();
}

TEST_F(CacheBackpressureTest, DownstreamStallDoesNotBlockUpstreamAcceptance) {
  // §4.2 点名的死锁源：dn_d.ready 不得因 dn_a.valid 为高而拉低。构造：下游 A 被
  // 卡住（ready 很稀疏）而 D 侧有响应要回。若 L2 把两者耦在一起，这里会挂。
  RealL2StubTbConfig c = bp_cfg();
  c.dn_a_ready = every(16);
  c.dn_latency = 0;
  build(c);
  issue_acquire(line(0), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(600)) << deadlock_report();
  EXPECT_EQ(captured_d().size(), 1u) << waveform();
}

// ---------------- Probe 路径的前进性 ----------------

TEST_F(CacheBackpressureTest, ProbeIsRePresentedUnderBReadyBackpressure) {
  // §9.4 的隐式 cap 是**用 stub 确定性造出 Probe 的唯一手段**：C 链路上的 Get 会让
  // L2 先 Probe 回收持有者再服务（义务 6）。真 L1 还会在权限冲突或 stale writeback recall 时被探。
  RealL2StubTbConfig c = bp_cfg();
  c.up_b_ready = every(6);
  build(c);
  issue_acquire(line(0), tl::Grow::NtoT);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  issue_get(line(0)); // 同一条 line：L2 必须先探回来
  ASSERT_TRUE(run_until_idle(600)) << deadlock_report();
  EXPECT_GE(captured_b().size(), 1u)
      << "L2 没发 Probe ⟹ §9.4 的隐式 cap 没实现" << waveform();
}

TEST_F(CacheBackpressureTest, WithoutProbeAckNothingProceedsButNothingBreaks) {
  // 负向：关掉自动 ProbeAck ⟹ L2 必须等（§9.2：收齐 ProbeAck 之前不得发 Grant），
  // 于是不收敛。**这条用例期待超时**，它验证的是"L2 没有偷跑"。
  RealL2StubTbConfig c = bp_cfg();
  build(c);
  issue_acquire(line(0), tl::Grow::NtoT);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  const size_t d_before = captured_d().size();
  set_auto_probe_ack(false);
  issue_get(line(0));
  EXPECT_FALSE(run_until_idle(200, /*expect_timeout=*/true))
      << "ProbeAck 没回，L2 却把这条 Get 服务完了 ⟹ 违反 §9.2";
  EXPECT_EQ(captured_d().size(), d_before)
      << "不该出现新的 D 响应" << waveform();
  expect_violations_ = true; // 看门狗会报停滞，那正是本用例制造的
}

// ---------------- 组合背压 ----------------

TEST_F(CacheBackpressureTest, BothSidesThrottledStillConverges) {
  RealL2StubTbConfig c = bp_cfg();
  c.up_d_ready = every(4);
  c.up_b_ready = every(3);
  c.dn_a_ready = every(5);
  c.dn_latency = 3;
  build(c);
  for (uint32_t k = 0; k < 4; ++k) {
    issue_acquire(line(k), tl::Grow::NtoB);
    ASSERT_TRUE(run_until_idle(600)) << "k=" << k << deadlock_report();
  }
  EXPECT_EQ(captured_d().size(), 4u) << waveform();
}

TEST_F(CacheBackpressureTest, RandomReadyPatternsConverge) {
  // 同 seed 必然同序列（`ReadyGen` 的约定），失败可原样重放。
  for (uint32_t seed = 1; seed <= 3; ++seed) {
    RealL2StubTbConfig c = bp_cfg();
    c.up_d_ready = random_ready(seed, 40);
    c.dn_a_ready = random_ready(seed + 100, 40);
    build(c);
    for (uint32_t k = 0; k < 3; ++k) {
      issue_acquire(line(k), k % 2 == 0 ? tl::Grow::NtoB : tl::Grow::NtoT);
      ASSERT_TRUE(run_until_idle(800))
          << "seed=" << seed << " k=" << k << deadlock_report();
    }
    EXPECT_EQ(captured_d().size(), 3u) << "seed=" << seed << waveform();
  }
}

TEST_F(CacheBackpressureTest, IdleL2DoesNotHoldUpstreamAReadyLow) {
  // §5 rule 3i：下游无未答复请求时不得持续拒收上游 A。判据是 monitor 的
  // a_stall 看门狗（TearDown 兜底），这里把它显式化：空转一段之后发一条请求，
  // 它必须很快被接受。
  RealL2StubTbConfig c = bp_cfg();
  c.w.a_stall_limit = 32;
  build(c);
  run(50); // 完全空闲
  issue_acquire(line(0), tl::Grow::NtoB);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  EXPECT_TRUE(mon_up_->violations().empty()) << violations_report();
}

} // namespace cache
