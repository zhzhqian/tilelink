// TL-C 权限迁移用例（设计文档 §8.2 红组，CPermTest）：{N,B,T} 迁移表的全路径
// 走动。判据 = coh checker 参考表（perm_of，线上事件折算）+ INV-P1/P2 全程成立
// （TearDown 的 checker 静默断言）。依赖 C DUT，填完前应全红。
//
// perm_of 读的是 checker 从线上握手折算的参考权限——它钉死的是「线上发生了什么」，
// 不是 DUT 内部状态；断言它等价于断言 manager/master 的权限协议走对了。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class CPermTest : public MultiCTb {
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

  void build3(uint32_t cap_lines = 4) {
    MultiCTbConfig cfg;
    cfg.n_masters = 3;
    cfg.cap_lines = cap_lines;
    build(cfg);
  }
};

// ---- 升级路径 ----

TEST_F(CPermTest, NtoBtoTFullPath) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(perm(0, kLine), Perm::B);
  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(perm(0, kLine), Perm::T);
  ASSERT_EQ(masters_[0]->done().size(), 2u);
}

TEST_F(CPermTest, NtoTDirectSkipsB) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(perm(0, kLine), Perm::T);
}

// ---- 共享（多 B 共存）----

TEST_F(CPermTest, TwoSharersCoexistB) {
  build();
  poke_line(kLine, 0x33);
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::B);
  EXPECT_EQ(perm(1, kLine), Perm::B);
  // 两位 sharer 拿到的都是同一最新值。
  ASSERT_EQ(masters_[0]->done().size(), 1u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[0]->done()[0].data, 0x33ull);
  EXPECT_EQ(masters_[1]->done()[0].data, 0x33ull);
}

TEST_F(CPermTest, ThreeSharersCoexistB) {
  build3();
  for (uint32_t m = 0; m < 3; ++m) {
    push(m, mk_acquire_block(kLine, Grow::NtoB));
  }
  ASSERT_TRUE(run_until_idle(600));
  for (uint32_t m = 0; m < 3; ++m) {
    EXPECT_EQ(perm(m, kLine), Perm::B);
    ASSERT_EQ(masters_[m]->done().size(), 1u);
  }
}

// ---- 降级路径（Probe 驱动）----

TEST_F(CPermTest, TShrinksToBOnPeerReadAcquire) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::B);
  EXPECT_EQ(perm(1, kLine), Perm::B);
}

TEST_F(CPermTest, TShrinksToNOnPeerWriteAcquire) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::T);
}

TEST_F(CPermTest, UpgradeToTEvictsAllSharers) {
  build3();
  for (uint32_t m = 0; m < 3; ++m) {
    push(m, mk_acquire_block(kLine, Grow::NtoB));
  }
  ASSERT_TRUE(run_until_idle(600));
  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  ASSERT_TRUE(run_until_idle(600));
  // m0 升 T 必须先把 m1/m2 都探到 N（INV-P2）。
  EXPECT_EQ(perm(0, kLine), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::N);
  EXPECT_EQ(perm(2, kLine), Perm::N);
}

TEST_F(CPermTest, TtoBThenReacquireTRoundTrip) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(1, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::B);
  // m0 升回 T：m1 必须被探到 N。
  push(0, mk_acquire_perm(kLine, Grow::BtoT));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::N);
}

// ---- 隔离性 ----

TEST_F(CPermTest, PermsAreIndependentAcrossLines) {
  build();
  poke_line(kLine, 0x1);
  poke_line(kLine2, 0x2);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_acquire_block(kLine2, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  // 不同 line 互不触发 Probe。
  EXPECT_EQ(perm(0, kLine), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::N);
  EXPECT_EQ(perm(0, kLine2), Perm::N);
  EXPECT_EQ(perm(1, kLine2), Perm::T);
}

// ---- §9.4 隐式 cap 对权限表的作用 ----

TEST_F(CPermTest, WireGetDropsRequestorToN) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoB));
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(perm(0, kLine), Perm::B);
  // §9.4：Get 的隐式 cap 是 None——manager 必须回收请求方权限后才服务。
  push(0, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::N);
}

TEST_F(CPermTest, WirePutDropsHolderRequestorToN) {
  build();
  poke_line(kLine, 0x10);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_put_full(kLine, 0x20));
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::N);
  // 值已落 backing memory，第三方可见。
  push(1, mk_get(kLine));
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].data, 0x20ull);
}

// ---- 自愿 Release 驱动 ----

TEST_F(CPermTest, CapacityEvictionReleasesPerm) {
  MultiCTbConfig cfg;
  cfg.cap_lines = 1;
  build(cfg);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  // 驱逐 = 自愿 Release：line1 权限落 N，line2 持 T。
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(0, kLine2), Perm::T);
}

TEST_F(CPermTest, ReacquireAfterEvictionRelease) {
  MultiCTbConfig cfg;
  cfg.cap_lines = 1;
  build(cfg);
  poke_line(kLine, 0x99);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));  // 驱逐 kLine
  ASSERT_TRUE(run_until_idle(400));
  push(0, mk_acquire_block(kLine, Grow::NtoT));   // 驱逐 kLine2，重新拿 kLine
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::T);
  EXPECT_EQ(perm(0, kLine2), Perm::N);
  // 重新 Acquire 拿到的仍是最新值。
  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 3u);
  EXPECT_EQ(d[2].data, 0x99ull);
}

TEST_F(CPermTest, OwnershipPingPongBetweenTwoMasters) {
  build();
  poke_line(kLine, 0x5A);
  // T 在两 master 间往返两轮：每轮都是「Acquire → Probe 对端到 N → Grant」。
  for (int round = 0; round < 2; ++round) {
    push(0, mk_acquire_block(kLine, Grow::NtoT));
    ASSERT_TRUE(run_until_idle(400));
    EXPECT_EQ(perm(0, kLine), Perm::T) << "round " << round;
    EXPECT_EQ(perm(1, kLine), Perm::N) << "round " << round;
    push(1, mk_acquire_block(kLine, Grow::NtoT));
    ASSERT_TRUE(run_until_idle(400));
    EXPECT_EQ(perm(0, kLine), Perm::N) << "round " << round;
    EXPECT_EQ(perm(1, kLine), Perm::T) << "round " << round;
  }
  // 全程数据链不断：最后一个持 T 者看到的仍是初值。
  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 2u);
  EXPECT_EQ(d1[1].data, 0x5Aull);
}
