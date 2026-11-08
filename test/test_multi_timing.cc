// 多 master 时序用例（设计文档 §8.3 红组）。
//
// 两个数的区别必须分清（设计文档 §3.6）：
//   * 纯 spec 下界：上游 d_cycle >= 上游 a_cycle + latency_n + 1
//     （对任何合规实现成立，含组合转发 A 的 xbar）
//   * 本项目约定：义务 8b 钉死寄存转发 A，于是无背压无竞争时
//     上游 d_cycle == 上游 a_cycle + latency_n + 2 是**可断言的等式**
// checker 的 XBAR_LATENCY_MIN 只断言与 slave 配置无关的 +2 常量部分；
// 带 latency_n 的完整等式由本文件断言——这里 fixture 知道自己传了什么配置。
//
// 串行化守卫的预算规则（设计文档 §8.4）：budget >= **总**请求条数
// （不是每 master 的条数）——下游 A 是单通道，N 个 master 的请求最终都要
// 串行通过它。test_atomic.cc 曾踩过这个 off-by-one。

#include <gtest/gtest.h>

#include "multi_tb.h"

using namespace tl;

class MultiTimingTest : public MultiMasterTb {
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

  void check_lower_bound(uint32_t latency) const {
    for (uint32_t i = 0; i < cfg_.n_masters; ++i) {
      for (const Rsp& r : masters_[i]->done()) {
        EXPECT_GE(r.d_cycle, r.a_cycle + latency + 2)
            << "master " << i << " txn " << r.txn_index;
      }
    }
  }
};

TEST_F(MultiTimingTest, LowerBoundHoldsUnderNoBackpressure) {
  for (uint32_t latency : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE("latency=" + std::to_string(latency));
    MultiTbConfig cfg;
    cfg.n_masters = 2;
    cfg.latency_n = latency;
    cfg.depth     = 4;
    build(cfg);
    for (uint32_t i = 0; i < 2; ++i) {
      push(i, mk_get(0x1000 + 0x100 * i));
      push(i, mk_put(0x1008 + 0x100 * i, 0x1111 * (i + 1)));
    }
    ASSERT_TRUE(run_until_idle(400));
    check_lower_bound(latency);
  }
}

TEST_F(MultiTimingTest, EqualityHoldsWhenUncontended) {
  MultiTbConfig cfg;
  cfg.n_masters = 2;
  cfg.latency_n = 1;
  build(cfg);
  // 一次只有一个 master 活跃 => 无竞争，等式成立（实现约定）
  push(0, mk_get(0x1000));
  push(0, mk_get(0x1008));
  ASSERT_TRUE(run_until_idle(100));
  push(1, mk_get(0x1100));
  ASSERT_TRUE(run_until_idle(100));
  for (uint32_t i = 0; i < 2; ++i) {
    for (const Rsp& r : masters_[i]->done()) {
      EXPECT_EQ(r.d_cycle, r.a_cycle + cfg.latency_n + 2)
          << "master " << i << " txn " << r.txn_index;
    }
  }
}

TEST_F(MultiTimingTest, RetireIsDPlusOne) {
  MultiTbConfig cfg;
  cfg.n_masters = 2;
  cfg.latency_n = 2;
  build(cfg);
  for (uint32_t i = 0; i < 2; ++i) {
    for (int k = 0; k < 3; ++k) push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(400));
  for (uint32_t i = 0; i < 2; ++i) {
    for (const Rsp& r : masters_[i]->done()) {
      EXPECT_EQ(r.retire_cycle, r.d_cycle + 1)
          << "master " << i << " txn " << r.txn_index;
    }
  }
}

TEST_F(MultiTimingTest, LowerBoundHoldsUnderContention) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.latency_n = 2;
  cfg.depth     = 1;  // 满竞争
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 4; ++k) push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(2000));
  check_lower_bound(cfg.latency_n);  // 实际值可远超下界，但不得低于
}

TEST_F(MultiTimingTest, LatencyZeroSlaveStillWorks) {
  MultiTbConfig cfg;
  cfg.n_masters = 2;
  cfg.latency_n = 0;  // D 方向 skid buffer 义务最紧的形态（设计文档 §3.5）
  cfg.depth     = 2;
  build(cfg);
  push(0, mk_get(0x1000));
  ASSERT_TRUE(run_until_idle(100));
  push(1, mk_get(0x1100));
  ASSERT_TRUE(run_until_idle(100));
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 1u);
    EXPECT_EQ(masters_[i]->done()[0].d_cycle,
              masters_[i]->done()[0].a_cycle + 2);
  }
}

TEST_F(MultiTimingTest, XbarABufferDepthDoesNotChangeLowerBound) {
  for (uint32_t a_buf : {1u, 4u}) {
    SCOPED_TRACE("a_buf_depth=" + std::to_string(a_buf));
    MultiTbConfig cfg;
    cfg.n_masters        = 2;
    cfg.latency_n        = 1;
    cfg.xbar_a_buf_depth = a_buf;
    build(cfg);
    push(0, mk_get(0x1000));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(masters_[0]->done().size(), 1u);
    EXPECT_EQ(masters_[0]->done()[0].d_cycle,
              masters_[0]->done()[0].a_cycle + cfg.latency_n + 2);
  }
}

