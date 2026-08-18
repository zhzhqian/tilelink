// TL-C 线级与跨 link 规则的负向自检（CCheckerTest）：monitor 的 B/C/E 新规则
// 与 xbar checker 的 B/C/E 新规则，每条「注入报出」。全绿组（设计文档 §8.2）。
//
// 合法基线（不报的那一半）由 StubCTest.DefaultLegalFlowIsClean 与
// CohCheckerTest 的两条 IsClean 覆盖，此处不再逐条重复。
#include <gtest/gtest.h>

#include "multi_c_tb.h"
#include "rules.h"

namespace tl {
namespace {

uint32_t dn_src(const LinkParams& up, uint32_t link, uint32_t src) {
  return TlXbarChecker::encode(up, link, src);
}

constexpr uint64_t kLine = 0x1000;

}  // namespace

class CCheckerTest : public StubCTb {
 protected:
  // 把一条 Acquire 送抵下游（在 stub slave 的在途表里登记），返回 void。
  void acquire_to_dn(uint32_t link, uint32_t src, uint64_t line) {
    drive_a(link, legal_acquire(line, Grow::NtoB, src));
    run(1);
    drive_a(link, ChanA{}, false);
    run(4);
  }
  // 一条 Probe 送抵上游 link（在 stub master 处被接受）。
  void probe_to_up(uint32_t link, uint32_t up_src, uint64_t line) {
    drive_b(legal_probe(line, Cap::toN, dn_src(up(), link, up_src)));
    run(1);
    drive_b(ChanB{}, false);
    run(4);
  }
};

// ======================= monitor：opcode / param / 保留位 =======================

TEST_F(CCheckerTest, BadBOpcodeIsCaught) {
  build(2);
  ChanB b = legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1));
  b.opcode = static_cast<OpB>(3);  // B 通道无此编码（§9.5 不覆盖）
  drive_b(b);
  run(1);
  drive_b(ChanB{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kBOpcode)) << report();
}

TEST_F(CCheckerTest, BadCOpcodeIsCaught) {
  build(2);
  ChanC c = legal_probeack(kLine, 5, 1);
  c.opcode = static_cast<OpC>(2);
  drive_c(0, c);
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kCOpcode)) << report();
}

TEST_F(CCheckerTest, BParamOutsideCapIsCaught) {
  build(2);
  ChanB b = legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1));
  b.param = 3;
  drive_b(b);
  run(1);
  drive_b(ChanB{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kBParamCap)) << report();
}

TEST_F(CCheckerTest, CParamOutsideShrinkReportIsCaught) {
  build(2);
  ChanC c = legal_probeack(kLine, 5, 1);
  c.param = 6;
  drive_c(0, c);
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kCParamShrinkReport)) << report();
}

TEST_F(CCheckerTest, AParamOutsideGrowIsCaught) {
  build(2);
  ChanA a = legal_acquire(kLine, Grow::NtoB, 1);
  a.param = 3;
  drive_a(0, a);
  run(1);
  drive_a(0, ChanA{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kAParamGrow)) << report();
}

TEST_F(CCheckerTest, DParamCapOnGrantIsCaught) {
  build(2);
  acquire_to_dn(0, 1, kLine);
  ChanD g;
  g.opcode = OpD::Grant;
  g.param  = 3;  // Cap 只有 0..2
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 1;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kDParamCap)) << report();
}

TEST_F(CCheckerTest, AcquireSubLineSizeIsCaught) {
  build(2);
  ChanA a = legal_acquire(kLine, Grow::NtoB, 1);
  a.size = 2;  // D3：C 链路 Acquire 恒整 line（实现边界）
  a.mask = 0xF0;
  drive_a(0, a);
  run(1);
  drive_a(0, ChanA{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kCAcquireMaskFull)) << report();
}

TEST_F(CCheckerTest, CorruptAcquireIsCaught) {
  build(2);
  ChanA a = legal_acquire(kLine, Grow::NtoB, 1);
  a.corrupt = true;
  drive_a(0, a);
  run(1);
  drive_a(0, ChanA{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kACorruptAcquire)) << report();
}

TEST_F(CCheckerTest, CorruptGrantIsCaught) {
  build(2);
  acquire_to_dn(0, 1, kLine);
  ChanD g;
  g.opcode  = OpD::Grant;
  g.size    = 3;
  g.source  = dn_src(up(), 0, 1);
  g.sink    = 1;
  g.corrupt = true;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kDCorruptGrant)) << report();
}

