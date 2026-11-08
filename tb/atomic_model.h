#pragma once

#include "tl/types.h"

namespace tl {

// Atomic 操作的参考 ALU（Table 23 / 25，§8.2.1-2）。
//
// 返回**写回值**。注意响应回给 master 的是**旧值**，不是这个返回值。
//
// 契约：old_val 与 operand 都已**右对齐到 lane 0**，即只有低 2^size 字节有意义、
// 高位为 0；返回值同样右对齐、高位为 0（ResultHighBytesAreZero 钉着这条）。
// byte lane 的搬运由调用方（scoreboard）负责。
//
// 这样切分是为了让 ALU 能脱离协议单独单测：宽度截断与符号扩展是本轮最富产 bug
// 的一块（拿 64 位比较代替窄宽比较、进位溢出操作数边界、MIN 与 MINU 在高位为 1
// 时分歧），它必须能被直接钉住，而不是只能透过一整条协议事务间接观察。
//
// **绝不放进 include/tl/。** DUT 与参考模型共用同一个 ALU，等于让被测者自己出
// 考卷 —— ALU 写错了两边一起错，测试全绿。这与「slave 必须自己硬编码 Table 15
// 的配对、不许读 tb/op_info.h」是同一条原则：tb/ 与 src/ 之间的重复是刻意的，
// 它就是验证独立性本身。
//
// size 覆盖 0..3 全范围，尽管本 slave 只在 size >= kMinAtomicSize 时调用它：
// 按宽度截断本来就是一个公式，特判反而更长；而 kMinAtomicSize 是**这个 slave**
// 的属性，不是**这个操作**的属性，参考模型不该被它污染。
//
// op 必须是 ArithmeticData 或 LogicalData，param 必须在该 opcode 的合法范围内，
// 否则 assert 崩掉。
//
// 参数类型是 uint64_t 而不是线上的 Beat（R0 加宽之后两者不再是同一个类型）：
// 这是一个 ALU，它的定义域是整数。让它收 Beat 会顺带把「lane 搬运」的责任吸进
// 来，而上面那条契约刚刚把这件事划给了调用方 —— 一个函数不该同时是 ALU 和
// 搬运器。size 的上界（3）也因此变成本函数自身的性质，见 .cc 里的 assert。
uint64_t atomic_apply(OpA op, uint8_t param, uint8_t size,
                    uint64_t old_val, uint64_t operand);

}  // namespace tl
