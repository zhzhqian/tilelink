// TL-C 功能用例（设计文档 §8.2 红组，COpsTest）：12 条新消息的合法往返、
// echo 字段、§9.4 隐式 cap 的 Get/Put/Atomic-under-C。依赖 C DUT（master 权限表
// + xbar B/C/E + manager directory），填完前应全红。
//
// tb 侧钉死的事务契约（spec §7.5 的推论）：
//   * pushed AcquireBlock/AcquirePerm → done() 恰好一项，来自 Grant{,Data}：
//     opcode == GrantData（AcquireBlock）/ Grant（AcquirePerm），denied 透传，
//     data 为 GrantData 的整 line。
//   * pushed Get/Put/Atomic/Hint 一律原样上线 A 通道（§9.4：manager 先 Probe
//     回收权限再服务），done() 项来自 AccessAck{,Data}，同既有 UL/UH 语义。
//     scoreboard 的 apply 点仍是下游 A 握手——manager 必须先收齐 ProbeAckData
//     才能服务，故 apply 时刻参考内存必然已折算到最新。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class COpsTest : public MultiCTb {
 protected:
  using Perm = TlCohChecker::Perm;

  static constexpr uint64_t kLine  = 0x1000;
  static constexpr uint64_t kLine2 = 0x1040;
  static constexpr uint64_t kLine3 = 0x1080;

  static Txn mk_acquire_block(uint64_t line, Grow g) {
    Txn t;
    t.opcode  = OpA::AcquireBlock;
    t.param   = static_cast<uint8_t>(g);
    t.address = line;
    t.size    = 3;  // line == w == 8B（D3）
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
  static Txn mk_put_full(uint64_t addr, uint64_t data) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = addr;
    t.size    = 3;
    t.data    = data;
    return t;
  }
  static Txn mk_atomic_add(uint64_t addr, uint64_t operand) {
    Txn t;
    t.opcode  = OpA::ArithmeticData;
    t.param   = static_cast<uint8_t>(AriOp::ADD);
    t.address = addr;
    t.size    = 3;
    t.data    = operand;
    return t;
  }
  static Txn mk_intent(uint64_t addr) {
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
    t.address = addr;
    t.size    = 3;
    return t;
  }

  Perm perm(uint32_t m, uint64_t line) const { return coh_->perm_of(m, line); }
};

// ---- Acquire / Grant 往返 ----

TEST_F(COpsTest, AcquireBlockNtoTReturnsGrantDataWithFreshLine) {
  build();
  poke_line(kLine, 0xDEADBEEF);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 1u);
  EXPECT_EQ(d[0].opcode, OpD::GrantData);
  EXPECT_FALSE(d[0].denied);
  EXPECT_EQ(d[0].data, 0xDEADBEEFull);
  EXPECT_EQ(perm(0, kLine), Perm::T);
}

TEST_F(COpsTest, AcquireBlockNtoBReturnsGrantData) {
  build();
  poke_line(kLine, 0x1234);
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(200));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 1u);
  EXPECT_EQ(d[0].opcode, OpD::GrantData);
  EXPECT_FALSE(d[0].denied);
  EXPECT_EQ(d[0].data, 0x1234ull);
  EXPECT_EQ(perm(0, kLine), Perm::B);
}

TEST_F(COpsTest, AcquirePermNtoTGetsGrantNotGrantData) {
  build();
  push(0, mk_acquire_perm(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 1u);
  // Table 15 + §9.3.7：AcquirePerm 的响应恒为 Grant（无数据）。
  EXPECT_EQ(d[0].opcode, OpD::Grant);
  EXPECT_FALSE(d[0].denied);
  EXPECT_EQ(perm(0, kLine), Perm::T);
}

TEST_F(COpsTest, AcquirePermBtoTUpgradeGetsGrant) {
  build();
  poke_line(kLine, 0x77);
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  ASSERT_TRUE(run_until_idle(200));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 2u);
  EXPECT_EQ(d[0].opcode, OpD::GrantData);
  EXPECT_EQ(d[1].opcode, OpD::Grant);
  EXPECT_FALSE(d[1].denied);
  EXPECT_EQ(perm(0, kLine), Perm::T);
}

TEST_F(COpsTest, GrantEchoesSizeAndCarriesSink) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 1u);
  EXPECT_EQ(d[0].size, 3u);  // d_size echo a_size（Table 38/39）
  // d_sink 分配唯一性与 e_sink 回声由 monitor 的 D_SINK_UNIQUE / E_ECHO_SINK
  // 线上检查，TearDown 断言全链路无违规即覆盖。
}

// ---- 容量驱逐：自愿 Release / ReleaseAck 往返 ----

TEST_F(COpsTest, CapacityEvictionIssuesVoluntaryRelease) {
  MultiCTbConfig cfg;
  cfg.cap_lines = 1;  // 第二条 Acquire 必然驱逐第一条
  build(cfg);
  poke_line(kLine, 0x11);
  poke_line(kLine2, 0x22);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 2u);  // 驱逐的 Release 不产生 done() 项
  EXPECT_EQ(d[1].opcode, OpD::GrantData);
  EXPECT_EQ(d[1].data, 0x22ull);
  // 驱逐后 line1 权限必须已释放（Release 握手落权限），line2 持 T。
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(0, kLine2), Perm::T);
}