TEST_F(CCheckerTest, ReleaseAckReservedFieldsAreCaught) {
  build(2);
  drive_c(0, legal_release(kLine, /*TtoN=*/1, 5));
  run(1);
  drive_c(0, ChanC{}, false);
  run(4);
  ChanD ra;
  ra.opcode = OpD::ReleaseAck;
  ra.param  = 1;  // Table 43：保留位必须 0
  ra.size   = 3;
  ra.source = dn_src(up(), 0, 5);
  drive_d(ra);
  run(1);
  drive_d(ChanD{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kDReleaseAckReserved)) << report();
}

TEST_F(CCheckerTest, CorruptProbeAckIsCaught) {
  build(2);
  probe_to_up(0, 1, kLine);
  ChanC c = legal_probeack(kLine, 5, 1);
  c.corrupt = true;
  drive_c(0, c);
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kCCorruptNoData)) << report();
}

// ======================= monitor：唯一性与 echo =======================

TEST_F(CCheckerTest, DuplicateProbeSourceAddressIsCaught) {
  build(2);
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(2);
  drive_b(legal_probe(kLine, Cap::toB, dn_src(up(), 0, 1)));  // 同 (src, addr)
  run(1);
  drive_b(ChanB{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kBSourceUnique)) << report();
}

TEST_F(CCheckerTest, DuplicateReleaseSourceIsCaught) {
  build(2);
  drive_c(0, legal_release(kLine, /*TtoN=*/1, 5));
  run(1);
  drive_c(0, legal_release(kLine + 8, 1, 5));  // 同 c_source 未 Ack 又用
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kCSourceUnique)) << report();
}

TEST_F(CCheckerTest, DuplicateGrantSinkIsCaught) {
  build(2);
  acquire_to_dn(0, 1, kLine);
  acquire_to_dn(0, 2, kLine + 8);
  for (uint32_t src : {1u, 2u}) {
    ChanD g;
    g.opcode = OpD::Grant;
    g.size   = 3;
    g.source = dn_src(up(), 0, src);
    g.sink   = 9;  // 两个 Grant 同一个 sink
    drive_d(g);
    run(1);
    drive_d(ChanD{}, false);
    run(4);
  }
  EXPECT_TRUE(mon_dn_has_rule(rule::kDSinkUnique)) << report();
}

TEST_F(CCheckerTest, ProbeAckWithoutProbeIsCaught) {
  build(2);
  drive_c(0, legal_probeack(kLine, 5, 1));
  run(1);
  drive_c(0, ChanC{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kCEchoProbe)) << report();
}

TEST_F(CCheckerTest, GrantAckWithoutGrantIsCaught) {
  build(2);
  ChanE e;
  e.sink = 4;
  drive_e(0, e);
  run(1);
  drive_e(0, ChanE{}, false);
  run(2);
  EXPECT_TRUE(mon_has_rule(0, rule::kEEchoSink)) << report();
}

TEST_F(CCheckerTest, ReleaseAckWithoutReleaseIsCaught) {
  build(2);
  ChanD ra;
  ra.opcode = OpD::ReleaseAck;
  ra.size   = 3;
  ra.source = dn_src(up(), 0, 5);
  drive_d(ra);
  run(1);
  drive_d(ChanD{}, false);
  run(2);
  EXPECT_TRUE(mon_dn_has_rule(rule::kDEchoReleaseAck)) << report();
}

// ======================= monitor：看门狗 =======================

TEST_F(CCheckerTest, ProbeNeverAcceptedIsCaught) {
  WatchdogLimits w;
  w.b_stall_limit = 8;
  build(2, w);
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  set_b_ready_pattern(0, never);
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(16);
  EXPECT_TRUE(mon_has_rule(0, rule::kBStall)) << report();
}

TEST_F(CCheckerTest, ProbeNeverAnsweredIsCaught) {
  WatchdogLimits w;
  w.probeack_limit = 8;
  build(2, w);
  probe_to_up(0, 1, kLine);  // 接受了但永远不回 ProbeAck
  run(16);
  EXPECT_TRUE(mon_has_rule(0, rule::kProbeAckStall)) << report();
}

TEST_F(CCheckerTest, GrantNeverAckedIsCaught) {
  WatchdogLimits w;
  w.grantack_limit = 8;
  build(2, w);
  acquire_to_dn(0, 1, kLine);
  ChanD g;
  g.opcode = OpD::Grant;
  g.size   = 3;
  g.source = dn_src(up(), 0, 1);
  g.sink   = 2;
  drive_d(g);
  run(1);
  drive_d(ChanD{}, false);
  run(16);  // Grant 被接受但 GrantAck 永不到
  EXPECT_TRUE(mon_has_rule(0, rule::kGrantAckStall)) << report();
}

