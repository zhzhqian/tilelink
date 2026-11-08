// 红组 8/8：随机流（8 条）。
//
// 定向用例覆盖"我想到的场景"，随机流覆盖"我没想到的组合"。判据全部来自既有的
// checker 与 scoreboard，用例本身几乎不写断言 —— 它只负责造流量并要求收敛：
//   * scoreboard —— 每条读的数据（apply 点 = accept，所以同地址顺序也被它盯着）
//   * 两个 monitor + coh checker —— 线级与一致性
//   * cache checker —— 十条 cache 层不变式 + 时序下界
//   * TearDown —— 零违规 + idle + quiescent 的 directory/data 状态检查
//
// **同 seed 必然同序列**：`std::mt19937_64` 显式播种，不用任何全局随机源。
// 一条随机用例失败之后必须能原样复现，否则它只是噪音（`ReadyPattern` 的同一条
// 约定）。

#include <gtest/gtest.h>

#include <random>

#include "l1l2_tb.h"

namespace cache {
namespace {

L1L2TbConfig random_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {4, 2};
  c.cache.l1.mshr_n = 3;
  c.cache.l2.geom = {8, 2};
  return c;
}

} // namespace

class CacheRandomTest : public L1L2Tb {
protected:
  void SetUp() override { build(random_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }

  // 在 [base, base + span) 里随机取一个 8B 对齐地址。span 刻意取得比两级容量都小，
  // 让冲突与驱逐**必然**发生 —— 地址撒得太开的随机流只会一路 cold miss，
  // 测不到替换与 directory/data 分离。
  uint64_t rand_addr(std::mt19937_64 &rng, uint64_t span) {
    const uint64_t words = span / 8;
    return base() + (rng() % words) * 8;
  }

  // 跑一段随机流。每拍最多一条请求；`can_push()` 为假就空转一拍（那正是 MSHR
  // 反压的自然形态）。
  void random_stream(uint64_t seed, uint32_t n, uint64_t span,
                     uint32_t write_pct) {
    std::mt19937_64 rng(seed);
    std::vector<size_t> idx;
    for (uint32_t k = 0; k < n; ++k) {
      const uint64_t a = rand_addr(rng, span);
      const bool wr = (rng() % 100) < write_pct;
      const size_t i = wr ? push_when_ready(make_write(a, rng()), 600)
                          : push_when_ready(make_read(a), 600);
      ASSERT_NE(i, kRejectedTxn) << "seed=" << seed << " k=" << k;
      idx.push_back(i);
      if ((rng() % 4) == 0)
        run(1); // 偶尔留一拍空隙，制造不同的在途组合
    }
    ASSERT_TRUE(run_until_idle(4000)) << "seed=" << seed << deadlock_report();
    for (size_t i : idx)
      ASSERT_NE(rsp_of(i), nullptr) << "seed=" << seed << " txn " << i;
  }
};

TEST_F(CacheRandomTest, ReadOnlyStreamStaysConsistent) {
  // 纯读：没有脏数据，压的是替换与 directory/data 分离。
  random_stream(/*seed=*/1, /*n=*/60, /*span=*/1024, /*write_pct=*/0);
}

TEST_F(CacheRandomTest, WriteOnlyStreamStaysConsistent) {
  // 纯写：每条 line 都要 T、都会脏，压的是驱逐 + 回写链。
  random_stream(/*seed=*/2, /*n=*/60, /*span=*/1024, /*write_pct=*/100);
}

TEST_F(CacheRandomTest, MixedStreamNarrowSpanThrashes) {
  // span 只有 512B，而 L1 是 512B、L2 是 1KB ⟹ 抖动 + 频繁 L2 data 替换。
  random_stream(/*seed=*/3, /*n=*/80, /*span=*/512, /*write_pct=*/50);
}

TEST_F(CacheRandomTest, MixedStreamWideSpanCyclesThroughBothLevels) {
  random_stream(/*seed=*/4, /*n=*/80, /*span=*/4096, /*write_pct=*/40);
}

TEST_F(CacheRandomTest, SameLineHeavyStreamExercisesMerging) {
  // 全部请求落在 4 条 line 里 ⟹ 大量 MSHR 合并与同地址读写。
  random_stream(/*seed=*/5, /*n=*/100, /*span=*/4 * kLineBytes, /*write_pct=*/50);
}

TEST_F(CacheRandomTest, AtomicHeavyStreamStaysConsistent) {
  std::mt19937_64 rng(6);
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 40; ++k) {
    const uint64_t a = rand_addr(rng, 512);
    const uint32_t pick = static_cast<uint32_t>(rng() % 3);
    const tl::AriOp op = pick == 0 ? tl::AriOp::ADD
                                   : (pick == 1 ? tl::AriOp::MIN : tl::AriOp::MAX);
    const size_t i = push_when_ready(make_atomic(a, op, rng() & 0xFFFF), 600);
    ASSERT_NE(i, kRejectedTxn) << "k=" << k;
    idx.push_back(i);
    if ((rng() % 3) == 0)
      run(1);
  }
  ASSERT_TRUE(run_until_idle(4000)) << deadlock_report();
  for (size_t i : idx)
    ASSERT_NE(rsp_of(i), nullptr) << "txn " << i;
}

TEST_F(CacheRandomTest, StreamWithOutOfRangeAccessesMixedIn) {
  // 每 8 条掺一条越界：denied 路径与正常路径交错，压"denied 不污染邻居"。
  std::mt19937_64 rng(7);
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 50; ++k) {
    const bool oob = (k % 8) == 7;
    const uint64_t a = oob ? cfg_.cache.dram_base + cfg_.cache.dram_bytes +
                                 (rng() % 8) * kLineBytes
                           : rand_addr(rng, 1024);
    const size_t i = (rng() % 2) ? push_when_ready(make_read(a), 600)
                                 : push_when_ready(make_write(a, rng()), 600);
    ASSERT_NE(i, kRejectedTxn) << "k=" << k;
    idx.push_back(i);
  }
  ASSERT_TRUE(run_until_idle(4000)) << deadlock_report();
  for (size_t i : idx) {
    const tl::Rsp *r = rsp_of(i);
    ASSERT_NE(r, nullptr) << "txn " << i;
    // denied 与否必须与参考模型一致（checker 的 DENIED_NO_ALLOC 也在查这条）
    EXPECT_EQ(r->denied, plan(i).level == HitLevel::Denied) << "txn " << i;
  }
}

TEST_F(CacheRandomTest, TwoSeedsGiveDifferentSchedulesAndBothConverge) {
  // 两个 seed 各跑一遍：确认这一族不是"恰好只有一个 seed 能过"。
  random_stream(/*seed=*/11, /*n=*/40, /*span=*/768, /*write_pct=*/60);
  const uint64_t after_first = cycle();
  random_stream(/*seed=*/12, /*n=*/40, /*span=*/768, /*write_pct=*/60);
  EXPECT_GT(cycle(), after_first);
}

} // namespace cache
