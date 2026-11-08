#pragma once

namespace cache {

// cache 层不变式的规则文本（spec §7.2 / 附录 A）。
//
// 三条约定，与 `tb/rules.h` 完全一致（那边踩过的坑不再踩一遍）：
//   1. 文本以**稳定的短 id** 开头，测试用它精确比对。
//   2. 比对一律走 `violations_contain()` 做**文本比较**，不要靠指针相等 ——
//      `inline constexpr const char*` 的字面量不保证跨 TU 合并，还会被就地常量折叠
//      （实测同一规则文本在二进制里有 4 份拷贝）。后果不是漏报而是
//      `EXPECT_FALSE(...)` 恒空绿。
//   3. 独立成一个文件而不是塞进 cache_checker.h：ref_model 与 fixture 都要引用规则名，
//      而它们不该为此包含整个 checker。
//
// 与 `tl::rule` 的分工：那一族是**线级协议**（opcode / param / echo / 看门狗）与
// **一致性语义**（COH_*）；本族是 **cache 层结构**（几何、替换、MSHR、directory/data 分离、
// 回写、时序等式）。一条违规该归哪族的判据很简单：把 cache 换成一个无 tag 的
// 权限表之后规则还成立吗？成立的归 tl::rule，不成立的归这里。
namespace rule {

inline constexpr const char *kWbNoLoss =
    "WB_NO_LOSS spec 4.4: a dirty line must never be dropped silently -- a "
    "dirty L1 victim must be released with ReleaseData, and a dirty L2 victim "
    "must be written back with PutFullData";
inline constexpr const char *kWbSingleOwner =
    "WB_SINGLE_OWNER spec 6.5: L2 must not write a stale line back to DRAM "
    "while an L1 owns the dirty freshest copy";
inline constexpr const char *kMshrNoDup =
    "MSHR_NO_DUP D11: at most one outstanding downstream Acquire per line";
inline constexpr const char *kMshrMerge =
    "MSHR_MERGE D11: a second CPU request to a line with an in-flight MSHR "
    "must merge into it and must not produce a second downstream request";
inline constexpr const char *kOrdSameAddr =
    "ORD_SAME_ADDR D11: requests merged into one MSHR must retire in push "
    "order";
inline constexpr const char *kTimeE1 =
    "TIME_E1 spec 4.2: an L1 hit must retire at accept + l1_hit_latency";
inline constexpr const char *kTimeE2 =
    "TIME_E2 spec 4.2: an L1 miss that hits in L2 must retire at accept + "
    "l1_hit_latency + 1 + l2_hit_latency + 1 (+1 if a victim is evicted)";
inline constexpr const char *kTimeE3 =
    "TIME_E3 spec 4.2: an L1 miss that misses in L2 must retire at accept + "
    "l1_hit_latency + 1 + l2_tag_latency + 1 + dram_latency + 2 (+1 if a "
    "victim is evicted)";
inline constexpr const char *kL2LineSerial =
    "L2_LINE_SERIAL spec 9.2 + D13: L2 must serialize upstream transactions on "
    "one line -- no second Grant on a line before the first GrantAck";
inline constexpr const char *kDeniedNoAlloc =
    "DENIED_NO_ALLOC spec 4.4 + 9.3.7: a denied fetch must not allocate in "
    "either data array, must not change permissions, and must not trigger a "
    "writeback";
// 结构预测与线上实际不符的通用规则。**它不是"某条不变式"，而是参考模型与 DUT 的
// 逐项对照**：命中级别、牺牲者、Grow 参数、该不该发下游请求。单独给一个 id 是因为
// 这类失败的诊断格式统一（期望 vs 实际），而它们的成因各不相同。
inline constexpr const char *kPlanMismatch =
    "PLAN_MISMATCH D8: the wire behaviour differs from the reference model's "
    "prediction (geometry / LRU / MSHR rules are spec, not DUT freedom)";

} // namespace rule
} // namespace cache
