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

// ---- 多 master / xbar 新增（设计文档 §5.2；规则文本前缀 XBAR_*）----
inline constexpr const char* kXbarAPayload =
    "XBAR_A_PAYLOAD implementation convention: downstream A beat must equal "
    "the corresponding upstream A beat field-by-field except a_source";
inline constexpr const char* kXbarASourceMap =
    "XBAR_A_SOURCE_MAP implementation convention: down_source must equal "
    "(link_id << up.o) | up_source";
inline constexpr const char* kXbarANoInvent =
    "XBAR_A_NO_INVENT §5.1: every downstream A handshake must correspond to "
    "an upstream beat already handed over and not yet forwarded";
inline constexpr const char* kXbarANoDrop =
    "XBAR_A_NO_DROP §5 rule 2: an upstream A beat handed over to the xbar "
    "must appear on the downstream link within a bounded number of cycles";
inline constexpr const char* kXbarAStall =
    "XBAR_A_STALL §5 rule 3i / §5.2: while the downstream link has no "
    "unanswered request and the xbar holds no accepted-but-unforwarded beat, "
    "it must not keep rejecting a presented A beat";
inline constexpr const char* kXbarDRoute =
    "XBAR_D_ROUTE §6.4 + implementation convention: a downstream D beat must "
    "be forwarded to the upstream link d_source >> up.o";
inline constexpr const char* kXbarDPayload =
    "XBAR_D_PAYLOAD implementation convention: upstream D beat must equal the "
    "corresponding downstream D beat field-by-field except d_source";
inline constexpr const char* kXbarDSourceUnmap =
    "XBAR_D_SOURCE_UNMAP implementation convention: upstream d_source must "
    "equal down_d_source & ((1 << up.o) - 1)";
inline constexpr const char* kXbarDNoInvent =
    "XBAR_D_NO_INVENT §5.1: every upstream D beat must correspond to a "
    "downstream D handshake";
inline constexpr const char* kXbarDNoDrop =
    "XBAR_D_NO_DROP §5 rule 2: a downstream D beat handed over to the xbar "
    "must appear on the upstream link within a bounded number of cycles";
inline constexpr const char* kXbarLatencyMin =
    "XBAR_LATENCY_MIN obligation 8b + port protocol (design doc §3.6): "
    "upstream d_cycle >= upstream a_cycle + 2 (pure-spec lower bound is +1; "
    "the registered-A forwarding convention makes it +2)";

// ---- TL-C 新增（设计文档 2026-08-11-tl-c-design.md §7）----
// monitor 线级规则
inline constexpr const char* kBOpcode =
    "B_OPCODE Table 12 / §9.5: b_opcode must be 6 (ProbeBlock) or 7 (ProbePerm); "
    "forwarding UL/UH messages on B is out of scope";
inline constexpr const char* kCOpcode =
    "C_OPCODE Table 12 / §9.5: c_opcode must be 4 (ProbeAck), 5 (ProbeAckData), "
    "6 (Release) or 7 (ReleaseData)";
inline constexpr const char* kBParamCap =
    "B_PARAM_CAP Table 34/35: b_param must select from the Cap category "
    "(toT=0, toB=1, toN=2)";
inline constexpr const char* kCParamShrinkReport =
    "C_PARAM_SHRINK_REPORT Table 36/37/41/42: c_param must select from the "
    "Shrink or Report categories (0..5)";
inline constexpr const char* kAParamGrow =
    "A_PARAM_GROW Table 32/33: a_param of an Acquire must select from the Grow "
    "category (NtoB=0, NtoT=1, BtoT=2)";
inline constexpr const char* kDParamCap =
    "D_PARAM_CAP Table 38/39: d_param of a Grant/GrantData must select from the "
    "Cap category (toT=0, toB=1, toN=2); ignored when d_denied is HIGH";
