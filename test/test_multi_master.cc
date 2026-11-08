// 多 master 功能与并发用例（设计文档 §8.3 红组）。依赖 xbar DUT：src/xbar.cc
// 填完前应全红，红的形态是 run_until_idle 超预算 + XBAR_A_STALL 噪音。
//
// 每个 master 用**可区分的 data pattern**：master i 的写数据统一为
// pattern(i, k) = (0xA0 + i) << 56 | k。「响应被对调」这类 bug 端到端的
// 「完成了 N 条」断言抓不到，只有 pattern 区分才抓得到。

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>

#include "multi_tb.h"

using namespace tl;

class MultiMasterTest : public MultiMasterTb {
 protected:
  static uint64_t pattern(uint32_t master, uint64_t k) {
    return (static_cast<uint64_t>(0xA0 + master) << 56) | k;
  }

  static Txn mk_get(uint64_t addr, uint8_t size = 3) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = addr;
    t.size    = size;
    return t;
  }
  static Txn mk_put_full(uint64_t addr, uint64_t data, uint8_t size = 3) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = addr;
    t.size    = size;
    t.data    = data;
    return t;
  }
  static Txn mk_put_partial(uint64_t addr, mask_t mask, uint64_t data,
                            uint8_t size = 3) {
    Txn t;
    t.opcode  = OpA::PutPartialData;
    t.address = addr;
    t.size    = size;
    t.mask    = mask;
    t.data    = data;
    return t;
  }
  static Txn mk_atomic_add(uint64_t addr, uint64_t operand, uint8_t size = 3) {
    Txn t;
    t.opcode  = OpA::ArithmeticData;
    t.param   = static_cast<uint8_t>(AriOp::ADD);
    t.address = addr;
    t.size    = size;
    t.data    = operand;
    return t;
  }
  static Txn mk_intent(uint64_t addr, uint8_t size = 3) {
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
    t.address = addr;
    t.size    = size;
    return t;
  }

  void peek8(uint64_t addr, uint8_t (&out)[8]) const {
    slave_->peek(addr, out, 8);
  }
};

// ---- N == 1 退化 ----

TEST_F(MultiMasterTest, SingleMasterDegenerateMatchesDirectTb) {
  MultiTbConfig cfg;
  cfg.n_masters = 1;
  cfg.latency_n = 1;
  build(cfg);

  const uint64_t preload = pattern(0, 42);
  poke(0x1000, reinterpret_cast<const uint8_t*>(&preload), 8);
  push(0, mk_get(0x1000));
  push(0, mk_put_full(0x1040, pattern(0, 7)));
  push(0, mk_get(0x1040));
  ASSERT_TRUE(run_until_idle(100));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 3u);
  EXPECT_EQ(d[0].data, pattern(0, 42));
  EXPECT_EQ(d[2].data, pattern(0, 7));
  // 退化路径的时序约定（设计文档 §3.6）：映射是恒等，延迟仍为 +2
  for (const Rsp& r : d) {
    EXPECT_EQ(r.d_cycle, r.a_cycle + cfg.latency_n + 2);
    EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
  }
}

TEST_F(MultiMasterTest, SingleMasterPutPartialRoundTrip) {
  MultiTbConfig cfg;
  cfg.n_masters = 1;
  build(cfg);

  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);
  // 只写 lane 1 与 lane 4。lane i 取 data 的 LE 第 i 字节 —— 约定由
  // OpsTest.PutPartialDataHonorsMask（test_ops.cc）钉死，那里
  // mask=0xA5 / data=0xF0E0D0C0B0A09080 期望 lane{0,2,5,7} 得到 {80,A0,D0,F0}。
  // 0xAABBCCDDEEFF0011 的 LE 字节序是 {11,00,FF,EE,DD,CC,BB,AA}。
  push(0, mk_put_partial(0x1000, 0x12, 0xAABBCCDDEEFF0011ull));
  ASSERT_TRUE(run_until_idle(64));

  uint8_t out[8];
  peek8(0x1000, out);
  EXPECT_EQ(out[0], 0x11);  // 未写（init[0] 恰也是 0x11）
  EXPECT_EQ(out[1], 0x00);  // 写了（data 的 lane 1 = LE 字节 1 = 0x00，init 是 0x22）
  EXPECT_EQ(out[2], 0x33);
  EXPECT_EQ(out[3], 0x44);
  EXPECT_EQ(out[4], 0xDD);  // 写了（data 的 lane 4 = LE 字节 4 = 0xDD，init 是 0x55）
  EXPECT_EQ(out[5], 0x66);
}

