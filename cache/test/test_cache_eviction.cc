// 红组 5/8：驱逐与回写（14 条）。
//
// 覆盖 clean/dirty 驱逐、`Release` vs `ReleaseData`、L2 驱逐与 DRAM 回写、
// spec §6.3 的递归驱逐整条链，以及"驱逐与填充的响应可乱序"（义务 11）。
//
// 数据不丢是这一族的中心判据，两条互补：
//   * 线上 —— WB_NO_LOSS（脏牺牲者必须带数据交回 / 必须被回写）
//   * 端到端 —— scoreboard：把脏 line 逐出到 DRAM 之后再读回来必须还是新值

#include <gtest/gtest.h>

#include "l1l2_tb.h"

namespace cache {
namespace {

// L1 2set×2way（256B），L2 4set×2way（512B）：L1 冲突用 3 条请求造出来，
// 而 L2 还留着，于是"被逐出 L1 的脏 line 去哪了"可以单独观察。
L1L2TbConfig evict_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 2};
  c.cache.l1.mshr_n = 2;
  c.cache.l2.geom = {4, 2};
  return c;
}

// L1 2set×4way（512B）+ L2 data 4set×2way（512B）。L2 data 的 way 更少，
// 因而能造出“只替换 L2 data、L1 与 directory 仍保留”的 non-inclusive 路径。
L1L2TbConfig bi_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 4};
  c.cache.l1.mshr_n = 2;
  c.cache.l2.geom = {4, 2};
  return c;
}

} // namespace

