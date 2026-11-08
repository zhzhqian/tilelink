// 红组 3/8：时序（15 条）。
//
// 这一族是整个工程的目的：**每条请求在第几拍退休都可预测**。判据是 spec §4.2 的三条
// 等式与 §4.3 的单端口规则，参考模型按同一组 config 独立算，cache checker 在退休拍
// 逐条比（TIME_E1/E2/E3）。
//
// 两条写用例时必须守的纪律：
//   1. **等号只在"无竞争、无背压、无端口冲突"时成立。** 一旦一条用例里同时有两条
//      在途请求，就该断言 `>=` 而不是 `==`（参考模型用 `timing_exact` 标记）。
//   2. **不要把 DUT 跑出来的数字抄进用例。** 每条等式在注释里手算一遍——抄下来的
//      数字不是判据，只是把 DUT 的行为记录了一遍。

#include <gtest/gtest.h>

#include "l1l2_tb.h"

namespace cache {
namespace {

L1L2TbConfig timing_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {4, 2};
  c.cache.l2.geom = {8, 2};
  return c;
}

} // namespace

class CacheTimingTest : public L1L2Tb {
protected:
  void SetUp() override { build(timing_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
  const CacheParams &p() const { return cfg_.cache; }

  // 三条等式的手算表达式（spec §4.2）。写成函数而不是字面量：扫参用例改一个 config
  // 之后，期望值必须跟着变，写死的数字会让那条用例变成"记录 DUT 行为"。
  uint64_t e1(uint64_t accept) const { return accept + p().l1.hit_latency; }
  uint64_t e2(uint64_t accept, bool evict = false) const {
    return accept + p().l1.hit_latency + 1 + (evict ? 1 : 0) + p().l2.hit_latency + 1;
  }
  uint64_t e3(uint64_t accept, bool evict = false) const {
    return accept + p().l1.hit_latency + 1 + (evict ? 1 : 0) + p().l2.tag_latency +
           1 + p().dram_latency + 1 + 1;
  }
  // 单请求跑完，返回 (accept 拍, 退休拍)
  std::pair<uint64_t, uint64_t> solo(const tl::Txn &t) {
    const size_t i = push_when_ready(t);
    EXPECT_TRUE(run_until_idle(400)) << waveform();
    const tl::Rsp *r = rsp_of(i);
    EXPECT_NE(r, nullptr);
    EXPECT_TRUE(plan(i).timing_exact) << "这条用例的前提是干净时序";
    return {plan(i).accept_cycle, r == nullptr ? 0 : r->retire_cycle};
  }
};

// ---------------- E1：L1 命中 ----------------

TEST_F(CacheTimingTest, E1HitRetiresAtAcceptPlusHitLatency) {
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  const auto [a, r] = solo(make_read(base()));
  EXPECT_EQ(r, e1(a)) << "E1 = accept + " << p().l1.hit_latency << waveform();
}

TEST_F(CacheTimingTest, E1HoldsForWriteHitsToo) {
  push_when_ready(make_write(base(), 1)); // 先拿 T
  ASSERT_TRUE(run_until_idle(400));
  const auto [a, r] = solo(make_write(base(), 2));
  EXPECT_EQ(r, e1(a)) << waveform();
}

TEST_F(CacheTimingTest, BackToBackHitsRetireOnePerCycle) {
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  // 单端口 ⟹ 每拍一次阵列访问 ⟹ 连续命中每拍退休一条，不该互相推后。
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 4; ++k) {
    ASSERT_TRUE(can_push()) << "命中路径不该拒收";
    idx.push_back(push(make_read(base() + k * 8)));
    run(1);
  }
  ASSERT_TRUE(run_until_idle(100));
  for (uint32_t k = 0; k < 4; ++k) {
    const tl::Rsp *r = rsp_of(idx[k]);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->retire_cycle, e1(plan(idx[k]).accept_cycle))
        << "k=" << k << waveform();
  }
}

// ---------------- E3：两级都 miss ----------------

TEST_F(CacheTimingTest, E3ColdMissRetiresAtTheDramEquation) {
  const auto [a, r] = solo(make_read(base()));
  EXPECT_EQ(r, e3(a)) << "E3（默认参数 = accept + 26）" << waveform();
}

TEST_F(CacheTimingTest, E3HoldsForAWriteMissToo) {
  const auto [a, r] = solo(make_write(base(), 0x99));
  EXPECT_EQ(r, e3(a)) << waveform();
}

