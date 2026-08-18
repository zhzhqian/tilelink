#include "xbar_checker.h"

#include <cassert>
#include <cstdio>

namespace tl {

TlXbarChecker::TlXbarChecker(const LinkParams& up, const LinkParams& down,
                             uint32_t n_masters, WatchdogLimits w)
    : up_(up), down_(down), n_(n_masters), w_(w), links_(n_masters) {
  assert(n_masters >= 1);
  assert(down.o >= up.o + ceil_log2(n_masters) &&
         "downstream source space must fit link bits + upstream source bits");
  assert(down.o <= 31 && "source is uint32_t");
}

uint32_t TlXbarChecker::ceil_log2(uint32_t v) {
  assert(v >= 1);
  uint32_t s = 0;
  uint32_t x = 1;
  while (x < v) {
    x <<= 1;
    ++s;
  }
  return s;
}

void TlXbarChecker::attach_up(uint32_t i, const OutPort<ChanA>& master_a,
                              const OutPort<ChanD>& xbar_d) {
  assert(i < n_);
  links_[i].a = &master_a;
  links_[i].d = &xbar_d;
}

void TlXbarChecker::attach_down(const OutPort<ChanA>& xbar_a,
                                const OutPort<ChanD>& slave_d) {
  dn_a_ = &xbar_a;
  dn_d_ = &slave_d;
}

void TlXbarChecker::attach_up_c(uint32_t i, const OutPort<ChanC>& master_c,
                                const OutPort<ChanE>& master_e,
                                const OutPort<ChanB>& xbar_b) {
  assert(i < n_);
  links_[i].b = &xbar_b;
  links_[i].c = &master_c;
  links_[i].e = &master_e;
}

void TlXbarChecker::attach_down_c(const OutPort<ChanB>& slave_b,
                                  const OutPort<ChanC>& xbar_c,
                                  const OutPort<ChanE>& xbar_e) {
  dn_b_ = &slave_b;
  dn_c_ = &xbar_c;
  dn_e_ = &xbar_e;
}

void TlXbarChecker::fail(uint64_t cycle, const char* rule, std::string detail) {
  v_.push_back(Violation{cycle, rule, std::move(detail)});
}

bool TlXbarChecker::a_payload_eq(const ChanA& x, const ChanA& y) {
  return x.opcode == y.opcode && x.param == y.param && x.size == y.size &&
         x.address == y.address && x.mask == y.mask && x.data == y.data &&
         x.corrupt == y.corrupt;
}

bool TlXbarChecker::d_payload_eq(const ChanD& x, const ChanD& y) {
  return x.opcode == y.opcode && x.param == y.param && x.size == y.size &&
         x.sink == y.sink && x.denied == y.denied && x.data == y.data &&
         x.corrupt == y.corrupt;
}

bool TlXbarChecker::b_payload_eq(const ChanB& x, const ChanB& y) {
  return x.opcode == y.opcode && x.param == y.param && x.size == y.size &&
         x.address == y.address && x.mask == y.mask;
}

bool TlXbarChecker::c_payload_eq(const ChanC& x, const ChanC& y) {
  return x.opcode == y.opcode && x.param == y.param && x.size == y.size &&
         x.address == y.address && x.data == y.data && x.corrupt == y.corrupt;
}

namespace {
std::string dec(uint64_t v) { return std::to_string(v); }
std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}
}  // namespace