inline constexpr const char* kCAcquireMaskFull =
    "C_ACQ_MASK_FULL design doc §3.4 (D3): on a TL-C link, Acquire/Probe/Release "
    "messages are single-beat line transfers: size == max_size(), address 8B "
    "aligned, mask == 0xFF";
inline constexpr const char* kACorruptAcquire =
    "A_CORRUPT_ACQUIRE Table 32/33: a_corrupt is reserved and must be 0 for "
    "AcquireBlock/AcquirePerm";
inline constexpr const char* kDCorruptGrant =
    "D_CORRUPT_GRANT Table 38: d_corrupt is reserved and must be 0 for Grant";
inline constexpr const char* kDCorruptReleaseAck =
    "D_CORRUPT_RELEASEACK Table 43: d_corrupt and d_denied are reserved and "
    "must be 0 for ReleaseAck";
inline constexpr const char* kCCorruptNoData =
    "C_CORRUPT_NODATA Table 36/41: c_corrupt must be 0 for messages without a "
    "data payload (ProbeAck, Release)";
inline constexpr const char* kDReleaseAckReserved =
    "D_RELEASEACK_RESERVED Table 43: d_param and d_denied are reserved and "
    "must be 0 for ReleaseAck";
inline constexpr const char* kBSourceUnique =
    "B_SOURCE_UNIQUE §6.4: the combination of b_source and b_address must be "
    "unique among unanswered Probe requests";
inline constexpr const char* kCSourceUnique =
    "C_SOURCE_UNIQUE §6.4: c_source must be unique among unanswered voluntary "
    "Release requests on a link";
inline constexpr const char* kDSinkUnique =
    "D_SINK_UNIQUE §6.4: d_sink must be unique among unanswered Grant requests";
inline constexpr const char* kCEchoProbe =
    "C_ECHO_PROBE Table 36/37: ProbeAck{,Data} must echo b_size, b_address and "
    "b_source of the Probe it answers";
inline constexpr const char* kDEchoGrant =
    "D_ECHO_GRANT Table 38/39: d_size and d_source of a Grant{,Data} must echo "
    "the a_size and a_source of the Acquire it answers";
inline constexpr const char* kEEchoSink =
    "E_ECHO_SINK Table 40: e_sink must echo the d_sink of an unanswered "
    "Grant{,Data}";
inline constexpr const char* kDEchoReleaseAck =
    "D_ECHO_RELEASEACK Table 43: d_source and d_size of a ReleaseAck must echo "
    "the c_source and c_size of the Release{,Data} it answers";
inline constexpr const char* kBStall =
    "B_STALL §5 rule 3ii: a master must eventually answer a received Probe; "
    "the rule-3 exemption requires a higher-priority message in flight or "
    "unanswered";
inline constexpr const char* kProbeAckStall =
    "PROBEACK_STALL §5 rule 2 / design doc §3.3: after a Probe is accepted, "
    "the ProbeAck{,Data} must be presented within a bounded number of cycles "
    "(registered generation: at least one cycle)";
inline constexpr const char* kGrantAckStall =
    "GRANTACK_STALL §5 rule 2 / §9.2: after a Grant{,Data} is accepted, the "
    "GrantAck must be presented within a bounded number of cycles";
inline constexpr const char* kReleaseAckStall =
    "RELEASEACK_STALL §5 rule 2: after a Release{,Data} is accepted, the "
    "ReleaseAck must be presented within a bounded number of cycles";

// xbar 跨 link 规则（B/C/E）
inline constexpr const char* kXbarBRoute =
    "XBAR_B_ROUTE §9.3.3 + implementation convention: a downstream B beat must "
    "be forwarded to the upstream link b_source >> up.o";
inline constexpr const char* kXbarBPayload =
    "XBAR_B_PAYLOAD implementation convention: upstream B beat must equal the "
    "corresponding downstream B beat field-by-field except b_source";
inline constexpr const char* kXbarBNoInvent =
    "XBAR_B_NO_INVENT §5.1: every upstream B handshake must correspond to a "
    "downstream B beat already handed over and not yet forwarded";
