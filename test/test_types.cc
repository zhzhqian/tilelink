#include <gtest/gtest.h>

#include <string>
#include <type_traits>

#include "tl/types.h"

using namespace tl;

// 这四条守卫的是"成员默认初始化器被人删掉"这一失败模式。
// 不能靠运行时读字段来守：默认构造一旦退化成 default-initialization，读到的是
// 不确定值，而不确定值恰好为 0 的概率很高，断言会偶然通过。
static_assert(!std::is_trivially_default_constructible_v<ChanA>,
              "ChanA 失去了成员默认初始化器");
static_assert(!std::is_trivially_default_constructible_v<ChanD>,
              "ChanD 失去了成员默认初始化器");
static_assert(!std::is_trivially_default_constructible_v<Txn>,
              "Txn 失去了成员默认初始化器");
static_assert(!std::is_trivially_default_constructible_v<Rsp>,
              "Rsp 失去了成员默认初始化器");

TEST(LinkParams, MaxSizeIsLog2OfBusBytes) {
  LinkParams p8;  p8.w = 8;
  LinkParams p4;  p4.w = 4;
  LinkParams p2;  p2.w = 2;
  LinkParams p1;  p1.w = 1;
  EXPECT_EQ(p8.max_size(), 3);
  EXPECT_EQ(p4.max_size(), 2);
  EXPECT_EQ(p2.max_size(), 1);
  EXPECT_EQ(p1.max_size(), 0);
  EXPECT_EQ(LinkParams{}.max_size(), 3);  // 默认 w=8
}

TEST(ActiveMask, FullBusWidthIsAllLanes) {
  LinkParams p;  // w = 8
  EXPECT_EQ(active_mask(p, 0x1000, 3), 0xFFu);
}

TEST(ActiveMask, SingleByteTracksAddressOffset) {
  LinkParams p;
  for (uint32_t off = 0; off < 8; ++off) {
    EXPECT_EQ(active_mask(p, 0x1000 + off, 0), 1u << off)
        << "offset=" << off;
  }
}

TEST(ActiveMask, TwoByteAtEachAlignedOffset) {
  LinkParams p;
  EXPECT_EQ(active_mask(p, 0x1000, 1), 0x03u);
  EXPECT_EQ(active_mask(p, 0x1002, 1), 0x0Cu);
  EXPECT_EQ(active_mask(p, 0x1004, 1), 0x30u);
  EXPECT_EQ(active_mask(p, 0x1006, 1), 0xC0u);
}

TEST(ActiveMask, FourByteAtEachAlignedOffset) {
  LinkParams p;
  EXPECT_EQ(active_mask(p, 0x1000, 2), 0x0Fu);
  EXPECT_EQ(active_mask(p, 0x1004, 2), 0xF0u);
}

TEST(ActiveMask, NarrowBusWidth) {
  LinkParams p;  p.w = 4;
  EXPECT_EQ(active_mask(p, 0x1000, 2), 0x0Fu);
  EXPECT_EQ(active_mask(p, 0x1002, 1), 0x0Cu);
  EXPECT_EQ(active_mask(p, 0x1001, 0), 0x02u);
}

TEST(ActiveMask, ExhaustiveOverAllLegalConfigs) {
  // 上面几个点测只是抽样。这里把 w × size × 对齐偏移的全部合法组合跑一遍，
  // 断言三条结构性质，而不是逐个硬编码期望值。
  for (uint32_t w : {1u, 2u, 4u, 8u}) {
    LinkParams p;
    p.w = w;
    for (uint8_t size = 0; size <= p.max_size(); ++size) {
      const uint64_t bytes = 1ull << size;
      for (uint64_t off = 0; off < w; off += bytes) {
        SCOPED_TRACE("w=" + std::to_string(w) +
                     " size=" + std::to_string(size) +
                     " off=" + std::to_string(off));
        const uint32_t am = active_mask(p, 0x1000 + off, size);

        // 置位数恰好等于操作字节数
        EXPECT_EQ(__builtin_popcount(am), static_cast<int>(bytes));
        // 不得点亮总线宽度之外的 lane
        EXPECT_EQ(am & ~((1u << w) - 1u), 0u) << "lane set outside the bus";
        // 自 off 起连续
        EXPECT_EQ(am, ((1u << bytes) - 1u) << off);
      }
    }
  }
}