void TlXbarChecker::handle_up_d(uint64_t cycle, uint32_t link,
                                const ChanD& sig) {
  // 主匹配：按 (link, up_source) 找对应的下游 D beat。
  bool matched = false;
  for (auto it = pend_d_.begin(); it != pend_d_.end(); ++it) {
    if (decode_link(up_, it->first) == link &&
        decode_source(up_, it->first) == sig.source) {
      if (!d_payload_eq(it->second.sig, sig)) {
        fail(cycle, rule::kXbarDPayload,
             "upstream link " + dec(link) + " d_source=" + dec(sig.source) +
                 " payload differs from downstream beat (down_source=" +
                 dec(it->first) + ")");
      }
      pend_d_.erase(it);
      matched = true;
      break;
    }
  }
  if (!matched) {
    // fallback：按 payload 找（source 不算）。走到这里说明 (link, source) 对不上。
    for (auto it = pend_d_.begin(); it != pend_d_.end(); ++it) {
      if (!d_payload_eq(it->second.sig, sig)) continue;
      if (decode_link(up_, it->first) != link) {
        fail(cycle, rule::kXbarDRoute,
             "downstream D (down_source=" + dec(it->first) +
                 ") belongs to link " + dec(decode_link(up_, it->first)) +
                 " but was delivered on link " + dec(link));
      } else {
        fail(cycle, rule::kXbarDSourceUnmap,
             "link " + dec(link) + " got d_source=" + dec(sig.source) +
                 " but downstream down_source=" + dec(it->first) +
                 " unmasks to " + dec(decode_source(up_, it->first)));
      }
      pend_d_.erase(it);
      matched = true;
      break;
    }
  }
  if (!matched) {
    fail(cycle, rule::kXbarDNoInvent,
         "upstream link " + dec(link) + " d_source=" + dec(sig.source) +
             " has no corresponding downstream D handshake");
  }

  // 最小延迟：上游 d_cycle >= 上游 a_cycle + 2（义务 8b + 端口协议）。
  auto lit = lat_.find({link, sig.source});
  if (lit != lat_.end()) {
    if (cycle < lit->second + 2) {
      fail(cycle, rule::kXbarLatencyMin,
           "upstream d_cycle=" + dec(cycle) + " < a_cycle=" + dec(lit->second) +
               " + 2 on link " + dec(link) + " source=" + dec(sig.source));
    }
    lat_.erase(lit);
  }
}

void TlXbarChecker::handle_down_a(uint64_t cycle, const ChanA& sig) {
  const uint32_t ds   = sig.source;
  const uint32_t link = decode_link(up_, ds);
  const uint32_t src  = decode_source(up_, ds);

  auto it = pend_a_.find({link, src});
  if (it != pend_a_.end()) {
    if (!a_payload_eq(it->second.sig, sig)) {
      fail(cycle, rule::kXbarAPayload,
           "downstream a_source=" + dec(ds) + " (link " + dec(link) +
               ", up_source=" + dec(src) +
               ") payload differs from the upstream beat accepted at cycle " +
               dec(it->second.cycle));
    }
    pend_a_.erase(it);
  } else {
    // fallback：按 payload 找。找到 = 真 beat 但 source 映射错；找不到 = 凭空造。
    bool found = false;
    for (auto pit = pend_a_.begin(); pit != pend_a_.end(); ++pit) {
      if (!a_payload_eq(pit->second.sig, sig)) continue;
      const uint32_t want = encode(up_, pit->first.first, pit->first.second);
      fail(cycle, rule::kXbarASourceMap,
           "downstream a_source=" + dec(ds) + " but the matching upstream "
           "beat (link " + dec(pit->first.first) + ", up_source=" +
               dec(pit->first.second) + ") maps to " + dec(want));
      pend_a_.erase(pit);
      found = true;
      break;
    }
    if (!found) {
      fail(cycle, rule::kXbarANoInvent,
           "downstream a_source=" + dec(ds) + " addr=" + hex(sig.address) +
               " has no corresponding upstream A handshake");
    }
  }
  down_out_[ds] = sig;
}

