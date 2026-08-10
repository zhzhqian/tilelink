#include "tl/slave.h"

#include <cassert>
#include <cinttypes>  // PRIx64：data_t 是 uint64_t，在别的平台上未必是 unsigned long
#include <cstdio>
#include <cstring>

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// ===================================================================

TlSlave::TlSlave(const LinkParams &p, uint64_t base, uint64_t bytes,
                 uint32_t latency_n, uint32_t depth)
    : p_(p), base_(base), bytes_(bytes), latency_n_(latency_n), depth_(depth),
      mem_(bytes, 0) {
  assert(base % p.w == 0 && "slave base must be bus-width aligned");
  assert(bytes % p.w == 0 && "slave size must be a multiple of bus width");
}

void TlSlave::poke(uint64_t addr, const uint8_t *src, size_t n) {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "poke out of range");
  for (size_t i = 0; i < n; ++i)
    mem_[addr + i - base_] = src[i];
}

void TlSlave::peek(uint64_t addr, uint8_t *dst, size_t n) const {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "peek out of range");
  for (size_t i = 0; i < n; ++i)
    dst[i] = mem_[addr + i - base_];
}

void TlSlave::dump_mem(uint64_t addr, size_t n, const char *tag) const {
  const uint64_t w = p_.w;
  const uint64_t first = addr & ~(w - 1);              // 向下对齐到 beat 起点
  const uint64_t last = (addr + n + w - 1) & ~(w - 1); // 向上对齐到 beat 末端

  std::fprintf(stderr,
               "--- mem dump%s%s: 0x%" PRIx64 " +%zu  区间 [0x%" PRIx64
               ", 0x%" PRIx64 ") ---\n",
               tag ? " " : "", tag ? tag : "", addr, n, base_, base_ + bytes_);

  for (uint64_t row = first; row < last; row += w) {
    std::fprintf(stderr, "0x%08" PRIx64 ":", row);
    bool all_in = true;
    data_t beat = 0;
    for (uint64_t i = 0; i < w; ++i) {
      const uint64_t a = row + i;
      if (a >= base_ && a < base_ + bytes_) {
        const uint8_t b = mem_[a - base_];
        std::fprintf(stderr, " %02x", b);
        beat |= static_cast<data_t>(b) << (8 * i);
      } else {
        std::fprintf(stderr, " --");
        all_in = false;
      }
    }
    if (all_in)
      std::fprintf(stderr, "  | 0x%016" PRIx64 "\n", beat);
    else
      std::fprintf(stderr, "  | (含区间外字节，不给 data_t)\n");
  }
}

void TlSlave::read(uint64_t addr, uint64_t &data, uint8_t mask) {
  data = 0;
  auto off = (addr - base_);
  for (auto idx = 7; idx >= 0; idx--) {
    data <<= 8;
    if (mask & (1 << idx))
      data |= mem_[off + idx];
  }
}

void TlSlave::write(uint64_t addr, uint64_t data, uint8_t mask) {
  auto off = (addr - base_);
  for (uint64_t idx = 0; idx < 8; idx++) {
    if (mask & (1 << idx))
      mem_[off + idx] = data & 0xff;
    data >>= 8;
  }
}

static void split_64(uint64_t ori, uint64_t &lo32, uint64_t &hi32) {
  hi32 = (ori & 0xffffffff00000000) >> 32;
  lo32 = (ori & 0x00000000ffffffff);
}

static void merge_64(uint64_t low32, uint64_t high32, uint64_t &dest) {
  dest = low32 | (high32 << 32);
}

bool TlSlave::handle_arith_op(uint64_t op_a, uint64_t op_b, uint64_t &res,
                              uint8_t mask, uint32_t size, AriOp subop) {

  if (mask != 0xf && mask != 0xf0 && mask != 0xff)
    return false;
  if (size != 4 && size != 8)
    return false;
  if (size == 4) {
    uint64_t lo32, hi32;
    split_64(op_a, lo32, hi32);
    int32_t op_a_s32 = static_cast<int32_t>(mask == 0xf0 ? hi32 : lo32);
    int32_t op_b_s32 = static_cast<int32_t>(op_b);
    int32_t part_res = ari_evaluate<int32_t>(op_a_s32, op_b_s32, subop);

    merge_64(mask == 0xf0 ? lo32 : static_cast<uint64_t>(part_res),
             mask == 0xf0 ? static_cast<uint64_t>(part_res) : hi32, res);
  } else {
    res = static_cast<uint64_t>(ari_evaluate<int64_t>(
        static_cast<int64_t>(op_a), static_cast<int64_t>(op_b), subop));
  }
  return true;
}