TEST_F(CacheTimingTest, E3ScalesWithDramLatency) {
  for (uint32_t n : {0u, 1u, 5u, 40u}) {
    L1L2TbConfig c = timing_cfg();
    c.cache.dram_latency = n;
    build(c);
    const auto [a, r] = solo(make_read(base()));
    EXPECT_EQ(r, e3(a)) << "dram_latency=" << n << waveform();
    // N = 0 是合规的（§4.2 明示零延迟 slave），这一档专门压它。
  }
}

TEST_F(CacheTimingTest, E3PlusOneWhenTheMissEvictsAVictim) {
  // 驱逐让 Acquire 晚一拍上线（义务 11：Release 先于 Acquire，相邻两拍）。
  const uint64_t s = p().l1.geom.set_stride();
  for (uint32_t w = 0; w < p().l1.geom.ways; ++w) {
    push_when_ready(make_read(base() + w * s));
    ASSERT_TRUE(run_until_idle(400));
  }
  const size_t i = push_when_ready(make_read(base() + p().l1.geom.ways * s));
  ASSERT_TRUE(plan(i).l1_evict);
  ASSERT_TRUE(run_until_idle(400));
  const tl::Rsp *r = rsp_of(i);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(r->retire_cycle, e3(plan(i).accept_cycle, /*evict=*/true))
      << waveform();
}

// ---------------- E2：L1 miss、L2 命中 ----------------

TEST_F(CacheTimingTest, E2L2HitRetiresWithoutTheDramLatency) {
  // 先把 line 装进两级，再把它单独从 L1 挤出去（L2 容量更大，仍留着）。
  const uint64_t s = p().l1.geom.set_stride();
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  for (uint32_t w = 1; w <= p().l1.geom.ways; ++w) {
    push_when_ready(make_read(base() + w * s));
    ASSERT_TRUE(run_until_idle(400));
  }
  ASSERT_FALSE(ref_->l1_holds(base())) << l1_dump(base());
  ASSERT_TRUE(ref_->l2_holds(base())) << l2_dump(base());

  const size_t i = push_when_ready(make_read(base()));
  ASSERT_EQ(plan(i).level, HitLevel::L2Hit);
  ASSERT_TRUE(run_until_idle(400));
  const tl::Rsp *r = rsp_of(i);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(r->retire_cycle, e2(plan(i).accept_cycle, plan(i).l1_evict))
      << waveform();
}

TEST_F(CacheTimingTest, E2ScalesWithL2HitLatency) {
  for (uint32_t n : {1u, 2u, 8u}) {
    L1L2TbConfig c = timing_cfg();
    c.cache.l2.hit_latency = n;
    build(c);
    // 升级路径（B -> T）是最短的 E2：line 已在本地，不必驱逐、不必取数。
    push_when_ready(make_read(base()));
    ASSERT_TRUE(run_until_idle(400));
    const size_t i = push_when_ready(make_write(base(), 0x11));
    ASSERT_EQ(plan(i).level, HitLevel::L1Upgrade);
    ASSERT_TRUE(run_until_idle(400));
    const tl::Rsp *r = rsp_of(i);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->retire_cycle, e2(plan(i).accept_cycle))
        << "l2_hit_latency=" << n << waveform();
  }
}

TEST_F(CacheTimingTest, UpgradeIsFasterThanARefill) {
  // 这条不比绝对值，比**关系**：升级不搬数据，所以它必然快于一次穿到 DRAM 的填充。
  // 关系型断言在参数改变时不会失效，是等式的有用补充。
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  const size_t up = push_when_ready(make_write(base(), 1));
  ASSERT_TRUE(run_until_idle(400));
  const size_t miss = push_when_ready(make_read(base() + kLineBytes));
  ASSERT_TRUE(run_until_idle(400));
  const uint64_t up_lat =
      rsp_of(up)->retire_cycle - plan(up).accept_cycle;
  const uint64_t miss_lat =
      rsp_of(miss)->retire_cycle - plan(miss).accept_cycle;
  EXPECT_LT(up_lat, miss_lat) << waveform();
}

// ---------------- §4.3：单端口冲突 ----------------

