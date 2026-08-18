#include "tl/slave.h"

#include <cassert>
#include <cinttypes> // PRIx64：data_t 是 uint64_t，在别的平台上未必是 unsigned long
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
  const uint64_t first = addr & ~(w - 1); // 向下对齐到 beat 起点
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

bool TlSlave::satisfy_req_perm(Grow req, Perm cur, Perm &next, Cap &send) {
  if (cur == Perm::T) {
    next = req == Grow::NtoB ? Perm::B : Perm::N;
    return true;
  }
  if (req == Grow::NtoB && cur == Perm::B) {
    next = Perm::N;
    return true;
  }
  if (req == Grow::NtoB) {
    send = Cap::toB;
    next = Perm::B;
  } else {
    send = Cap::toN;
    next = Perm::N;
  }
  return false;
}

/* NOTE: caller's reposibility to fill address/opcode...
 * @target: what perm slave want
 */
void TlSlave::make_probe_packets(DataPermContext &pte, Perm target,
                                 std::vector<ChanB> &pkt_arr) {
  auto target_m = pte.directory;
  for (; target_m != 0; target_m &= (target_m - 1)) {
    ChanB pkt;
    int m_idx = ffs(target_m) - 1;
    if (target == Perm::B)
      pkt.param = static_cast<uint8_t>(Cap::toB);
    else if (target == Perm::T)
      pkt.param = static_cast<uint8_t>(Cap::toN);
    else
      assert(false);
    pkt.source = static_cast<uint32_t>(m_idx);
    pkt_arr.push_back(pkt);
  }
}


void TlSlave::handle_a_chan_cmd(const ChanA &pkt) {
  ChanD d_req;
  auto addr = pkt.address;
  uint64_t old_data;
  auto pte = pt.find(addr);
  Grow req_grow = Grow::NtoB;
  Perm cur_perm, next_perm, req_perm;
  Cap send_cap;
  std::vector<ChanB> pkt_arr;
  switch (pkt.opcode) {
  case OpA::AcquireBlock:
  case OpA::AcquirePerm:
    req_grow = static_cast<Grow>(pkt.param);
    req_perm = get_grow_perm(req_grow);
    read(addr, old_data, 0xff);
    if (pte == pt.end()) {
      cur_perm = Perm::T;
      DataPermCtxPtr pte = std::make_shared<DataPermContext>( addr, 0, Perm::N);
      pt[addr] = pte;
    } else {
      cur_perm = pte->second->p;
    }
    fly_req_.req_perm = req_perm;
    fly_req_.addr = pkt.address;
    fly_req_.size = pkt.size;
    fly_req_.denied = false;
    fly_req_.source = pkt.source;
    fly_req_.pte = pte->second;
    fly_req_.state = CohProc::InChanB;
    fly_req_.probe_masters = 1U << fly_req_.m_id;
    if (satisfy_req_perm(req_grow, cur_perm, next_perm, send_cap)) {
      fly_req_.d_op = req_grow == Grow::BtoT ? OpD::GrantData : OpD::Grant;
      // d_req.param = static_cast<uint8_t>(make_cap_perm(req_perm));
      // d_req_q.push({cycle_ + latency_n_, d_req});
    } else {

      fly_req_.b_op = probe_op(cur_perm, req_grow);

      // make_probe_packets(pte->second, next_perm, pkt_arr);

      // find perm in pt, if exist, check it's perm, else,  treat it as trunk
      // if the perm of data can satisfy master, just push a grant packet to d
      // channel else, push several probeblock/probeperm to B channel according
      // to how many master hold the data(use directory), serve on acquire a
      // time
      // for (auto b_req : pkt_arr) {

      //   b_req.opcode = probe_op(cur_perm, req_grow);
      //   b_req.address = addr;
      //   b_req.size = pkt.size;
      //   b_req.mask = pkt.mask;
      //   b_req.source = b_chan_source;
      //   b_req_q.push({cycle_ + latency_n_, b_req});
      // }
    }
    fly_req_.next_perm = next_perm;
    fly_req_.probe_cap = send_cap;
    break;
  default:
    d_req_q.push({cycle_ + latency_n_, d_req});
    break;
  }
}