// ---- Probe 触发的权限迁移（含数据往返）----

TEST_F(COpsTest, PeerAcquireBlockProbesTHolderToB) {
  build();
  poke_line(kLine, 0xABCD);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_EQ(d1[0].opcode, OpD::GrantData);
  EXPECT_FALSE(d1[0].denied);
  // §5.2：manager 必须先探 m0 到 B 再 Grant；GrantData 携带折算后的最新值。
  EXPECT_EQ(d1[0].data, 0xABCDull);
  EXPECT_EQ(perm(0, kLine), Perm::B);
  EXPECT_EQ(perm(1, kLine), Perm::B);
}

TEST_F(COpsTest, PeerAcquirePermNtoTProbesHolderToN) {
  build();
  poke_line(kLine, 0x5555);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_perm(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_EQ(d1[0].opcode, OpD::Grant);
  EXPECT_FALSE(d1[0].denied);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::T);
}

// ---- §9.4 隐式 cap：C 链路上的 UL/UH 消息 ----

TEST_F(COpsTest, GetUnderCProbesTHolderAndSeesFreshData) {
  build();
  poke_line(kLine, 0xF00D);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_EQ(d1[0].opcode, OpD::AccessAckData);
  EXPECT_FALSE(d1[0].denied);
  // §2.3：Get 前 manager 把脏持有者 Probe 到 B；请求方隐式 cap 到 None。
  EXPECT_EQ(d1[0].data, 0xF00Dull);
  EXPECT_EQ(perm(0, kLine), Perm::B);
  EXPECT_EQ(perm(1, kLine), Perm::N);
}

TEST_F(COpsTest, PutUnderCProbesHolderToN) {
  build();
  poke_line(kLine, 0x1111);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_put_full(kLine, 0x2222));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_EQ(d1[0].opcode, OpD::AccessAck);
  EXPECT_FALSE(d1[0].denied);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  // 写完第三方可读回（scoreboard 也会按字节核对）。
  push(1, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(masters_[1]->done().size(), 2u);
  EXPECT_EQ(masters_[1]->done()[1].data, 0x2222ull);
}

TEST_F(COpsTest, PutUnderCFromHolderItselfCapsRequestor) {
  build();
  poke_line(kLine, 0xAAAA);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  // 持有者自己发线上 Put：§9.4 的隐式 cap 同样作用于请求方——manager 必须先
  // 把它 Probe 到 N 再服务（AccessAck 没有 cap 字段可告知）。
  push(0, mk_put_full(kLine, 0xBBBB));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d0 = masters_[0]->done();
  ASSERT_EQ(d0.size(), 2u);
  EXPECT_EQ(d0[1].opcode, OpD::AccessAck);
  EXPECT_FALSE(d0[1].denied);
  EXPECT_EQ(perm(0, kLine), Perm::N);
}

TEST_F(COpsTest, AtomicUnderCSeesFreshestValue) {
  build();
  poke_line(kLine, 100);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_atomic_add(kLine, 23));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  // §8.2.1：atomic 响应携带旧值；旧值必须是折算后的最新值（持有者已被 Probe 到 N）。
  EXPECT_EQ(d1[0].data, 100ull);
  EXPECT_FALSE(d1[0].denied);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  push(1, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(masters_[1]->done().size(), 2u);
  EXPECT_EQ(masters_[1]->done()[1].data, 123ull);
}

TEST_F(COpsTest, HintUnderCCompletesWithoutData) {
  build();
  poke_line(kLine, 0x42);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_intent(kLine));
  ASSERT_TRUE(run_until_idle(400));

  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_EQ(d1[0].opcode, OpD::HintAck);
  EXPECT_FALSE(d1[0].denied);
  // Hint 不改内存、不带权限 cap 义务（§8）；m0 的 T 不受影响。
  EXPECT_EQ(perm(0, kLine), Perm::T);
}

// ---- 多消息复合流 ----

TEST_F(COpsTest, FullMessageTourSingleLine) {
  // 一条 line 上依次走完：AcquireBlock(NtoB) → AcquirePerm(BtoT) →
  // 对端 AcquireBlock(NtoT)（触发 Probe 到 N）→ 对端线上 Get → 本端重新
  // AcquireBlock(NtoT)。覆盖 Acquire{Block,Perm}/Probe/Grant{,Data}/GrantAck/
  // ProbeAck 全族在同一 line 上的交替。
  build();
  poke_line(kLine, 0xC0DE);
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(perm(0, kLine), Perm::T);

  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::T);

  push(0, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(1, kLine), Perm::B);

  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::N);

  const auto& d0 = masters_[0]->done();
  ASSERT_EQ(d0.size(), 4u);
  EXPECT_EQ(d0[3].opcode, OpD::GrantData);
  EXPECT_EQ(d0[3].data, 0xC0DEull);
}
