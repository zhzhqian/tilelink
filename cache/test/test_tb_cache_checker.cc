// T8：`CacheChecker` 的 cache 层不变式负向自检。不依赖任何 cache DUT。
//
// 存在的理由是本仓库的一条硬原则：**未经负向验证的 checker 等于没有**。一个永远不报
// 的 checker 会让后面 112 条红组全部变绿，而那种"绿"比红更贵——它把一个没实现的功能
// 说成实现好了。
//
// 每条规则至少两个方向：
//   * 「该报」—— 注入违规行为，断言那条规则出现
//   * 「不该报」—— 走一遍合法序列，断言 checker 一条不报
// 只有前者的 checker 可能是"永远报"，只有后者的可能是"永远不报"，两者都没验到东西。

#include <gtest/gtest.h>

#include "cache_rules.h"
#include "stub_cache_tb.h"

namespace cache {

// L1 为 2 set × 2 way，L2 data 为 2 set × 1 way：
//   kA / kC 同 set；装入 kC 时只替换 L2 data，L1 可以同时保留二者。
class CacheCheckerTest : public StubCacheTb {
protected:
  void SetUp() override { build(); }
  uint64_t kA() const { return cfg_.dram_base; }
  uint64_t kB() const { return cfg_.dram_base + kLineBytes; }
  uint64_t kC() const { return cfg_.dram_base + uint64_t{2} * kLineBytes; }
};

// ---------------- 基线：一条合法的搬入序列什么都不该报 ----------------

TEST_F(CacheCheckerTest, CleanFillSequenceReportsNothing) {
  bring_in(kA(), /*for_write=*/false, 0);
  EXPECT_EQ(violation_count(), 0u) << violations_report();
  EXPECT_TRUE(ref_->l1_holds(kA()));
  EXPECT_TRUE(ref_->l2_holds(kA()));
  chk_->check_quiescent(cycle());
  EXPECT_EQ(violation_count(), 0u) << "quiescent 也该干净\n" << violations_report();
}

// ---------------- MSHR_NO_DUP / MSHR_MERGE ----------------

TEST_F(CacheCheckerTest, MshrNoDupIsReportedOnTwoOverlappingAcquires) {
  const AccessPlan p = accept(read(kA()), 0);
  drive_up_a(acquire(kA(), p.l1_grow, 0));
  step();
  drive_up_a(acquire(kA(), p.l1_grow, 1)); // 第一条还没被 Grant
  step();
  EXPECT_TRUE(violations_contain(rule::kMshrNoDup)) << violations_report();
}

TEST_F(CacheCheckerTest, MshrMergeIsReportedWhenAMergedRequestGoesDownstream) {
  const AccessPlan p0 = accept(read(kA()), 0);
  const AccessPlan p1 = accept(read(kA() + 8), 1);
  ASSERT_EQ(p1.level, HitLevel::L1Merge) << "同 line 的第二条该并入";
  drive_up_a(acquire(kA(), p0.l1_grow, 0));
  step();
  // 走完这一次填充，让 MSHR 退休；然后再发一条同 line 的 Acquire —— 那条请求本该
  // 由刚才那次填充满足（并入），不该再上线。
  drive_dn_a(dn_get(kA(), 10));
  step();
  drive_dn_d(dn_data(10));
  step();
  drive_up_d(grant(0, 0, tl::Cap::toB, true));
  step();
  drive_up_e(grant_ack(0));
  step();
  const size_t before = violation_count();
  drive_up_a(acquire(kA(), tl::Grow::NtoB, 2));
  step();
  EXPECT_GT(violation_count(), before);
  EXPECT_TRUE(violations_contain(rule::kMshrMerge)) << violations_report();
}

TEST_F(CacheCheckerTest, AcquireWithTheWrongGrowParamIsReported) {
  // 读 miss 该发 NtoB（Table 29：读只要 B）。发 NtoT 是"抄了近路要独占"，
  // 参考模型的 Grow 预测就是判据（决定 D8）。
  const AccessPlan p = accept(read(kA()), 0);
  ASSERT_EQ(p.l1_grow, tl::Grow::NtoB);
  drive_up_a(acquire(kA(), tl::Grow::NtoT, 0));
  step();
  EXPECT_TRUE(violations_contain(rule::kPlanMismatch)) << violations_report();
}

// ---------------- data non-inclusive / metadata-inclusive ----------------

TEST_F(CacheCheckerTest, L2MayInstallOverACleanVictimStillHeldByL1) {
  bring_in(kA(), false, 0);
  ASSERT_TRUE(ref_->l1_holds(kA()));
  ASSERT_TRUE(ref_->directory_holds(kA()));

  // kC 与 kA 同 L2 set，L2 data 只有 1 way。合法路径不发 Probe：安装 kC 只替换
  // data way，kA 的 L1 副本与 directory entry 都继续存在。
  const AccessPlan p = accept(read(kC()), 1);
  ASSERT_TRUE(p.l2_evict);
  ASSERT_FALSE(p.l1_evict) << "L1 有第二个 way，不应为了 L2 data 替换而驱逐";
  drive_up_a(acquire(kC(), p.l1_grow, 5));
  step();
  drive_dn_a(dn_get(kC(), 20));
  step();
  drive_dn_d(dn_data(20));
  step();
  drive_up_d(grant(5, 1, tl::Cap::toB, true));
  step();
  drive_up_e(grant_ack(1));
  step();

  EXPECT_EQ(violation_count(), 0u) << violations_report();
  EXPECT_TRUE(ref_->l1_holds(kA()));
  EXPECT_TRUE(ref_->directory_holds(kA()));
  EXPECT_FALSE(ref_->l2_holds(kA()));
  EXPECT_TRUE(ref_->l2_holds(kC()));
}

TEST_F(CacheCheckerTest, WritebackWhileL1OnlyHasACleanCopyIsLegal) {
  bring_in(kA(), /*for_write=*/false, 0);
  ASSERT_EQ(ref_->l1_perm(kA()), tl::Perm::B);
  const size_t before = violation_count();
  drive_dn_a(dn_put(kA(), 30));
  step();
  EXPECT_EQ(violation_count(), before)
      << "clean L1 holder does not make the L2 writeback stale\n"
      << violations_report();
  EXPECT_TRUE(ref_->l1_holds(kA()));
  EXPECT_TRUE(ref_->directory_holds(kA()));
}

// ---------------- WB_NO_LOSS ----------------

TEST_F(CacheCheckerTest, WbNoLossIsReportedWhenADirtyLineIsReleasedWithoutData) {
  bring_in(kA(), true, 0);
  ASSERT_TRUE(ref_->l1_dirty(kA()));
  // 脏副本用无数据的 Release 交回 ⟹ 那次修改凭空消失。
  drive_up_c(release(kA(), static_cast<uint8_t>(tl::Prune::TtoN), 7, false));
  step();
  EXPECT_TRUE(violations_contain(rule::kWbNoLoss)) << violations_report();
}

TEST_F(CacheCheckerTest, DirtyReleaseWithDataReportsNothing) {
  bring_in(kA(), true, 0);
  drive_up_c(release(kA(), static_cast<uint8_t>(tl::Prune::TtoN), 7, true));
  step();
  drive_up_d(release_ack(7));
  step();
  EXPECT_EQ(violation_count(), 0u) << violations_report();
  EXPECT_FALSE(ref_->l1_holds(kA()));
}

TEST_F(CacheCheckerTest, WbNoLossIsReportedWhenL2DropsADirtyVictim) {
  // kA 变脏并交回 L2（L2 因此持脏），然后 L2 装 kC 覆盖它却不回写。
  bring_in(kA(), true, 0);
  drive_up_c(release(kA(), static_cast<uint8_t>(tl::Prune::TtoN), 7, true));
  step();
  drive_up_d(release_ack(7));
  step();
  // ReleaseData 把脏数据交给了 L2 ⟹ 参考模型里 L2 必须是脏的（write-back）。
  ASSERT_TRUE(ref_->l2_holds(kA()));
  ASSERT_TRUE(ref_->l2_dirty(kA()))
      << "ReleaseData 的脏数据没被折算进 L2 —— 那会让下面这条规则静默失效";

  const AccessPlan p = accept(read(kC()), 1);
  drive_up_a(acquire(kC(), p.l1_grow, 8));
  step();
  drive_dn_a(dn_get(kC(), 21));
  step();
  drive_dn_d(dn_data(21));
  step();
  drive_up_d(grant(8, 2, tl::Cap::toB, true));
  step();
  // L2 的牺牲者是脏的 kA，而线上没有 PutFullData ⟹ 那份修改凭空消失。
  EXPECT_TRUE(violations_contain(rule::kWbNoLoss)) << violations_report();
}

// ---------------- WB_SINGLE_OWNER ----------------

TEST_F(CacheCheckerTest, WbSingleOwnerIsReportedWhenL1StillHoldsTip) {
  bring_in(kA(), true, 0);
  ASSERT_EQ(ref_->l1_perm(kA()), tl::Perm::T);
  drive_dn_a(dn_put(kA(), 31));
  step();
  EXPECT_TRUE(violations_contain(rule::kWbSingleOwner)) << violations_report();
}

TEST_F(CacheCheckerTest, WritebackAfterTheLineIsReleasedReportsNoOwnerConflict) {
  bring_in(kA(), true, 0);
  drive_up_c(release(kA(), static_cast<uint8_t>(tl::Prune::TtoN), 7, true));
  step();
  drive_up_d(release_ack(7));
  step();
  const size_t before = violation_count();
  drive_dn_a(dn_put(kA(), 31)); // L1 已经交回，回写是合法的
  step();
  EXPECT_EQ(violation_count(), before)
      << "L1 不再持有 ⟹ 回写不该报任何规则\n" << violations_report();
}

// ---------------- 时序等式 ----------------

TEST_F(CacheCheckerTest, TimeE1IsReportedWhenAHitRetiresLate) {
  bring_in(kA(), false, 0);
  const AccessPlan p = accept(read(kA()), 1);
  ASSERT_EQ(p.level, HitLevel::L1Hit);
  tl::Rsp r;
  r.txn_index = 1;
  r.a_cycle = p.accept_cycle;
  r.d_cycle = p.retire_cycle + 3;
  r.retire_cycle = p.retire_cycle + 3; // 晚了 3 拍
  chk_->on_retire(r);
  EXPECT_TRUE(violations_contain(rule::kTimeE1)) << violations_report();
}

TEST_F(CacheCheckerTest, RetiringExactlyOnTheEquationReportsNothing) {
  bring_in(kA(), false, 0);
  const AccessPlan p = accept(read(kA()), 1);
  tl::Rsp r;
  r.txn_index = 1;
  r.a_cycle = p.accept_cycle;
  r.d_cycle = p.retire_cycle;
  r.retire_cycle = p.retire_cycle;
  chk_->on_retire(r);
  EXPECT_EQ(violation_count(), 0u) << violations_report();
}

TEST_F(CacheCheckerTest, RetiringEarlierThanTheLowerBoundIsReportedEvenUnderBackpressure) {
  // 背压下等式退化成下界，但**更早**永远是违规（DUT 抄了近路，例如跳过一次填充）。
  ref_->set_timing_exact(false);
  bring_in(kA(), false, 0);
  const AccessPlan p = accept(read(kA()), 1);
  ASSERT_FALSE(p.timing_exact);
  tl::Rsp r;
  r.txn_index = 1;
  r.a_cycle = p.accept_cycle;
  r.retire_cycle = p.retire_cycle - 1;
  chk_->on_retire(r);
  EXPECT_TRUE(violations_contain(rule::kTimeE1)) << violations_report();
}

// ---------------- ORD_SAME_ADDR ----------------

TEST_F(CacheCheckerTest, OrdSameAddrIsReportedOnOutOfOrderRetireInOneEpisode) {
  const AccessPlan p0 = accept(read(kA()), 0);
  const AccessPlan p1 = accept(read(kA() + 8), 1);
  ASSERT_EQ(p1.level, HitLevel::L1Merge);
  ASSERT_EQ(p0.mshr_episode, p1.mshr_episode) << "两条该属同一次 MSHR 分配";

  tl::Rsp r1;
  r1.txn_index = 1;
  r1.retire_cycle = p1.retire_cycle;
  chk_->on_retire(r1); // 后面那条先退休
  tl::Rsp r0;
  r0.txn_index = 0;
  r0.retire_cycle = p0.retire_cycle;
  chk_->on_retire(r0);
  EXPECT_TRUE(violations_contain(rule::kOrdSameAddr)) << violations_report();
}

// ---------------- DENIED_NO_ALLOC ----------------

TEST_F(CacheCheckerTest, DeniedNoAllocIsReportedWhenAnInRangeRequestIsDenied) {
  bring_in(kA(), false, 0);
  const AccessPlan p = accept(read(kA()), 1);
  ASSERT_NE(p.level, HitLevel::Denied) << "kA 在 DRAM 区间内";
  tl::Rsp r;
  r.txn_index = 1;
  r.retire_cycle = p.retire_cycle;
  r.denied = true; // 区间内却被拒
  chk_->on_retire(r);
  EXPECT_TRUE(violations_contain(rule::kDeniedNoAlloc)) << violations_report();
}

TEST_F(CacheCheckerTest, DeniedFetchThatEvictsAVictimIsReported) {
  bring_in(kA(), false, 0);
  const uint64_t bad = cfg_.dram_base + cfg_.dram_bytes; // 区间外
  const AccessPlan p = accept(read(bad), 1);
  ASSERT_EQ(p.level, HitLevel::Denied);
  drive_up_a(acquire(cfg_.l1.geom.line_of(bad), p.l1_grow, 9));
  step();
  drive_dn_a(dn_get(cfg_.l1.geom.line_of(bad), 22));
  step();
  drive_dn_d(dn_data(22, /*denied=*/true));
  step();
  // 越界取数不该驱逐任何东西：这里故意为它回写一条 line。
  drive_dn_a(dn_put(kB(), 23));
  step();
  drive_up_d([&] {
    tl::ChanD d = grant(9, 3, tl::Cap::toB, false);
    d.denied = true;
    return d;
  }());
  step();
  EXPECT_TRUE(violations_contain(rule::kDeniedNoAlloc)) << violations_report();
}

// ---------------- L2_LINE_SERIAL ----------------

TEST_F(CacheCheckerTest, L2LineSerialIsReportedOnASecondGrantBeforeGrantAck) {
  // 两条同 line 的 Acquire 同时在途（那本身会报 MSHR_NO_DUP，这里不管它），
  // 然后两条 Grant 都不回 GrantAck —— §9.2 的序列化点被破坏。
  const AccessPlan p = accept(read(kA()), 0);
  drive_up_a(acquire(kA(), p.l1_grow, 0));
  step();
  drive_up_a(acquire(kA(), p.l1_grow, 1));
  step();
  drive_dn_a(dn_get(kA(), 10));
  step();
  drive_dn_d(dn_data(10));
  step();
  drive_up_d(grant(0, 0, tl::Cap::toB, true));
  step();
  drive_up_d(grant(1, 1, tl::Cap::toB, true)); // 第一条的 GrantAck 还没回
  step();
  EXPECT_TRUE(violations_contain(rule::kL2LineSerial)) << violations_report();
}

// ---------------- PLAN_MISMATCH（下游形态）----------------

TEST_F(CacheCheckerTest, DownstreamRequestThatIsNotAWholeLineIsReported) {
  // 义务 4：下游一律整 line。抄上游那条请求的 a_size 是最容易犯的错
  // （slave.cc 的 Probe 犯过一次：b_size 被发成 2）。
  const AccessPlan p = accept(read(kA()), 0);
  drive_up_a(acquire(kA(), p.l1_grow, 0));
  step();
  tl::ChanA g = dn_get(kA(), 10);
  g.size = 3; // 8B 而不是整 line
  g.mask = 0xFF;
  drive_dn_a(g);
  step();
  EXPECT_TRUE(violations_contain(rule::kPlanMismatch)) << violations_report();
}

TEST_F(CacheCheckerTest, QuiescentWithAnOutstandingAcquireIsReported) {
  const AccessPlan p = accept(read(kA()), 0);
  drive_up_a(acquire(kA(), p.l1_grow, 0));
  step();
  chk_->check_quiescent(cycle()); // Grant 还没来就宣布收敛
  EXPECT_TRUE(violations_contain(rule::kMshrNoDup)) << violations_report();
}

TEST_F(CacheCheckerTest, LateUncontendedColdMissIsStillReported) {
  const auto p = bring_in(kA(), false, 0);
  ASSERT_TRUE(p.timing_exact);
  tl::Rsp r;
  r.txn_index = 0;
  r.a_cycle = p.accept_cycle;
  r.retire_cycle = p.retire_cycle + 5;
  chk_->on_retire(r);
  EXPECT_TRUE(violations_contain(rule::kTimeE3)) << violations_report();
}

} // namespace cache