bool TlSlave::handle_log_op(uint64_t op_a, uint64_t op_b, uint64_t &res,
                            uint8_t mask, uint32_t size, LogOp subop) {

  if (mask != 0xf && mask != 0xf0 && mask != 0xff)
    return false;
  if (size != 4 && size != 8)
    return false;
  if (size == 4) {
    uint64_t lo32, hi32;
    split_64(op_a, lo32, hi32);
    uint32_t op_a_s32 = static_cast<uint32_t>(mask == 0xf0 ? hi32 : lo32);
    uint32_t op_b_s32 = static_cast<uint32_t>(op_b);
    uint32_t part_res = log_evaluate<uint32_t>(op_a_s32, op_b_s32, subop);

    merge_64(mask == 0xf0 ? lo32 : static_cast<uint64_t>(part_res),
             mask == 0xf0 ? static_cast<uint64_t>(part_res) : hi32, res);
  } else {
    res = static_cast<uint64_t>(log_evaluate<uint64_t>(
        static_cast<uint64_t>(op_a), static_cast<uint64_t>(op_b), subop));
  }
  return true;
}

void TlSlave::do_a_chan_req(Txn &req, Rsp &rsp) {
  auto req_addr_align = req.address & ~(p_.w - 1);
  auto req_bytes = 1U << req.size;
  uint64_t ori_data, a_data = req.data;
  uint64_t res_data;
  auto mask = req.mask;
  switch (req.opcode) {
  case OpA::Get:
    read(req_addr_align, rsp.data, mask);
    break;
  case OpA::PutFullData:
    write(req_addr_align, req.data, mask);
    break;
  case OpA::PutPartialData:
    write(req_addr_align, req.data, mask);
    break;
  case OpA::ArithmeticData:
    rsp.denied = !is_arith_op_valid(req.param);
    if (rsp.denied)
      break;
    read(req_addr_align, ori_data, mask);
    rsp.data = ori_data;
    rsp.denied = !handle_arith_op(ori_data, a_data, res_data, mask, req_bytes,
                                  static_cast<AriOp>(req.param));
    if (!rsp.denied)
      write(req_addr_align, res_data, mask);
    break;
  case OpA::LogicalData:
    rsp.denied = !is_logic_op_valid(req.param);
    if (rsp.denied)
      break;
    read(req_addr_align, ori_data, mask);
    rsp.data = ori_data;
    rsp.denied = !handle_log_op(ori_data, a_data, res_data, mask, req_bytes,
                                static_cast<LogOp>(req.param));
    if (!rsp.denied)
      write(req_addr_align, res_data, mask);
    break;
  case OpA::Intent:
    break;
  default:
    rsp.denied = true;
    break;
  };
}

void TlSlave::handle_a_chan_req(Txn &req, Rsp &rsp) {
  auto req_bytes = 1U << req.size;
  rsp.source = req.source;
  rsp.size = req.size;
  rsp.corrupt = 0;

  if (range_valid(req.address, req_bytes)) {
    do_a_chan_req(req, rsp);
  } else {
    rsp.denied = true;
  }

  fill_rsp_ack(rsp, req.opcode);
}
void TlSlave::tick() {
  ++cycle_;

  if (D.has_fired()) {
    D.clear_fire();
    D.valid = false;
  }

  A.ready = a_req_q.size() < depth_;
  if (A.fire()) {
    Txn a_req = A.sig->to_txn();
    a_req_q.push({cycle_ + latency_n_, a_req});
  }

  if (!a_req_q.empty() && !D.valid) {
    Rsp rsp;
    auto a_req_e = a_req_q.front();
    if (a_req_e.timeout <= cycle_) {
      D.valid = true;
      a_req_q.pop();
      handle_a_chan_req(a_req_e.req, rsp);
      D.sig.from_rsp(rsp);
    }
  }

  //   1. 依在途队列余量与 *D.ready 驱动 A.ready（可组合依赖 *A.valid）
  //   2. 若本周期 A 握手成立，按 opcode
  //   施加内存副作用、构造响应并排入在途队列，
  //      到期周期 = cycle + latency_n_（越界地址则构造 denied 响应且不改内存）
  //   3. 若队首响应已到期，驱动 D.sig / D.valid；被拒则下周期继续 present
}

} // namespace tl
