// TlCohChecker 单元（CohCheckerTest）：每条权限规则的「合法不报 + 注入报出」。
// 全绿组——StubCTb 脚本化构造全部激励，不依赖 DUT（设计文档 §8.2）。
#include <gtest/gtest.h>

#include "multi_c_tb.h"
#include "rules.h"

namespace tl {
namespace {

uint32_t dn_src(const LinkParams& up, uint32_t link, uint32_t src) {
  return TlXbarChecker::encode(up, link, src);
}

constexpr uint64_t kLine  = 0x1000;
constexpr uint64_t kLine2 = 0x1040;

}  // namespace

// 套件名载体 + 两条事务流助手（fixture 成员是 protected，助手必须是成员）。
class CohCheckerTest : public StubCTb {
 protected:
  // Acquire -> Grant{,Data} -> GrantAck 全流程，结束后权限落定。
  void grant_flow(uint32_t link, uint32_t src, uint64_t line, Grow grow,
                  Cap cap, uint32_t sink, bool with_data = false,
                  uint64_t data = 0) {
    ChanA a = legal_acquire(line, grow, src);
    drive_a(link, a);
    run(1);
    drive_a(link, ChanA{}, false);
    run(4);

    ChanD g;
    g.opcode = with_data ? OpD::GrantData : OpD::Grant;
    g.param  = static_cast<uint8_t>(cap);
    g.size   = 3;
    g.source = dn_src(up(), link, src);
    g.sink   = sink;
    g.data   = data;
    drive_d(g);
    run(1);
    drive_d(ChanD{}, false);
    run(4);

    ChanE e;
    e.sink = sink;
    drive_e(link, e);
    run(1);
    drive_e(link, ChanE{}, false);
    run(4);
  }

  // Probe -> ProbeAck 全流程。
  void probe_flow(uint32_t link, uint32_t up_src, uint64_t line, Cap cap,
                  uint8_t shrink, bool with_data = false, uint64_t data = 0) {
    drive_b(legal_probe(line, cap, dn_src(up(), link, up_src)));
    run(1);
    drive_b(ChanB{}, false);
    run(4);

    ChanC pa = legal_probeack(line, shrink, up_src);
    if (with_data) {
      pa.opcode = OpC::ProbeAckData;
      pa.data   = data;
    }
    drive_c(link, pa);
    run(1);
    drive_c(link, ChanC{}, false);
    run(4);
  }
};

// ---- 基线：合法序列不报 ----

TEST_F(CohCheckerTest, LegalUpgradePathIsClean) {
  build(2);
  expect_violations_ = false;
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoB, Cap::toB, /*sink=*/1, true, 0xABCD);
  grant_flow(0, 2, kLine, Grow::BtoT, Cap::toT, /*sink=*/2);
  SUCCEED() << report();
}

TEST_F(CohCheckerTest, LegalProbeShrinkIsClean) {
  build(2);
  expect_violations_ = false;
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoT, Cap::toT, 1, true, 0xABCD);
  probe_flow(0, 1, kLine, Cap::toB, /*TtoB=*/0);
  SUCCEED() << report();
}

// ---- COH_GROW_LEGAL ----

TEST_F(CohCheckerTest, GrowDowngradeFromNoneIsCaught) {
  build(2);
  drive_a(0, legal_acquire(kLine, Grow::BtoT, 1));  // 当前 N，BtoT 非法
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohGrowLegal)) << report();
}

TEST_F(CohCheckerTest, GrowRepeatWhileBranchIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoB, Cap::toB, 1, true, 0xABCD);
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 2));  // 已持 B，NtoB 非法
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohGrowLegal)) << report();
}

// ---- COH_ACQ_SERIAL ----

TEST_F(CohCheckerTest, SecondAcquireBeforeGrantIsCaught) {
  build(2);
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 1));
  run(1);
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 2));  // 第一个还没收 Grant
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohAcqSerial)) << report();
}

TEST_F(CohCheckerTest, AcquireWhileGrantUnackedIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  // 流程停在 GrantAck 之前：Grant 已收、未回。
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 1));
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  ChanD g;
  g.opcode = OpD::Grant;
  g.param  = static_cast<uint8_t>(Cap::toB);
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 7;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(4);
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 2));  // Grant 未 Ack
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohAcqSerial)) << report();
}

// ---- COH_RELEASE_BLOCK ----

TEST_F(CohCheckerTest, AcquireWhileReleaseOutstandingIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoT, Cap::toT, 1, true, 0xABCD);
  drive_c(0, legal_release(kLine, /*TtoN=*/1, 5));
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  drive_a(0, legal_acquire(kLine, Grow::NtoT, 3));  // Release 未 Ack
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohReleaseBlock)) << report();
}

TEST_F(CohCheckerTest, ProbeAckWhileReleaseOutstandingIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoT, Cap::toT, 1, true, 0xABCD);
  drive_c(0, legal_release(kLine, /*TtoN=*/1, 5));
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  // Release 在途期间收到 Probe：必须推迟到 ReleaseAck 后（§9.2 Figure 30）。
  // 这里立刻回 ProbeAck 是违规的。NtoN（权限已随 Release 落到 N）。
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(4);
  drive_c(0, legal_probeack(kLine, /*NtoN=*/5, 1));
  run(1);
  drive_c(0, ChanC{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohReleaseBlock)) << report();
}