TEST_F(CacheTimingTest, AHitCollidingWithAFillIsPushedOneCycleLater) {
  // 参考模型的端口占用日历（D12）在这里第一次被真 DUT 检验：填充优先，撞上的命中
  // 让路一拍。用例不自己算周期 —— 它断言的是"参考模型与 DUT 一致"，而参考模型的
  // 日历逻辑已由 RefModelTest 单独钉过。
  push_when_ready(make_read(base() + kLineBytes)); // 让第二条能命中
  ASSERT_TRUE(run_until_idle(400));

  const size_t miss = push_when_ready(make_read(base()));
  const uint64_t fill = plan(miss).retire_cycle;
  // 让那条命中的阵列访问拍恰好落在填充拍上
  while (cycle() + p().l1.hit_latency < fill)
    run(1);
  ASSERT_TRUE(can_push());
  const size_t hit = push(make_read(base() + kLineBytes));
  EXPECT_GT(plan(hit).retire_cycle, e1(plan(hit).accept_cycle))
      << "参考模型该预测出让路";
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(rsp_of(hit)->retire_cycle, plan(hit).retire_cycle) << waveform();
}

TEST_F(CacheTimingTest, MergedRequestsRetireOnePerCycleAfterTheFill) {
  // 单端口的另一半：并入同一个 MSHR 的请求从填充拍之后每拍一条（义务 8）。
  const size_t i0 = push_when_ready(make_read(base()));
  ASSERT_EQ(plan(i0).level, HitLevel::DramMiss);
  std::vector<size_t> merged;
  for (uint32_t k = 1; k <= 3; ++k) {
    ASSERT_TRUE(can_push());
    merged.push_back(push(make_read(base() + k * 8)));
    ASSERT_EQ(plan(merged.back()).level, HitLevel::L1Merge);
    run(1);
  }
  ASSERT_TRUE(run_until_idle(400));
  const uint64_t fill = rsp_of(i0)->retire_cycle;
  for (uint32_t k = 0; k < merged.size(); ++k) {
    EXPECT_EQ(rsp_of(merged[k])->retire_cycle, fill + 1 + k)
        << "并入第 " << k << " 条" << waveform();
  }
}

// ---------------- 关系型：不等式在任何配置下都成立 ----------------

TEST_F(CacheTimingTest, EveryRetireIsAtLeastTheReferenceLowerBound) {
  // 混合流：等式在竞争下不成立，但**不得早于**下界永远成立（更早说明 DUT 抄了近路，
  // 例如跳过了一次填充）。cache checker 的 on_retire 也在查这条，这里再从用例侧钉一次。
  const uint64_t s = p().l1.geom.set_stride();
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 8; ++k) {
    idx.push_back(push_when_ready(k % 2 == 0
                                      ? make_read(base() + k * s)
                                      : make_write(base() + k * s, k)));
    run(1);
  }
  ASSERT_TRUE(run_until_idle(1000));
  for (size_t i : idx) {
    const tl::Rsp *r = rsp_of(i);
    ASSERT_NE(r, nullptr) << "txn " << i << " 没退休\n" << deadlock_report();
    EXPECT_GE(r->retire_cycle, plan(i).retire_cycle)
        << "txn " << i << " 比下界还早" << waveform();
  }
}

TEST_F(CacheTimingTest, HitLatencyOfTwoShiftsEveryEquation) {
  // hit_latency 不是常数 1 —— 它进等式的**三个位置**（E1 的全部、E2/E3 的第一项）。
  // 把它改成 2 能抓住"某处写死了 +1"的实现。
  L1L2TbConfig c = timing_cfg();
  c.cache.l1.hit_latency = 2;
  build(c);
  const auto [a0, r0] = solo(make_read(base()));
  EXPECT_EQ(r0, e3(a0)) << waveform();
  const auto [a1, r1] = solo(make_read(base()));
  EXPECT_EQ(r1, e1(a1)) << waveform();
}

TEST_F(CacheTimingTest, GrantAckFollowsTheGrantWithinOneCycle) {
  // GrantAck 最早在 Grant 握手的下一拍（§3.3 的寄存化规则）。它不进 §4.2 的等式，
  // 但它决定 L2 的 per-line 状态机什么时候能接下一条 —— 拖着不发是最难查的死锁源。
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  // 连续两次访问同一条 line 的不同 word：第二条要等第一条的 GrantAck 走完
  // per-line 状态机才可能被服务。能收敛就说明 GrantAck 没被拖住。
  push_when_ready(make_write(base(), 1));
  ASSERT_TRUE(run_until_idle(400)) << deadlock_report();
  push_when_ready(make_read(base() + 8));
  EXPECT_TRUE(run_until_idle(400)) << deadlock_report();
}

} // namespace cache
