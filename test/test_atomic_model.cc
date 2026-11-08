#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "atomic_model.h"
#include "tl/types.h"

using namespace tl;

namespace {

// 2^size 字节的位宽掩码。**测试自己算一份**，不去复用 atomic_model.cc 里的
// 同名逻辑：参考模型的单测若借用被测者的辅助函数，两边一起错时测试全绿。
uint64_t wmask(uint8_t size) {
  const uint32_t bits = 8u * (1u << size);
  return (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
}

uint64_t ari(uint8_t param, uint8_t size, uint64_t old_val, uint64_t operand) {
  return atomic_apply(OpA::ArithmeticData, param, size, old_val, operand);
}
uint64_t lgc(uint8_t param, uint8_t size, uint64_t old_val, uint64_t operand) {
  return atomic_apply(OpA::LogicalData, param, size, old_val, operand);
}

}  // namespace

TEST(AtomicModelTest, AddWrapsAtWidth) {
  // size=2 -> 4 字节。0xFFFFFFFF + 1 必须回绕成 0，**不得**进位进高 32 位。
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), 2, 0xFFFFFFFFull, 1ull), 0ull);
  // 再要一条非零回绕，否则"永远返回 0"的实现也能通过上一行
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), 2, 0xFFFFFFFFull, 3ull), 2ull);
}

TEST(AtomicModelTest, AddAllSizes) {
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint64_t wm = wmask(size);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), size, wm, 1ull), 0ull);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), size, 1ull, 2ull), 3ull);
    // wm + wm 模 2^bits == wm - 1；进位不得漏到 2^size 字节以外
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), size, wm, wm), wm - 1);
  }
}

TEST(AtomicModelTest, MinMaxSigned) {
  // size=2：0x7FFFFFFF 是最大正数，0x80000000 是最小负数。
  const uint64_t pos = 0x7FFFFFFFull, neg = 0x80000000ull;
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN), 2, pos, neg), neg);
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAX), 2, pos, neg), pos);
  // 交换操作数位置，结论必须不变
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN), 2, neg, pos), neg);
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAX), 2, neg, pos), pos);
}

TEST(AtomicModelTest, MinMaxUnsigned) {
  // **同一对值**，结论与上一条恰好相反：无符号下 0x80000000 更大。
  // 两条并存才能定位错因：拿 64 位无符号比较冒充窄宽有符号比较时，
  // MinMaxSigned 红而本条绿；宽度截断漏了则两条一起红。
  const uint64_t pos = 0x7FFFFFFFull, neg = 0x80000000ull;
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MINU), 2, pos, neg), pos);
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAXU), 2, pos, neg), neg);
}

TEST(AtomicModelTest, MinMaxSignBoundaryPerSize) {
  // 每个 size 的符号位边界：size=0 -> 0x7F/0x80，size=1 -> 0x7FFF/0x8000 …
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint32_t bits = 8u * (1u << size);
    const uint64_t   wm   = wmask(size);
    const uint64_t   neg  = (bits >= 64) ? (1ull << 63) : (1ull << (bits - 1));
    const uint64_t   pos  = neg - 1;   // 该宽度下的最大正数
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN),  size, pos, neg), neg);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAX),  size, pos, neg), pos);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MINU), size, pos, neg), pos);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAXU), size, pos, neg), neg);
    // 全 1 即 -1：有符号下比任何数都小，无符号下比任何数都大
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN),  size, wm, 0ull), wm);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAXU), size, wm, 0ull), wm);
  }
}

TEST(AtomicModelTest, MinMaxEqualOperands) {
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint64_t v = 0x5A5A5A5A5A5A5A5Aull & wmask(size);
    for (AriOp op : {AriOp::MIN, AriOp::MAX, AriOp::MINU, AriOp::MAXU}) {
      SCOPED_TRACE("param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(ari(static_cast<uint8_t>(op), size, v, v), v);
    }
  }
}

