// 红组 2/8：几何与替换（12 条）。
//
// 这一族全靠 D8 那条裁定才有判据：sets / ways / LRU / 牺牲者选择**是规格**，
// 不是 DUT 的自由度。撤销的是 `master.h:248`「替换策略是 DUT 的设计参数」——
// 理由与代价记在 spec 附录 B.3。
//
// 全部用小几何（L1 2set×2way，L2 4set×2way）：造一次冲突只要 3 条请求，波形短。
// L2 data 容量与 L1 解耦；directory 几何由 L1 单独推导。

#include <gtest/gtest.h>

#include "l1l2_tb.h"

namespace cache {
namespace {

L1L2TbConfig tiny_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 2};
  c.cache.l1.mshr_n = 2;
  c.cache.l2.geom = {4, 2};
  return c;
}

} // namespace

class CacheGeometryTest : public L1L2Tb {
protected:
  void SetUp() override { build(tiny_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
  uint64_t l1s() const { return cfg_.cache.l1.geom.set_stride(); } // 0x80
  // 同 L1 set 的第 k 条 line（k=0,1,2,... tag 递增）
  uint64_t same_set(uint32_t k) const { return base() + k * l1s(); }
  // 读一条 line 并跑到静止，返回 txn_index
  size_t touch(uint64_t addr) {
    const size_t i = push_when_ready(make_read(addr));
    EXPECT_TRUE(run_until_idle(300)) << waveform();
    return i;
  }
};

TEST_F(CacheGeometryTest, LinesInDifferentSetsNeverEvictEachOther) {
  // L1 有 2 个 set：相邻两条 line 落在不同 set。
  touch(base());
  const size_t i = touch(base() + kLineBytes);
  EXPECT_FALSE(plan(i).l1_evict) << l1_dump(base() + kLineBytes);
  EXPECT_TRUE(ref_->l1_holds(base()));
  EXPECT_TRUE(ref_->l1_holds(base() + kLineBytes));
}

TEST_F(CacheGeometryTest, WaysFillBeforeAnyEvictionHappens) {
  // 2 way：前两条同 set 的 line 都该用空位，不驱逐。
  const size_t i0 = touch(same_set(0));
  const size_t i1 = touch(same_set(1));
  EXPECT_FALSE(plan(i0).l1_evict);
  EXPECT_FALSE(plan(i1).l1_evict);
  EXPECT_NE(plan(i0).l1_way, plan(i1).l1_way) << "两条 line 必须落在不同 way";
}

TEST_F(CacheGeometryTest, TheWayAfterCapacityIsReachedTriggersAnEviction) {
  touch(same_set(0));
  touch(same_set(1));
  const size_t i = touch(same_set(2)); // 第 3 条 ⟹ ways=2 已满
  EXPECT_TRUE(plan(i).l1_evict) << l1_dump(same_set(2));
  EXPECT_EQ(plan(i).l1_evict_line, same_set(0)) << "LRU：最老的那条";
}

TEST_F(CacheGeometryTest, LruPicksTheLeastRecentlyUsedNotTheFirstInstalled) {
  touch(same_set(0));
  touch(same_set(1));
  touch(same_set(0)); // 命中，把 0 变成最新
  const size_t i = touch(same_set(2));
  EXPECT_TRUE(plan(i).l1_evict);
  EXPECT_EQ(plan(i).l1_evict_line, same_set(1))
      << "1 现在最老\n" << l1_dump(same_set(2));
}

TEST_F(CacheGeometryTest, AHitRefreshesLruEvenWhenItIsAWrite) {
  touch(same_set(0));
  touch(same_set(1));
  push_when_ready(make_write(same_set(0), 0x1234ull)); // 写命中（升级）
  ASSERT_TRUE(run_until_idle(300));
  const size_t i = touch(same_set(2));
  EXPECT_EQ(plan(i).l1_evict_line, same_set(1)) << l1_dump(same_set(2));
}

TEST_F(CacheGeometryTest, EvictedLineMissesAgainOnTheNextAccess) {
  touch(same_set(0));
  touch(same_set(1));
  touch(same_set(2)); // 挤掉 0
  ASSERT_FALSE(ref_->l1_holds(same_set(0)));
  const size_t i = touch(same_set(0));
  EXPECT_NE(plan(i).level, HitLevel::L1Hit) << "被换出的 line 不能还命中";
  EXPECT_TRUE(plan(i).l1_acquire);
}

TEST_F(CacheGeometryTest, IndexBitsSelectTheSetNotTheTag) {
  // 两条只差 index 位的 line 必须落在不同 set（若 index 被算进 tag，它们会挤同一个
  // set；若 tag 漏掉高位，不同 line 会互相别名成命中）。
  const uint64_t a = base();
  const uint64_t b = base() + kLineBytes;
  ASSERT_NE(cfg_.cache.l1.geom.index_of(a), cfg_.cache.l1.geom.index_of(b));
  ASSERT_EQ(cfg_.cache.l1.geom.tag_of(a), cfg_.cache.l1.geom.tag_of(b));
  poke_u64(a, 0xAAAAull);
  poke_u64(b, 0xBBBBull);
  const size_t ia = touch(a);
  const size_t ib = touch(b);
  EXPECT_EQ(value_of(ia, a), 0xAAAAull);
  EXPECT_EQ(value_of(ib, b), 0xBBBBull) << "别名成命中会让这里读到 0xAAAA";
}

TEST_F(CacheGeometryTest, WalkingTheWholeL1CapacityKeepsEveryLineResident) {
  // 恰好 sets × ways 条 line、每 set 恰好 ways 条 ⟹ 一条都不该被换出。
  const uint32_t sets = cfg_.cache.l1.geom.sets;
  const uint32_t ways = cfg_.cache.l1.geom.ways;
  for (uint32_t w = 0; w < ways; ++w)
    for (uint32_t s = 0; s < sets; ++s)
      touch(base() + w * l1s() + s * kLineBytes);
  for (uint32_t w = 0; w < ways; ++w)
    for (uint32_t s = 0; s < sets; ++s) {
      const uint64_t a = base() + w * l1s() + s * kLineBytes;
      EXPECT_TRUE(ref_->l1_holds(a)) << "line " << std::hex << a << l1_dump(a);
    }
}

TEST_F(CacheGeometryTest, OneMoreLineThanCapacityEvictsExactlyOne) {
  const uint32_t ways = cfg_.cache.l1.geom.ways;
  for (uint32_t w = 0; w < ways; ++w)
    touch(same_set(w));
  const size_t i = touch(same_set(ways));
  EXPECT_TRUE(plan(i).l1_evict);
  // 只该掉一条：其余 ways-1 条仍在
  uint32_t still = 0;
  for (uint32_t w = 0; w < ways; ++w)
    if (ref_->l1_holds(same_set(w)))
      ++still;
  EXPECT_EQ(still, ways - 1) << l1_dump(same_set(0));
}

TEST_F(CacheGeometryTest, L2HasItsOwnGeometryAndSurvivesL1Thrashing) {
  // L2 4set×2way = 8 条 line，L1 只有 4 条。把 L1 抖穿之后 L2 仍该持有那些 line。
  poke_u64(same_set(0), 0x1111ull);
  touch(same_set(0));
  touch(same_set(1));
  touch(same_set(2)); // L1 里挤掉 same_set(0)
  ASSERT_FALSE(ref_->l1_holds(same_set(0)));
  // same_set(k) 的 L2 set = (k * l1s / 64) & 3 = (2k) & 3 ⟹ 0 和 2 撞同一个 L2 set，
  // 而 L2 有 2 way，所以 0/2 都还在。
  EXPECT_TRUE(ref_->l2_holds(same_set(0))) << l2_dump(same_set(0));
  const size_t i = touch(same_set(0));
  EXPECT_EQ(plan(i).level, HitLevel::L2Hit) << l2_dump(same_set(0));
  EXPECT_EQ(value_of(i, same_set(0)), 0x1111ull);
}

TEST_F(CacheGeometryTest, VictimWayIsReusedByTheIncomingLine) {
  touch(same_set(0));
  touch(same_set(1));
  const size_t i = touch(same_set(2));
  ASSERT_TRUE(plan(i).l1_evict);
  // 新 line 必须占用牺牲者那个 way（不是又找了个别的）
  const uint32_t way = plan(i).l1_way;
  const RefArray &l1 = ref_->l1();
  const uint32_t set = l1.set_of(same_set(2));
  EXPECT_TRUE(l1.at(set, way).valid);
  EXPECT_EQ(l1.at(set, way).tag, cfg_.cache.l1.geom.tag_of(same_set(2)))
      << l1_dump(same_set(2));
}

TEST_F(CacheGeometryTest, AlternatingBetweenThreeLinesInOneSetThrashesPredictably) {
  // 2 way + 3 条轮转 ⟹ 每次都 miss，且牺牲者按 LRU 轮转。这条同时压 §9.2 的
  // 序列化：每次 miss 都带一次驱逐 + 一次填充。
  for (uint32_t round = 0; round < 3; ++round) {
    for (uint32_t k = 0; k < 3; ++k) {
      const size_t i = touch(same_set(k));
      if (round == 0 && k < 2)
        continue; // 前两条用空位
      EXPECT_NE(plan(i).level, HitLevel::L1Hit)
          << "round " << round << " k " << k << l1_dump(same_set(k));
      EXPECT_TRUE(plan(i).l1_evict);
    }
  }
}

} // namespace cache