// ---- 独立区间往返 ----

TEST_F(MultiMasterTest, TwoMastersIndependentRangesGet) {
  build();
  for (int k = 0; k < 4; ++k) {
    const uint64_t v0 = pattern(0, k), v1 = pattern(1, k);
    poke(0x1000 + 8 * k, reinterpret_cast<const uint8_t*>(&v0), 8);
    poke(0x1800 + 8 * k, reinterpret_cast<const uint8_t*>(&v1), 8);
  }
  for (int k = 0; k < 4; ++k) {
    push(0, mk_get(0x1000 + 8 * k));
    push(1, mk_get(0x1800 + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(masters_[0]->done().size(), 4u);
  ASSERT_EQ(masters_[1]->done().size(), 4u);
  for (int k = 0; k < 4; ++k) {
    EXPECT_EQ(masters_[0]->done()[k].data, pattern(0, k));
    EXPECT_EQ(masters_[1]->done()[k].data, pattern(1, k));
  }
}

TEST_F(MultiMasterTest, TwoMastersIndependentRangesPutFull) {
  build();
  for (int k = 0; k < 4; ++k) {
    push(0, mk_put_full(0x1000 + 8 * k, pattern(0, k)));
    push(1, mk_put_full(0x1800 + 8 * k, pattern(1, k)));
  }
  ASSERT_TRUE(run_until_idle(200));
  for (int k = 0; k < 4; ++k) {
    uint8_t o0[8], o1[8];
    peek8(0x1000 + 8 * k, o0);
    peek8(0x1800 + 8 * k, o1);
    uint64_t v0, v1;
    std::memcpy(&v0, o0, 8);
    std::memcpy(&v1, o1, 8);
    EXPECT_EQ(v0, pattern(0, k));
    EXPECT_EQ(v1, pattern(1, k));
  }
}

TEST_F(MultiMasterTest, TwoMastersIndependentRangesPutPartial) {
  build();
  // m0 写偶数 lane，m1 写奇数 lane，同一组地址也不冲突
  for (int k = 0; k < 4; ++k) {
    push(0, mk_put_partial(0x1000 + 8 * k, 0x55, pattern(0, k)));
    push(1, mk_put_partial(0x1800 + 8 * k, 0xAA, pattern(1, k)));
  }
  ASSERT_TRUE(run_until_idle(200));
  for (int k = 0; k < 4; ++k) {
    uint8_t o0[8], o1[8];
    peek8(0x1000 + 8 * k, o0);
    peek8(0x1800 + 8 * k, o1);
    for (int b = 0; b < 8; ++b) {
      if (b % 2 == 0) {
        EXPECT_EQ(o0[b], static_cast<uint8_t>((pattern(0, k) >> (8 * b)) & 0xFF));
        EXPECT_EQ(o1[b], 0x00);  // 奇数 lane mask 不覆盖偶数
      } else {
        EXPECT_EQ(o0[b], 0x00);
        EXPECT_EQ(o1[b], static_cast<uint8_t>((pattern(1, k) >> (8 * b)) & 0xFF));
      }
    }
  }
}

TEST_F(MultiMasterTest, FourMastersIndependentRangesRoundTrip) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t base = 0x1000 + 0x100 * i;
    push(i, mk_put_full(base, pattern(i, 1)));
    push(i, mk_get(base));
    push(i, mk_put_partial(base + 8, 0x0F, pattern(i, 2)));
  }
  ASSERT_TRUE(run_until_idle(400));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 3u);
    EXPECT_EQ(masters_[i]->done()[1].data, pattern(i, 1));
  }
}

