// quiescent 前进性用例（设计文档 §8.3 红组）。
//
// 公平性**不是**协议不变式（设计文档 §5.3）：§5.2 明文允许 xbar 在下游有
// 未答复请求时无限期拒绝上游 A，故纯固定优先级仲裁也合规——任何「相对公平」
// 断言都会把合规实现判红。这里测的是 quiescent 前进性：有限请求 + 有限
// budget，run_until_idle() 必须成功。

#include <gtest/gtest.h>

#include "multi_tb.h"

using namespace tl;

class MultiFairnessTest : public MultiMasterTb {
 protected:
  static Txn mk_get(uint64_t addr) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = addr;
    t.size    = 3;
    return t;
  }
  static Txn mk_put(uint64_t addr, uint64_t data) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = addr;
    t.size    = 3;
    t.data    = data;
    return t;
  }
};

TEST_F(MultiFairnessTest, QuiescentTwoMastersBothComplete) {
  build();
  for (uint32_t i = 0; i < 2; ++i) {
    for (int k = 0; k < 4; ++k) push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(1000));
  for (uint32_t i = 0; i < 2; ++i) {
    EXPECT_EQ(masters_[i]->done().size(), 4u);
  }
}

TEST_F(MultiFairnessTest, QuiescentFourMastersAllComplete) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 6; ++k) push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(2000));
  for (uint32_t i = 0; i < 4; ++i) {
    EXPECT_EQ(masters_[i]->done().size(), 6u);
  }
}

TEST_F(MultiFairnessTest, SaturatedMasterDoesNotStarveSporadicOne) {
  build();
  for (int k = 0; k < 8; ++k) push(0, mk_get(0x1000 + 8 * k));
  run(10);  // m0 满负荷在途
  push(1, mk_get(0x1800));  // 偶发请求
  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(masters_[1]->done().size(), 1u)
      << "偶发 master 被饿死：m0 停止后它必须轮得到";
  EXPECT_EQ(masters_[0]->done().size(), 8u);
}

TEST_F(MultiFairnessTest, AlternateBurstsComplete) {
  build();
  for (int k = 0; k < 4; ++k) push(0, mk_get(0x1000 + 8 * k));
  ASSERT_TRUE(run_until_idle(500));
  for (int k = 0; k < 4; ++k) push(1, mk_get(0x1800 + 8 * k));
  ASSERT_TRUE(run_until_idle(500));
  // 双 master 同发
  for (int k = 0; k < 4; ++k) {
    push(0, mk_get(0x1040 + 8 * k));
    push(1, mk_get(0x1840 + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(1000));
  EXPECT_EQ(masters_[0]->done().size(), 8u);
  EXPECT_EQ(masters_[1]->done().size(), 8u);
}

TEST_F(MultiFairnessTest, XbarAStallNeverFiresOnRealXbar) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.depth     = 1;
  cfg.latency_n = 2;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 12; ++k) {
      push(i, mk_put(0x1000 + 0x100 * i + 8 * k, 0xABCD0000u | i));
    }
  }
  ASSERT_TRUE(run_until_idle(4000));
  // 满负荷长跑下 XBAR_A_STALL 绝不能响：§5.2 的豁免（下游有未答复请求）
  // 在满负荷时几乎永远成立，checker 的豁免判据必须与此一致。
  EXPECT_FALSE(violations_contain(chk_->violations(), rule::kXbarAStall))
      << violations_report();
  EXPECT_TRUE(chk_->violations().empty()) << violations_report();
}

TEST_F(MultiFairnessTest, CompletionCycleCountIsDeterministic) {
  auto scenario = [this]() {
    MultiTbConfig cfg;
    cfg.n_masters = 2;
    cfg.depth     = 2;
    cfg.latency_n = 1;
    build(cfg);
    for (uint32_t i = 0; i < 2; ++i) {
      for (int k = 0; k < 4; ++k) push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
    }
    if (!run_until_idle(1000)) return uint64_t{0};
    return cycle();
  };
  const uint64_t first  = scenario();
  const uint64_t second = scenario();
  ASSERT_NE(first, 0u) << "场景本身未完成（DUT 骨架下属预期红）";
  EXPECT_EQ(first, second) << "真路径无 RNG，完成周期数必须可复现";
}

TEST_F(MultiFairnessTest, SporadicDuringSustainedLoad) {
  build();
  push(1, mk_get(0x1800));  // 开局一个偶发请求
  for (int round = 0; round < 4; ++round) {
    for (int k = 0; k < 4; ++k) push(0, mk_get(0x1000 + 8 * (4 * round + k)));
    ASSERT_TRUE(run_until_idle(1500));  // 每轮都要排空到全 idle
  }
  EXPECT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[0]->done().size(), 16u);
}

TEST_F(MultiFairnessTest, N1QuiescentBaseline) {
  MultiTbConfig cfg;
  cfg.n_masters = 1;
  build(cfg);
  for (int k = 0; k < 4; ++k) push(0, mk_get(0x1000 + 8 * k));
  ASSERT_TRUE(run_until_idle(500));
  EXPECT_EQ(masters_[0]->done().size(), 4u);
}