void TlSlave::handle_c_chan_cmd(const ChanC &pkt) {
  uint32_t m_id = unmap_link(pkt.source);
  uint32_t m_source = unmap_source(pkt.source);
  uint64_t data = pkt.data;
  uint64_t addr = pkt.address;
  switch (pkt.opcode) {
  case OpC::ProbeAck:
    assert(m_source == fly_req_.source);
    fly_req_.pte.directory &= (1U << m_id);
    if (fly_req_.pte.directory == (1U << fly_req_.m_id)) {
      /* probe ok, change perm and so send grant*/
      fly_req_.d_op = OpD::Grant;
      fly_req_.state = CohProc::InChanD;
    }
    break;
  case OpC::ProbeAckData:
    assert(m_source == fly_req_.source);
    write(addr, data, 0xff);
    fly_req_.pte.directory &= (1U << m_id);
    if (fly_req_.pte.directory == (1U << fly_req_.m_id)) {
      /* probe ok, change perm and so send grant*/
      fly_req_.d_op = OpD::Grant;
      fly_req_.state = CohProc::InChanD;
    } /* only one master can do */
    break;
  case OpC::Release:
    break;
  case OpC::ReleaseData:
    write(addr, data, 0xff);
    /*
      check pt. if match, modify permission and data
    */
  default:
    break;
  }
}

void TlSlave::a_chan_tick() {

  /* only one coherent request can exist */
  A.set_ready(!fly_req_.valid);
  if (A.fire()) {
    handle_a_chan_cmd(A.get_signal());
  }
}

void TlSlave::b_chan_tick() {
  if (!B.is_valid() && fly_req_.valid && fly_req_.state == CohProc::InChanB &&
      fly_req_.probe_masters != fly_req_.pte.directory) {
    auto self_mask = ~(1U << fly_req_.m_id);
    auto wait_master = fly_req_.pte.directory & self_mask;
    auto probe_master = wait_master & ~(wait_master - 1);

    assert(fly_req_.probe_masters);
    fly_req_.probe_masters |= probe_master;
    B.set_valid();
    B.signal().address = fly_req_.addr;
    B.signal().mask = fly_req_.mask;
    B.signal().opcode = fly_req_.b_op;
    B.signal().size = fly_req_.size;
    B.signal().source = 1U << probe_master;
    B.signal().param = static_cast<uint8_t>(fly_req_.probe_cap);
  }

  if (B.has_fired()) {
    B.clear_fire();
  }
}

void TlSlave::c_chan_tick() {
  C.set_ready();
  if (C.fire()) {
    handle_c_chan_cmd(C.get_signal());
  }
}

void TlSlave::d_chan_tick() {
  if (!d_req_q.empty() && !D.is_valid()) {
    auto a_req_e = d_req_q.front();
    if (a_req_e.timeout <= cycle_) {
      D.set_valid();
      d_req_q.pop();
      D.set_signal(a_req_e.req);
    }
  } else if (!D.is_valid() && fly_req_.state == CohProc::InChanD) {
    D.set_valid();
    D.signal().opcode = fly_req_.d_op;
    D.signal().corrupt = false;
    D.signal().denied = fly_req_.denied;
    D.signal().param = static_cast<uint8_t>(make_cap_perm(fly_req_.req_perm));
    fly_req_.pte.p = fly_req_.next_perm;
    D.signal().sink = sc.alloc();
    if (fly_req_.d_op == OpD::GrantData) {
      read(fly_req_.addr, D.signal().data, 0xff);
    }
  }

  if (D.has_fired()) {
    D.clear_fire();
    D.unset_valid();
    if (D.get_signal().opcode == fly_req_.d_op) {
      fly_req_.state = CohProc::InChanE;
    }
  }
}
void TlSlave::e_chan_tick() {
  E.set_ready();
  if (E.fire()) {
    /* mark coherence handle success */
    fly_req_.valid = false;
  }
}

void TlSlave::tick() {
  ++cycle_;
  a_chan_tick();
  b_chan_tick();
  c_chan_tick();
  d_chan_tick();
  e_chan_tick();
}

} // namespace tl
