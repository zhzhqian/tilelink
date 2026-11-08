// 红组 6/8：metadata-inclusive directory + data non-inclusive（10 条）。
//
// 新不变式：
//   * L1 持有 line => 独立 directory 有 entry/sharer。
//   * L1 持有 line !=> L2 data array 驻留该 line。
//
// 因此 L2 data way 的干净替换不再触发 back-invalidate；ReleaseData / ProbeAckData
// 必须能在 data 已缺失时重新安装脏数据。directory 的内部 SRAM 不从 DUT 暴露，测试
// 通过可观测后果验证：L2 data 替换后 L1 仍命中、权限冲突时 manager 仍能找到 holder、
// 最后一个 holder Release 后 metadata 才消失。

#include <gtest/gtest.h>

#include "l1l2_tb.h"

namespace cache {
namespace {

L1L2TbConfig dir_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 4};
  c.cache.l1.mshr_n = 2;
  c.cache.l2.geom = {4, 2};
  return c;
}

} // namespace

class CacheDirectoryTest : public L1L2Tb {
protected:
  void SetUp() override { build(dir_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
  uint64_t l2_set(uint32_t k) const {
    return base() + k * cfg_.cache.l2.geom.set_stride();
  }
  size_t touch(uint64_t addr) {
    const size_t i = push_when_ready(make_read(addr));
    EXPECT_TRUE(run_until_idle(600)) << waveform();
    return i;
  }
  size_t store(uint64_t addr, uint64_t value) {
    const size_t i = push_when_ready(make_write(addr, value));
    EXPECT_TRUE(run_until_idle(600)) << waveform();
    return i;
  }
  bool directory_coverage_holds() const {
    const RefArray &l1 = ref_->l1();
    for (uint32_t set = 0; set < l1.geom().sets; ++set) {
      for (uint32_t way = 0; way < l1.geom().ways; ++way) {
        const RefArray::Entry &e = l1.at(set, way);
        if (!e.valid || e.perm == tl::Perm::N)
          continue;
        const uint64_t line = l1.geom().addr_of(e.tag, set);
        if (!ref_->directory_holds(line))
          return false;
      }
    }
    return true;
  }
};

TEST_F(CacheDirectoryTest, DirectoryGeometryIsDerivedFromL1Geometry) {
  const CacheGeometry g = cfg_.cache.directory_geometry();
  EXPECT_EQ(g.sets, cfg_.cache.l1.geom.sets);
  EXPECT_EQ(g.ways, cfg_.cache.l1.geom.ways * cfg_.cache.n_l1);
  EXPECT_NE(g.sets, cfg_.cache.l2.geom.sets)
      << "directory 不能误用 L2 data 的 set 数";
}

TEST_F(CacheDirectoryTest, FirstFillCreatesDataAndDirectoryState) {
  touch(l2_set(0));
  EXPECT_TRUE(ref_->l1_holds(l2_set(0)));
  EXPECT_TRUE(ref_->l2_holds(l2_set(0)));
  EXPECT_TRUE(ref_->directory_holds(l2_set(0)));
  EXPECT_NE(ref_->directory_sharers(l2_set(0)), 0u);
}

TEST_F(CacheDirectoryTest, L2DataEvictionDoesNotInvalidateL1) {
  touch(l2_set(0));
  touch(l2_set(1));
  const size_t i = push_when_ready(make_read(l2_set(2)));
  ASSERT_TRUE(plan(i).l2_evict);
  const uint64_t victim = plan(i).l2_evict_line;
  ASSERT_TRUE(run_until_idle(600));
  EXPECT_FALSE(ref_->l2_holds(victim));
  EXPECT_TRUE(ref_->l1_holds(victim));
  EXPECT_TRUE(ref_->directory_holds(victim));
}

TEST_F(CacheDirectoryTest, ReaccessOfDataEvictedLineIsAnL1Hit) {
  poke_u64(l2_set(0), 0x1010ull);
  touch(l2_set(0));
  touch(l2_set(1));
  const size_t i = push_when_ready(make_read(l2_set(2)));
  ASSERT_TRUE(run_until_idle(600));
  const uint64_t victim = plan(i).l2_evict_line;
  ASSERT_FALSE(ref_->l2_holds(victim));
  ASSERT_TRUE(ref_->l1_holds(victim));

  const size_t j = push_when_ready(make_read(victim));
  EXPECT_EQ(plan(j).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(j, victim), 0x1010ull);
}

TEST_F(CacheDirectoryTest, L2DataLruIsIndependentFromL1Lru) {
  touch(l2_set(0));
  touch(l2_set(1));
  push_when_ready(make_read(l2_set(0))); // 只触碰 L1 LRU
  ASSERT_TRUE(run_until_idle(200));
  const size_t i = push_when_ready(make_read(l2_set(2)));
  ASSERT_TRUE(plan(i).l2_evict);
  EXPECT_EQ(plan(i).l2_evict_line, l2_set(0))
      << "L1 hit 不应刷新 L2 data LRU\n" << l2_dump(l2_set(0));
  ASSERT_TRUE(run_until_idle(600));
}

TEST_F(CacheDirectoryTest, DirtyL1OwnerSurvivesL2DataEviction) {
  store(l2_set(0), 0xABCDull);
  ASSERT_TRUE(ref_->l1_dirty(l2_set(0)));
  touch(l2_set(1));
  touch(l2_set(2));
  EXPECT_FALSE(ref_->l2_holds(l2_set(0)));
  EXPECT_TRUE(ref_->l1_dirty(l2_set(0)));
  EXPECT_TRUE(ref_->directory_holds(l2_set(0)));

  const size_t i = push_when_ready(make_read(l2_set(0)));
  EXPECT_EQ(plan(i).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(i, l2_set(0)), 0xABCDull);
}

TEST_F(CacheDirectoryTest, ReleaseDataCanRepopulateAnAbsentL2DataLine) {
  store(l2_set(0), 0xD1A7ull);
  touch(l2_set(1));
  touch(l2_set(2)); // L2 data 中已无 line 0，但 L1 仍持脏
  ASSERT_FALSE(ref_->l2_holds(l2_set(0)));
  ASSERT_TRUE(ref_->l1_dirty(l2_set(0)));

  touch(l2_set(3));
  touch(l2_set(4)); // L1 同 set 第 5 条，LRU 的 line 0 走 ReleaseData
  EXPECT_FALSE(ref_->l1_holds(l2_set(0)));
  EXPECT_FALSE(ref_->directory_holds(l2_set(0)))
      << "最后一个 holder 交回后 directory entry 才可释放";
  EXPECT_TRUE(ref_->l2_holds(l2_set(0)))
      << "ReleaseData 必须能在原 data way 已缺失时重新安装";
  EXPECT_TRUE(ref_->l2_dirty(l2_set(0)));
}

TEST_F(CacheDirectoryTest, CleanReleaseDoesNotNeedToRepopulateAbsentData) {
  touch(l2_set(0));
  touch(l2_set(1));
  touch(l2_set(2));
  ASSERT_FALSE(ref_->l2_holds(l2_set(0)));
  touch(l2_set(3));
  touch(l2_set(4)); // clean line 0 最终 Release(BtoN)，无数据
  EXPECT_FALSE(ref_->l1_holds(l2_set(0)));
  EXPECT_FALSE(ref_->directory_holds(l2_set(0)));
  EXPECT_FALSE(ref_->l2_holds(l2_set(0)))
      << "无数据的 clean Release 不应凭空创建 data copy";
}

TEST_F(CacheDirectoryTest, RepeatedDataThrashingKeepsDirectoryCoverage) {
  for (uint32_t round = 0; round < 8; ++round) {
    const uint64_t addr = l2_set(round % 4);
    push_when_ready(round % 2 == 0 ? make_read(addr)
                                   : make_write(addr, 0x200 + round));
    ASSERT_TRUE(run_until_idle(900)) << "round " << round << deadlock_report();
    EXPECT_TRUE(directory_coverage_holds()) << "round " << round;
  }
}

TEST_F(CacheDirectoryTest, MixedStreamCanEndWithL1LinesAbsentFromL2Data) {
  for (uint32_t k = 0; k < 12; ++k) {
    const uint64_t addr = l2_set(k % 5);
    push_when_ready(k % 3 == 0 ? make_write(addr, k) : make_read(addr));
    ASSERT_TRUE(run_until_idle(900)) << "k=" << k << deadlock_report();
    ASSERT_TRUE(directory_coverage_holds()) << "k=" << k;
  }

  bool saw_noninclusive = false;
  const RefArray &l1 = ref_->l1();
  for (uint32_t set = 0; set < l1.geom().sets; ++set) {
    for (uint32_t way = 0; way < l1.geom().ways; ++way) {
      const RefArray::Entry &e = l1.at(set, way);
      if (!e.valid || e.perm == tl::Perm::N)
        continue;
      const uint64_t line = l1.geom().addr_of(e.tag, set);
      saw_noninclusive |= !ref_->l2_holds(line);
    }
  }
  EXPECT_TRUE(saw_noninclusive)
      << "流量没有造出 L1 resident / L2 data absent 的目标状态";
}

} // namespace cache