TEST(AtomicModelTest, LogicalXorOrAnd) {
  const uint64_t a = 0xF0F0F0F0F0F0F0F0ull, b = 0xFF00FF00FF00FF00ull;
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint64_t wm = wmask(size);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::XOR), size, a, b), (a ^ b) & wm);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::OR),  size, a, b), (a | b) & wm);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::AND), size, a, b), (a & b) & wm);
    // 全 0 / 全 1 边界
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::OR),  size, 0ull, wm), wm);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::AND), size, wm, 0ull), 0ull);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::XOR), size, wm, wm), 0ull);
  }
}

TEST(AtomicModelTest, SwapIgnoresOldValue) {
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint64_t wm = wmask(size);
    const uint64_t b  = 0x0123456789ABCDEFull & wm;
    // 三个截然不同的旧值，写回值必须都等于 operand。
    // 三个元素都写成 uint64_t：本平台 uint64_t 是 unsigned long，混进一个
    // unsigned long long 字面量会让 initializer_list 的类型推导失败。
    for (uint64_t a : {uint64_t{0}, wm, static_cast<uint64_t>(0x5A5A5A5A5A5A5A5Aull) & wm}) {
      EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::SWAP), size, a, b), b);
    }
  }
}

TEST(AtomicModelTest, HighOperandBitsIgnored) {
  // Table 22："Any byte of a_data that is not masked by a_mask is ignored"。
  // 高于 2^size 的输入位不得影响结果 —— 这是**函数自身的性质**，不是调用方的义务。
  for (uint8_t size = 0; size < 3; ++size) {   // size=3 时无"高位"可言
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint64_t wm   = wmask(size);
    const uint64_t dirt = ~wm;                   // 全部高位置 1
    const uint64_t a = 0x12ull & wm, b = 0x34ull & wm;
    for (AriOp op : {AriOp::MIN, AriOp::MAX, AriOp::MINU, AriOp::MAXU,
                     AriOp::ADD}) {
      const uint8_t p = static_cast<uint8_t>(op);
      SCOPED_TRACE("ari param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(ari(p, size, a | dirt, b), ari(p, size, a, b));
      EXPECT_EQ(ari(p, size, a, b | dirt), ari(p, size, a, b));
    }
    for (LogOp op : {LogOp::XOR, LogOp::OR, LogOp::AND, LogOp::SWAP}) {
      const uint8_t p = static_cast<uint8_t>(op);
      SCOPED_TRACE("log param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(lgc(p, size, a | dirt, b), lgc(p, size, a, b));
      EXPECT_EQ(lgc(p, size, a, b | dirt), lgc(p, size, a, b));
    }
  }
}

TEST(AtomicModelTest, ResultHighBytesAreZero) {
  // 右对齐契约：返回值中 >= 2^size 的字节恒 0。scoreboard 会把返回值直接
  // 左移 8*off 写回内存，高位有残留就会污染相邻 byte lane。
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint64_t wm = wmask(size);
    const uint64_t a = 0xFEDCBA9876543210ull & wm;
    const uint64_t b = 0x0123456789ABCDEFull & wm;
    for (AriOp op : {AriOp::MIN, AriOp::MAX, AriOp::MINU, AriOp::MAXU,
                     AriOp::ADD}) {
      SCOPED_TRACE("ari param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(ari(static_cast<uint8_t>(op), size, a, b) & ~wm, 0ull);
    }
    for (LogOp op : {LogOp::XOR, LogOp::OR, LogOp::AND, LogOp::SWAP}) {
      SCOPED_TRACE("log param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(lgc(static_cast<uint8_t>(op), size, a, b) & ~wm, 0ull);
    }
  }
}

#ifndef NDEBUG
TEST(AtomicModelDeathTest, IllegalParamAborts) {
  // Table 23 只到 4、Table 25 只到 3。越界 param 选择响亮崩掉而非静默返回 0：
  // 静默返回会让一条本该被 monitor 报 A_PARAM_RANGE 的用例在 scoreboard 侧
  // 悄悄"比对通过"，正是本仓库 assert 策略要消灭的静默假绿。
  EXPECT_DEATH(ari(5, 2, 0ull, 0ull), "ArithmeticData");
  EXPECT_DEATH(lgc(4, 2, 0ull, 0ull), "LogicalData");
}
#endif  // NDEBUG
