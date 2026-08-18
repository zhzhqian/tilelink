// TL-C 背压用例（设计文档 §8.2 红组，CBackpressureTest）：B/C/E 三通道的
// 「被拒 → 重新 present」路径。载体是 RealXbarStubCTb（stub master + 真 xbar +
// stub manager）——真 stack 的 ready 由 DUT 内部缓冲决定，只有 stub 能按
// ReadyPattern 精确制造「第一拍就被拒」（EveryK offset=1，见 ready_pattern.h
// 头注）。依赖 xbar C 扩展 DUT，填完前应全红。
//
// 每个用例都先把对端义务做全（Probe 先到位再回 ProbeAck、Grant 先到位再回
// GrantAck），使 monitor 的 echo 规则静默——失败必须指向 xbar 的转发/重
// present，而不是激励本身非法。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class CBackpressureTest : public RealXbarStubCTb {
 protected:
  static constexpr uint64_t kLine  = 0x1000;
  static constexpr uint64_t kLine2 = 0x1040;

  uint32_t dn_src(uint32_t link, uint32_t src) const {
    return TlXbarChecker::encode(up_, link, src);
  }

  static ReadyPattern every_k(uint32_t k, uint32_t offset) {
    ReadyPattern p;
    p.kind   = ReadyPattern::EveryK;
    p.k      = k;
    p.offset = offset;
    return p;
  }
  static ReadyPattern never() {
    ReadyPattern p;
    p.kind = ReadyPattern::Never;
    return p;
  }
  static ReadyPattern always() { return ReadyPattern{}; }

  // RealXbarStubCTb 没有 legal_release（它的战场不需要）；本地补一个，
  // 「先建合法再覆写」的约定同 stub fixture。
  ChanC legal_release(uint64_t line, uint8_t shrink, uint32_t src) const {
    ChanC s;
    s.opcode  = OpC::Release;
    s.param   = shrink;
    s.address = line;
    s.size    = up_.max_size();
    s.source  = src;
    return s;
  }

  // 下游驱动一条 Probe 并等它落到指定上游 link（前提：xbar B 转发已实现）。
  void deliver_probe(uint32_t link, uint64_t line, Cap cap, uint32_t up_src) {
    drive_b(legal_probe(line, cap, dn_src(link, up_src)));
    run(1);
    drive_b(ChanB{}, false);
    run(6);
  }
};

// B：上游 master 拒收（EveryK offset=1 第一拍必拒），xbar 必须重 present。
TEST_F(CBackpressureTest, BBeatRejectedThenRePresented) {
  build(2);
  set_b_ready_pattern(0, every_k(3, 1));
  drive_b(legal_probe(kLine, Cap::toN, dn_src(0, 5)));
  run(1);
  drive_b(ChanB{}, false);
  run(10);

  ASSERT_EQ(m_[0]->captured_b().size(), 1u);
  // xbar 还原上游本地 source（§4.1：反映射）。
  EXPECT_EQ(m_[0]->captured_b()[0].source, 5u);
  EXPECT_EQ(m_[0]->captured_b()[0].address, kLine);
}

// C：下游 manager 拒收，xbar 必须重 present。先送一条 Probe 让 ProbeAck 的
// echo 有合法出处。
TEST_F(CBackpressureTest, CBeatRejectedThenRePresented) {
  build(2);
  deliver_probe(0, kLine, Cap::toN, 5);
  ASSERT_EQ(m_[0]->captured_b().size(), 1u);

  set_c_ready_pattern(every_k(3, 1));
  drive_c(0, legal_probeack(kLine, static_cast<uint8_t>(Prune::BtoN), 5));
  run(1);
  drive_c(0, ChanC{}, false);
  run(10);

  ASSERT_EQ(s_->accepted_c().size(), 1u);
  // 下游 c_source 必须是重映射值（(link << up.o) | src，§4.1/§4.2）。
  EXPECT_EQ(s_->accepted_c()[0].source, dn_src(0, 5));
}