// ---- 跨 master 同地址串行化（设计文档 §7.2）----

TEST_F(MultiMasterTest, TwoMastersSameAddressWritesSerialize) {
  build();
  const uint64_t X = pattern(0, 99), Y = pattern(1, 99);
  push(0, mk_put_full(0x1000, X));
  push(1, mk_put_full(0x1000, Y));
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(masters_[0]->done().size(), 1u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_FALSE(masters_[0]->done()[0].denied);
  EXPECT_FALSE(masters_[1]->done()[0].denied);
  // 串行化顺序由仲裁决定，用例不得假设谁先；但终值必须是其中之一，
  // 且 scoreboard（accept-order 求值）零失配（TearDown 断言）。
  uint8_t o[8];
  peek8(0x1000, o);
  uint64_t v;
  std::memcpy(&v, o, 8);
  EXPECT_TRUE(v == X || v == Y);
}

TEST_F(MultiMasterTest, TwoMastersSameAddressReadWriteTwoPhase) {
  build();
  const uint64_t X = pattern(0, 5);
  push(0, mk_put_full(0x1000, X));
  ASSERT_TRUE(run_until_idle(100));
  push(1, mk_get(0x1000));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].data, X);
}

TEST_F(MultiMasterTest, AtomicFromTwoMastersSameAddressSerializes) {
  MultiTbConfig cfg;
  cfg.up.level = Level::UH;
  build(cfg);
  const uint64_t zero = 0;
  poke(0x1000, reinterpret_cast<const uint8_t*>(&zero), 8);
  push(0, mk_atomic_add(0x1000, 1));
  push(1, mk_atomic_add(0x1000, 1));
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(masters_[0]->done().size(), 1u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  // 串行化 => 两个旧值必然一个是 0 一个是 1，终值必然是 2
  std::array<uint64_t, 2> olds = {u64_of_beat(masters_[0]->done()[0].data),
                                  u64_of_beat(masters_[1]->done()[0].data)};
  std::sort(olds.begin(), olds.end());
  EXPECT_EQ(olds[0], 0u);
  EXPECT_EQ(olds[1], 1u);
  uint8_t o[8];
  peek8(0x1000, o);
  uint64_t v;
  std::memcpy(&v, o, 8);
  EXPECT_EQ(v, 2u);
}

// ---- UL + UH 混合透传 ----

TEST_F(MultiMasterTest, UhMixedAtomicAndHintThroughXbar) {
  MultiTbConfig cfg;
  cfg.up.level = Level::UH;
  cfg.n_masters = 2;
  build(cfg);
  const uint64_t hundred = 100;
  poke(0x1000, reinterpret_cast<const uint8_t*>(&hundred), 8);

  push(0, mk_atomic_add(0x1000, 5));      // atomic：旧值 100，内存变 105
  push(1, mk_intent(0x1800));             // hint：只回 HintAck
  push(0, mk_get(0x1000));                // 读回 105
  push(1, mk_put_full(0x1800, pattern(1, 3)));
  ASSERT_TRUE(run_until_idle(300));

  ASSERT_EQ(masters_[0]->done().size(), 2u);
  ASSERT_EQ(masters_[1]->done().size(), 2u);
  EXPECT_EQ(masters_[0]->done()[0].data, 100u);  // 旧值
  EXPECT_EQ(masters_[0]->done()[1].data, 105u);  // 写后读
  EXPECT_EQ(masters_[1]->done()[0].opcode, OpD::HintAck);
  uint8_t o[8];
  peek8(0x1000, o);
  uint64_t v;
  std::memcpy(&v, o, 8);
  EXPECT_EQ(v, 105u);
}

// ---- source 空间 ----

TEST_F(MultiMasterTest, SingleMasterSaturates16Sources) {
  MultiTbConfig cfg;
  cfg.n_masters = 1;
  cfg.depth     = 16;   // slave 必须能容纳 16 笔在途
  cfg.latency_n = 1;
  build(cfg);
  for (int k = 0; k < 16; ++k) {
    const uint64_t v = pattern(0, k);
    poke(0x1000 + 8 * k, reinterpret_cast<const uint8_t*>(&v), 8);
    push(0, mk_get(0x1000 + 8 * k));
  }
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(masters_[0]->done().size(), 16u);
  for (int k = 0; k < 16; ++k) {
    EXPECT_EQ(masters_[0]->done()[k].data, pattern(0, k));
  }
}

TEST_F(MultiMasterTest, FourMastersSaturateDownstreamSourceSpace) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.down_o    = 4 + 2;  // 恰好：up.o + ceil_log2(4)
  cfg.depth     = 16;
  cfg.latency_n = 1;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 4; ++k) {
      const uint64_t v = pattern(i, k);
      const uint64_t a = 0x1000 + 0x100 * i + 8 * k;
      poke(a, reinterpret_cast<const uint8_t*>(&v), 8);
      push(i, mk_get(a));
    }
  }
  ASSERT_TRUE(run_until_idle(600));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 4u);
    for (int k = 0; k < 4; ++k) {
      EXPECT_EQ(masters_[i]->done()[k].data, pattern(i, k));
    }
  }
}

