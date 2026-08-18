#include "tl/master.h"
#include <cstdio>

// TODO: use a class to contain signals
namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// 依赖它的集成测试（test/test_ops.cc）因此全部失败，这是 TDD 的预期状态。
// ===================================================================

TlMaster::TlMaster(const LinkParams &p, uint32_t d_buf_depth,
                   uint32_t cap_lines)
    : free_source_bit((uint64_t)-1), req_cnter(0), p_(p),
      d_buf_depth_(d_buf_depth), fly_rsp(false), tx_index(0) {
  assert(p_.o < 6);
}

void TlMaster::push(const Txn &t) {
  assert(A_op_to_level(t.opcode) <= p_.level);
  pending_req_.push(t);
}

// 骨架返回 true，使 run_until_idle 立即返回而非耗尽预算：
// 测试随即在 done().size() 上失败，报"没有响应"，比等到超时报"死锁"更贴近真相。
bool TlMaster::idle() const {
  return pending_req_.empty() && !fly_prob_req_.is_valid() &&
         !fly_req_.is_valid();
  // TODO(impl): 待发队列空 && 无在途 && D 缓冲空
}

const std::vector<Rsp> &TlMaster::done() const { return done_; }

Grow grow_perm(Perm cur, Perm next) {
  Grow m = Grow::BtoT;
  assert(cur != Perm::T);
  assert(next > cur);
  switch (cur) {
  case Perm::N:
    if (next == Perm::B)
      m = Grow::NtoB;
    else if (next == Perm::T)
      m = Grow::NtoT;
    break;
  case Perm::B:
    m = Grow::BtoT;
    break;
  default:
    assert(false);
    break;
  }
  return m;
}

Prune prune_perm(Perm cur, Perm next) {
  Prune m = Prune::BtoN;
  assert(cur != Perm::N);
  assert(next < cur);
  switch (cur) {
  case Perm::B:
    m = Prune::BtoN;
    break;
  case Perm::T:
    if (next == Perm::B)
      m = Prune::TtoB;
    else
      m = Prune::TtoN;
    break;
  default:
    assert(false);
    break;
  }
  return m;
}

Perm cap_perm(Perm cur, Cap m) {
  Perm next = cur;
  switch (cur) {
  case Perm::N:
    if (m == Cap::toB) {
      next = Perm::B;
    } else if (m == Cap::toT) {
      next = Perm::T;
    } else {
    }
    break;
  case Perm::B:
    if (m == Cap::toT) {
      next = Perm::T;
    } else if (m == Cap::toN) {
      next = Perm::N;
    } else {
    }
    break;
  case Perm::T:
    if (m == Cap::toB) {
      next = Perm::B;
    } else if (m == Cap::toN) {
      next = Perm::N;
    } else {
    }
    break;
  }
  return next;
}

Report report_perm(Perm cur) {
  switch (cur) {
  case Perm::B:
    return Report::BtoB;
  case Perm::T:
    return Report::TtoT;
  case Perm::N:
    return Report::NtoN;
  }
}

void TlMaster::handle_b_cmd(ChanB &pkt) {}

Rsp TlMaster::handle_d_cmd(const ChanD &pkt) {
  Rsp rsp;
  // printf("rsp source:%d, tx source:%d\n", rsp.source, tx.source);
  // fflush(stdout);
  // assert(rsp.source == tx.source);
  rsp.opcode = pkt.opcode;
  rsp.size = pkt.size;
  rsp.source = pkt.source;
  rsp.denied = pkt.denied;
  rsp.data = pkt.data;
  rsp.corrupt = pkt.corrupt;
  rsp.source = fly_req_.source;
  rsp.a_cycle = fly_req_.a_cycle;
  rsp.d_cycle = cycle_;
  rsp.retire_cycle = cycle_ + 1;
  rsp.txn_index = fly_req_.tx_index;

  switch (pkt.opcode) {
  case OpD::AccessAck:
  case OpD::AccessAckData:
  case OpD::HintAck:
  case OpD::ReleaseAck:
    sc.free(fly_req_.source);
    fly_req_.invalidate();
    break;
  case OpD::Grant:
  case OpD::GrantData:
    fly_req_.e_sink = pkt.sink;
    fly_req_.loc = CohProc::InChanE;

    break;
  }
  done_.push_back(rsp);
  return rsp;
}

