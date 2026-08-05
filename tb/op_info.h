#pragma once

#include <cstdint>

#include "rules.h"
#include "tl/types.h"

namespace tl {

// Table 12 / 13 / 15 与各消息字段表的**唯一真相源**。
//
// monitor 的四组检查（opcode 合法性、响应配对、param 范围、corrupt 保留位）与
// waveform 的名字全部从这里派生。之前这些事实散在 check_a / check_d / waveform
// 三处各自硬编码，waveform 里残留的 "?2" "?3" "?5" 就是它漂掉的证据。
//
// **DUT 不得读本文件。** slave 必须自己硬编码 Table 15 的配对——共用一份表意味着
// 表填错时被测者与参考模型一起错，测试全绿。tb/ 与 src/ 之间的这份重复是刻意的，
// 它就是验证独立性本身。

static_assert(static_cast<uint8_t>(Level::None) > static_cast<uint8_t>(Level::C),
              "Level::None must sort above every real conformance level; "
              "level_allows() relies on it");

// 该 opcode 是否在本链路级别下合法。
inline constexpr bool level_allows(Level op_level, Level link_level) {
  return op_level != Level::None &&
         static_cast<uint8_t>(op_level) <= static_cast<uint8_t>(link_level);
}

struct AOpInfo {
  const char* name;          // 波形用，长度须 <= 8（waveform 的 %-8s）
  Level       level;         // 引入该 opcode 的最低级别；None = 该编码不存在
  bool        carries_data;  // 决定 a_corrupt 是否允许为 1（§4.4）
  uint8_t     param_max;     // a_param 合法上限（含）；0 表示必须为 0
  const char* corrupt_rule;  // !carries_data 时违规该报哪条规则；否则 nullptr
  OpD         response;      // Table 15 强制响应
};

struct DOpInfo {
  const char* name;          // 长度须 <= 7（waveform 的 %-7s）
  Level       level;
  bool        carries_data;
  uint8_t     param_max;
  const char* corrupt_rule;
};

// 索引即 opcode。数组恒为 8 项（opcode 是 3-bit 域），故 kAInfo[op] 对任何
// op <= 7 都安全；**op > 7 必须由调用方先挡掉**，不能靠 & 7 —— 那会把
// opcode 9 别名成 1（PutPartialData）从而漏报违规。
inline constexpr AOpInfo kAInfo[8] = {
  /*0*/ {"PutFull", Level::UL, true,  0, nullptr,               OpD::AccessAck},
  /*1*/ {"PutPart", Level::UL, true,  0, nullptr,               OpD::AccessAck},
  /*2*/ {"AriData", Level::UH, true,  4, nullptr,               OpD::AccessAckData},
  /*3*/ {"LogData", Level::UH, true,  3, nullptr,               OpD::AccessAckData},
  /*4*/ {"Get",     Level::UL, false, 0, rule::kACorruptGet,    OpD::AccessAckData},
  /*5*/ {"Intent",  Level::UH, false, 1, rule::kACorruptIntent, OpD::HintAck},
  // TL-C 两行：level 已足以让本轮判 opcode 6/7 非法，其余字段是占位。
  // response 尤其**不可当真**——AcquireBlock 的响应是 Grant / GrantData，而
  // OpD 里还没有这两个枚举子可填。test_op_info.cc 因此只对这两行断言 level。
  /*6*/ {"AcqBlock", Level::C, false, 0, nullptr,               OpD::AccessAck},
  /*7*/ {"AcqPerm",  Level::C, false, 0, nullptr,               OpD::AccessAck},
};

inline constexpr DOpInfo kDInfo[8] = {
  /*0*/ {"Ack",     Level::UL,   false, 0, rule::kDCorruptAccessAck},
  /*1*/ {"AckDat",  Level::UL,   true,  0, nullptr},
  /*2*/ {"HintAck", Level::UH,   false, 0, rule::kDCorruptHintAck},
  /*3*/ {"-",       Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 3
  /*4*/ {"Grant",   Level::C,    false, 0, nullptr},
  /*5*/ {"GrntDat", Level::C,    true,  0, nullptr},
  /*6*/ {"RelAck",  Level::C,    false, 0, nullptr},
  /*7*/ {"-",       Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 7
};

}  // namespace tl
