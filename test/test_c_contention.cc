// TL-C 竞争用例（设计文档 §8.2 红组，CContentionTest）：多 master 同 line 的
// 并发 Acquire / 线上 Get/Put 竞争。N=2 与 N=3 都覆盖。依赖 C DUT，填完前应
// 全红。
//
// 竞争的终态大多有多种合法结局（manager 序列化顺序自由选择），断言一律写成
// 「合法结局集合」——恰一个 T、数据 ∈ 写入集合、checker 全程静默。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class CContentionTest : public MultiCTb {
 protected:
  using Perm = TlCohChecker::Perm;

  static constexpr uint64_t kLine  = 0x1000;
  static constexpr uint64_t kLine2 = 0x1040;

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
  static Txn mk_put_full(uint64_t addr, uint64_t data) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = addr;
    t.size    = 3;
    t.data    = data;
    return t;
  }

  Perm perm(uint32_t m, uint64_t line) const { return coh_->perm_of(m, line); }

  void build3() {
    MultiCTbConfig cfg;
    cfg.n_masters = 3;
    build(cfg);
  }
};

// ---- 同拍 Acquire 竞争 ----

TEST_F(CContentionTest, SimultaneousAcquireSameLineN2) {
  build();
  poke_line(kLine, 0x11);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(600));

  ASSERT_EQ(masters_[0]->done().size(), 1u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_FALSE(masters_[0]->done()[0].denied);
  EXPECT_FALSE(masters_[1]->done()[0].denied);
  // 后到者等先者的 GrantAck（§9.2 序列化点）再探先者——终态恰一个 T。
  const bool m0_t = perm(0, kLine) == Perm::T;
  const bool m1_t = perm(1, kLine) == Perm::T;
  EXPECT_TRUE(m0_t != m1_t);
  // 两人都拿到了该时刻的最新值（先者拿初值，后者拿先者副本折算值——真 stack
  // 上二者相同，但 Grant 必须等在 ProbeAck 之后这一点由 checker 钉死）。
  EXPECT_EQ(masters_[0]->done()[0].data, 0x11ull);
  EXPECT_EQ(masters_[1]->done()[0].data, 0x11ull);
}

TEST_F(CContentionTest, SimultaneousAcquireSameLineN3) {
  build3();
  poke_line(kLine, 0x22);
  for (uint32_t m = 0; m < 3; ++m) {
    push(m, mk_acquire_block(kLine, Grow::NtoT));
  }
  ASSERT_TRUE(run_until_idle(900));

  uint32_t t_holders = 0;
  for (uint32_t m = 0; m < 3; ++m) {
    ASSERT_EQ(masters_[m]->done().size(), 1u);
    EXPECT_EQ(masters_[m]->done()[0].data, 0x22ull);
    if (perm(m, kLine) == Perm::T) ++t_holders;
    else EXPECT_EQ(perm(m, kLine), Perm::N);
  }
  EXPECT_EQ(t_holders, 1u);
}

// 双方都已持 B、同拍升级 BtoT：后到者的 Grow 基准已被前者的 Probe 作废
// （B→N），manager 给 Grant 或 denied 都合规（§9.3.7），但不得两人都持 T。
TEST_F(CContentionTest, SimultaneousUpgradeBtoT) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(perm(0, kLine), Perm::B);
  ASSERT_EQ(perm(1, kLine), Perm::B);

  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  push(1, mk_acquire_perm(kLine, Grow::BtoT));
  ASSERT_TRUE(run_until_idle(600));

  ASSERT_EQ(masters_[0]->done().size(), 2u);
  ASSERT_EQ(masters_[1]->done().size(), 2u);
  const bool m0_t = perm(0, kLine) == Perm::T;
  const bool m1_t = perm(1, kLine) == Perm::T;
  EXPECT_FALSE(m0_t && m1_t) << "INV-P1: 一条 line 至多一个 T";
}

// ---- Acquire 与线上 UL/UH 消息竞争 ----

TEST_F(CContentionTest, AcquireRacesWireGet) {
  build();
  poke_line(kLine, 0x33);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(600));

  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].data, 0x33ull);
  EXPECT_EQ(perm(1, kLine), Perm::N);  // Get 隐式 cap None
  // m0 终态 ∈ {T, B}：Get 先服务则 m0 后拿 T；m0 先拿 T 则被探到 B。
  const Perm p0 = perm(0, kLine);
  EXPECT_TRUE(p0 == Perm::T || p0 == Perm::B);
}

TEST_F(CContentionTest, AcquireRacesWirePut) {
  build3();
  poke_line(kLine, 0x40);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_put_full(kLine, 0x44));
  ASSERT_TRUE(run_until_idle(600));

  // 第三方读回：无论谁赢，最后可见的必须是 0x44 与初值之一被正确序列化后的
  // 结果——Put 先服务则 m0 的 GrantData 是 0x44；m0 先拿 T 则被 Put 探到 N、
  // 内存写 0x44。两种顺序下第三方 Get 都必须是 0x44。
  push(2, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(600));
  ASSERT_EQ(masters_[2]->done().size(), 1u);
  EXPECT_EQ(masters_[2]->done()[0].data, 0x44ull);
}

// 持有者在线时两路线上 Put 竞争：终值 ∈ {va, vb}，且持有者被探到 N。
TEST_F(CContentionTest, ConcurrentWirePutsWithLiveHolder) {
  build3();
  poke_line(kLine, 0x50);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_put_full(kLine, 0x5A));
  push(1, mk_put_full(kLine, 0x5B));
  ASSERT_TRUE(run_until_idle(600));

  push(2, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(600));
  ASSERT_EQ(masters_[2]->done().size(), 1u);
  const uint64_t v = u64_of_beat(masters_[2]->done()[0].data);
  EXPECT_TRUE(v == 0x5A || v == 0x5B) << "actual=" << v;
  EXPECT_EQ(perm(0, kLine), Perm::N);
}

// ---- N=3 多 sharer 逐项回收 ----

TEST_F(CContentionTest, DoubleSharerProbedOneByOne) {
  build3();
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(600));
  push(2, mk_acquire_perm(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(600));

  EXPECT_EQ(perm(2, kLine), Perm::T);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::N);
}

// ---- 交叉 line 竞争 ----

TEST_F(CContentionTest, CrossedTwoLineContention) {
  build();
  poke_line(kLine, 0x61);
  poke_line(kLine2, 0x62);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_acquire_block(kLine2, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  // 交叉：m0 要 line2（m1 持 T），m1 要 line1（m0 持 T）。manager 按 line
  // 独立序列化，不死锁是基本盘（run_until_idle 本身即判据）。
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(900));

  EXPECT_EQ(perm(0, kLine2), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::T);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine2), Perm::N);
}

// ---- 同 line 反复争夺（quiescent 前进性附带覆盖）----

TEST_F(CContentionTest, RepeatedContentionConvergesEachRound) {
  build();
  poke_line(kLine, 0x70);
  for (int round = 0; round < 3; ++round) {
    push(0, mk_acquire_block(kLine, Grow::NtoT));
    push(1, mk_acquire_block(kLine, Grow::NtoT));
    ASSERT_TRUE(run_until_idle(600)) << "round " << round;
    const bool m0_t = perm(0, kLine) == Perm::T;
    const bool m1_t = perm(1, kLine) == Perm::T;
    EXPECT_TRUE(m0_t != m1_t) << "round " << round;
  }
  // 每 master 3 条 Acquire 全部完成。
  EXPECT_EQ(masters_[0]->done().size(), 3u);
  EXPECT_EQ(masters_[1]->done().size(), 3u);
}
