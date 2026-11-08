#pragma once

#include <cstdint>
#include <string>

#include "tl/types.h"

namespace tl {

// Beat 的诊断格式化。**testbench-only**，刻意不放进 include/tl/：
// DUT 只需要 Beat 的语义（字节 + 比较），不需要知道怎么把它印成字符串；
// 而 types.h 是每个 TU 都要过一遍的头，为一个诊断函数把 <string> 拉进去不值。
//
// 三个使用者，三种需求：
//   * monitor 的波形 data 列 —— 一行一拍是硬约束，w > 8 时印不下 64 字节
//   * coh_checker 的 COH_GRANT_FRESH 诊断 —— 要能看出"新鲜度基准"差在哪
//   * scoreboard 的逐字节 diff —— 它自己按 lane 印，不用这里的函数

// 低 nbytes 字节的十六进制，**高位在左**（与 0x%016llx 的观感一致，而不是内存序）。
// nbytes 上限是 Beat::kBytes。
std::string beat_hex(const Beat& x, uint32_t nbytes);

// 全 64 字节的 8 位十六进制指纹（FNV-1a 折叠到 32 位）。
//
// 存在的理由是波形的行宽：w = 64 时整拍是 128 个十六进制字符，一行一拍就没法看
// 了（而"一行一拍"正是跨 link 紧凑图定位"第几拍开始不对"的依据）。于是 data 列
// 印「首 8 字节 + 全拍指纹」：前者让常见的窄访问与加宽前逐字符一致，后者保证
// **任何**字节的变化都会让这一列变化 —— 可以直接 diff 两次运行的波形文件。
//
// 指纹不是校验和，碰撞是可能的；要看具体字节差异去读 scoreboard 的逐字节 diff
// （那是它的职责）。选 FNV-1a 是因为它够短、无依赖、且对单字节变化敏感。
std::string beat_hash8(const Beat& x);

// 波形 data 列的完整渲染。w <= 8 时**逐字符等于**加宽前的 `0x%016llx`
// （既有波形文件仍可作 diff 基线）；w > 8 时是 `0x<首 8B>+<hash8>`。
std::string beat_wave_field(const Beat& x, uint32_t w);

// 上面那个字段的固定宽度（用于 valid == 0 那些行的占位对齐）。
uint32_t beat_wave_width(uint32_t w);

// gtest 的失败信息走这里。没有它，EXPECT_EQ 失败时打的是「64-byte object
// <XX-XX-...>」—— 信息没丢，但 w = 8 的用例本来能看到一个整数。
std::ostream& operator<<(std::ostream& os, const Beat& x);

}  // namespace tl
