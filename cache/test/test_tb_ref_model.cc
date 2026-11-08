// T4：CacheRefModel 的自测（12 条）。**不依赖任何 cache DUT**。
//
// 存在的理由：参考模型是「命中了没有 / 谁被换出 / 第几拍退休」这三个判据的唯一权威
// 来源（决定 D8）。判据本身没验过，后面 112 条红组变绿也说明不了什么 —— 这与
// 「未经负向验证的 checker 等于没有」是同一条原则。
//
// 手算对照写在每条用例里：一条延迟等式如果只是"跑出来是这个数"，它就不再是判据，
// 而是把 DUT 的行为记录了一遍。

#include <gtest/gtest.h>

#include "cache/config.h"
#include "ref_model.h"
#include "tl/types.h"

namespace cache {
namespace {

CacheParams small_params() {
  // 刻意比默认几何小：L1 2 set × 2 way、L2 data 4 set × 2 way，冲突用
  // 2+1 条请求就能造出来，手算对照也短。directory 几何由 L1 独立推导。
  CacheParams c;
  c.l1.geom = {2, 2};
  c.l1.mshr_n = 2;
  c.l2.geom = {4, 2};
  c.n_l1 = 1;
  return c;
}

tl::Txn rd(uint64_t addr, uint8_t size = 3) {
  tl::Txn t;
  t.opcode = tl::OpA::Get;
  t.address = addr;
  t.size = size;
  return t;
}

tl::Txn wr(uint64_t addr, uint64_t data = 0x1122334455667788ull, uint8_t size = 3) {
  tl::Txn t;
  t.opcode = tl::OpA::PutFullData;
  t.address = addr;
  t.size = size;
  t.data = data;
  return t;
}

// 把一条 miss 走完：accept -> L2 填充 -> L1 填充。granted 默认按 Grow 推。
void complete_miss(CacheRefModel &m, const AccessPlan &p, tl::Perm granted) {
  if (p.l1_evict)
    m.on_l1_release(p.l1_evict_line);
  if (p.level == HitLevel::DramMiss)
    m.on_l2_fill(p.line, p.retire_cycle - 1);
  m.on_l1_fill(p.line, granted, p.retire_cycle);
}

} // namespace

// ---------------- 几何 ----------------

TEST(RefModelGeometryTest, IndexAndTagSplitTheAddressWithoutOverlap) {
  CacheGeometry g{16, 4}; // 默认 L1：index = addr[9:6]
  EXPECT_EQ(g.line_of(0x1043), 0x1040ull);
  EXPECT_EQ(g.index_of(0x1000), 0u);
  EXPECT_EQ(g.index_of(0x1040), 1u);
  EXPECT_EQ(g.index_of(0x13C0), 15u);
  EXPECT_EQ(g.index_of(0x1400), 0u) << "步长 1KB 之后回到 set 0";
  EXPECT_EQ(g.set_stride(), 1024ull);
  // 同 set 的两条 line：index 相同、tag 必须不同（否则它们会互相别名成命中）
  EXPECT_EQ(g.index_of(0x1000), g.index_of(0x1400));
  EXPECT_NE(g.tag_of(0x1000), g.tag_of(0x1400));
  // addr_of 是 index_of / tag_of 的逆
  EXPECT_EQ(g.addr_of(g.tag_of(0x1400), g.index_of(0x1400)), 0x1400ull);
  EXPECT_EQ(g.addr_of(g.tag_of(0x13C0), g.index_of(0x13C0)), 0x13C0ull);
}

TEST(RefModelGeometryTest, CapacityAndStrideFollowSetsAndWays) {
  EXPECT_EQ((CacheGeometry{16, 4}).bytes(), 4096ull);   // 默认 L1 = 4KB（D9）
  EXPECT_EQ((CacheGeometry{64, 8}).bytes(), 32768ull);  // 默认 L2 = 32KB（D10）
  EXPECT_EQ((CacheGeometry{64, 8}).set_stride(), 4096ull);
  EXPECT_EQ((CacheGeometry{16, 4}).lines(), 64u);
}

TEST(RefModelGeometryTest, DirectoryGeometryComesFromAllUpstreamL1Ways) {
  CacheParams c;
  c.l1.geom = {8, 4};
  c.l2.geom = {2, 1}; // 故意更小：data 容量不参与 directory coverage
  c.n_l1 = 3;
  const CacheGeometry d = c.directory_geometry();
  EXPECT_EQ(d.sets, 8u);
  EXPECT_EQ(d.ways, 12u) << "每个 L1 的 4 ways × 3 个 L1";
  c.check();
}

// ---------------- 命中级别 ----------------

TEST(RefModelTest, FirstAccessMissesToDramThenSecondHitsInL1) {
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;

  const AccessPlan p0 = m.on_accept(0, rd(a), 10);
  EXPECT_EQ(p0.level, HitLevel::DramMiss);
  EXPECT_TRUE(p0.l1_acquire);
  EXPECT_EQ(p0.l1_grow, tl::Grow::NtoB) << "读只要 B（Table 29）";
  EXPECT_TRUE(p0.l2_fetch);
  EXPECT_FALSE(p0.l1_evict) << "set 里有空位，不该驱逐";
  complete_miss(m, p0, tl::Perm::B);

  const AccessPlan p1 = m.on_accept(1, rd(a), 100);
  EXPECT_EQ(p1.level, HitLevel::L1Hit);
  EXPECT_FALSE(p1.l1_acquire);
  EXPECT_EQ(p1.retire_cycle, 101u) << "E1：accept + hit_latency";
}

TEST(RefModelTest, WriteToABranchLineIsAnUpgradeNotAFullMiss) {
  // 最容易被漏掉的那个级别：数据在、权限不足。读 miss 拿到 B，再写同一条 line。
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;
  complete_miss(m, m.on_accept(0, rd(a), 0), tl::Perm::B);

  const AccessPlan p = m.on_accept(1, wr(a), 50);
  EXPECT_EQ(p.level, HitLevel::L1Upgrade);
  EXPECT_TRUE(p.l1_acquire);
  EXPECT_EQ(p.l1_grow, tl::Grow::BtoT) << "B -> T（Table 31）";
  EXPECT_FALSE(p.l1_evict) << "line 已在本地，不该驱逐任何东西";
  EXPECT_FALSE(p.l2_fetch)
      << "升级只改权限；directory 命中即可，L2 data 不必驻留";
  // 时序等于 E2：accept + hit_latency + 1（Acquire present）+ l2_hit_latency
  //              + 1（L1 的 D 寄存输入 —— 权限落地与写生效都在这一拍）
  // 末尾那个 +1 很容易漏：Grant 在 56 拍握手，L1 要到 57 拍才看得见（寄存输入）。
  EXPECT_EQ(p.retire_cycle, 50u + 1 + 1 + m.cfg().l2.hit_latency + 1)
      << "升级不搬数据，但仍要走一趟 Acquire/Grant";
  m.on_l1_fill(a, tl::Perm::T, p.retire_cycle);
  EXPECT_EQ(m.l1_perm(a), tl::Perm::T);
  EXPECT_TRUE(m.l1_dirty(a)) << "写完成后必须置脏";
}

TEST(RefModelTest, SecondRequestToTheSameLineMergesIntoTheMshr) {
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;
  const AccessPlan p0 = m.on_accept(0, rd(a), 0);
  ASSERT_EQ(p0.level, HitLevel::DramMiss);

  // 同一条 line 的第二、第三条：必须并入，**不得**再发下游请求（D11 义务 4）
  const AccessPlan p1 = m.on_accept(1, rd(a + 8), 1);
  const AccessPlan p2 = m.on_accept(2, rd(a + 16), 2);
  EXPECT_EQ(p1.level, HitLevel::L1Merge);
  EXPECT_EQ(p2.level, HitLevel::L1Merge);
  EXPECT_FALSE(p1.l1_acquire);
  EXPECT_FALSE(p2.l1_acquire);
  EXPECT_EQ(m.mshr_used(), 1u) << "三条请求只该占一个 MSHR";

  // 单端口：队首在填充拍退休，其余每拍一条（§4.3）
  EXPECT_EQ(p1.retire_cycle, p0.retire_cycle + 1);
  EXPECT_EQ(p2.retire_cycle, p0.retire_cycle + 2);
}

TEST(RefModelTest, DifferentLinesUseDifferentMshrsUpToTheLimit) {
  CacheParams c = small_params();
  c.l1.mshr_n = 2;
  CacheRefModel m(c);
  const uint64_t s = c.l1.geom.set_stride();
  // 两条不同 set 的 line（不互相驱逐）
  m.on_accept(0, rd(m.cfg().dram_base), 0);
  m.on_accept(1, rd(m.cfg().dram_base + kLineBytes), 1);
  EXPECT_EQ(m.mshr_used(), 2u);
  EXPECT_TRUE(m.mshr_full()) << "mshr_n=2 已满，fixture 该停止 accept";
  (void)s;
}

// ---------------- 替换与驱逐 ----------------

TEST(RefModelTest, ConflictEvictionPicksTheLeastRecentlyUsedWay) {
  CacheParams c = small_params(); // L1 2 way
  CacheRefModel m(c);
  const uint64_t s = c.l1.geom.set_stride();
  const uint64_t a0 = m.cfg().dram_base;         // set 0
  const uint64_t a1 = a0 + s;                    // 同 set，不同 tag
  const uint64_t a2 = a0 + 2 * s;                // 同 set，第三条 -> 必须驱逐

  complete_miss(m, m.on_accept(0, rd(a0), 0), tl::Perm::B);
  complete_miss(m, m.on_accept(1, rd(a1), 100), tl::Perm::B);
  // 再访问 a0，让它变成"最近使用"，于是 LRU 牺牲者必须是 a1
  const AccessPlan ph = m.on_accept(2, rd(a0), 200);
  ASSERT_EQ(ph.level, HitLevel::L1Hit);

  const AccessPlan p = m.on_accept(3, rd(a2), 300);
  EXPECT_EQ(p.level, HitLevel::DramMiss);
  EXPECT_TRUE(p.l1_evict);
  EXPECT_EQ(p.l1_evict_line, a1)
      << "LRU 必须选 a1（a0 刚被访问过）\n" << m.l1().dump_set(0);
  EXPECT_FALSE(p.l1_evict_dirty) << "两条都是读进来的，clean -> Release 而非 ReleaseData";
}

TEST(RefModelTest, DirtyVictimIsReportedAsReleaseData) {
  CacheParams c = small_params();
  CacheRefModel m(c);
  const uint64_t s = c.l1.geom.set_stride();
  const uint64_t a0 = m.cfg().dram_base;
  const uint64_t a1 = a0 + s;
  const uint64_t a2 = a0 + 2 * s;

  // a0 写进来（T + dirty），a1 读进来（B + clean）
  complete_miss(m, m.on_accept(0, wr(a0), 0), tl::Perm::T);
  ASSERT_TRUE(m.l1_dirty(a0));
  complete_miss(m, m.on_accept(1, rd(a1), 100), tl::Perm::B);

  const AccessPlan p = m.on_accept(2, rd(a2), 200);
  ASSERT_TRUE(p.l1_evict);
  EXPECT_EQ(p.l1_evict_line, a0) << "a0 更老\n" << m.l1().dump_set(0);
  EXPECT_TRUE(p.l1_evict_dirty) << "脏牺牲者必须走 ReleaseData";
  // 驱逐让 Acquire 晚一拍上线（义务 11：Release 先于 Acquire，相邻两拍）
  EXPECT_EQ(p.retire_cycle,
            200u + c.l1.hit_latency + 1 + 1 + c.l2.tag_latency + 1 +
                c.dram_latency + 1 + 1)
      << "E3 + 1（驱逐）";
}

TEST(RefModelTest, TwoConcurrentMissesInOneSetReserveDifferentWays) {
  // reserved 位存在的理由：两条同 set 的在途 miss 不能挑中同一个 way，否则一次填充
  // 会把另一条的数据盖掉（现象是"数据错"，离原因很远）。
  CacheParams c = small_params(); // 2 way，mshr_n = 2
  CacheRefModel m(c);
  const uint64_t s = c.l1.geom.set_stride();
  const AccessPlan p0 = m.on_accept(0, rd(m.cfg().dram_base), 0);
  const AccessPlan p1 = m.on_accept(1, rd(m.cfg().dram_base + s), 1);
  EXPECT_NE(p0.l1_way, p1.l1_way) << m.l1().dump_set(0);
}

TEST(RefModelTest, L2DataEvictionLeavesL1AndDirectoryResident) {
  CacheParams c;
  c.l1.geom = {1, 2};  // L1 可同时保留 a0/a1
  c.l1.mshr_n = 1;
  c.l2.geom = {1, 1};  // L2 data 只有一条，a1 必然替换 a0
  c.n_l1 = 1;
  CacheRefModel m(c);

  const uint64_t a0 = m.cfg().dram_base;
  const uint64_t a1 = a0 + c.l2.geom.set_stride();
  complete_miss(m, m.on_accept(0, rd(a0), 0), tl::Perm::B);
  ASSERT_TRUE(m.l1_holds(a0));
  ASSERT_TRUE(m.l2_holds(a0));
  ASSERT_TRUE(m.directory_holds(a0));

  const AccessPlan p = m.on_accept(1, rd(a1), 100);
  EXPECT_EQ(p.level, HitLevel::DramMiss);
  EXPECT_TRUE(p.l2_evict);
  EXPECT_EQ(p.l2_evict_line, a0);
  EXPECT_FALSE(p.l1_evict) << "L1 还有空 way";
  EXPECT_TRUE(p.timing_exact) << "干净 data victim 不需要 Probe 或 writeback";

  m.on_l2_evict(a0);
  m.on_l2_fill(a1, p.retire_cycle - 1);
  m.on_l1_fill(a1, tl::Perm::B, p.retire_cycle);
  EXPECT_FALSE(m.l2_holds(a0));
  EXPECT_TRUE(m.l1_holds(a0));
  EXPECT_TRUE(m.directory_holds(a0));

  const AccessPlan hit = m.on_accept(2, rd(a0), 200);
  EXPECT_EQ(hit.level, HitLevel::L1Hit)
      << "L2 data 不驻留不影响 L1 命中";
}

// ---------------- 时序 ----------------

TEST(RefModelTest, ThreeLatencyEquationsMatchTheHandComputedValues) {
  CacheParams c = small_params();
  CacheRefModel m(c);
  const uint64_t a = m.cfg().dram_base;

  // E3：accept + 1(tag) + 1(A present) + 1(L2 tag) + 1(下游 A) + 20(DRAM)
  //     + 1(L2 寄存输入=fill+Grant) + 1(L1 寄存输入=fill=结果) = accept + 26
  const AccessPlan miss = m.on_accept(0, rd(a), 0);
  ASSERT_EQ(miss.level, HitLevel::DramMiss);
  EXPECT_EQ(miss.retire_cycle, 26u) << "E3（默认参数）";
  EXPECT_TRUE(miss.timing_exact);
  complete_miss(m, miss, tl::Perm::B);

  // E1：accept + hit_latency
  const AccessPlan hit = m.on_accept(1, rd(a), 40);
  EXPECT_EQ(hit.retire_cycle, 41u) << "E1";

  // E2：L1 miss、L2 命中。先把 L1 那条 Release 掉腾出权限，再重新访问。
  m.on_l1_release(a);
  ASSERT_FALSE(m.l1_holds(a));
  ASSERT_TRUE(m.l2_holds(a)) << "L2 仍持有 ⟹ 下一次访问是 L2Hit";
  const AccessPlan l2h = m.on_accept(2, rd(a), 60);
  EXPECT_EQ(l2h.level, HitLevel::L2Hit);
  EXPECT_EQ(l2h.retire_cycle, 60u + 1 + 1 + c.l2.hit_latency + 1) << "E2 = 67";
}

TEST(RefModelTest, FillTakesTheArrayPortAndPushesACollidingHitOneCycleLater) {
  // D12：数据阵列单端口、填充优先。撞上填充拍的 CPU 访问推后 1 拍，可级联。
  CacheParams c = small_params();
  CacheRefModel m(c);
  const uint64_t a0 = m.cfg().dram_base;
  const uint64_t a1 = a0 + kLineBytes; // 不同 set，互不驱逐

  // 先把 a1 装进 L1，之后对它的访问都是命中
  complete_miss(m, m.on_accept(0, rd(a1), 0), tl::Perm::B);

  // 一条 miss，填充拍 = accept(50) + 26 = 76
  const AccessPlan miss = m.on_accept(1, rd(a0), 50);
  ASSERT_EQ(miss.retire_cycle, 76u);

  // 一条命中，其阵列访问拍恰好也是 76 ⟹ 必须推后到 77
  const AccessPlan hit = m.on_accept(2, rd(a1), 75);
  EXPECT_EQ(hit.retire_cycle, 77u)
      << "填充优先，命中让路（accept 75 + hit_latency 1 = 76 被占）";

  // 再来一条，本该 77，被上一条占了 ⟹ 78（级联）
  const AccessPlan hit2 = m.on_accept(3, rd(a1), 76);
  EXPECT_EQ(hit2.retire_cycle, 78u) << "级联推后";
}

// ---------------- denied ----------------

TEST(RefModelTest, OutOfRangeAccessIsDeniedAndAllocatesNothing) {
  CacheParams c = small_params();
  CacheRefModel m(c);
  const uint64_t bad = c.dram_base + c.dram_bytes; // 区间外第一个 line

  const AccessPlan p = m.on_accept(0, rd(bad), 0);
  EXPECT_EQ(p.level, HitLevel::Denied);
  EXPECT_TRUE(p.l1_acquire) << "L1 不知道地址越界（那是 DRAM 的判据），照常 Acquire";
  EXPECT_TRUE(p.l2_fetch);
  EXPECT_FALSE(p.l2_evict) << "L2 是 allocate-on-fill：denied 不会换出任何东西";
  EXPECT_EQ(p.retire_cycle, 26u) << "时序与 E3 相同（一路走到 DRAM 才被拒）";
  // denied 的 Grant 不填充、不改权限（§9.3.7）
  EXPECT_FALSE(m.l1_holds(bad));
  EXPECT_EQ(m.l1_perm(bad), tl::Perm::N);
}

TEST(RefModelTest, DeniedGrantFreesTheMshrForTheNextAccess) {
  CacheParams c = small_params();
  CacheRefModel m(c);
  const uint64_t bad = c.dram_base + c.dram_bytes;
  const auto p = m.on_accept(0, rd(bad), 0);
  ASSERT_EQ(p.level, HitLevel::Denied);
  m.on_l1_denied(bad);
  EXPECT_EQ(m.mshr_used(), 0u);
  EXPECT_FALSE(m.l1_holds(bad));
  const auto again = m.on_accept(1, rd(bad), 40);
  EXPECT_EQ(again.level, HitLevel::Denied);
  EXPECT_TRUE(again.l1_acquire);
  EXPECT_EQ(m.mshr_used(), 1u);
}

TEST(RefModelTest, ConcurrentMissesKeepIndependentLatencyLowerBounds) {
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;
  m.on_accept(0, rd(a), 0);
  const auto independent = m.on_accept(1, rd(a + kLineBytes), 1);
  const auto merge = m.on_accept(2, rd(a + 8), 2);
  EXPECT_FALSE(m.plan(0).timing_exact);
  EXPECT_FALSE(independent.timing_exact);
  EXPECT_FALSE(merge.timing_exact);
  EXPECT_EQ(independent.retire_cycle, 27u);
  // The other miss's speculative fill at 27 is not a guaranteed obstruction.
  EXPECT_EQ(merge.retire_cycle, 27u);
}

TEST(RefModelTest, AWriteBeforeAcquireChangesThePendingGrowToTip) {
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;
  m.on_accept(0, rd(a), 0);
  const auto merge = m.on_accept(1, wr(a), 1);
  EXPECT_EQ(merge.level, HitLevel::L1Merge);
  EXPECT_EQ(m.plan(0).l1_grow, tl::Grow::NtoT);
}

TEST(RefModelTest, AWriteAfterAcquireNeedsASeparatePermissionRound) {
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;
  m.on_accept(0, rd(a), 0);
  m.on_l1_acquire_present(a);
  m.on_accept(1, wr(a), 4);
  m.on_l2_fill(a, 25);
  m.on_l1_fill(a, tl::Perm::B, 26);
  EXPECT_TRUE(m.mshr_active(a));
  EXPECT_EQ(m.l1_perm(a), tl::Perm::B);
  EXPECT_FALSE(m.l1_dirty(a));
  EXPECT_EQ(m.plan(0).l1_grow, tl::Grow::BtoT);
  m.on_retire(0);
  m.on_l1_fill(a, tl::Perm::T, 34);
  EXPECT_FALSE(m.mshr_active(a));
  EXPECT_EQ(m.l1_perm(a), tl::Perm::T);
  EXPECT_TRUE(m.l1_dirty(a));
}

TEST(RefModelTest, APermissionUpgradePinsItsWayAgainstOtherMisses) {
  CacheRefModel m(small_params());
  const uint64_t a = m.cfg().dram_base;
  complete_miss(m, m.on_accept(0, rd(a), 0), tl::Perm::B);
  const auto upgrade = m.on_accept(1, wr(a), 40);
  ASSERT_EQ(upgrade.level, HitLevel::L1Upgrade);
  EXPECT_TRUE(m.l1().entry_of(a, upgrade.l1_way).reserved);
  const auto miss = m.on_accept(2, rd(a + m.cfg().l1.geom.set_stride()), 41);
  EXPECT_NE(miss.l1_way, upgrade.l1_way);
}

} // namespace cache