// E：下游拒收 GrantAck，xbar 必须重 present。Grant 由 stub manager 手动驱动。
TEST_F(CBackpressureTest, EBeatRejectedThenRePresented) {
  build(2);
  drive_a(0, legal_acquire(kLine, Grow::NtoT, 3));
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);

  ChanD g;
  g.opcode = OpD::Grant;
  g.param  = static_cast<uint8_t>(Cap::toT);
  g.size   = 3;
  g.source = dn_src(0, 3);
  g.sink   = 7;
  s_->drive_d(g, true);
  run(1);
  s_->drive_d(ChanD{}, false);
  run(4);

  set_e_ready_pattern(every_k(3, 1));
  drive_e(0, legal_grantack(7));
  run(1);
  drive_e(0, ChanE{}, false);
  run(10);

  ASSERT_EQ(s_->accepted_e().size(), 1u);
  EXPECT_EQ(s_->accepted_e()[0].sink, 7u);  // E 透传，不重映射（Table 40）
}

// manager 侧 C 背压下 ProbeAck 与自愿 Release 混合：两条都要按序落地。
TEST_F(CBackpressureTest, CMixedProbeAckAndReleaseUnderBackpressure) {
  build(2);
  deliver_probe(1, kLine2, Cap::toN, 4);
  ASSERT_EQ(m_[1]->captured_b().size(), 1u);

  set_c_ready_pattern(every_k(2, 1));
  drive_c(1, legal_probeack(kLine2, static_cast<uint8_t>(Prune::BtoN), 4));
  run(1);
  drive_c(1, ChanC{}, false);
  run(4);
  drive_c(1, legal_release(kLine, static_cast<uint8_t>(Prune::TtoN), 9));
  run(1);
  drive_c(1, ChanC{}, false);
  run(10);

  ASSERT_EQ(s_->accepted_c().size(), 2u);
  EXPECT_EQ(s_->accepted_c()[0].opcode, OpC::ProbeAck);
  EXPECT_EQ(s_->accepted_c()[0].source, dn_src(1, 4));
  EXPECT_EQ(s_->accepted_c()[1].opcode, OpC::Release);
  EXPECT_EQ(s_->accepted_c()[1].source, dn_src(1, 9));
}

// B 单播路由：两条 Probe 去不同 link，各自的上游背压互不拖累。
TEST_F(CBackpressureTest, BUnicastToTwoLinksUnderIndependentBackpressure) {
  build(2);
  set_b_ready_pattern(0, every_k(3, 1));
  set_b_ready_pattern(1, every_k(5, 1));
  drive_b(legal_probe(kLine, Cap::toN, dn_src(0, 5)));
  run(1);
  drive_b(ChanB{}, false);
  run(3);
  drive_b(legal_probe(kLine2, Cap::toB, dn_src(1, 6)));
  run(1);
  drive_b(ChanB{}, false);
  run(14);

  ASSERT_EQ(m_[0]->captured_b().size(), 1u);
  ASSERT_EQ(m_[1]->captured_b().size(), 1u);
  EXPECT_EQ(m_[0]->captured_b()[0].source, 5u);
  EXPECT_EQ(m_[0]->captured_b()[0].address, kLine);
  EXPECT_EQ(m_[1]->captured_b()[0].source, 6u);
  EXPECT_EQ(m_[1]->captured_b()[0].address, kLine2);
}

// E 通道积压不得阻塞 B 通道（通道间独立；§5 的前进性要求逐通道成立）。
TEST_F(CBackpressureTest, EBacklogDoesNotBlockB) {
  build(2);
  drive_a(0, legal_acquire(kLine, Grow::NtoT, 3));
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);

  ChanD g;
  g.opcode = OpD::Grant;
  g.param  = static_cast<uint8_t>(Cap::toT);
  g.size   = 3;
  g.source = dn_src(0, 3);
  g.sink   = 7;
  s_->drive_d(g, true);
  run(1);
  s_->drive_d(ChanD{}, false);
  run(4);

  // E 恒拒：GrantAck 积压在 xbar。
  set_e_ready_pattern(never());
  drive_e(0, legal_grantack(7));
  run(1);
  drive_e(0, ChanE{}, false);
  run(3);

  // E 积压期间 B 必须照常送达 link1。
  drive_b(legal_probe(kLine2, Cap::toB, dn_src(1, 8)));
  run(1);
  drive_b(ChanB{}, false);
  run(6);
  EXPECT_EQ(m_[1]->captured_b().size(), 1u);

  // 放行 E，积压的 GrantAck 落地，TearDown 前不留 dangling。
  set_e_ready_pattern(always());
  run(6);
  ASSERT_EQ(s_->accepted_e().size(), 1u);
  EXPECT_EQ(s_->accepted_e()[0].sink, 7u);
}
