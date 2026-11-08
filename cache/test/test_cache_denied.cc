// 红组 7/8：denied 传播（8 条）。
//
// DRAM 区间之外的地址一路回 denied（§4.4 / §9.3.7）。三条判据：
//   * 传播 —— CPU 的 Rsp 必须 denied；区间内的请求**不许**被拒
//   * 不 allocate —— 两级都不得留下这条 line，权限不变
//   * 不落副作用 —— 被拒的写不得改内存（§4.4）
//
// 一条反直觉但正确的行为（spec §6.2 义务 11）：**denied 仍然会驱逐 L1 的牺牲者**。
// L1 是 allocate-on-miss（义务 11 要求 Release 先于 Acquire），而"这个地址越界"
// 要到 DRAM 才知道。把这一族写成"不该有任何副作用"是错的。

#include <gtest/gtest.h>

#include "l1l2_tb.h"

namespace cache {
namespace {

L1L2TbConfig denied_cfg() {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 2};
  c.cache.l1.mshr_n = 2;
  c.cache.l2.geom = {4, 2};
  return c;
}

} // namespace

class CacheDeniedTest : public L1L2Tb {
protected:
  void SetUp() override { build(denied_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
  // 区间外的第一条 line
  uint64_t bad() const { return cfg_.cache.dram_base + cfg_.cache.dram_bytes; }
  uint64_t l1_same_set(uint32_t k) const {
    return base() + k * cfg_.cache.l1.geom.set_stride();
  }
};

TEST_F(CacheDeniedTest, ReadOutOfRangeIsDenied) {
  const size_t i = push(make_read(bad()));
  EXPECT_EQ(plan(i).level, HitLevel::Denied);
  ASSERT_TRUE(run_until_idle(400));
  const tl::Rsp *r = rsp_of(i);
  ASSERT_NE(r, nullptr);
  EXPECT_TRUE(r->denied) << waveform();
}

TEST_F(CacheDeniedTest, WriteOutOfRangeIsDenied) {
  const size_t i = push(make_write(bad(), 0x1234ull));
  EXPECT_EQ(plan(i).level, HitLevel::Denied);
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_NE(rsp_of(i), nullptr);
  EXPECT_TRUE(rsp_of(i)->denied) << waveform();
}

TEST_F(CacheDeniedTest, DeniedAccessAllocatesInNeitherLevel) {
  push(make_read(bad()));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_FALSE(ref_->l1_holds(bad())) << l1_dump(bad());
  EXPECT_FALSE(ref_->l2_holds(bad())) << l2_dump(bad());
  EXPECT_EQ(ref_->l1_perm(bad()), tl::Perm::N) << "§9.3.7：denied 的 Grant 不改权限";
}

TEST_F(CacheDeniedTest, SecondDeniedAccessIsDeniedAgainNotHit) {
  // 若第一次 denied 之后 DUT 错误地 allocate 了，第二次就会"命中"一条不存在的 line
  // 并返回垃圾数据 —— 这条用例专门抓那种 poison。
  push(make_read(bad()));
  ASSERT_TRUE(run_until_idle(400));
  const size_t i = push_when_ready(make_read(bad()));
  EXPECT_EQ(plan(i).level, HitLevel::Denied);
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_TRUE(rsp_of(i)->denied) << waveform();
}

TEST_F(CacheDeniedTest, DeniedWriteDoesNotChangeMemory) {
  // §4.4：被拒操作不得改变内存内容。越界地址本身读不回来，所以判据落在**区间内**
  // 的邻居上：区间最后一条 line 不该被越界写波及。
  const uint64_t last = base() + cfg_.cache.dram_bytes - kLineBytes;
  poke_u64(last, 0xC0FFEEull);
  push(make_write(bad(), 0xBADBADull));
  ASSERT_TRUE(run_until_idle(400));
  const size_t j = push_when_ready(make_read(last));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(value_of(j, last), 0xC0FFEEull) << waveform();
}

TEST_F(CacheDeniedTest, DeniedAccessStillEvictsTheL1Victim) {
  // 见文件头注：这是义务 11 两半的推论，不是 bug。L1 在 miss 当拍就 Release 了
  // 牺牲者，而越界要到 DRAM 才知道。
  push_when_ready(make_read(l1_same_set(0)));
  ASSERT_TRUE(run_until_idle(400));
  push_when_ready(make_read(l1_same_set(1)));
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_TRUE(ref_->l1_holds(l1_same_set(0)));

  // 越界地址落在哪个 L1 set 取决于它的 index 位；这里直接问参考模型要牺牲者。
  const size_t i = push_when_ready(make_read(bad()));
  const bool evicts = plan(i).l1_evict;
  const uint64_t victim = plan(i).l1_evict_line;
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_TRUE(rsp_of(i)->denied);
  if (evicts) {
    EXPECT_FALSE(ref_->l1_holds(victim))
        << "牺牲者已经被 Release 掉了，这是 allocate-on-miss 的代价\n"
        << l1_dump(victim);
  }
  // 而**新 line 一定没进来**
  EXPECT_FALSE(ref_->l1_holds(bad()));
}

TEST_F(CacheDeniedTest, InRangeAccessesAroundADeniedOneStillWork) {
  poke_u64(base(), 0x1111ull);
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  push_when_ready(make_read(bad()));
  ASSERT_TRUE(run_until_idle(400));
  const size_t i = push_when_ready(make_read(base() + kLineBytes));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_FALSE(rsp_of(i)->denied) << "区间内的请求不许被拒" << waveform();
  const size_t j = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(value_of(j, base()), 0x1111ull) << waveform();
}

TEST_F(CacheDeniedTest, DeniedAndNormalMissesCanBeInFlightTogether) {
  // 一条越界、一条正常，同时在途。denied 的那条不得污染另一条（共用 MSHR 表、
  // 共用 L2 的事务槽）。
  poke_u64(base(), 0x2222ull);
  const size_t bad_i = push(make_read(bad()));
  run(1);
  const size_t ok_i = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(600)) << deadlock_report();
  EXPECT_TRUE(rsp_of(bad_i)->denied);
  EXPECT_FALSE(rsp_of(ok_i)->denied);
  EXPECT_EQ(value_of(ok_i, base()), 0x2222ull) << waveform();
}

} // namespace cache
