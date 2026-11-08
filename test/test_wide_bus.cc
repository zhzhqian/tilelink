// R0（Beat 加宽）自己的用例。
//
// 存在的理由：既有 545 条全部跑在 w = 8 上，它们证明的是「加宽没有让旧行为变
// 样」，**不是**「加宽真的能用」。少了这个文件，w = 64 这条路径要等到 cache 工程
// R1 才第一次被执行 —— 那时 L1/L2 的 DUT 也是新的，一个失败分不清是载荷类型的
// 锅还是 cache 状态机的锅。
//
// 分两层：
//   1. types.h 的新原语（Beat / mask_t / full_mask / active_mask /
//      address_align）。这些是纯函数，能精确钉住 UB 分支（bytes == 64）。
//   2. 一条 w = 64 的真 master + 真 slave 端到端链路。它同时把 monitor 的
//      A_MASK_EXACT（64 位掩码）、scoreboard 的逐字节比对、波形的 data 列
//      渲染、master 自算 mask 全部走一遍 —— 这些组件在 w = 8 下的表现证明不了
//      64 lane 的正确性（`1u << 32` 那一类 UB 恰好只在宽链路上发作）。

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "beat_fmt.h"
#include "tb.h"
#include "tl/types.h"

namespace tl {
namespace {

LinkParams wide_params() {
  LinkParams p;
  p.w = 64;  // = Beat::kBytes，line == beat（决定 D1）
  p.o = 4;
  p.level = Level::UL;
  return p;
}

// 可复现的 line 内容：第 i 字节 = i ^ salt。逐字节不同，于是任何 lane 错位都
// 会在比对里显形（拿 beat_fill 那种全同字节填充会把「移位错了一位」藏起来）。
Beat line_pattern(uint8_t salt) {
  Beat b;
  for (uint32_t i = 0; i < Beat::kBytes; ++i)
    b[i] = static_cast<uint8_t>(i ^ salt);
  return b;
}

}  // namespace

// ---------------- 第 1 层：types.h 的新原语 ----------------

TEST(WideBusTypesTest, BeatImplicitCtorFillsLowEightBytesAndZeroesTheRest) {
  const Beat b = 0x1122334455667788ull;
  EXPECT_EQ(b[0], 0x88);  // little-endian（§4.5）
  EXPECT_EQ(b[7], 0x11);
  for (uint32_t i = 8; i < Beat::kBytes; ++i) {
    EXPECT_EQ(b[i], 0u) << "byte " << i
                        << " must be zero: operator== 比全部 64 字节，"
                           "高位残留会让 w = 8 的比对无故失配";
  }
}

TEST(WideBusTypesTest, BeatEqualityComparesEveryByteNotJustTheLowEight) {
  Beat x = 0x1122334455667788ull;
  Beat y = 0x1122334455667788ull;
  ASSERT_EQ(x, y);
  y[40] = 1;  // 只有低 8 字节视图看不见的位置
  EXPECT_NE(x, y) << "只比低 8 字节的 operator== 会让 64B line 的失配静默通过";
}

TEST(WideBusTypesTest, BeatU64RoundTripsAtEveryEightByteOffset) {
  for (uint32_t off = 0; off + 8 <= Beat::kBytes; off += 8) {
    Beat b;
    beat_set_u64(b, off, 8, 0xDEADBEEFCAFEBABEull);
    EXPECT_EQ(beat_get_u64(b, off, 8), 0xDEADBEEFCAFEBABEull) << "off=" << off;
    // 其余字节不受影响
    for (uint32_t i = 0; i < Beat::kBytes; ++i) {
      if (i < off || i >= off + 8) EXPECT_EQ(b[i], 0u) << "off=" << off << " i=" << i;
    }
  }
}

TEST(WideBusTypesTest, BeatGetU64TakesOnlyTheRequestedBytes) {
  const Beat b = line_pattern(0);
  // 低 2 字节：0x00, 0x01 -> little-endian 0x0100
  EXPECT_EQ(beat_get_u64(b, 0, 2), 0x0100ull);
  // 偏移 56 的 8 字节（w=64 下 lane 56..63 是合法 active 区间）
  EXPECT_EQ(beat_get_u64(b, 56, 8), 0x3F3E3D3C3B3A3938ull);
}

TEST(WideBusTypesTest, FullMaskCoversEveryLaneAtSixtyFourBytes) {
  const LinkParams p = wide_params();
  EXPECT_EQ(full_mask(p), ~mask_t{0})
      << "w == 64 必须单独走一支：(1 << 64) 是 UB";
  LinkParams p8;
  EXPECT_EQ(full_mask(p8), 0xFFull) << "w = 8 的取值不得变（既有用例的判据）";
}

TEST(WideBusTypesTest, ActiveMaskHandlesTheFullLineWithoutShiftOverflow) {
  const LinkParams p = wide_params();
  ASSERT_EQ(p.max_size(), 6);
  // 整 line：bytes == 64，正是 `1 << bytes` 的 UB 分支
  EXPECT_EQ(active_mask(p, 0x1000, 6), ~mask_t{0});
  // 半 line（32B）在两个对齐位置上
  EXPECT_EQ(active_mask(p, 0x1000, 5), 0x00000000FFFFFFFFull);
  EXPECT_EQ(active_mask(p, 0x1020, 5), 0xFFFFFFFF00000000ull);
  // 8B 访问落在最高的那一组 lane —— 加宽前这个位置根本不存在
  EXPECT_EQ(active_mask(p, 0x1038, 3), 0xFF00000000000000ull);
  // 单字节
  EXPECT_EQ(active_mask(p, 0x103F, 0), 0x8000000000000000ull);
}

TEST(WideBusTypesTest, AddressAlignFollowsBusWidthNotSizeofBeat) {
  const LinkParams p64 = wide_params();
  LinkParams p8;
  // 同一个地址，两条链路上的 line 起点不同。加宽前这个函数取的是
  // sizeof(ChanA::data)，于是 w = 8 的链路也会被按 64B 对齐（静默变行为）。
  EXPECT_EQ(address_align(p8, 0x1038), 0x1038ull);
  EXPECT_EQ(address_align(p64, 0x1038), 0x1000ull);
  EXPECT_EQ(address_align(p64, 0x103F), 0x1000ull);
  EXPECT_EQ(address_align(p64, 0x1040), 0x1040ull);
}

TEST(WideBusTypesTest, BeatFillOnlyTouchesTheBusWidth) {
  LinkParams p8;
  const Beat b = beat_fill(p8, 0xAB);
  for (uint32_t i = 0; i < 8; ++i) EXPECT_EQ(b[i], 0xAB) << "i=" << i;
  for (uint32_t i = 8; i < Beat::kBytes; ++i)
    EXPECT_EQ(b[i], 0u) << "i=" << i << "：填到 w 之外会破坏 Beat 的不变式";
}

TEST(WideBusTypesTest, WaveFieldKeepsTheNarrowFormatAndFingerprintsTheWideOne) {
  const Beat b = line_pattern(0);
  // w <= 8：与加宽前的 `0x%016llx` 逐字符相同（既有 362 份波形是 diff 基线）
  EXPECT_EQ(beat_wave_field(b, 8), "0x0706050403020100");
  EXPECT_EQ(beat_wave_width(8), 18u);
  // w > 8：首 8B + 全拍指纹，且指纹对第 40 字节的变化敏感
  const std::string wide = beat_wave_field(b, 64);
  EXPECT_EQ(wide.size(), beat_wave_width(64));
  Beat b2 = b;
  b2[40] ^= 0xFF;
  EXPECT_EQ(beat_wave_field(b2, 64).substr(0, 18), wide.substr(0, 18))
      << "首 8B 不该变";
  EXPECT_NE(beat_wave_field(b2, 64), wide)
      << "指纹必须对任何字节的变化敏感，否则波形 diff 会漏掉 line 尾部的错";
}

// ---------------- 第 2 层：w = 64 的端到端链路 ----------------

class WideBusTb : public TlTb {
 protected:
  void SetUp() override { build(wide_params(), /*latency_n=*/1, /*depth=*/1); }
};

TEST_F(WideBusTb, PutFullLineThenGetItBack) {
  const Beat line = line_pattern(0x5A);
  Txn put;
  put.opcode = OpA::PutFullData;
  put.address = 0x1000;
  put.size = 6;  // 整条 64B line 一拍
  put.data = line;
  ASSERT_NE(push(put), kRejectedTxn);

  Txn get;
  get.opcode = OpA::Get;
  get.address = 0x1000;
  get.size = 6;
  ASSERT_NE(push(get), kRejectedTxn);

  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  ASSERT_EQ(master_->done().size(), 2u);
  // scoreboard 已经逐字节比过（TearDown 断言 mismatches 为空）；这里再直接断言
  // 一次整拍相等，把「64 字节都对」写成用例自己的判据。
  EXPECT_EQ(master_->done()[1].data, line) << waveform();
}

TEST_F(WideBusTb, MasterComputesTheSixtyFourLaneMaskItself) {
  // master 必须自算 a_mask = active_mask（义务 2）。w = 64 时那是一个 64 位值，
  // 而 monitor 的 A_MASK_EXACT 会逐位比 —— 任何 32 位截断都会在这里报违规。
  Txn put;
  put.opcode = OpA::PutFullData;
  put.address = 0x1000;
  put.size = 6;
  put.data = line_pattern(1);
  ASSERT_NE(push(put), kRejectedTxn);
  run(1);  // A 握手发生在第 0 拍，第 1 拍能看到 monitor 的采样结果
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  EXPECT_TRUE(mon_->violations().empty()) << violations_report() << waveform();
}

TEST_F(WideBusTb, PartialWritesTouchOnlyTheirOwnLanesAcrossTheWholeLine) {
  // 八个 8B 写，各自落在 line 的一段；再整条读回。任何 lane 错位（尤其
  // `1u << lane` 在 lane >= 32 上的 UB）都会让某一段读回错值。
  for (uint32_t k = 0; k < 8; ++k) {
    Txn put;
    put.opcode = OpA::PutFullData;
    put.address = 0x1000 + k * 8;
    put.size = 3;
    // 每段一个不同的 64 位值，且**按线上位置就位**（§4.5：lane = addr & (w-1)）
    Beat d;
    beat_set_u64(d, k * 8, 8, 0x1100ull * (k + 1) + k);
    put.data = d;
    ASSERT_NE(push(put), kRejectedTxn) << "k=" << k;
  }
  ASSERT_TRUE(run_until_idle(400)) << deadlock_report();

  Txn get;
  get.opcode = OpA::Get;
  get.address = 0x1000;
  get.size = 6;
  ASSERT_NE(push(get), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();

  const Beat& got = master_->done().back().data;
  for (uint32_t k = 0; k < 8; ++k) {
    EXPECT_EQ(beat_get_u64(got, k * 8, 8), 0x1100ull * (k + 1) + k)
        << "段 k=" << k << " 的 lane 搬运错了" << waveform();
  }
}

// atomic 需要 UH 链路（Table 12：opcode 2/3/5 由 TL-UH 引入），故单独一个
// fixture —— push() 在 level = UL 上会正确地拒掉它们。
class WideBusUhTb : public TlTb {
 protected:
  void SetUp() override {
    LinkParams p = wide_params();
    p.level = Level::UH;
    build(p, /*latency_n=*/1, /*depth=*/1);
  }
};

TEST_F(WideBusUhTb, EightByteAtomicAtTheHighestLaneGroup) {
  // 加宽之后 atomic 的操作数可以坐在第 56 字节 —— 一个 uint64_t 装不下「整拍 +
  // 位置」，所以 lane 搬运被移出了 ALU（slave.h atomic_apply 的右对齐契约）。
  // 这条用例走的正是那条新路径：off = 56。
  Beat init;
  beat_set_u64(init, 56, 8, 0x0000000000000007ull);
  Txn seed;
  seed.opcode = OpA::PutFullData;
  seed.address = 0x1038;
  seed.size = 3;
  seed.data = init;
  ASSERT_NE(push(seed), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();

  Txn add;
  add.opcode = OpA::ArithmeticData;
  add.param = static_cast<uint8_t>(AriOp::ADD);
  add.address = 0x1038;
  add.size = 3;
  Beat operand;
  beat_set_u64(operand, 56, 8, 0x35ull);
  add.data = operand;
  ASSERT_NE(push(add), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();

  // 响应带**旧值**（§8.2.1），就位在 lane 56..63
  EXPECT_EQ(beat_get_u64(master_->done().back().data, 56, 8), 0x07ull)
      << waveform();

  Txn get;
  get.opcode = OpA::Get;
  get.address = 0x1038;
  get.size = 3;
  ASSERT_NE(push(get), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  EXPECT_EQ(beat_get_u64(master_->done().back().data, 56, 8), 0x3Cull)
      << "7 + 0x35 = 0x3C" << waveform();
}

TEST_F(WideBusUhTb, FullLineAtomicIsDeniedNotUndefined) {
  // size = 6 的 atomic 在 w = 64 的链路上是**协议合法**的，但两边的 ALU 都只做
  // 到 8 字节。DUT 必须回 denied（TlSlave::kMaxAtomicSize），而不是崩、也不是
  // 算出截断结果。scoreboard 镜像着同一条上界，所以这条用例是**正向**的：
  // TearDown 会断言零违规、零失配。
  Beat operand = beat_fill(p_, 0x11);
  Txn add;
  add.opcode = OpA::ArithmeticData;
  add.param = static_cast<uint8_t>(AriOp::ADD);
  add.address = 0x1000;
  add.size = 6;
  add.data = operand;
  ASSERT_NE(push(add), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();

  ASSERT_EQ(master_->done().size(), 1u);
  const Rsp& r = master_->done()[0];
  EXPECT_TRUE(r.denied) << waveform();
  // §7.2.5：带数据的响应被拒时必须 corrupt=1
  EXPECT_TRUE(r.corrupt) << waveform();
  EXPECT_EQ(r.opcode, OpD::AccessAckData) << "不得降级成 AccessAck（Table 15）";

  // §4.4：被拒操作不得改变内存
  Txn get;
  get.opcode = OpA::Get;
  get.address = 0x1000;
  get.size = 6;
  ASSERT_NE(push(get), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  EXPECT_EQ(master_->done().back().data, Beat{})
      << "内存本该还是初值 0" << waveform();
}

}  // namespace tl