TEST(Opcodes, NumericValuesMatchSpec) {
  // Table 12/13：A、D 通道 opcode 命名空间独立
  EXPECT_EQ(static_cast<uint8_t>(OpA::PutFullData),    0);
  EXPECT_EQ(static_cast<uint8_t>(OpA::PutPartialData), 1);
  EXPECT_EQ(static_cast<uint8_t>(OpA::Get),            4);
  EXPECT_EQ(static_cast<uint8_t>(OpD::AccessAck),      0);
  EXPECT_EQ(static_cast<uint8_t>(OpD::AccessAckData),  1);
}

TEST(ChanDefaults, AllFieldsHaveTheSpecifiedDefaults) {
  ChanA a;
  EXPECT_EQ(a.opcode, OpA::Get);
  EXPECT_EQ(a.param, 0);       // Table 16-18: reserved, must be 0
  EXPECT_EQ(a.size, 0);
  EXPECT_EQ(a.source, 0u);
  EXPECT_EQ(a.address, 0u);
  EXPECT_EQ(a.mask, 0u);
  EXPECT_EQ(a.data, 0u);
  EXPECT_FALSE(a.corrupt);     // Table 16: Get 时恒 0

  ChanD d;
  EXPECT_EQ(d.opcode, OpD::AccessAck);
  EXPECT_EQ(d.param, 0);       // Table 19/20
  EXPECT_EQ(d.size, 0);
  EXPECT_EQ(d.source, 0u);
  EXPECT_EQ(d.sink, 0u);
  EXPECT_FALSE(d.denied);
  EXPECT_EQ(d.data, 0u);
  EXPECT_FALSE(d.corrupt);     // Table 19: AccessAck 时恒 0
}

TEST(RspDefaults, AllFieldsZeroed) {
  // Rsp 的三个 cycle 字段同型相邻，位置聚合初始化写反不会有编译期诊断。
  // 这条测试同时也让"往结构中间插字段"这类改动至少可见。
  Rsp r;
  EXPECT_EQ(r.source, 0u);
  EXPECT_EQ(r.opcode, OpD::AccessAck);
  EXPECT_EQ(r.size, 0);
  EXPECT_EQ(r.data, 0u);
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  EXPECT_EQ(r.a_cycle, 0u);
  EXPECT_EQ(r.d_cycle, 0u);
  EXPECT_EQ(r.retire_cycle, 0u);
  EXPECT_EQ(r.txn_index, 0u);
}

#ifndef NDEBUG
// active_mask 的前提条件由 assert 强制。这些死亡测试钉住的是一个具体的
// 假绿路径：越界 size 若被静默算成 mask == 0，scoreboard 会"一个字节都没比"
// 却报通过。最容易触发的写法是把 size 当字节数填（size = 8 而非 3）。
// Release 构建下 assert 被消掉，故整组用 NDEBUG 屏蔽。

TEST(ActiveMaskDeathTest, SizeExceedingBusWidthAborts) {
  LinkParams p;  // w = 8 -> max_size = 3
  EXPECT_DEATH(active_mask(p, 0x1000, 4), "a_size exceeds bus width");
  // size 被当成字节数填写：这是最常见的手误
  EXPECT_DEATH(active_mask(p, 0x1000, 8), "a_size exceeds bus width");
}

TEST(ActiveMaskDeathTest, MisalignedAddressAborts) {
  LinkParams p;
  EXPECT_DEATH(active_mask(p, 0x1001, 1), "must be aligned");
  EXPECT_DEATH(active_mask(p, 0x1002, 2), "must be aligned");
}

TEST(ActiveMaskDeathTest, NonPowerOfTwoBusWidthAborts) {
  LinkParams bad;
  bad.w = 3;
  EXPECT_DEATH(active_mask(bad, 0x1000, 0), "power of two");
  LinkParams zero;
  zero.w = 0;
  EXPECT_DEATH(active_mask(zero, 0x1000, 0), "power of two");
}
#endif  // NDEBUG

// ---- TL-UH：Level 与新 opcode ----

