#pragma once

namespace tl {

// 规则文本以稳定的短 id 开头，便于测试用 EXPECT_STREQ 精确比对。
//
// 本文件从 monitor.h 独立出来，是为了打破 monitor.h -> op_info.h -> rule:: 的
// 循环包含：op_info.h 的 corrupt_rule 列需要引用这些常量，而 monitor.h 需要
// 包含 op_info.h。依赖方向现在是 monitor.h -> op_info.h -> rules.h。
//
// monitor.h 仍然包含本文件，所以既有测试里的 `rule::kX` 无需任何改动。
namespace rule {
inline constexpr const char* kAOpcode =
    "A_OPCODE Table 12/13: TL-UL a_opcode must be 0 (PutFullData), "
    "1 (PutPartialData) or 4 (Get)";
inline constexpr const char* kAParam =
    "A_PARAM Table 16-18: a_param is reserved and must be 0";
inline constexpr const char* kASize =
    "A_SIZE §7.2.1-3: in TL-UL, a_size cannot be larger than the width of "
    "the physical data bus";
inline constexpr const char* kASource =
    "A_SOURCE §6.4: a_source exceeds the link source id width";
inline constexpr const char* kASourceUnique =
    "A_SOURCE_UNIQUE §6.4: each outstanding request identifier must be unique; "
    "the id is still outstanding on the cycle its response is received";
inline constexpr const char* kAAddrAlign =
    "A_ADDR_ALIGN Table 6 / §4.5: a_address must be aligned to a_size";
inline constexpr const char* kAMaskExact =
    "A_MASK_EXACT §4.5 / §7.2.1-2: for all messages other than PutPartialData, "
    "mask must be HIGH on every active byte lane and LOW elsewhere";
inline constexpr const char* kAMaskSubset =
    "A_MASK_SUBSET §7.2.3: PutPartialData mask bits must be contained within "
    "an aligned region of a_size";
inline constexpr const char* kACorruptGet =
    "A_CORRUPT_GET Table 16 / §7.2.1: a_corrupt is reserved and must be 0 "
    "for Get";
inline constexpr const char* kDOpcode =
    "D_OPCODE Table 12: TL-UL d_opcode must be 0 (AccessAck) or "
    "1 (AccessAckData)";
inline constexpr const char* kDParam =
    "D_PARAM Table 19/20: d_param is reserved and must be 0";
inline constexpr const char* kDSourceEcho =
    "D_SOURCE_ECHO §6.4 / §5.1: d_source must echo the a_source of an "
    "outstanding request; it is illegal to receive a response without "
    "receiving the request";
inline constexpr const char* kDPairing =
    "D_PAIRING Table 15: Get must be answered with AccessAckData and "
    "PutFullData/PutPartialData with AccessAck; these are the only responses "
    "possible";
inline constexpr const char* kDSize =
    "D_SIZE §7.2.4/5: in a request/response message pair, d_size and a_size "
    "must always correspond";
inline constexpr const char* kDCorruptAccessAck =
    "D_CORRUPT_ACCESSACK Table 19: d_corrupt is reserved and must be 0 for "
    "AccessAck, unconditionally (denied is not an exception)";
inline constexpr const char* kDDeniedNeedsCorrupt =
    "D_DENIED_NEEDS_CORRUPT §7.2.5 / §4.4: if d_denied is HIGH on a response "
    "carrying data then d_corrupt must also be HIGH";
inline constexpr const char* kDBeforeRequest =
    "D_BEFORE_REQUEST §4.2: the response may be valid on the same cycle as the "
    "request, but not before";
inline constexpr const char* kDStall =
    "D_STALL §5 rule 3: a master must eventually accept a presented D beat; "
    "the rule-3 exemption requires a higher-priority message in flight, and "
    "the master's D receive side has none in TL-UL";
inline constexpr const char* kNoProgress =
    "NO_PROGRESS §5 forward progress: agents must eventually answer a received "
    "request message";
inline constexpr const char* kAStall =
    "A_STALL §5 rule 3i: a slave must eventually accept a presented A beat; "
    "the rule-3 exemption requires a higher-priority message in flight or "
    "unanswered, i.e. a non-empty outstanding table";

// ---- TL-UH 新增 ----
inline constexpr const char* kACorruptIntent =
    "A_CORRUPT_INTENT Table 26: a_corrupt is reserved and must be 0 for Intent";
inline constexpr const char* kDCorruptHintAck =
    "D_CORRUPT_HINTACK Table 28: d_corrupt is reserved and must be 0 for "
    "HintAck, unconditionally (denied is not an exception)";
inline constexpr const char* kAParamRange =
    "A_PARAM_RANGE Table 23/25/27: a_param is outside the opcode's parameter "
    "namespace (ArithmeticData 0..4, LogicalData 0..3, Intent 0..1)";
}  // namespace rule
}  // namespace tl