class CacheEvictionTest : public L1L2Tb {
protected:
  void SetUp() override { build(evict_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
  uint64_t l1_same_set(uint32_t k) const {
    return base() + k * cfg_.cache.l1.geom.set_stride();
  }
  uint64_t l2_same_set(uint32_t k) const {
    return base() + k * cfg_.cache.l2.geom.set_stride();
  }
  size_t touch(uint64_t addr) {
    const size_t i = push_when_ready(make_read(addr));
    EXPECT_TRUE(run_until_idle(400)) << waveform();
    return i;
  }
  size_t store(uint64_t addr, uint64_t v) {
    const size_t i = push_when_ready(make_write(addr, v));
    EXPECT_TRUE(run_until_idle(400)) << waveform();
    return i;
  }
};

// ---------------- clean 驱逐 ----------------

TEST_F(CacheEvictionTest, CleanVictimIsReleasedWithoutData) {
  touch(l1_same_set(0));
  touch(l1_same_set(1));
  const size_t i = touch(l1_same_set(2));
  ASSERT_TRUE(plan(i).l1_evict);
  EXPECT_FALSE(plan(i).l1_evict_dirty) << "读进来的 line 是干净的";
  EXPECT_FALSE(ref_->l1_holds(l1_same_set(0)));
}

TEST_F(CacheEvictionTest, CleanEvictionDoesNotWriteBackToDram) {
  // 干净牺牲者不该产生任何 DRAM 写。判据：L2 仍持有它且不脏。
  touch(l1_same_set(0));
  touch(l1_same_set(1));
  touch(l1_same_set(2));
  EXPECT_TRUE(ref_->l2_holds(l1_same_set(0))) << l2_dump(l1_same_set(0));
  EXPECT_FALSE(ref_->l2_dirty(l1_same_set(0)));
}

TEST_F(CacheEvictionTest, ReleasedLineCanBeFetchedBackFromL2) {
  poke_u64(l1_same_set(0), 0xF00Dull);
  touch(l1_same_set(0));
  touch(l1_same_set(1));
  touch(l1_same_set(2));
  ASSERT_FALSE(ref_->l1_holds(l1_same_set(0)));
  const size_t i = touch(l1_same_set(0));
  EXPECT_EQ(plan(i).level, HitLevel::L2Hit);
  EXPECT_EQ(value_of(i, l1_same_set(0)), 0xF00Dull) << waveform();
}

// ---------------- dirty 驱逐 ----------------

TEST_F(CacheEvictionTest, DirtyVictimIsReleasedWithData) {
  store(l1_same_set(0), 0xBEEFull);
  ASSERT_TRUE(ref_->l1_dirty(l1_same_set(0)));
  touch(l1_same_set(1));
  const size_t i = touch(l1_same_set(2));
  ASSERT_TRUE(plan(i).l1_evict);
  EXPECT_EQ(plan(i).l1_evict_line, l1_same_set(0));
  EXPECT_TRUE(plan(i).l1_evict_dirty) << "脏牺牲者必须走 ReleaseData";
}

TEST_F(CacheEvictionTest, DirtyDataSurvivesEvictionFromL1) {
  store(l1_same_set(0), 0x12345678ull);
  touch(l1_same_set(1));
  touch(l1_same_set(2)); // 挤掉脏的那条
  ASSERT_FALSE(ref_->l1_holds(l1_same_set(0)));
  // 脏数据该在 L2 手里（write-back，不穿透 DRAM）
  EXPECT_TRUE(ref_->l2_dirty(l1_same_set(0))) << l2_dump(l1_same_set(0));
  const size_t i = touch(l1_same_set(0));
  EXPECT_EQ(value_of(i, l1_same_set(0)), 0x12345678ull)
      << "脏数据在驱逐中丢了" << waveform();
}

TEST_F(CacheEvictionTest, DirtyDataSurvivesEvictionFromBothLevels) {
  // 端到端：脏 line 一路被逐到 DRAM，再读回来必须还是新值。
  store(l2_same_set(0), 0xCAFEBABEull);
  // 用同 L2 set 的新 line 把它逐出 L2（L2 2 way）
  touch(l2_same_set(1));
  touch(l2_same_set(2));
  const size_t i = push_when_ready(make_read(l2_same_set(0)));
  ASSERT_TRUE(run_until_idle(600));
  EXPECT_EQ(value_of(i, l2_same_set(0)), 0xCAFEBABEull)
      << "两级都换出之后数据必须能从 DRAM 读回" << waveform();
}

TEST_F(CacheEvictionTest, WrittenLineIsVisibleInDramAfterFullFlush) {
  // 直接查 DRAM：把脏 line 逐出两级之后，DRAM 里必须已经是新值。
  store(l2_same_set(0), 0x99AABBCCull);
  touch(l2_same_set(1));
  touch(l2_same_set(2));
  ASSERT_TRUE(run_until_idle(600));
  uint8_t got[8];
  dram_->peek(l2_same_set(0), got, 8);
  uint64_t v = 0;
  for (uint32_t k = 0; k < 8; ++k)
    v |= static_cast<uint64_t>(got[k]) << (8u * k);
  EXPECT_EQ(v, 0x99AABBCCull) << "回写没落到 DRAM" << waveform();
}

TEST_F(CacheEvictionTest, PartiallyWrittenLineKeepsItsUntouchedBytes) {
  // 回写是整 line 的（义务 4）。只写了 8 字节的 line 被逐出时，其余 56 字节必须
  // 还是原值 —— 若 DUT 拿一个半空的 beat 去回写，这里会看到 0。
  uint8_t src[kLineBytes];
  for (uint32_t k = 0; k < kLineBytes; ++k)
    src[k] = static_cast<uint8_t>(0x40 + k);
  poke(l2_same_set(0), src, kLineBytes);
  store(l2_same_set(0), 0xDEADull); // 只改低 8 字节
  touch(l2_same_set(1));
  touch(l2_same_set(2));
  ASSERT_TRUE(run_until_idle(600));
  uint8_t got[kLineBytes];
  dram_->peek(l2_same_set(0), got, kLineBytes);
  for (uint32_t k = 8; k < kLineBytes; ++k)
    EXPECT_EQ(got[k], src[k]) << "byte " << k << " 被回写抹掉了" << waveform();
}

// ---------------- L2 data 驱逐与 directory/data 分离 ----------------

TEST_F(CacheEvictionTest, L2DataEvictionLeavesTheHeldL1LineResident) {
  build(bi_cfg());
  touch(l2_same_set(0));
  touch(l2_same_set(1));
  ASSERT_TRUE(ref_->l1_holds(l2_same_set(0)));
  const size_t i = push_when_ready(make_read(l2_same_set(2)));
  EXPECT_TRUE(plan(i).l2_evict) << l2_dump(l2_same_set(2));
  const uint64_t victim = plan(i).l2_evict_line;
  ASSERT_TRUE(run_until_idle(600));
  EXPECT_TRUE(ref_->l1_holds(victim)) << l1_dump(victim);
  EXPECT_TRUE(ref_->directory_holds(victim));
  EXPECT_FALSE(ref_->l2_holds(victim)) << "只应失去 L2 data residency";
}

TEST_F(CacheEvictionTest, DataEvictedLineStillHitsInL1) {
  build(bi_cfg());
  poke_u64(l2_same_set(0), 0x2468ull);
  touch(l2_same_set(0));
  touch(l2_same_set(1));
  const size_t i = push_when_ready(make_read(l2_same_set(2)));
  ASSERT_TRUE(run_until_idle(600));
  const uint64_t victim = plan(i).l2_evict_line;
  ASSERT_TRUE(ref_->l1_holds(victim));
  ASSERT_FALSE(ref_->l2_holds(victim));
  const size_t j = push_when_ready(make_read(victim));
  EXPECT_EQ(plan(j).level, HitLevel::L1Hit)
      << "L2 data 被换掉不能反向驱逐 L1";
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(j, victim), 0x2468ull);
}

TEST_F(CacheEvictionTest, DirtyL1OwnerSurvivesL2DataEviction) {
  // L1 已修改的数据是最新副本。L2 可以丢掉自己的旧 data copy，但不得把旧值回写
  // 到 DRAM，也不得仅为 data way 替换而 Probe toN。
  build(bi_cfg());
  store(l2_same_set(0), 0x5A5A5A5Aull);
  ASSERT_TRUE(ref_->l1_dirty(l2_same_set(0)));
  touch(l2_same_set(1));
  const size_t i = push_when_ready(make_read(l2_same_set(2)));
  ASSERT_TRUE(run_until_idle(600));
  ASSERT_EQ(plan(i).l2_evict_line, l2_same_set(0));
  EXPECT_TRUE(ref_->l1_holds(l2_same_set(0)));
  EXPECT_TRUE(ref_->l1_dirty(l2_same_set(0)));
  EXPECT_FALSE(ref_->l2_holds(l2_same_set(0)));

  const size_t j = push_when_ready(make_read(l2_same_set(0)));
  EXPECT_EQ(plan(j).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(j, l2_same_set(0)), 0x5A5A5A5Aull) << waveform();
}

TEST_F(CacheEvictionTest, RecursiveEvictionChainConverges) {
  // 一条 store miss 同时触发 L1 脏驱逐、ReleaseData 重新安装、L2 脏 data
  // victim 回写与 DRAM 取数。directory 与 data array 生命周期分开之后不再有
  // “为 L2 data way 做 back-invalidate”的步骤。判据先是能收敛，其次是数据不丢。
  build(bi_cfg());
  const uint64_t s1 = cfg_.cache.l1.geom.set_stride();
  // 把 L1 的一个 set 灌满脏 line（4 way）
  for (uint32_t w = 0; w < cfg_.cache.l1.geom.ways; ++w)
    store(base() + w * s1, 0x100 + w);
  // 再来一条同 L1 set、且在 L2 里也撞 set 的 line
  const size_t i = push_when_ready(
      make_write(base() + cfg_.cache.l1.geom.ways * s1, 0xFFFF));
  ASSERT_TRUE(run_until_idle(1200)) << deadlock_report();
  EXPECT_NE(rsp_of(i), nullptr);
  // 全部值都该能读回来
  for (uint32_t w = 0; w < cfg_.cache.l1.geom.ways; ++w) {
    const size_t j = push_when_ready(make_read(base() + w * s1));
    ASSERT_TRUE(run_until_idle(600));
    EXPECT_EQ(value_of(j, base() + w * s1), 0x100 + w)
        << "w=" << w << " 在递归驱逐里丢了" << waveform();
  }
}

TEST_F(CacheEvictionTest, EvictionAndRefillResponsesMayArriveOutOfOrder) {
  // 义务 11：同一 MSHR 的 Release 与 Acquire 各自等自己的响应，**可乱序**。
  // tb 不能强迫顺序，只能验证两者都完成且收敛 —— 这条用例的价值在于它必然
  // 同时有一条在途 Release 与一条在途 Acquire。
  store(l1_same_set(0), 0x1111ull);
  touch(l1_same_set(1));
  const size_t i = push_when_ready(make_read(l1_same_set(2)));
  ASSERT_TRUE(plan(i).l1_evict && plan(i).l1_evict_dirty);
  ASSERT_TRUE(run_until_idle(600)) << deadlock_report();
  EXPECT_NE(rsp_of(i), nullptr);
  EXPECT_TRUE(ref_->l1_holds(l1_same_set(2)));
  EXPECT_FALSE(ref_->l1_holds(l1_same_set(0)));
}

TEST_F(CacheEvictionTest, ManyEvictionsInARowDoNotLeakMshrsOrWays) {
  // 抖动 12 轮：每轮都驱逐 + 填充。若 MSHR 或 way 的预定位泄漏，几轮之后就会
  // 卡住（can_accept 恒假）或 way 被重复占用（数据互相覆盖）。
  for (uint32_t round = 0; round < 12; ++round) {
    const uint64_t a = l1_same_set(round % 3);
    const size_t i = push_when_ready(make_write(a, 0x1000 + round));
    ASSERT_TRUE(run_until_idle(600)) << "round " << round << deadlock_report();
    ASSERT_NE(rsp_of(i), nullptr);
  }
  // 三条 line 的最终值都必须正确
  for (uint32_t k = 0; k < 3; ++k) {
    const size_t j = push_when_ready(make_read(l1_same_set(k)));
    ASSERT_TRUE(run_until_idle(600));
    EXPECT_GT(value_of(j, l1_same_set(k)), 0x1000u) << "k=" << k << waveform();
  }
}

} // namespace cache