inline constexpr const char* kXbarBNoDrop =
    "XBAR_B_NO_DROP §5 rule 2: a downstream B beat handed over to the xbar must "
    "appear on the upstream link within a bounded number of cycles";
inline constexpr const char* kXbarCSourceMap =
    "XBAR_C_SOURCE_MAP implementation convention: down c_source must equal "
    "(link_id << up.o) | up_c_source, for ProbeAck{,Data} and Release{,Data} "
    "alike";
inline constexpr const char* kXbarCPayload =
    "XBAR_C_PAYLOAD implementation convention: downstream C beat must equal "
    "the corresponding upstream C beat field-by-field except c_source";
inline constexpr const char* kXbarCNoInvent =
    "XBAR_C_NO_INVENT §5.1: every downstream C handshake must correspond to an "
    "upstream C beat already handed over and not yet forwarded";
inline constexpr const char* kXbarCNoDrop =
    "XBAR_C_NO_DROP §5 rule 2: an upstream C beat handed over to the xbar must "
    "appear on the downstream link within a bounded number of cycles";
inline constexpr const char* kXbarENoInvent =
    "XBAR_E_NO_INVENT §5.1: every downstream E handshake must correspond to an "
    "upstream E beat already handed over and not yet forwarded";
inline constexpr const char* kXbarENoDrop =
    "XBAR_E_NO_DROP §5 rule 2: an upstream E beat handed over to the xbar must "
    "appear on the downstream link within a bounded number of cycles";
inline constexpr const char* kXbarEPassthrough =
    "XBAR_E_PASSTHROUGH Table 40 + §6.4: e_sink is in the downstream namespace "
    "and must be forwarded unmodified";

// coh checker 权限规则
inline constexpr const char* kCohPermLegal =
    "COH_PERM_LEGAL Table 31/36/41: the Shrink/Report param of a "
    "ProbeAck{,Data} or Release{,Data} must match the master's current "
    "permissions in the reference table";
inline constexpr const char* kCohGrowLegal =
    "COH_GROW_LEGAL Table 31/32: an Acquire's Grow param must be a genuine "
    "upgrade over the master's current permissions";
inline constexpr const char* kCohGrantMatch =
    "COH_GRANT_MATCH §9.3.7/8: the Grant opcode must match the Acquire "
    "(AcquirePerm never gets GrantData); a denied Grant leaves permissions "
    "unchanged";
inline constexpr const char* kCohWriteUnique =
    "COH_WRITE_UNIQUE §9.1: at most one master may hold Tip permissions on a "
    "line at any time";
inline constexpr const char* kCohRwExcl =
    "COH_RW_EXCL §9.1: while a master holds Tip permissions on a line, every "
    "other master must hold None";
inline constexpr const char* kCohDirtyData =
    "COH_DIRTY_DATA §9.1: only a Tip holder can hold dirty data, so the "
    "from-permission of ProbeAckData/ReleaseData must be T (payload content "
    "is not wire-observable; it is covered end-to-end by COH_GRANT_FRESH)";
inline constexpr const char* kCohGrantFresh =
    "COH_GRANT_FRESH §9.2 (Figure 29): GrantData payload must equal the "
    "freshest value of the line at the Grant handshake";
inline constexpr const char* kCohAcqSerial =
    "COH_ACQ_SERIAL §9.2 + implementation boundary: a master must not issue an "
    "Acquire on a block with a pending Grant, nor a second Acquire before the "
    "first is Granted";
inline constexpr const char* kCohProbeSerial =
    "COH_PROBE_SERIAL §9.2: the manager must not Probe a block with a pending "
    "GrantAck, nor issue a second Probe before the first ProbeAck arrives";
inline constexpr const char* kCohReleaseBlock =
    "COH_RELEASE_BLOCK §9.2: after issuing a Release and before ReleaseAck, a "
    "master must not issue an Acquire, another Release, or a ProbeAck on the "
    "same block";
}  // namespace rule
}  // namespace tl
