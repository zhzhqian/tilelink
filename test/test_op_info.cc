#include <gtest/gtest.h>

#include <cstring>

#include "op_info.h"
#include "tl/types.h"

namespace tl {

// ---- Level 的序 ----

TEST(OpInfoTest, LevelNoneIsLargestEnumerator) {
  // static_assert 的运行时镜像。level_allows() 的正确性依赖这个序。
  EXPECT_GT(static_cast<uint8_t>(Level::None), static_cast<uint8_t>(Level::C));
}

TEST(OpInfoTest, LevelAllowsGatesByConformanceLevel) {
  EXPECT_TRUE (level_allows(Level::UL, Level::UL));
  EXPECT_TRUE (level_allows(Level::UL, Level::UH));
  EXPECT_FALSE(level_allows(Level::UH, Level::UL));   // UH opcode 在 UL 链路上非法
  EXPECT_TRUE (level_allows(Level::UH, Level::UH));
  EXPECT_FALSE(level_allows(Level::C,  Level::UH));   // TL-C 在 UH 下仍非法
  EXPECT_FALSE(level_allows(Level::None, Level::UL)); // 未分配编码永远非法
  EXPECT_FALSE(level_allows(Level::None, Level::C));
}

// ---- 表内容 vs Table 12 / 13 / 15 ----

TEST(OpInfoTest, AInfoMatchesTable13ForUlAndUh) {
  struct Row { uint8_t op; const char* name; Level lv; bool data;
               uint8_t pmax; OpD rsp; };
  const Row want[] = {
    {0, "PutFull", Level::UL, true,  0, OpD::AccessAck},
    {1, "PutPart", Level::UL, true,  0, OpD::AccessAck},
    {2, "AriData", Level::UH, true,  4, OpD::AccessAckData},
    {3, "LogData", Level::UH, true,  3, OpD::AccessAckData},
    {4, "Get",     Level::UL, false, 0, OpD::AccessAckData},
    {5, "Intent",  Level::UH, false, 1, OpD::HintAck},
  };
  for (const Row& r : want) {
    SCOPED_TRACE("a_opcode=" + std::to_string(r.op));
    const AOpInfo& i = kAInfo[r.op];
    EXPECT_STREQ(i.name, r.name);
    EXPECT_EQ(i.level, r.lv);
    EXPECT_EQ(i.carries_data, r.data);
    EXPECT_EQ(i.param_max, r.pmax);
    EXPECT_EQ(i.response, r.rsp);
  }
}

TEST(OpInfoTest, DInfoMatchesTable13ForUlAndUh) {
  struct Row { uint8_t op; const char* name; Level lv; bool data; };
  const Row want[] = {
    {0, "Ack",     Level::UL, false},
    {1, "AckDat",  Level::UL, true },
    {2, "HintAck", Level::UH, false},
  };
  for (const Row& r : want) {
    SCOPED_TRACE("d_opcode=" + std::to_string(r.op));
    const DOpInfo& i = kDInfo[r.op];
    EXPECT_STREQ(i.name, r.name);
    EXPECT_EQ(i.level, r.lv);
    EXPECT_EQ(i.carries_data, r.data);
    EXPECT_EQ(i.param_max, 0);  // d_param 在 UL/UH 下恒 0（Table 19/20/28）
  }
}

TEST(OpInfoTest, TlcRowsAreMarkedC) {
  // 只断言 level。这些行的 response 等字段是占位——AcquireBlock 的响应是
  // Grant / GrantData，而 OpD 还没有这两个枚举子可填。断言占位值会把它固化成规格。
  EXPECT_EQ(kAInfo[6].level, Level::C);
  EXPECT_EQ(kAInfo[7].level, Level::C);
  EXPECT_EQ(kDInfo[4].level, Level::C);
  EXPECT_EQ(kDInfo[5].level, Level::C);
  EXPECT_EQ(kDInfo[6].level, Level::C);
}

TEST(OpInfoTest, UnassignedDOpcodesAreNone) {
  // Table 13：D 通道只有 0,1,2,4,5,6，3 与 7 未分配。
  EXPECT_EQ(kDInfo[3].level, Level::None);
  EXPECT_EQ(kDInfo[7].level, Level::None);
}

TEST(OpInfoTest, PairingIsTotalWithinUh) {
  // 每个 level <= UH 的 A opcode 都必须有一个 level <= UH 的强制响应。
  // 少了这条，一个 response 填错成 TL-C 消息的表项会让 kDPairing 永远报违规。
  for (uint8_t op = 0; op < 8; ++op) {
    if (!level_allows(kAInfo[op].level, Level::UH)) continue;
    SCOPED_TRACE("a_opcode=" + std::to_string(op));
    const uint8_t r = static_cast<uint8_t>(kAInfo[op].response);
    ASSERT_LT(r, 8u);
    EXPECT_TRUE(level_allows(kDInfo[r].level, Level::UH));
  }
}

// ---- 波形列宽前提 ----

TEST(OpInfoTest, NamesFitWaveformColumns) {
  // waveform() 用 %-8s / %-7s 打这两列。名字超宽会让 valid 与 invalid 两种行
  // 错位，而那份转储的唯一用途就是被人眼扫读。
  for (uint8_t op = 0; op < 8; ++op) {
    SCOPED_TRACE("opcode=" + std::to_string(op));
    EXPECT_LE(std::strlen(kAInfo[op].name), 8u);
    EXPECT_LE(std::strlen(kDInfo[op].name), 7u);
  }
}

// ---- corrupt_rule 列 ----

TEST(OpInfoTest, CorruptRuleSetExactlyForNoDataUhAndUlMessages) {
  // 带数据的消息 corrupt 合法，故 corrupt_rule 必须是 nullptr；不带数据的
  // UL/UH 消息必须各自指向自己 Table 出处的规则。
  EXPECT_EQ(kAInfo[0].corrupt_rule, nullptr);              // PutFullData
  EXPECT_EQ(kAInfo[1].corrupt_rule, nullptr);              // PutPartialData
  EXPECT_EQ(kAInfo[2].corrupt_rule, nullptr);              // ArithmeticData
  EXPECT_EQ(kAInfo[3].corrupt_rule, nullptr);              // LogicalData
  EXPECT_STREQ(kAInfo[4].corrupt_rule, rule::kACorruptGet);
  EXPECT_STREQ(kAInfo[5].corrupt_rule, rule::kACorruptIntent);

  EXPECT_STREQ(kDInfo[0].corrupt_rule, rule::kDCorruptAccessAck);
  EXPECT_EQ(kDInfo[1].corrupt_rule, nullptr);              // AccessAckData
  EXPECT_STREQ(kDInfo[2].corrupt_rule, rule::kDCorruptHintAck);
}

}  // namespace tl
