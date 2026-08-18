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
  // Acquire 的 param ∈ Grow（0..2）。response 列只放得下单一值：Table 30 里
  // AcquireBlock 的响应集是 {Grant, GrantData} 两个（有/无数据），此处填
  // GrantData，monitor 的配对检查对 AcquireBlock 必须两个都接受（§9.3.7/8）。
  /*6*/ {"AcqBlock", Level::C, false, 2, rule::kACorruptAcquire, OpD::GrantData},
  /*7*/ {"AcqPerm",  Level::C, false, 2, rule::kACorruptAcquire, OpD::Grant},
};

inline constexpr DOpInfo kDInfo[8] = {
  /*0*/ {"Ack",     Level::UL,   false, 0, rule::kDCorruptAccessAck},
  /*1*/ {"AckDat",  Level::UL,   true,  0, nullptr},
  /*2*/ {"HintAck", Level::UH,   false, 0, rule::kDCorruptHintAck},
  /*3*/ {"-",       Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 3
  // Grant/GrantData 的 d_param ∈ Cap（0..2，2-bit 域）；denied 时 d_param 忽略
  // （§9.3.7），故 monitor 对 denied 的 Grant 不查 param 范围。
  /*4*/ {"Grant",   Level::C,    false, 2, rule::kDCorruptGrant},
  /*5*/ {"GrntDat", Level::C,    true,  2, nullptr},
  /*6*/ {"RelAck",  Level::C,    false, 0, rule::kDCorruptReleaseAck},
  /*7*/ {"-",       Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 7
};

// B / C 通道（TL-C only）。E 无 opcode 域（Table 10），不需要表。
// response 列不存在：B/C 的配对是权限语义（Probe→ProbeAck{,Data}、
// Release→ReleaseAck），由 monitor 的配对逻辑直接表达，不走 OpInfo。
struct BOpInfo {
  const char* name;          // 长度须 <= 8
  Level       level;
  bool        carries_data;  // 恒 false——§9.5 的转发用法不覆盖（设计文档 §2.2）
  uint8_t     param_max;     // param ∈ Cap（0..2）
};

struct COpInfo {
  const char* name;
  Level       level;
  bool        carries_data;  // ProbeAckData / ReleaseData 为 true
  uint8_t     param_max;     // param ∈ Prune ∪ Report（0..5）
  const char* corrupt_rule;  // !carries_data 时 c_corrupt 必须 0 的违规规则
};

inline constexpr BOpInfo kBInfo[8] = {
  /*0..5*/ {"-", Level::None, false, 0},
          {"-", Level::None, false, 0},
          {"-", Level::None, false, 0},
          {"-", Level::None, false, 0},
          {"-", Level::None, false, 0},
          {"-", Level::None, false, 0},
  /*6*/ {"ProbeBlk", Level::C, false, 2},
  /*7*/ {"ProbePrm", Level::C, false, 2},
};

inline constexpr COpInfo kCInfo[8] = {
  /*0..3*/ {"-", Level::None, false, 0, nullptr},
          {"-", Level::None, false, 0, nullptr},
          {"-", Level::None, false, 0, nullptr},
          {"-", Level::None, false, 0, nullptr},
  /*4*/ {"ProbeAck",  Level::C, false, 5, rule::kCCorruptNoData},
  /*5*/ {"ProbeAckD", Level::C, true,  5, nullptr},
  /*6*/ {"Release",   Level::C, false, 5, rule::kCCorruptNoData},
  /*7*/ {"ReleaseD",  Level::C, true,  5, nullptr},
};

}  // namespace tl
