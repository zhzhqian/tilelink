// TL-C Probe 流用例（设计文档 §8.2 红组，CProbeTest）：Probe 与在途 Acquire 的
// 交错（Figure 29 族）、Probe 序列化、Probe 后数据可见性。依赖 C DUT，填完前
// 应全红。
//
// 注意：真 stack 上 master 的本地写不可见（所有 pushed Get/Put 都上线，缓存副本
// 恒为干净），ProbeAckData 的**脏 payload 内容**核对在 stub 域（CohCheckerTest）。
// 这里钉的是协议序列化与权限/数据链的端到端后果。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class CProbeTest : public MultiCTb {
 protected:
  using Perm = TlCohChecker::Perm;

  static constexpr uint64_t kLine = 0x1000;

  static Txn mk_acquire_block(uint64_t line, Grow g) {
    Txn t;
    t.opcode  = OpA::AcquireBlock;
    t.param   = static_cast<uint8_t>(g);
    t.address = line;
    t.size    = 3;
    return t;
  }
  static Txn mk_acquire_perm(uint64_t line, Grow g) {
    Txn t;
    t.opcode  = OpA::AcquirePerm;
    t.param   = static_cast<uint8_t>(g);
    t.address = line;
    t.size    = 3;
    return t;
  }
  static Txn mk_get(uint64_t addr) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = addr;
    t.size    = 3;
    return t;
  }

  Perm perm(uint32_t m, uint64_t line) const { return coh_->perm_of(m, line); }
};

// m0 的升级 Acquire 与 m1 的冲突 Acquire 同拍竞争：manager 序列化后总有一方
// 先走。若 m0 的 Acquire 在途期间被 Probe（Figure 29 的情形），master 有
// pending Grant 仍必须应答 Probe（§9.2 Figure 29 step 3）。最终恰好一个 T。
TEST_F(CProbeTest, ProbeInterleavedWithInFlightAcquire) {
  build();
  poke_line(kLine, 0x77);
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(200));
  // 同一拍推入两条冲突 Acquire：xbar 按 link 序串行，manager 逐个序列化。
  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(600));

  ASSERT_EQ(masters_[0]->done().size(), 2u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  // 恰好一个 T（INV-P1 的端到端具象化）；谁是 T 取决于 manager 的序列化顺序，
  // 两种结局都合法，不断言具体归属。
  const bool m0_t = perm(0, kLine) == Perm::T;
  const bool m1_t = perm(1, kLine) == Perm::T;
  EXPECT_TRUE(m0_t != m1_t);
}

// ProbeAckData 回写后，第三方随后读到的必须是持有者副本的值。真 stack 上副本
// 恒干净（值 == 内存），但 Probe→回写→Grant 的次序链路与脏情形完全相同——
// manager 若跳过 Probe 直接用 backing memory 应答，在持有者优先写的场景会
// 返回过期值（该场景的内容核对在 stub 域）。
TEST_F(CProbeTest, ThirdPartyReadsHolderCopyAfterProbe) {
  build();
  poke_line(kLine, 0xBEEF);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(400));

  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].data, 0xBEEFull);
  EXPECT_EQ(perm(0, kLine), Perm::B);
}

// §9.2：Probe 未收齐 ProbeAck 不得发 Grant；Grant 未收 GrantAck 不得再 Probe。
// N=3 双 sharer 逐一被探：manager 对 m1/m2 的 Probe 也必须串行收齐。
TEST_F(CProbeTest, GrantWaitsForAllProbeAcks) {
  MultiCTbConfig cfg;
  cfg.n_masters = 3;
  build(cfg);
  poke_line(kLine, 0x66);
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(600));
  ASSERT_EQ(perm(0, kLine), Perm::B);
  ASSERT_EQ(perm(1, kLine), Perm::B);

  push(2, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(600));
  EXPECT_EQ(perm(2, kLine), Perm::T);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::N);
  ASSERT_EQ(masters_[2]->done().size(), 1u);
  EXPECT_EQ(masters_[2]->done()[0].data, 0x66ull);
}

// Probe 只发给持有者：无权限的 master 不应收到 Probe。线上不可直接断言「没
// 收到」，但 COH_PROBE_SERIAL / B_SOURCE_UNIQUE 等规则静默 + 权限终态共同
// 钉死这一点（多探到无权限者会立即触发 COH_PERM_LEGAL）。
TEST_F(CProbeTest, ProbeOnlyReachesHolders) {
  MultiCTbConfig cfg;
  cfg.n_masters = 3;
  build(cfg);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::T);
  EXPECT_EQ(perm(2, kLine), Perm::N);  // 全程未被卷入
  ASSERT_EQ(masters_[2]->done().size(), 0u);
}

// 被探到 B 之后数据仍可读：m0 走线上 Get（§9.4 把自己 cap 到 N），读到的
// 仍是该 line 的最新值。
TEST_F(CProbeTest, ProbedToBLineStillReadableViaWireGet) {
  build();
  poke_line(kLine, 0x123456);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoB));  // m0: T -> B
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(perm(0, kLine), Perm::B);

  push(0, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));
  const auto& d0 = masters_[0]->done();
  ASSERT_EQ(d0.size(), 2u);
  EXPECT_EQ(d0[1].opcode, OpD::AccessAckData);
  EXPECT_EQ(d0[1].data, 0x123456ull);
}

// ProbePerm 路径：AcquirePerm 不需要数据，manager 可以用 ProbePerm 回收权限
// （用 ProbeBlock 也合规——不断言 opcode，只断言权限迁移与完成）。
TEST_F(CProbeTest, AcquirePermForcesProbeOnTHolder) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_perm(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::T);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].opcode, OpD::Grant);
}

// 连续两轮换手：每一轮 manager 都得等上一轮的 GrantAck 才能发新的 Probe
// （§9.2 序列化点）。第二轮若 manager 抢跑，COH_PROBE_SERIAL 会报。
TEST_F(CProbeTest, BackToBackOwnershipTransferRespectsGrantAckSerialization) {
  build();
  poke_line(kLine, 0xA5);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::N);
  // 数据链全程不断。
  const auto& d0 = masters_[0]->done();
  ASSERT_EQ(d0.size(), 2u);
  EXPECT_EQ(d0[1].data, 0xA5ull);
}

// Probe 期间第三方线上 Get 同 line：manager 序列化三方的合法交错之一落地，
// 数据必须是最新值。
TEST_F(CProbeTest, WireGetRacingPeerAcquireSeesFreshData) {
  build();
  poke_line(kLine, 0x777);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  // 同一 master 的 A FIFO：先 Acquire(NtoB) 后 Get。Get 上线时 m0 已被探到 B、
  // m1 持 B；§9.4 下 manager 服务 Get 前还要把 m1 自己 cap 到 N。
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  push(1, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(600));
  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 2u);
  EXPECT_EQ(d1[0].opcode, OpD::GrantData);
  EXPECT_EQ(d1[1].opcode, OpD::AccessAckData);
  EXPECT_EQ(d1[1].data, 0x777ull);
}