TEST_F(CCheckerTest, ReleaseNeverAckedIsCaught) {
  WatchdogLimits w;
  w.releaseack_limit = 8;
  build(2, w);
  drive_c(0, legal_release(kLine, 1, 5));
  run(1);
  drive_c(0, ChanC{}, false);
  run(16);  // Release 被接受但 ReleaseAck 永不到
  EXPECT_TRUE(mon_has_rule(0, rule::kReleaseAckStall)) << report();
}

// ======================= xbar checker：B/C/E =======================

TEST_F(CCheckerTest, BMisroutedIsCaught) {
  build(2);
  xbar_inj().corrupt_b_route = true;   // 目标是 L1，实际发 L0
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 1, 2)));
  run(1);
  drive_b(ChanB{}, false);
  run(6);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarBRoute)) << report();
}

TEST_F(CCheckerTest, BTamperedPayloadIsCaught) {
  build(2);
  xbar_inj().tamper_b_payload = true;
  probe_to_up(0, 2, kLine);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarBPayload)) << report();
}

TEST_F(CCheckerTest, BDuplicatedIsCaught) {
  build(2);
  xbar_inj().duplicate_b = true;
  probe_to_up(0, 2, kLine);
  run(4);  // 第二份重复 beat 没有对应的下游握手
  EXPECT_TRUE(xbar_has_rule(rule::kXbarBNoInvent)) << report();
}

TEST_F(CCheckerTest, BDroppedIsCaught) {
  WatchdogLimits w;
  w.xbar_b_forward_limit = 8;
  build(2, w);
  xbar_inj().drop_b = true;
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 2)));
  run(1);
  drive_b(ChanB{}, false);
  run(16);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarBNoDrop)) << report();
}

TEST_F(CCheckerTest, CBadSourceMapIsCaught) {
  build(2);
  xbar_inj().bad_c_source_map = true;  // link 位多移一位；须用 link >= 1
  drive_c(1, legal_probeack(kLine, 5, 2));
  run(1);
  drive_c(1, ChanC{}, false);
  run(6);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarCSourceMap)) << report();
}

TEST_F(CCheckerTest, CTamperedPayloadIsCaught) {
  build(2);
  xbar_inj().tamper_c_payload = true;
  drive_c(0, legal_probeack(kLine, 5, 2));
  run(1);
  drive_c(0, ChanC{}, false);
  run(6);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarCPayload)) << report();
}

TEST_F(CCheckerTest, CDuplicatedIsCaught) {
  build(2);
  xbar_inj().duplicate_c = true;
  drive_c(0, legal_probeack(kLine, 5, 2));
  run(1);
  drive_c(0, ChanC{}, false);
  run(8);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarCNoInvent)) << report();
}

TEST_F(CCheckerTest, CDroppedIsCaught) {
  WatchdogLimits w;
  w.xbar_c_forward_limit = 8;
  build(2, w);
  xbar_inj().drop_c = true;
  drive_c(0, legal_probeack(kLine, 5, 2));
  run(1);
  drive_c(0, ChanC{}, false);
  run(16);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarCNoDrop)) << report();
}

TEST_F(CCheckerTest, EDuplicatedIsCaught) {
  build(2);
  xbar_inj().duplicate_e = true;
  ChanE e;
  e.sink = 3;
  drive_e(0, e);
  run(1);
  drive_e(0, ChanE{}, false);
  run(8);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarENoInvent)) << report();
}

TEST_F(CCheckerTest, EDroppedIsCaught) {
  WatchdogLimits w;
  w.xbar_e_forward_limit = 8;
  build(2, w);
  xbar_inj().drop_e = true;
  ChanE e;
  e.sink = 3;
  drive_e(0, e);
  run(1);
  drive_e(0, ChanE{}, false);
  run(16);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarENoDrop)) << report();
}

TEST_F(CCheckerTest, ETamperedSinkIsCaught) {
  build(2);
  xbar_inj().tamper_e_sink = true;
  ChanE e;
  e.sink = 3;
  drive_e(0, e);
  run(1);
  drive_e(0, ChanE{}, false);
  run(8);
  EXPECT_TRUE(xbar_has_rule(rule::kXbarEPassthrough)) << report();
}

}  // namespace tl
