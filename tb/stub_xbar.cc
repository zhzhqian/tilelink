#include "stub_xbar.h"

#include <cassert>

namespace tl {

namespace {
// 载荷篡改（负向注入：让 xbar checker 的逐字段透传比对报违规）。
//
// 只翻低 8 字节：w = 8 时与加宽前的 `s.data ^= K` 逐位相同，而 w = 64 时也照样
// 触发比对失败 —— checker 比的是整拍 64 字节，改一个字节就够。不写成整拍取反是
// 为了让"注入了什么"在波形的首 8B 列里直接看得见。
void tamper_payload(Beat& d, uint64_t k) {
  beat_set_u64(d, 0, 8, u64_of_beat(d) ^ k);
}
}  // namespace

TlStubXbar::TlStubXbar(const LinkParams& up, const LinkParams& down,
                       uint32_t n_masters)
    : up_(up),
      down_(down),
      n_(n_masters),
      d_presenting_(n_masters, false),
      d_sig_(n_masters),
      b_presenting_(n_masters, false),
      b_sig_(n_masters) {
  assert(n_masters >= 1);
  assert(down.o >= up.o && "downstream source space must fit upstream");
  // 一次性定尺寸，绝不 resize（设计文档 §4.1 的悬空陷阱）。
  up_a_.resize(n_masters);
  up_d_.resize(n_masters);
  up_b_.resize(n_masters);
  up_c_.resize(n_masters);
  up_e_.resize(n_masters);
}

InPort<ChanA>& TlStubXbar::up_a(uint32_t i) {
  assert(i < n_);
  return up_a_[i];
}

OutPort<ChanD>& TlStubXbar::up_d(uint32_t i) {
  assert(i < n_);
  return up_d_[i];
}

OutPort<ChanB>& TlStubXbar::up_b(uint32_t i) {
  assert(i < n_);
  return up_b_[i];
}

InPort<ChanC>& TlStubXbar::up_c(uint32_t i) {
  assert(i < n_);
  return up_c_[i];
}

InPort<ChanE>& TlStubXbar::up_e(uint32_t i) {
  assert(i < n_);
  return up_e_[i];
}

namespace {
// 伪造响应的 Table 15 配对（与 stub_slave 的自动应答同一套）。
ChanD fabricate_ack(const ChanA& a) {
  ChanD r;
  r.opcode = (a.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
  r.size   = a.size;
  r.source = a.source;  // 上游 source（未映射）：伪造响应直接回上游
  r.param  = 0;
  return r;
}
}  // namespace

void TlStubXbar::tick() {
  // ---- 1. 发送侧轮询（寄存检测：读上周期落的锁）----
  if (A.has_fired()) {
    A.clear_fire();
    a_presenting_ = false;
  }
  if (C.has_fired()) {
    C.clear_fire();
    c_presenting_ = false;
  }
  if (E.has_fired()) {
    E.clear_fire();
    e_presenting_ = false;
  }
  for (uint32_t i = 0; i < n_; ++i) {
    if (up_d_[i].has_fired()) {
      up_d_[i].clear_fire();
      d_presenting_[i] = false;
    }
    if (up_b_[i].has_fired()) {
      up_b_[i].clear_fire();
      b_presenting_[i] = false;
    }
  }

  // ---- 2. 下游 D 接收（寄存侧：fire() 必须在改写 D.ready 之前调用——
  //      此刻读到的是上周期的 valid 与上周期的 ready，两者同真即上周期握手。
  //      手写 valid && ready 是 bug，对侧 fired 不会被置位，见 stub_master.cc）----
  if (D.fire()) {
    if (!inj.drop_d) d_q_.push_back(D.get_signal());
  }
  // 下游 B 接收：同 D 的寄存侧语义（slave 在本 stub 之后 tick）。
  // 未 bind 守卫：level < C 的 fixture 从不 bind B/C/E，fire() 的未 bind
  // 断言会在那种用例里误炸（与 stub_master/stub_slave 的同一守卫）。
  if (B.is_bound() && B.fire()) {
    if (!inj.drop_b) b_q_.push_back(B.get_signal());
  }

  // ---- 3. 下游 A 发送（寄存转发：T 接受、T+1 present）----
  // 顺序是 load-bearing：本步必须在「上游 A 接收」**之前**，否则当拍接受的
  // beat 当拍就 present 下游，退化成组合转发——延迟形状少一拍，latency_n = 0
  // 时默认行为会违反 XBAR_LATENCY_MIN，合法透传就不再合法。
  if (!a_presenting_ && !a_q_.empty()) {
    const UpBeat b = a_q_.front();
    a_q_.pop_front();
    ChanA s = b.sig;
    // 错误公式：link 位多移一位。注意 link == 0 时退化成正确值，
    // 负向用例必须用 link >= 1。
    s.source = inj.bad_source_map
                   ? ((b.link << (up_.o + 1)) | b.sig.source)
                   : map_source(b.link, b.sig.source);
    if (inj.tamper_a_payload) {
      tamper_payload(s.data, 0xDEADBEEFCAFEBABEull);
      s.address ^= 0x100;  // 保持 8 字节对齐，不连带触发 A_ADDR_ALIGN
    }
    A.set_signal(s);
    A.set_valid();
    a_presenting_ = true;
  }
  // 下游 C 发送：同 A 的寄存转发 + source 重映射（义务 13 的 tb 镜像）。
  if (!c_presenting_ && !c_q_.empty()) {
    const UpCBeat b = c_q_.front();
    c_q_.pop_front();
    ChanC s = b.sig;
    s.source = inj.bad_c_source_map
                   ? ((b.link << (up_.o + 1)) | b.sig.source)
                   : map_source(b.link, b.sig.source);
    if (inj.tamper_c_payload) {
      tamper_payload(s.data, 0x0F0F0F0F0F0F0F0Full);
      s.address ^= 0x100;  // 保持 8B 对齐，不连带触发 C_ACQ_MASK_FULL
    }
    C.set_signal(s);
    C.set_valid();
    c_presenting_ = true;
  }
  // 下游 E 发送：透传 sink（tamper_e_sink 时翻转——E 只有这一个字段）。
  if (!e_presenting_ && !e_q_.empty()) {
    const UpEBeat b = e_q_.front();
    e_q_.pop_front();
    ChanE s = b.sig;
    if (inj.tamper_e_sink) s.sink ^= 1u;
    E.set_signal(s);
    E.set_valid();
    e_presenting_ = true;
  }

  // ---- 4. 上游 A 接收（组合侧：master 已 tick，*a_valid 是本周期值）----
  // 固定优先级 link 0 -> N-1，本周期至多接受一条（下游是单通道）。
  bool accepted = false;
  for (uint32_t i = 0; i < n_; ++i) {
    const bool room = a_q_.size() + fab_q_.size() < kMaxQueue;
    up_a_[i].set_ready(!inj.stall_a_forever && !accepted && room);
    if (!up_a_[i].fire()) continue;
    accepted = true;
    const ChanA sig = up_a_[i].get_signal();
    if (inj.drop_a) {
      // 吞掉：握手成立但 beat 永不转发 -> XBAR_A_NO_DROP
    } else if (inj.fast_forward_d) {
      // 同周期伪造上游 D：上游 D 握手与上游 A 握手同拍发生
      // -> XBAR_LATENCY_MIN（也连带 XBAR_D_NO_INVENT，负向用例只断言目标规则）。
      // 请求本身不下游。
      d_sig_[i] = fabricate_ack(sig);
      up_d_[i].set_signal(d_sig_[i]);
      up_d_[i].set_valid();
      d_presenting_[i] = true;
    } else if (inj.invent_d) {
      // 延 2 拍伪造上游 D：cd == ca + 2 不违反延迟下界，但没有对应的下游 D
      // -> XBAR_D_NO_INVENT。请求本身不下游。
      fab_q_.push_back({i, fabricate_ack(sig), cycle_ + 2});
    } else {
      a_q_.push_back({i, sig});
      if (inj.duplicate_a) a_q_.push_back({i, sig});  // -> XBAR_A_NO_INVENT
    }
  }
  // 上游 C/E 接收：与 A 同构（组合侧、固定优先级、每周期至多一条）。
  // 未 bind 守卫：level < C 时 up_c_/up_e_ 不 bind，不能调 fire()。
  bool accepted_c = false;
  for (uint32_t i = 0; i < n_; ++i) {
    if (!up_c_[i].is_bound()) continue;
    const bool room = c_q_.size() < kMaxQueue;
    up_c_[i].set_ready(!accepted_c && room);
    if (!up_c_[i].fire()) continue;
    accepted_c = true;
    const ChanC sig = up_c_[i].get_signal();
    if (inj.drop_c) {
      // -> XBAR_C_NO_DROP
    } else {
      c_q_.push_back({i, sig});
      if (inj.duplicate_c) c_q_.push_back({i, sig});  // -> XBAR_C_NO_INVENT
    }
  }
  bool accepted_e = false;
  for (uint32_t i = 0; i < n_; ++i) {
    if (!up_e_[i].is_bound()) continue;
    const bool room = e_q_.size() < kMaxQueue;
    up_e_[i].set_ready(!accepted_e && room);
    if (!up_e_[i].fire()) continue;
    accepted_e = true;
    const ChanE sig = up_e_[i].get_signal();
    if (inj.drop_e) {
      // -> XBAR_E_NO_DROP
    } else {
      e_q_.push_back({i, sig});
      if (inj.duplicate_e) e_q_.push_back({i, sig});  // -> XBAR_E_NO_INVENT
    }
  }

  // ---- 5. 上游 D 发送 ----
  // 5a. invent_d 的延时伪造响应
  while (!fab_q_.empty() && fab_q_.front().ready_cycle <= cycle_ &&
         !d_presenting_[fab_q_.front().link]) {
    const Fabricated f = fab_q_.front();
    fab_q_.pop_front();
    d_sig_[f.link]       = f.sig;
    up_d_[f.link].set_signal(f.sig);
    up_d_[f.link].set_valid();
    d_presenting_[f.link] = true;
  }
  // 5b. 下游回来的真响应。被拒（目标 link 正挂着别的 beat）时保持队首，
  //     下拍重试——§5 rule 2 的 tb 侧镜像。
  if (!d_q_.empty()) {
    const ChanD rsp = d_q_.front();
    uint32_t link = unmap_link(rsp.source);
    if (inj.corrupt_route) link = (link + 1) % n_;  // -> XBAR_D_ROUTE
    if (link < n_ && !d_presenting_[link]) {
      ChanD s = rsp;
      // 翻转低位的错误反映射。负向用例的 up_source 任意（xor 1 必变）。
      s.source = inj.bad_source_unmap ? (unmap_source(rsp.source) ^ 1u)
                                      : unmap_source(rsp.source);
      if (inj.tamper_d_payload) {
        s.denied = !s.denied;
        s.size   = static_cast<uint8_t>((s.size + 1) & 7);
      }
      d_sig_[link]        = s;
      up_d_[link].set_signal(s);
      up_d_[link].set_valid();
      d_presenting_[link] = true;
      d_q_.pop_front();
    }
  }

  // ---- 5c. 上游 B 发送：按 b_source 反映射单播（义务 13 的 tb 镜像）----
  if (!b_q_.empty()) {
    const ChanB probe = b_q_.front();
    uint32_t link = unmap_link(probe.source);
    if (inj.corrupt_b_route) link = (link + 1) % n_;  // -> XBAR_B_ROUTE
    if (link < n_ && !b_presenting_[link]) {
      ChanB s = probe;
      s.source = unmap_source(probe.source);
      if (inj.tamper_b_payload) {
        s.param   = static_cast<uint8_t>((s.param + 1) & 3);  // 仍在 Cap 域内
        s.address ^= 0x100;  // 保持 8B 对齐
      }
      b_sig_[link]        = s;
      up_b_[link].set_signal(s);
      up_b_[link].set_valid();
      b_presenting_[link] = true;
      b_q_.pop_front();
      if (inj.duplicate_b) b_q_.push_back(probe);  // -> XBAR_B_NO_INVENT
    }
  }

  // ---- 6. 下游 D.ready / B.ready：无限缓冲，无条件接受 ----
  D.set_ready();
  B.set_ready();

  ++cycle_;
}

}  // namespace tl