// B：下游 → 上游单播。主匹配按 down_source（上游 beat 的 source 应等于
// decode_source）；fallback 按 payload 找，区分"路由错"与"source 还原错"。
void TlXbarChecker::handle_up_b(uint64_t cycle, uint32_t link,
                                const ChanB& sig) {
  bool matched = false;
  for (auto it = pend_b_.begin(); it != pend_b_.end(); ++it) {
    if (decode_link(up_, it->first) == link &&
        decode_source(up_, it->first) == sig.source) {
      if (!b_payload_eq(it->second.sig, sig)) {
        fail(cycle, rule::kXbarBPayload,
             "upstream link " + dec(link) + " b_source=" + dec(sig.source) +
                 " payload differs from downstream beat (down_source=" +
                 dec(it->first) + ")");
      }
      pend_b_.erase(it);
      matched = true;
      break;
    }
  }
  if (!matched) {
    for (auto it = pend_b_.begin(); it != pend_b_.end(); ++it) {
      if (!b_payload_eq(it->second.sig, sig)) continue;
      if (decode_link(up_, it->first) != link) {
        fail(cycle, rule::kXbarBRoute,
             "downstream B (down_source=" + dec(it->first) +
                 ") belongs to link " + dec(decode_link(up_, it->first)) +
                 " but was delivered on link " + dec(link));
      } else {
        fail(cycle, rule::kXbarBRoute,
             "link " + dec(link) + " got b_source=" + dec(sig.source) +
                 " but downstream down_source=" + dec(it->first) +
                 " unmasks to " + dec(decode_source(up_, it->first)));
      }
      pend_b_.erase(it);
      matched = true;
      break;
    }
  }
  if (!matched) {
    fail(cycle, rule::kXbarBNoInvent,
         "upstream link " + dec(link) + " b_source=" + dec(sig.source) +
             " has no corresponding downstream B handshake");
  }
}

// C：上游 → 下游合并 + source 重映射（义务 13）。结构与 handle_down_a 对偶。
void TlXbarChecker::handle_down_c(uint64_t cycle, const ChanC& sig) {
  const uint32_t ds   = sig.source;
  const CKey     key{decode_link(up_, ds),
                     static_cast<uint32_t>(sig.opcode),
                     decode_source(up_, ds)};

  auto it = pend_c_.find(key);
  if (it != pend_c_.end()) {
    if (!c_payload_eq(it->second.sig, sig)) {
      fail(cycle, rule::kXbarCPayload,
           "downstream c_source=" + dec(ds) + " payload differs from the "
           "upstream beat accepted at cycle " + dec(it->second.cycle));
    }
    pend_c_.erase(it);
    return;
  }
  // fallback：按 payload 找。找到 = 真 beat 但 source 映射错；找不到 = 凭空造。
  for (auto pit = pend_c_.begin(); pit != pend_c_.end(); ++pit) {
    if (!c_payload_eq(pit->second.sig, sig)) continue;
    const uint32_t want = encode(up_, std::get<0>(pit->first),
                                 std::get<2>(pit->first));
    fail(cycle, rule::kXbarCSourceMap,
         "downstream c_source=" + dec(ds) + " but the matching upstream beat "
         "(link " + dec(std::get<0>(pit->first)) + ", up_source=" +
             dec(std::get<2>(pit->first)) + ") maps to " + dec(want));
    pend_c_.erase(pit);
    return;
  }
  fail(cycle, rule::kXbarCNoInvent,
       "downstream c_source=" + dec(ds) + " addr=" + hex(sig.address) +
           " has no corresponding upstream C handshake");
}

// E：上游 → 下游合并，e_sink 透传（sink 是下游命名空间，§6.4）。
void TlXbarChecker::handle_down_e(uint64_t cycle, const ChanE& sig) {
  auto it = pend_e_.find(sig.sink);
  if (it != pend_e_.end()) {
    pend_e_.erase(it);
    return;
  }
  if (!pend_e_.empty()) {
    // 有在途 E 但 sink 对不上：透传被改写。E 只有 sink 一个字段，
    // "payload 不符"与"sink 错"是同一件事。
    fail(cycle, rule::kXbarEPassthrough,
         "downstream e_sink=" + dec(sig.sink) + " matches no pending upstream "
         "E beat (" + dec(pend_e_.size()) + " pending)");
    return;
  }
  fail(cycle, rule::kXbarENoInvent,
       "downstream e_sink=" + dec(sig.sink) +
           " has no corresponding upstream E handshake");
}

