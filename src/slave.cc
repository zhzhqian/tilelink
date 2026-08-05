#include "tl/slave.h"

#include <cassert>
#include <cstring>
#include <cstdio>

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



void TlSlave::read(uint64_t addr, uint64_t &data, uint8_t mask) {
    data = 0;
    auto off = (addr - base_);
    for(auto idx =7; idx >= 0; idx--) {
      data <<= 8;
      if(mask & (1 << idx)) data |= mem_[off+idx];
    }
}

void TlSlave::write(uint64_t addr, uint64_t data, uint8_t mask) {
    auto off = (addr - base_);
    for(uint64_t idx =0; idx < 8; idx++) {
      if(mask & (1 << idx)) mem_[off+idx] = data & 0xff;
      data >>= 8;
    }
}

void TlSlave::handle_simple(Txn &req, Rsp &rsp) {
  auto req_addr_align = req.address & ~(p_.w - 1);
  auto req_bytes = 1 << req.size;
  rsp.source = req.source;
  rsp.size = req.size;
  rsp.denied  = req.address < base_ ||
                (req.address - base_ + req_bytes) > bytes_;
  rsp.corrupt = 0;

  // §4.4："When an operation is denied, it must have no effect ... nor change
  // its contents"。denied 时必须整个跳过访存：既是 spec 义务，也是安全前提——
  // 越界地址算出的 off 落在 mem_ 之外，照常访存就是一次堆越界读写（ASan 可见，
  // 普通构建下只是静默踩坏相邻堆，更难查）。
  const bool hit = !rsp.denied;
  auto mask = req.mask;
  switch (req.opcode) {
    case OpA::Get:
      rsp.corrupt = rsp.denied;
      rsp.opcode = OpD::AccessAckData;
      if (hit) read(req_addr_align, rsp.data, mask);
      break;
    case OpA::PutFullData:
      rsp.opcode = OpD::AccessAck;
      if (hit) write(req_addr_align, req.data, mask);
      break;
    case OpA::PutPartialData:
      rsp.opcode = OpD::AccessAck;
      if (hit) write(req_addr_align, req.data, mask);
      break;
    default:
      rsp.denied = true;
      break;
  };
  
}
void TlSlave::tick() {
  ++cycle_;

  if(D.has_fired()){
    D.clear_fire();
    D.valid = false;
  }

  A.ready = a_req_q.size() < depth_;
  if(A.fire()) {
    Txn a_req = A.sig->to_txn();
    a_req_q.push({cycle_ + latency_n_, a_req});
  }

  if(!a_req_q.empty() && !D.valid) {
    Rsp rsp;
    auto a_req_e = a_req_q.front();
    if(a_req_e.timeout <= cycle_){
      D.valid = true;
      a_req_q.pop();
      handle_simple(a_req_e.req, rsp);
      D.sig.from_rsp(rsp);
    }
  }
  

  //   1. 依在途队列余量与 *D.ready 驱动 A.ready（可组合依赖 *A.valid）
  //   2. 若本周期 A 握手成立，按 opcode 施加内存副作用、构造响应并排入在途队列，
  //      到期周期 = cycle + latency_n_（越界地址则构造 denied 响应且不改内存）
  //   3. 若队首响应已到期，驱动 D.sig / D.valid；被拒则下周期继续 present
}

}  // namespace tl