// ---- denied 路径 ----

TEST_F(MultiMasterTest, DeniedResponseRoutedToRequestingMaster) {
  build();
  const uint64_t v0 = pattern(0, 1);
  poke(0x1000, reinterpret_cast<const uint8_t*>(&v0), 8);
  push(0, mk_get(0x1000));
  push(1, mk_get(0x3000));  // 范围外（[0x1000, 0x2000)）
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(masters_[0]->done().size(), 1u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_FALSE(masters_[0]->done()[0].denied);
  EXPECT_EQ(masters_[0]->done()[0].data, v0);
  EXPECT_TRUE(masters_[1]->done()[0].denied);   // denied 回到发起者
  EXPECT_EQ(masters_[1]->done()[0].opcode, OpD::AccessAckData);
}

TEST_F(MultiMasterTest, DeniedPutDoesNotCorruptMemory) {
  build();
  const uint64_t v1 = pattern(1, 2);
  poke(0x1000, reinterpret_cast<const uint8_t*>(&v1), 8);
  push(0, mk_put_full(0x3000, 0xDEADDEADDEADDEADull));  // 范围外
  push(1, mk_get(0x1000));
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(masters_[0]->done().size(), 1u);
  EXPECT_TRUE(masters_[0]->done()[0].denied);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].data, v1);  // 内存未被越界写污染
}

// ---- pattern 区分 / 并发 ----

TEST_F(MultiMasterTest, DataPatternsDistinguishMasters) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  build(cfg);
  // 每个 master 写自己的地址再读回。若响应被对调，读回值会带着别的 master
  // 的高字节 pattern —— 端到端「完成了 N 条」断言抓不到这个。
  for (uint32_t i = 0; i < 4; ++i) {
    push(i, mk_put_full(0x1000 + 0x40 * i, pattern(i, 1)));
    push(i, mk_get(0x1000 + 0x40 * i));
  }
  ASSERT_TRUE(run_until_idle(400));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 2u);
    EXPECT_EQ(masters_[i]->done()[1].data, pattern(i, 1));
  }
}

TEST_F(MultiMasterTest, ConcurrentBurstAllMasters) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.depth     = 4;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 8; ++k) {
      const uint64_t a = 0x1000 + 0x100 * i + 8 * k;
      if (k % 2 == 0) push(i, mk_put_full(a, pattern(i, k)));
      else            push(i, mk_get(a));
    }
  }
  ASSERT_TRUE(run_until_idle(2000));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 8u);
  }
}