void TlMaster::a_chan_tick() {

  // last requst has been receive, send next
  if (A.has_fired()) {
    A.clear_fire(); // beat 无论如何都已被对侧接受，必须收掉
    // 待发队列为空却观测到 A 握手，说明 A.is_valid() 不是本层驱动的（tb
    // 直接改写端口 注入激励时就会这样）。事务层没有对应条目，跳过退休；空 queue
    // 上 front()/ pop() 是 UB，会把一个全是垃圾的 Txn 推进 d_req_fly，随后污染
    // A.get_signal()。
    pending_req_.pop();
    fly_req_.a_cycle = cycle_;
    fly_req_.loc = CohProc::InChanD;
  }
  // no request, push one
  if (!A.is_valid() && !pending_req_.empty() && !fly_req_.valid) {
    Txn &tx = pending_req_.front();
    DataPermCtxPtr pte;
    if (tx.opcode != OpA::PutPartialData)
      tx.mask = make_bit_mask(tx.address, 1 << tx.size, p_.w);
    tx.source = sc.alloc();
    A.signal().from_txn(tx);
    A.set_valid();
    auto addr_masked = tx.address & (sizeof(tx.data) - 1);
    auto pte_it = pt.find(addr_masked);
    if (pte_it == pt.end()) {
      pte = std::make_shared<DataPermContext>(addr_masked, tx.data, Perm::N);
      pt[addr_masked] = fly_req_.pte;
    } else {
      pte = pte_it->second;
    }
    fly_req_ =
        InFlightReq(tx.address, tx.source, tx.mask, tx.size, tx_index++, pte);
  }
}

void TlMaster::b_chan_tick() {
  // 在途表为空却收到 D，是对侧的协议违规（§6.4：d_source
  // 必须回声某个在途请求）。 报错是 monitor 的职责（D_SOURCE_ECHO），master
  // 这里只需不把它当成一次退休： 空队列上 front() 是 UB，取到的 source
  // 会拿去索引 abs_idx_map[64] 而越界。
  if (B.fire()) {
    auto pkt = B.get_signal();
    auto ask_perm = get_cap_perm(static_cast<Cap>(pkt.param));
    auto pte_it = pt.find(pkt.address);
    /* error probe */
    assert(pte_it != pt.end());
    auto pte = pte_it->second;
    auto old_perm = pte->p;
    assert(ask_perm <= old_perm);

    // c_req.param = rep_perm;
    fly_prob_req_ =
        InFlightProbe(pkt.address, pkt.source, pkt.mask, pkt.size, pte);
    if (pte->dirty && pkt.opcode == OpB::ProbeBlock) {
      fly_prob_req_.opc = OpC::ProbeAckData;
      fly_prob_req_.data = pte->data;
    } else {
      fly_prob_req_.opc = OpC::ProbeAck;
    }
  }
  B.set_ready(!fly_prob_req_.is_valid());
  ;
}

void TlMaster::c_chan_tick() {
  // 在途表为空却收到 D，是对侧的协议违规（§6.4：d_source
  // 必须回声某个在途请求）。 报错是 monitor 的职责（D_SOURCE_ECHO），master
  // 这里只需不把它当成一次退休： 空队列上 front() 是 UB，取到的 source
  // 会拿去索引 abs_idx_map[64] 而越界。
  if (!C.is_valid() && fly_prob_req_.is_valid()) {
    ChanC c_req;
    c_req.address = fly_prob_req_.addr;
    c_req.corrupt = false;
    c_req.data = fly_prob_req_.data;
    c_req.opcode = fly_prob_req_.opc;
    c_req.size = fly_prob_req_.size;
    c_req.source = fly_prob_req_.source;
    c_req.param = static_cast<uint8_t>(
        make_prune_perm(fly_prob_req_.pte->p, fly_prob_req_.ask_perm));
    fly_prob_req_.pte->p = fly_prob_req_.ask_perm;
    C.set_valid();
    C.set_signal(c_req);
  }

  if (C.has_fired()) {
    C.clear_fire();
    fly_prob_req_.invalidate();
  }
}

void TlMaster::d_chan_tick() {
  // 在途表为空却收到 D，是对侧的协议违规（§6.4：d_source
  // 必须回声某个在途请求）。 报错是 monitor 的职责（D_SOURCE_ECHO），master
  // 这里只需不把它当成一次退休： 空队列上 front() 是 UB，取到的 source
  // 会拿去索引 abs_idx_map[64] 而越界。
  if (D.fire()) {
    handle_d_cmd(D.get_signal());
  }
  D.set_ready();
}

void TlMaster::e_chan_tick() {
  if (!E.is_valid() && fly_req_.is_valid() &&
      fly_req_.loc == CohProc::InChanE) {
    E.set_valid();
    E.signal().sink = fly_req_.e_sink;
  }

  if (E.has_fired()) {
    E.clear_fire();
    fly_req_.invalidate();
    sc.free(fly_req_.source);
  }
}

void TlMaster::tick() {

  a_chan_tick();
  b_chan_tick();
  c_chan_tick();
  d_chan_tick();
  e_chan_tick();
  ++cycle_;
}

} // namespace tl