// ---- COH_PERM_LEGAL ----

TEST_F(CohCheckerTest, ProbeAckWrongFromIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoB, Cap::toB, 1, true, 0xABCD);
  // 持 B，被探 toB，却回 TtoN（from=T 与参考表的 B 不符）。
  probe_flow(0, 1, kLine, Cap::toB, /*TtoN=*/1);
  EXPECT_TRUE(coh_has_rule(rule::kCohPermLegal)) << report();
}

TEST_F(CohCheckerTest, ProbeAckExceedsCapIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoT, Cap::toT, 1, true, 0xABCD);
  // 持 T，被探 toB，却回 TtoT（to=T 超过 cap=B）。
  probe_flow(0, 1, kLine, Cap::toB, /*TtoT=*/3);
  EXPECT_TRUE(coh_has_rule(rule::kCohPermLegal)) << report();
}

// ---- COH_DIRTY_DATA ----

TEST_F(CohCheckerTest, ProbeAckDataFromNonTipIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoB, Cap::toB, 1, true, 0xABCD);
  // 持 B（不可能有脏数据）却回 ProbeAckData。
  probe_flow(0, 1, kLine, Cap::toN, /*BtoN=*/2, /*with_data=*/true, 0x1234);
  EXPECT_TRUE(coh_has_rule(rule::kCohDirtyData)) << report();
}

TEST_F(CohCheckerTest, ReleaseDataFromNonTipIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoB, Cap::toB, 1, true, 0xABCD);
  ChanC r = legal_release(kLine, /*BtoN=*/2, 5);
  r.opcode = OpC::ReleaseData;
  r.data   = 0x1234;
  drive_c(0, r);
  run(1);
  drive_c(0, ChanC{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohDirtyData)) << report();
}

// ---- COH_GRANT_MATCH ----

TEST_F(CohCheckerTest, GrantDataForAcquirePermIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  ChanA a = legal_acquire(kLine, Grow::NtoT, 1);
  a.opcode = OpA::AcquirePerm;
  drive_a(0, a);
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  ChanD g;  // AcquirePerm 恒配 Grant，GrantData 违规
  g.opcode = OpD::GrantData;
  g.param  = static_cast<uint8_t>(Cap::toT);
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 3;
  g.data   = 0xABCD;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohGrantMatch)) << report();
}

TEST_F(CohCheckerTest, GrantWithoutAcquireIsCaught) {
  build(2);
  ChanD g;
  g.opcode = OpD::Grant;
  g.param  = static_cast<uint8_t>(Cap::toB);
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 3;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohGrantMatch)) << report();
}

// ---- INV-P1 / P2 ----

TEST_F(CohCheckerTest, SecondTipGrantIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoT, Cap::toT, 1, true, 0xABCD);
  // manager 没探 L0 就直接把 T 授给 L1 —— directory 错的可观测后果。
  grant_flow(1, 1, kLine, Grow::NtoT, Cap::toT, 2, true, 0xABCD);
  EXPECT_TRUE(coh_has_rule(rule::kCohWriteUnique)) << report();
}

TEST_F(CohCheckerTest, TipGrantWhileBranchHeldIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  grant_flow(1, 1, kLine, Grow::NtoB, Cap::toB, 1, true, 0xABCD);
  grant_flow(0, 1, kLine, Grow::NtoT, Cap::toT, 2, true, 0xABCD);
  EXPECT_TRUE(coh_has_rule(rule::kCohRwExcl)) << report();
}

// ---- COH_GRANT_FRESH ----

TEST_F(CohCheckerTest, StaleGrantDataIsCaught) {
  build(2);
  poke_line(kLine, 0xAAAA);
  grant_flow(0, 1, kLine, Grow::NtoB, Cap::toB, 1, /*with_data=*/true,
             /*stale=*/0xBBBB);
  EXPECT_TRUE(coh_has_rule(rule::kCohGrantFresh)) << report();
}

// ---- COH_PROBE_SERIAL（manager 侧，下游观测）----

TEST_F(CohCheckerTest, ProbeWhileGrantUnackedIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  // Grant 已到 L0 但 GrantAck 未发（停在 Ack 前）。
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 1));
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  ChanD g;
  g.opcode = OpD::Grant;
  g.param  = static_cast<uint8_t>(Cap::toB);
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 7;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(4);
  // manager 在 GrantAck 未收时对同 line 发 Probe —— §9.2 Probe 条违规。
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohProbeSerial)) << report();
}

TEST_F(CohCheckerTest, SecondProbeBeforeAckIsCaught) {
  build(2);
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(2);
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));  // ack 未回又探
  run(1);
  drive_b(ChanB{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohProbeSerial)) << report();
}

TEST_F(CohCheckerTest, GrantWhileProbePendingIsCaught) {
  build(2);
  poke_line(kLine, 0xABCD);
  drive_a(0, legal_acquire(kLine, Grow::NtoB, 1));
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);
  // 先发 Probe（未收 ack），紧接着发 Grant —— §9.2 Grant 条违规。
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(2);
  ChanD g;
  g.opcode = OpD::GrantData;
  g.param  = static_cast<uint8_t>(Cap::toB);
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 7;
  g.data   = 0xABCD;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(4);
  EXPECT_TRUE(coh_has_rule(rule::kCohProbeSerial)) << report();
}

}  // namespace tl