TEST_F(MultiMasterTest, SourceReuseAcrossMastersIndependent) {
  build();
  // 两个 master 都从 source 0 起分配（alloc 必然）：0,1,2 在两条 link 上
  // 各用一遍。映射必须让响应不串。
  for (uint32_t i = 0; i < 2; ++i) {
    for (int k = 0; k < 3; ++k) {
      push(i, mk_put_full(0x1000 + 0x100 * i + 8 * k, pattern(i, k)));
      push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
    }
  }
  ASSERT_TRUE(run_until_idle(400));
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 6u);
    for (int k = 0; k < 3; ++k) {
      EXPECT_EQ(masters_[i]->done()[2 * k + 1].data, pattern(i, k));
    }
  }
}

TEST_F(MultiMasterTest, PutPartialPartialLanesThroughXbar) {
  build();
  // 多种 mask/size 组合
  push(0, mk_put_partial(0x1000, 0x01, pattern(0, 1), 3));
  push(0, mk_put_partial(0x1008, 0x80, pattern(0, 2), 3));
  push(1, mk_put_partial(0x1010, 0x18, pattern(1, 1), 3));
  ASSERT_TRUE(run_until_idle(200));
  uint8_t o[8];
  peek8(0x1000, o);
  EXPECT_EQ(o[0], static_cast<uint8_t>(pattern(0, 1) & 0xFF));
  EXPECT_EQ(o[1], 0x00);
  peek8(0x1008, o);
  EXPECT_EQ(o[7], static_cast<uint8_t>((pattern(0, 2) >> 56) & 0xFF));
  EXPECT_EQ(o[6], 0x00);
  peek8(0x1010, o);
  EXPECT_EQ(o[3], static_cast<uint8_t>((pattern(1, 1) >> 24) & 0xFF));
  EXPECT_EQ(o[4], static_cast<uint8_t>((pattern(1, 1) >> 32) & 0xFF));
  EXPECT_EQ(o[2], 0x00);
}

TEST_F(MultiMasterTest, GetSizeVariantsThroughXbar) {
  build();
  const uint8_t bytes[16] = {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
                             0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F,0x10};
  poke(0x1000, bytes, 16);
  push(0, mk_get(0x1000, 0));  // 1B
  push(0, mk_get(0x1001, 0));
  push(1, mk_get(0x1002, 1));  // 2B
  push(1, mk_get(0x1004, 2));  // 4B
  push(0, mk_get(0x1008, 3));  // 8B
  ASSERT_TRUE(run_until_idle(300));
  ASSERT_EQ(masters_[0]->done().size(), 3u);
  ASSERT_EQ(masters_[1]->done().size(), 2u);
  // 子 beat 的返回数据**按地址就位**，不右对齐到 lane 0：地址 A 的字节落在
  // lane (A & (w-1))，非 active lane 是 don't-care（§4.6）。约定由
  // OpsTest.GetNarrowerThanBusIgnoresInactiveLanes 钉死（那里用 mask_lanes()
  // 只比 active lane，0x1004/size=2 的数据在 lane 4..7）。故下面每条只读自己的
  // active lane，先移位再取宽度。
  EXPECT_EQ(u64_of_beat(masters_[0]->done()[0].data) & 0xFF, 0x01u);           // 0x1000 -> lane 0
  EXPECT_EQ((u64_of_beat(masters_[0]->done()[1].data) >> 8) & 0xFF, 0x02u);    // 0x1001 -> lane 1
  EXPECT_EQ((u64_of_beat(masters_[1]->done()[0].data) >> 16) & 0xFFFF,
            0x0403u);                                            // 0x1002 -> lane 2..3
  EXPECT_EQ((u64_of_beat(masters_[1]->done()[1].data) >> 32) & 0xFFFFFFFF,
            0x08070605u);                                        // 0x1004 -> lane 4..7
  EXPECT_EQ(masters_[0]->done()[2].data, 0x100F0E0D0C0B0A09ull);  // 0x1008 -> 全 8 lane
}