TEST(TypesTest, LevelNoneIsLargestEnumerator) {
  // level_allows() 依赖这个序：None 必须大于任何真实 conformance level，
  // 否则「该编码不存在」会被当成「某个级别下合法」。
  EXPECT_LT(static_cast<uint8_t>(Level::UL), static_cast<uint8_t>(Level::UH));
  EXPECT_LT(static_cast<uint8_t>(Level::UH), static_cast<uint8_t>(Level::C));
  EXPECT_LT(static_cast<uint8_t>(Level::C),  static_cast<uint8_t>(Level::None));
}

TEST(TypesTest, LinkParamsDefaultsToUl) {
  // 默认 UL 是现有 213 条用例语义不变的前提。
  EXPECT_EQ(LinkParams{}.level, Level::UL);
}

TEST(TypesTest, UhOpcodeValuesMatchTable13) {
  EXPECT_EQ(static_cast<uint8_t>(OpA::ArithmeticData), 2);
  EXPECT_EQ(static_cast<uint8_t>(OpA::LogicalData),    3);
  EXPECT_EQ(static_cast<uint8_t>(OpA::Intent),         5);
  EXPECT_EQ(static_cast<uint8_t>(OpD::HintAck),        2);
}

TEST(TypesTest, AtomicParamValuesMatchTable23And25) {
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MIN),  0);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MAX),  1);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MINU), 2);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MAXU), 3);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::ADD),  4);

  EXPECT_EQ(static_cast<uint8_t>(LogOp::XOR),  0);
  EXPECT_EQ(static_cast<uint8_t>(LogOp::OR),   1);
  EXPECT_EQ(static_cast<uint8_t>(LogOp::AND),  2);
  EXPECT_EQ(static_cast<uint8_t>(LogOp::SWAP), 3);
}

TEST(TypesTest, IntentParamValuesMatchTable27) {
  EXPECT_EQ(static_cast<uint8_t>(HintOp::PrefetchRead),  0);
  EXPECT_EQ(static_cast<uint8_t>(HintOp::PrefetchWrite), 1);
}

TEST(TypesTest, TxnParamDefaultsToZero) {
  // Get / Put* 的 a_param 恒 0（Table 16-18），默认值必须直接可用。
  EXPECT_EQ(Txn{}.param, 0);
}

// ---- Txn <-> ChanA 的 param 往返 ----

// Part 1 给 Txn 加了 param，但 from_txn / to_txn 当时没跟着改。两侧 DUT
// （src/master.cc 的 from_txn、src/slave.cc 的 to_txn）都走这两个函数，漏一行
// 就意味着每条 atomic 都以 a_param = 0（MIN）上线，且 monitor 判它合法
// ——失败信息会指向 ALU，而错在搬运。
TEST(TypesTest, ChanAFromTxnCarriesParam) {
  Txn t;
  t.opcode  = OpA::ArithmeticData;
  t.param   = static_cast<uint8_t>(AriOp::ADD);
  t.address = 0x1000;
  t.size    = 2;
  t.source  = 3;
  t.data    = 0x11223344ull;
  t.mask    = active_mask(LinkParams{}, 0x1000, 2);

  ChanA a;
  a.from_txn(t);
  EXPECT_EQ(a.param,   static_cast<uint8_t>(AriOp::ADD));
  EXPECT_EQ(a.opcode,  OpA::ArithmeticData);
  EXPECT_EQ(a.size,    2);
  EXPECT_EQ(a.source,  3u);
  EXPECT_EQ(a.address, 0x1000ull);
  EXPECT_EQ(a.data,    0x11223344ull);
}

TEST(TypesTest, ChanAToTxnCarriesParam) {
  ChanA a;
  a.opcode  = OpA::Intent;
  a.param   = static_cast<uint8_t>(HintOp::PrefetchWrite);
  a.address = 0x1008;
  a.size    = 3;
  a.source  = 5;

  const Txn t = a.to_txn();
  EXPECT_EQ(t.param,  static_cast<uint8_t>(HintOp::PrefetchWrite));
  EXPECT_EQ(t.opcode, OpA::Intent);
  EXPECT_EQ(t.size,   3);
  EXPECT_EQ(t.source, 5u);
}