TEST_F(MultiTimingTest, XbarDBufferDepthDoesNotChangeLowerBound) {
  for (uint32_t d_buf : {1u, 4u}) {
    SCOPED_TRACE("d_buf_depth=" + std::to_string(d_buf));
    MultiTbConfig cfg;
    cfg.n_masters        = 2;
    cfg.latency_n        = 1;
    cfg.xbar_d_buf_depth = d_buf;
    build(cfg);
    push(0, mk_get(0x1000));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(masters_[0]->done().size(), 1u);
    EXPECT_EQ(masters_[0]->done()[0].d_cycle,
              masters_[0]->done()[0].a_cycle + cfg.latency_n + 2);
  }
}

TEST_F(MultiTimingTest, DeeperXbarBuffersNeverSlower) {
  uint64_t cycles_shallow = 0, cycles_deep = 0;
  for (int pass = 0; pass < 2; ++pass) {
    MultiTbConfig cfg;
    cfg.n_masters        = 4;
    cfg.latency_n        = 1;
    cfg.depth            = 1;
    cfg.xbar_a_buf_depth = (pass == 0) ? 1 : 4;
    build(cfg);
    for (uint32_t i = 0; i < 4; ++i) {
      for (int k = 0; k < 8; ++k) push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
    }
    ASSERT_TRUE(run_until_idle(3000));
    if (pass == 0) cycles_shallow = cycle();
    else           cycles_deep    = cycle();
  }
  // 更深的 A 缓冲只会让 xbar 更早接收，不会更慢（下游才是瓶颈）。
  EXPECT_LE(cycles_deep, cycles_shallow);
}

TEST_F(MultiTimingTest, SequentialSameMasterPipelined) {
  MultiTbConfig cfg;
  cfg.n_masters = 1;
  cfg.latency_n = 1;
  cfg.depth     = 8;  // slave 容得下全部在途，才能形成流水
  build(cfg);
  for (int k = 0; k < 8; ++k) push(0, mk_get(0x1000 + 8 * k));
  ASSERT_TRUE(run_until_idle(200));
  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 8u);
  check_lower_bound(cfg.latency_n);
  // 流水形态：master 在前一条被接受后立即 present 下一条，slave depth 足够时
  // 响应应当背靠背（间隔 <= 2 拍），而不是每条都走完整往返。
  for (int k = 1; k < 8; ++k) {
    EXPECT_LE(d[k].d_cycle - d[k - 1].d_cycle, 2u) << "between rsp " << k - 1
                                                    << " and " << k;
  }
  EXPECT_LE(d[7].d_cycle - d[0].d_cycle, 16u);
}

TEST_F(MultiTimingTest, SerializationGuardBudgetRule) {
  // 把设计文档 §8.4 的陷阱钉成用例：形如「第 K 条请求的 a_cycle 早于第 0 条的
  // d_cycle」的串行化守卫，要求 latency_n >= 总请求条数 - 2（下游 A 单通道，
  // 一周期只能握手一次），且 run_until_idle 的 budget >= 总请求条数 × 单条开销。
  //
  // §8.4 的公式只算了「A 通道一周期一次握手」这一层，但它隐含假设整条链路真能
  // 撑住 1 请求/拍。默认配置撑不住，两个瓶颈都得显式放开，否则守卫恒假：
  //   * cfg.depth（slave 在途表）= 1 时 slave 答完一条才收下一条，请求被完全
  //     串行成每条 ~latency_n+3 拍（实测 d[3].a_cycle 到 38，而 d[0].d_cycle 才 9）。
  //     故 depth 必须 >= 总请求条数，同 SequentialSameMasterPipelined。
  //   * cfg.xbar_a_buf_depth = 1 时 xbar 的寄存转发只能撑 1 请求/**2** 拍
  //     （受理→下游 present→下游受理→次拍才 pop 出空位），实测 d[3].a_cycle=13。
  //     深度 2 才能在 pop 的同一拍已有下一条待发，凑满 1 请求/拍。
  constexpr uint32_t kPerMaster = 4;
  constexpr uint32_t kTotal     = 2 * kPerMaster;      // 8，**不是** 4
  constexpr uint32_t kLatency   = kTotal - 2;          // 6：恰好满足守卫
  MultiTbConfig cfg;
  cfg.n_masters = 2;
  cfg.latency_n = kLatency;
  cfg.depth     = kTotal;              // 见上：1 会让守卫恒假
  cfg.xbar_a_buf_depth = 2;            // 见上：1 只有半速
  build(cfg);
  for (uint32_t i = 0; i < 2; ++i) {
    for (uint32_t k = 0; k < kPerMaster; ++k) {
      push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
    }
  }
  ASSERT_TRUE(run_until_idle(kTotal * (kLatency + 3)));
  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), kPerMaster);
  // 守卫本体：最后一条请求被接受时，第一条的响应还没回来
  ASSERT_LT(d[kPerMaster - 1].a_cycle, d[0].d_cycle);
}