TEST_F(MultiMasterTest, TwoMastersInterleavedPushOrder) {
  build();
  // 交替 push；per-master 的 done txn_index 集合必须完整（不比顺序：
  // spec 未钉 per-link 跨 source 重排，本 DUT 是 FIFO 但用例不超规格断言）。
  for (int k = 0; k < 4; ++k) {
    push(0, mk_put_full(0x1000 + 8 * k, pattern(0, k)));
    push(1, mk_put_full(0x1800 + 8 * k, pattern(1, k)));
  }
  ASSERT_TRUE(run_until_idle(300));
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 4u);
    std::vector<size_t> idx;
    for (const Rsp& r : masters_[i]->done()) idx.push_back(r.txn_index);
    std::sort(idx.begin(), idx.end());
    for (size_t k = 0; k < 4; ++k) EXPECT_EQ(idx[k], k);
  }
}

TEST_F(MultiMasterTest, XbarIdleAfterAllDone) {
  build();
  push(0, mk_put_full(0x1000, pattern(0, 1)));
  push(1, mk_put_full(0x1800, pattern(1, 1)));
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_TRUE(xbar_->idle());
  for (uint32_t i = 0; i < 2; ++i) {
    EXPECT_TRUE(masters_[i]->idle());
    EXPECT_FALSE(masters_[i]->A.is_valid());
    EXPECT_FALSE(xbar_->up_d(i).is_valid());
  }
  EXPECT_FALSE(xbar_->A.is_valid());
  EXPECT_FALSE(slave_->D.is_valid());
}

TEST_F(MultiMasterTest, PokePreloadVisibleToAllMasters) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  build(cfg);
  const uint64_t v = 0x0123456789ABCDEFull;
  poke(0x1000, reinterpret_cast<const uint8_t*>(&v), 8);
  for (uint32_t i = 0; i < 4; ++i) push(i, mk_get(0x1000));
  ASSERT_TRUE(run_until_idle(300));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 1u);
    EXPECT_EQ(masters_[i]->done()[0].data, v);
  }
}

TEST_F(MultiMasterTest, MixedOpsContendedSmallRange) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.depth     = 4;
  build(cfg);
  // 全部打同一 64B 区域内的 8 个地址（每 master 写 2 个、读 2 个）
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t a0 = 0x1000 + 8 * (i % 8);
    const uint64_t a1 = 0x1000 + 8 * ((i + 4) % 8);
    push(i, mk_put_full(a0, pattern(i, 1)));
    push(i, mk_put_full(a1, pattern(i, 2)));
    push(i, mk_get(a0));
    push(i, mk_get(a1));
  }
  ASSERT_TRUE(run_until_idle(1000));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 4u);
    // 注意：不同 master 可能写同一地址，Get 读到的取决于串行化顺序，
    // 故只断言「读回值属于出现过的 pattern 家族」而非精确值。
    for (int r = 2; r < 4; ++r) {
      const uint64_t got = u64_of_beat(masters_[i]->done()[r].data);
      bool known = false;
      for (uint32_t j = 0; j < 4 && !known; ++j) {
        if (got == pattern(j, 1) || got == pattern(j, 2)) known = true;
      }
      EXPECT_TRUE(known) << "master " << i << " rsp " << r
                         << " read back unknown data";
    }
  }
}

TEST_F(MultiMasterTest, SixteenOutstandingAcrossTwoMasters) {
  MultiTbConfig cfg;
  cfg.n_masters = 2;
  cfg.depth     = 16;
  cfg.latency_n = 1;
  build(cfg);
  for (uint32_t i = 0; i < 2; ++i) {
    for (int k = 0; k < 8; ++k) {
      const uint64_t v = pattern(i, k);
      const uint64_t a = 0x1000 + 0x100 * i + 8 * k;
      poke(a, reinterpret_cast<const uint8_t*>(&v), 8);
      push(i, mk_get(a));
    }
  }
  ASSERT_TRUE(run_until_idle(600));
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 8u);
    for (int k = 0; k < 8; ++k) {
      EXPECT_EQ(masters_[i]->done()[k].data, pattern(i, k));
    }
  }
}