void TlXbarChecker::sample(uint64_t cycle) {
  assert(dn_a_ != nullptr && dn_d_ != nullptr &&
         "TlXbarChecker::sample() before attach_down()");
  for (uint32_t i = 0; i < n_; ++i) {
    assert(links_[i].a != nullptr && links_[i].d != nullptr &&
           "TlXbarChecker::sample() before attach_up() on some link");
  }
  assert((!have_last_cycle_ || cycle >= last_cycle_) &&
         "TlXbarChecker::sample() called with a decreasing cycle");
  have_last_cycle_ = true;
  last_cycle_      = cycle;

  // 顺序是 load-bearing：
  //  * 上游 A 先于上游 D —— fast_forward 注入会让两者同拍发生，延迟检查必须能
  //    看到本拍刚登记的 a_cycle。合法 DUT 不受影响：master 到响应周期的下一拍
  //    才能复用 source（寄存侧才知道响应到达），故合法行为里这两个事件永不同拍。
  //    同拍 source 复用本身是 §6.4 违规，由上游 monitor 的 A_SOURCE_UNIQUE 负责。
  //  * 下游 D 先于下游 A —— 下游 source 复用的同拍串扰同理规避。
  for (uint32_t i = 0; i < n_; ++i) {
    const OutPort<ChanA>& a = *links_[i].a;
    if (a.is_valid() && a.is_ready()) {
      pend_a_[{i, a.get_signal().source}] = UpAPending{a.get_signal(), cycle, false};
      lat_[{i, a.get_signal().source}]    = cycle;
    }
  }
  for (uint32_t i = 0; i < n_; ++i) {
    const OutPort<ChanD>& d = *links_[i].d;
    if (d.is_valid() && d.is_ready()) handle_up_d(cycle, i, d.get_signal());
  }
  if (dn_d_->is_valid() && dn_d_->is_ready()) {
    pend_d_[dn_d_->get_signal().source] = DownDPending{dn_d_->get_signal(), cycle, false};
    down_out_.erase(dn_d_->get_signal().source);  // 该请求已被应答
  }
  if (dn_a_->is_valid() && dn_a_->is_ready()) handle_down_a(cycle, dn_a_->get_signal());

  // ---- TL-C 通道 ----
  // 顺序：下游 B 先于上游 B（NO_INVENT 判据读 pend_b_；合法 DUT 寄存转发
  // 差至少一拍，这里只是让 stub 的 fast-forward 注入也报在正确的规则上）；
  // 上游 C/E 先于下游 C/E（同 handle_down_a 与上游 A 的关系）。
  const bool is_c = dn_b_ != nullptr;
  assert(!is_c || up_.level == Level::C);
  if (is_c) {
    assert(dn_c_ != nullptr && dn_e_ != nullptr &&
           "TlXbarChecker::sample() before attach_down_c()");
    if (dn_b_->is_valid() && dn_b_->is_ready()) {
      pend_b_[dn_b_->get_signal().source] = BPending{dn_b_->get_signal(), cycle, false};
    }
    for (uint32_t i = 0; i < n_; ++i) {
      assert(links_[i].b != nullptr && links_[i].c != nullptr &&
             links_[i].e != nullptr &&
             "TlXbarChecker::sample() before attach_up_c() on some link");
      const OutPort<ChanB>& b = *links_[i].b;
      if (b.is_valid() && b.is_ready()) handle_up_b(cycle, i, b.get_signal());
      const OutPort<ChanC>& c = *links_[i].c;
      if (c.is_valid() && c.is_ready()) {
        pend_c_[CKey{i, static_cast<uint32_t>(c.get_signal().opcode),
                      c.get_signal().source}] = UPCPending{c.get_signal(), cycle, false};
      }
      const OutPort<ChanE>& e = *links_[i].e;
      if (e.is_valid() && e.is_ready()) {
        pend_e_[e.get_signal().sink] = EPending{i, cycle, false};
      }
    }
    if (dn_c_->is_valid() && dn_c_->is_ready()) handle_down_c(cycle, dn_c_->get_signal());
    if (dn_e_->is_valid() && dn_e_->is_ready()) handle_down_e(cycle, dn_e_->get_signal());
  }

  // ---- 看门狗 ----
  for (auto& kv : pend_a_) {
    if (!kv.second.drop_reported &&
        cycle > kv.second.cycle + w_.xbar_a_forward_limit) {
      fail(cycle, rule::kXbarANoDrop,
           "upstream beat (link " + dec(kv.first.first) + ", up_source=" +
               dec(kv.first.second) + ") accepted at cycle " +
               dec(kv.second.cycle) + " never reached the downstream link "
               "(limit=" + dec(w_.xbar_a_forward_limit) + ")");
      kv.second.drop_reported = true;
    }
  }
  for (auto& kv : pend_d_) {
    if (!kv.second.drop_reported &&
        cycle > kv.second.cycle + w_.xbar_d_forward_limit) {
      fail(cycle, rule::kXbarDNoDrop,
           "downstream D beat (down_source=" + dec(kv.first) +
               ") accepted at cycle " + dec(kv.second.cycle) +
               " never reached an upstream link (limit=" +
               dec(w_.xbar_d_forward_limit) + ")");
      kv.second.drop_reported = true;
    }
  }
  for (auto& kv : pend_b_) {
    if (!kv.second.drop_reported &&
        cycle > kv.second.cycle + w_.xbar_b_forward_limit) {
      fail(cycle, rule::kXbarBNoDrop,
           "downstream B beat (down_source=" + dec(kv.first) +
               ") accepted at cycle " + dec(kv.second.cycle) +
               " never reached an upstream link (limit=" +
               dec(w_.xbar_b_forward_limit) + ")");
      kv.second.drop_reported = true;
    }
  }
  for (auto& kv : pend_c_) {
    if (!kv.second.drop_reported &&
        cycle > kv.second.cycle + w_.xbar_c_forward_limit) {
      fail(cycle, rule::kXbarCNoDrop,
           "upstream C beat (link " + dec(std::get<0>(kv.first)) +
               ", up_source=" + dec(std::get<2>(kv.first)) +
               ") accepted at cycle " + dec(kv.second.cycle) +
               " never reached the downstream link (limit=" +
               dec(w_.xbar_c_forward_limit) + ")");
      kv.second.drop_reported = true;
    }
  }
  for (auto& kv : pend_e_) {
    if (!kv.second.drop_reported &&
        cycle > kv.second.cycle + w_.xbar_e_forward_limit) {
      fail(cycle, rule::kXbarENoDrop,
           "upstream E beat (link " + dec(kv.second.link) + ", sink=" +
               dec(kv.first) + ") accepted at cycle " + dec(kv.second.cycle) +
               " never reached the downstream link (limit=" +
               dec(w_.xbar_e_forward_limit) + ")");
      kv.second.drop_reported = true;
    }
  }

  // XBAR_A_STALL：任一上游 present 被拒，且 checker 视角无任何在途
  // （下游无未答复请求 && 无已接受未转发的 beat —— 后者是 §5.2 的 busy 豁免，
  // 只看线上信号的 checker 必须把它算进豁免，否则对合法实现误报）。
  bool rejected = false;
  for (uint32_t i = 0; i < n_; ++i) {
    if (links_[i].a->is_valid() && !links_[i].a->is_ready()) rejected = true;
  }
  const bool exempt = !down_out_.empty() || !pend_a_.empty();
  if (rejected && !exempt) {
    if (!stall_) {
      stall_          = true;
      stall_reported_ = false;
      stall_start_    = cycle;
    } else if (!stall_reported_ &&
               cycle - stall_start_ >= w_.xbar_a_stall_limit) {
      fail(cycle, rule::kXbarAStall,
           "upstream A rejected for " + dec(cycle - stall_start_ + 1) +
               " consecutive cycles while nothing is in flight downstream "
               "(limit=" + dec(w_.xbar_a_stall_limit) + ")");
      stall_reported_ = true;
    }
  } else {
    stall_ = false;
  }
}

}  // namespace tl
