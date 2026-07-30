#include "tl/slave.h"

#include <cassert>

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// ===================================================================

TlSlave::TlSlave(const LinkParams& p, uint64_t base, uint64_t bytes,
                 uint32_t latency_n, uint32_t depth)
    : p_(p),
      base_(base),
      bytes_(bytes),
      latency_n_(latency_n),
      depth_(depth),
      mem_(bytes, 0) {
  assert(base % p.w == 0 && "slave base must be bus-width aligned");
  assert(bytes % p.w == 0 && "slave size must be a multiple of bus width");
}

void TlSlave::poke(uint64_t addr, const uint8_t* src, size_t n) {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "poke out of range");
  for (size_t i = 0; i < n; ++i) mem_[addr + i - base_] = src[i];
}

void TlSlave::peek(uint64_t addr, uint8_t* dst, size_t n) const {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "peek out of range");
  for (size_t i = 0; i < n; ++i) dst[i] = mem_[addr + i - base_];
}

void TlSlave::tick() {
  ++cycle_;
  // TODO(impl):
  //   1. 依在途队列余量与 *D.ready 驱动 A.ready（可组合依赖 *A.valid）
  //   2. 若本周期 A 握手成立，按 opcode 施加内存副作用、构造响应并排入在途队列，
  //      到期周期 = cycle + latency_n_（越界地址则构造 denied 响应且不改内存）
  //   3. 若队首响应已到期，驱动 D.sig / D.valid；被拒则下周期继续 present
}

}  // namespace tl
