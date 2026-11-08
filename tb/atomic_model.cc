#include "atomic_model.h"

#include <cassert>
#include <cstdint>

namespace tl {
namespace {

// 2^size 字节对应的位掩码。
//
// bits == 64 时 (1ull << 64) 是 **UB** —— 移位量必须严格小于被移类型的位宽。
// 这不是理论风险：w = 8 且 size = 3（整总线宽 atomic）是最常用的一组参数。
// 用 ~0ull 特判，而不是靠 unsigned 回绕侥幸。
uint64_t width_mask(uint8_t size) {
  const uint32_t bits = 8u * (1u << size);
  return (bits >= 64) ? ~uint64_t{0} : ((uint64_t{1} << bits) - 1);
}

// 按 2^size 字节宽做符号扩展，供 MIN / MAX 的有符号比较使用。
//
// 用 (v ^ sign) - sign 而不是"左移到顶再算术右移"：后者对负值的行为在 C++17
// 里是实现定义的，而本函数的全部价值就在于窄宽符号语义的精确性。
int64_t sign_extend(uint64_t v, uint8_t size) {
  const uint32_t bits = 8u * (1u << size);
  if (bits >= 64) return static_cast<int64_t>(v);
  const uint64_t sign = uint64_t{1} << (bits - 1);
  return static_cast<int64_t>((v ^ sign) - sign);
}

}  // namespace

uint64_t atomic_apply(OpA op, uint8_t param, uint8_t size,
                    uint64_t old_val, uint64_t operand) {
  // R0 之后这条 assert 的含义更硬了：载荷类型加宽到 64 字节，但这个 ALU 仍然
  // 在 uint64_t 上算，所以 size <= 3 是它的**能力上界**，不再只是"当前总线宽"。
  // DUT 侧对称的那条是 TlSlave::kMaxAtomicSize（回 denied 而不是崩——它在接收
  // 侧，而这里在参考模型侧，调用方是测试自己）。
  assert(size <= 3 &&
         "size exceeds the 8-byte u64 ALU; see TlSlave::kMaxAtomicSize");

  const uint64_t wm = width_mask(size);
  // 契约要求入参已右对齐且高位为 0，但这里**再截一次**，使
  // "高于 2^size 的输入位不影响结果"（Table 22）成为本函数自身的性质，
  // 而不是调用方的义务。HighOperandBitsIgnored 钉着这条。
  const uint64_t a = old_val & wm;
  const uint64_t b = operand & wm;

  if (op == OpA::ArithmeticData) {
    switch (static_cast<AriOp>(param)) {
      case AriOp::MIN:
        return (sign_extend(a, size) <= sign_extend(b, size)) ? a : b;
      case AriOp::MAX:
        return (sign_extend(a, size) >= sign_extend(b, size)) ? a : b;
      case AriOp::MINU: return (a <= b) ? a : b;
      case AriOp::MAXU: return (a >= b) ? a : b;
      case AriOp::ADD:  return (a + b) & wm;   // 模 2^bits 回绕
    }
    assert(false && "a_param out of range for ArithmeticData (Table 23: 0..4)");
    return 0;
  }

  assert(op == OpA::LogicalData &&
         "atomic_apply called with a non-atomic opcode");
  switch (static_cast<LogOp>(param)) {
    case LogOp::XOR:  return (a ^ b) & wm;
    case LogOp::OR:   return (a | b) & wm;
    case LogOp::AND:  return (a & b) & wm;
    case LogOp::SWAP: return b;                // 与旧值无关（Table 25）
  }
  assert(false && "a_param out of range for LogicalData (Table 25: 0..3)");
  return 0;
}

}  // namespace tl
