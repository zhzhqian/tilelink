#include "cache/l1.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <utility>

namespace cache {
namespace {

bool needs_tip(tl::OpA op) {
  switch (op) {
  case tl::OpA::PutFullData:
  case tl::OpA::PutPartialData:
  case tl::OpA::ArithmeticData:
  case tl::OpA::LogicalData:
    return true;
  case tl::OpA::Get:
  case tl::OpA::Intent:
    return false;
  default:
    assert(false && "CPU must not issue coherence opcodes");
    return false;
  }
}

// Operate on an unsigned bit pattern so ADD wraps instead of overflowing a
// signed integer. MIN/MAX select signed or unsigned comparison by opcode.
template <typename U, typename S>
U atomic_result(U old, U operand, tl::OpA op, uint8_t param) {
  if (op == tl::OpA::LogicalData) {
    switch (static_cast<tl::LogOp>(param)) {
    case tl::LogOp::XOR: return old ^ operand;
    case tl::LogOp::OR: return old | operand;
    case tl::LogOp::AND: return old & operand;
    case tl::LogOp::SWAP: return operand;
    }
  } else {
    switch (static_cast<tl::AriOp>(param)) {
    case tl::AriOp::MIN:
      return static_cast<S>(old) < static_cast<S>(operand) ? old : operand;
    case tl::AriOp::MAX:
      return static_cast<S>(old) > static_cast<S>(operand) ? old : operand;
    case tl::AriOp::MINU: return std::min(old, operand);
    case tl::AriOp::MAXU: return std::max(old, operand);
    case tl::AriOp::ADD: return static_cast<U>(old + operand);
    }
  }
  assert(false && "invalid atomic subopcode");
  return old;
}

} // namespace

L1Cache::L1Cache(const tl::LinkParams &p, const L1Config &cfg)
    : p_(p), cfg_(cfg),
      lines_(static_cast<size_t>(cfg.geom.sets) * cfg.geom.ways),
      source_pool_(1u << p.o) {
  cfg_.geom.check();
  assert(cfg_.mshr_n != 0 && p_.w == kLineBytes && p_.level == tl::Level::C);
  assert(p_.o >= 1 && p_.o <= 6);
}

L1Cache::Line &L1Cache::way(uint32_t set, uint32_t index) {
  return lines_[static_cast<size_t>(set) * cfg_.geom.ways + index];
}
const L1Cache::Line &L1Cache::way(uint32_t set, uint32_t index) const {
  return lines_[static_cast<size_t>(set) * cfg_.geom.ways + index];
}

L1Cache::Line *L1Cache::find(uint64_t addr) {
  const uint32_t set = cfg_.geom.index_of(addr);
  const uint64_t tag = cfg_.geom.tag_of(addr);
  for (uint32_t i = 0; i < cfg_.geom.ways; ++i) {
    Line &l = way(set, i);
    if (l.valid && l.tag == tag && l.perm != tl::Perm::N)
      return &l;
  }
  return nullptr;
}
const L1Cache::Line *L1Cache::find(uint64_t addr) const {
  return const_cast<L1Cache *>(this)->find(addr);
}

L1Cache::Miss *L1Cache::find_miss(uint64_t line) {
  for (auto &m : misses_)
    if (m.line == line && (!m.grant_received || m.next < m.requests.size()))
      return &m;
  return nullptr;
}

bool L1Cache::can_accept() const {
  // The caller supplies the address only to push(), so readiness cannot make a
  // same-line exception when every MSHR is occupied.
  if (probe_pending_ || accepted_this_cycle_ || misses_.size() >= cfg_.mshr_n)
    return false;
  // can_accept() has no address argument. If a set has no unreserved way,
  // accepting an arbitrary new miss could not be honored. Backpressure rather
  // than advertising readiness and then asserting in push().
  for (uint32_t set = 0; set < cfg_.geom.sets; ++set) {
    bool available = false;
    for (uint32_t i = 0; i < cfg_.geom.ways; ++i)
      available = available || !way(set, i).reserved;
    if (!available)
      return false;
  }
  for (const auto &m : misses_) {
    const Line &l = way(cfg_.geom.index_of(m.line), m.way);
    if (m.release_needed && !m.release_sent && l.valid)
      return false; // the victim is locked until its Release is presented
  }
  for (const auto &m : misses_)
    if (m.grant_received && m.next < m.requests.size())
      return false; // the single array port is draining a merged queue
  // A fill consumes this cycle's sole data-array port. D is registered: the
  // beat visible to us now was presented by the manager on the previous tick.
  if (D.is_bound() && D.is_valid() && D.is_ready()) {
    const tl::OpD op = D.get_signal().opcode;
    if (op == tl::OpD::Grant || op == tl::OpD::GrantData)
      return false;
  }
  return true;
}

void L1Cache::push(const Txn &t) { (void)submit(t); }

size_t L1Cache::submit(const Txn &t, CpuAccessKind kind) {
  assert(can_accept() && "L1 CPU request issued while not ready");
  assert(t.opcode != tl::OpA::AcquireBlock && t.opcode != tl::OpA::AcquirePerm);
  assert(t.size <= p_.max_size());
  if (t.opcode == tl::OpA::ArithmeticData ||
      t.opcode == tl::OpA::LogicalData)
    assert(tl::atomic_size_ok(t.size) && "unsupported L1 atomic width");
  (void)tl::active_mask(p_, t.address, t.size);

  assert(kind == CpuAccessKind::Normal ||
         (tl::atomic_size_ok(t.size) &&
          ((kind == CpuAccessKind::LoadReserved && t.opcode == tl::OpA::Get) ||
           (kind == CpuAccessKind::StoreConditional &&
            t.opcode == tl::OpA::PutFullData))));
  const size_t index = next_index_;
  accepted_this_cycle_ = true;
  CpuReq req;
  req.txn = t;
  req.kind = kind;
  req.index = next_index_++;
  req.accepted = cycle_;
  req.ready = cycle_ + cfg_.hit_latency;
  const uint64_t addr = cfg_.geom.line_of(t.address);
  ++stamp_;

  if (Miss *m = find_miss(addr)) {
    if (needs_tip(t.opcode) && !m->acquire_presented &&
        m->grow == tl::Grow::NtoB)
      m->grow = tl::Grow::NtoT;
    m->requests.push_back(req);
    return index;
  }

  Line *existing = find(addr);
  const tl::Perm old = existing == nullptr ? tl::Perm::N : existing->perm;
  if (existing != nullptr && !existing->reserved &&
      (!needs_tip(t.opcode) || old == tl::Perm::T)) {
    existing->stamp = stamp_;
    if (needs_tip(t.opcode))
      existing->dirty = true;
    hits_.push_back(req);
    return index;
  }

  const uint32_t set = cfg_.geom.index_of(addr);
  uint32_t selected = cfg_.geom.ways;
  if (existing != nullptr && !existing->reserved) {
    selected = static_cast<uint32_t>(existing - &way(set, 0));
  } else {
    // Allocate on miss: reserve the way now, rather than on receipt of D.
    for (uint32_t i = 0; i < cfg_.geom.ways; ++i) {
      const Line &l = way(set, i);
      if (!l.valid && !l.reserved) {
        selected = i;
        break;
      }
    }
    if (selected == cfg_.geom.ways) {
      uint64_t oldest = std::numeric_limits<uint64_t>::max();
      for (uint32_t i = 0; i < cfg_.geom.ways; ++i) {
        const Line &l = way(set, i);
        if (!l.reserved && l.stamp < oldest) {
          oldest = l.stamp;
          selected = i;
        }
      }
    }
  }
  assert(selected < cfg_.geom.ways && "all ways reserved by outstanding misses");
  Line &victim = way(set, selected);
  Miss miss;
  miss.line = addr;
  miss.victim_line = cfg_.geom.addr_of(victim.tag, set);
  miss.way = selected;
  miss.grow = tl::make_grow_perm(old, needs_tip(t.opcode) ? tl::Perm::T
                                                            : tl::Perm::B);
  miss.present_at = req.ready + 1;
  miss.release_needed = victim.valid && victim.perm != tl::Perm::N &&
                        (victim.tag != cfg_.geom.tag_of(addr));
  miss.release_acked = !miss.release_needed;
  if (miss.release_needed)
    ++miss.present_at;
  victim.reserved = true;
  miss.requests.push_back(req);
  misses_.push_back(std::move(miss));
  return index;
}

bool L1Cache::idle() const {
  return hits_.empty() && misses_.empty() && !probe_pending_ &&
         !A.is_valid() && !C.is_valid() && !E.is_valid() && grant_acks_.empty();
}

const std::vector<Rsp> &L1Cache::done() const { return done_; }

std::vector<Rsp> L1Cache::take_done() {
  std::vector<Rsp> result;
  result.swap(done_);
  return result;
}
void L1Cache::clear_reservation() { reservation_valid_ = false; }
bool L1Cache::reserved(uint64_t address, uint8_t size) const {
  return reservation_valid_ && reservation_address_ == address &&
         reservation_size_ == size;
}
void L1Cache::set_access_observer(std::function<void(const CpuAccessEvent &)> o) {
  access_observer_ = std::move(o);
}
void L1Cache::set_permission_observer(std::function<void(uint64_t)> o) {
  permission_observer_ = std::move(o);
}
void L1Cache::lose_permission(uint64_t line) {
  if (reservation_valid_ && cfg_.geom.line_of(reservation_address_) == line)
    clear_reservation();
  if (permission_observer_) permission_observer_(line);
}

void L1Cache::finish_cpu(const CpuReq &req, Line &line, bool denied,
                         bool corrupt) {
  Rsp r;
  r.txn_index = req.index;
  r.a_cycle = req.accepted;
  r.d_cycle = cycle_;
  r.retire_cycle = cycle_;
  r.size = req.txn.size;
  r.source = req.txn.source;
  r.denied = denied;
  r.corrupt = corrupt;
  const tl::OpA op = req.txn.opcode;
  r.opcode = op == tl::OpA::Intent ? tl::OpD::HintAck
           : (op == tl::OpA::Get || op == tl::OpA::ArithmeticData ||
              op == tl::OpA::LogicalData) ? tl::OpD::AccessAckData
                                         : tl::OpD::AccessAck;
  if (!denied) {
    assert(line.perm >= tl::Perm::B);
    assert(!needs_tip(op) || line.perm == tl::Perm::T);
    const tl::mask_t active = tl::active_mask(p_, req.txn.address, req.txn.size);
    const uint32_t off = static_cast<uint32_t>(req.txn.address & (p_.w - 1));
    const uint32_t bytes = 1u << req.txn.size;
    switch (op) {
    case tl::OpA::Get:
      r.data = line.data;
      if (req.kind == CpuAccessKind::LoadReserved) {
        reservation_valid_ = true;
        reservation_address_ = req.txn.address;
        reservation_size_ = req.txn.size;
      }
      break;
    case tl::OpA::PutFullData:
    case tl::OpA::PutPartialData: {
      if (req.kind == CpuAccessKind::StoreConditional) {
        const bool success = reserved(req.txn.address, req.txn.size);
        clear_reservation();
        r.opcode = tl::OpD::AccessAckData;
        tl::beat_set_u64(r.data, off, bytes, success ? 0 : 1);
        if (!success) break;
      }
      if (reservation_valid_ && cfg_.geom.line_of(reservation_address_) ==
          cfg_.geom.line_of(req.txn.address)) clear_reservation();
      const tl::mask_t write_mask = op == tl::OpA::PutFullData
                                        ? active : (active & req.txn.mask);
      for (uint32_t i = 0; i < p_.w; ++i)
        if (tl::test_bit(write_mask, i))
          line.data[i] = req.txn.data[i];
      line.dirty = true;
      break;
    }
    case tl::OpA::ArithmeticData:
    case tl::OpA::LogicalData: {
      const uint64_t before = tl::beat_get_u64(line.data, off, bytes);
      const uint64_t operand = tl::beat_get_u64(req.txn.data, off, bytes);
      uint64_t after = 0;
      if (bytes == 4)
        after = atomic_result<uint32_t, int32_t>(
            static_cast<uint32_t>(before), static_cast<uint32_t>(operand),
            op, req.txn.param);
      else
        after = atomic_result<uint64_t, int64_t>(before, operand, op,
                                                 req.txn.param);
      tl::beat_set_u64(r.data, off, bytes, before);
      tl::beat_set_u64(line.data, off, bytes, after);
      line.dirty = true;
      if (reservation_valid_ && cfg_.geom.line_of(reservation_address_) ==
          cfg_.geom.line_of(req.txn.address)) clear_reservation();
      break;
    }
    case tl::OpA::Intent:
      break;
    default:
      assert(false && "not a CPU operation");
    }
  }
  if (access_observer_) access_observer_(CpuAccessEvent{req.txn, r, req.kind});
  done_.push_back(r);
}

void L1Cache::handle_response(const ChanD &d) {
  if (d.opcode == tl::OpD::ReleaseAck) {
    for (auto &m : misses_) {
      if (m.release_needed && m.release_sent && !m.release_acked &&
          m.release_source == d.source) {
        m.release_acked = true;
        source_pool_.free(m.release_source);
        return;
      }
    }
    return;
  }
  if (d.opcode != tl::OpD::Grant && d.opcode != tl::OpD::GrantData)
    return;
  for (auto &m : misses_) {
    if (!m.acquire_sent || m.grant_received || d.source != m.source)
      continue;
    m.grant_received = true;
    m.denied = d.denied;
    m.corrupt = d.corrupt;
    m.sink = d.sink;
    m.next_cycle = cycle_;
    Line &l = way(cfg_.geom.index_of(m.line), m.way);
    if (!d.denied) {
      if (d.opcode == tl::OpD::GrantData)
        l.data = d.data;
      l.tag = cfg_.geom.tag_of(m.line);
      l.valid = true;
      l.perm = tl::get_cap_perm(static_cast<tl::Cap>(d.param));
      l.dirty = false;
      l.stamp = ++stamp_;
    }
    l.reserved = !d.denied && l.perm == tl::Perm::B &&
                 std::any_of(m.requests.begin() + static_cast<std::ptrdiff_t>(m.next),
                             m.requests.end(), [](const CpuReq &req) {
      return needs_tip(req.txn.opcode);
    });
    // E is registered: it cannot be presented before the next cycle after D
    // was presented. We receive D one cycle after its wire handshake.
    grant_acks_.push_back(GrantAck{d.sink, cycle_ + 1});
    return;
  }
}

void L1Cache::handle_c_fire() {
  if (!C.has_fired())
    return;
  const ChanC c = C.get_signal();
  C.clear_fire();
  if (c_is_release_) {
    for (auto &m : misses_) {
      if (m.release_needed && m.release_presented && !m.release_sent &&
          m.release_source == c.source) {
        m.release_sent = true;
        Line &l = way(cfg_.geom.index_of(m.line), m.way);
        lose_permission(m.victim_line);
        l.valid = false;
        l.perm = tl::Perm::N;
        l.dirty = false;
        break;
      }
    }
  } else {
    probe_pending_ = false;
  }
}

void L1Cache::handle_probe() {
  if (B.fire()) {
    probe_.sig = B.get_signal();
    probe_pending_ = true;
  }
  B.set_ready(!probe_pending_);
}

void L1Cache::present_c() {
  if (C.is_valid())
    return;
  // Release must precede the corresponding Acquire even if L2 responds to
  // the Release after the Acquire was presented.
  for (auto &m : misses_) {
    if (!m.release_needed || m.release_sent ||
        cycle_ + 1 < m.present_at || !source_pool_.has_free())
      continue;
    Line &l = way(cfg_.geom.index_of(m.line), m.way);
    const uint64_t victim_line =
        cfg_.geom.addr_of(l.tag, cfg_.geom.index_of(m.line));
    // A write accepted just before this miss may not have reached the single
    // array port yet. Releasing now would send its old data to L2.
    const bool prior_access_pending = std::any_of(
        hits_.begin(), hits_.end(), [&](const CpuReq &req) {
          return cfg_.geom.line_of(req.txn.address) == victim_line;
        });
    if (prior_access_pending)
      continue;
    ChanC c;
    c.opcode = l.dirty ? tl::OpC::ReleaseData : tl::OpC::Release;
    c.param = static_cast<uint8_t>(tl::make_prune_perm(l.perm, tl::Perm::N));
    c.address = cfg_.geom.addr_of(l.tag, cfg_.geom.index_of(m.line));
    c.size = p_.max_size();
    c.source = source_pool_.alloc();
    c.data = l.dirty ? l.data : tl::Beat{};
    m.release_source = c.source;
    m.release_presented = true;
    C.set_signal(c);
    C.set_valid();
    // A cannot overtake a Release postponed by C-channel contention.
    m.present_at = std::max(m.present_at, cycle_ + 1);
    c_is_release_ = true;
    return;
  }
  if (!probe_pending_)
    return;
  const ChanB &b = probe_.sig;
  // A voluntary Release must finish before acknowledging a Probe of the
  // same line (TileLink-C per-line serialization / Figure 30).
  for (const Miss &m : misses_) {
    if (m.release_needed && !m.release_acked) {
      if (m.victim_line == cfg_.geom.line_of(b.address))
        return;
    }
  }
  // Accepted array hits precede relinquishing their permission. Holding a
  // Probe while they drain is bounded; can_accept() stops new admissions.
  if (std::any_of(hits_.begin(), hits_.end(), [&](const CpuReq &r) {
        return cfg_.geom.line_of(r.txn.address) == cfg_.geom.line_of(b.address);
      })) return;
  Line *l = find(b.address);
  const tl::Perm current = l == nullptr ? tl::Perm::N : l->perm;
  const tl::Perm target = tl::get_cap_perm(static_cast<tl::Cap>(b.param));
  const bool shrink = target < current;
  ChanC c;
  c.opcode = tl::OpC::ProbeAck;
  if (l != nullptr && l->dirty && shrink && b.opcode == tl::OpB::ProbeBlock) {
    c.opcode = tl::OpC::ProbeAckData;
    c.data = l->data;
  }
  c.param = shrink
      ? static_cast<uint8_t>(tl::make_prune_perm(current, target))
      : static_cast<uint8_t>(tl::make_report_perm(current));
  c.address = b.address;
  c.source = b.source;
  c.size = b.size;
  if (shrink && l != nullptr) {
    lose_permission(cfg_.geom.line_of(b.address));
    l->perm = target;
    l->dirty = false;
    if (target == tl::Perm::N)
      l->valid = false;
  }
  C.set_signal(c);
  C.set_valid();
  c_is_release_ = false;
}

void L1Cache::present_a() {
  if (A.is_valid() || !source_pool_.has_free())
    return;
  for (auto &m : misses_) {
    if (m.acquire_sent || cycle_ < m.present_at ||
        (m.release_needed && !m.release_sent))
      continue;
    ChanA a;
    a.opcode = tl::OpA::AcquireBlock;
    a.param = static_cast<uint8_t>(m.grow);
    a.address = m.line;
    a.mask = tl::full_mask(p_);
    a.size = p_.max_size();
    a.source = source_pool_.alloc();
    m.source = a.source;
    m.acquire_presented = true;
    A.set_signal(a);
    A.set_valid();
    return;
  }
}

void L1Cache::tick() {
  // Sender-side fired flags persist from the previous receiver tick. Retire
  // them before presenting a new beat on the same channel.
  if (A.has_fired()) {
    const uint32_t src = A.get_signal().source;
    A.clear_fire();
    for (auto &m : misses_)
      if (m.acquire_presented && !m.acquire_sent && m.source == src) {
        m.acquire_sent = true;
        break;
      }
  }
  handle_c_fire();
  if (E.has_fired()) {
    const uint32_t sink = E.get_signal().sink;
    E.clear_fire();
    for (auto &m : misses_)
      if (m.grant_received && !m.grant_acked && m.sink == sink) {
        m.grant_acked = true;
        source_pool_.free(m.source);
        break;
      }
  }
  if (B.is_bound())
    handle_probe();
  D.set_ready();
  bool filled = false;
  if (D.fire()) {
    const ChanD d = D.get_signal();
    filled = d.opcode == tl::OpD::Grant || d.opcode == tl::OpD::GrantData;
    handle_response(d);
  }

  // Fill bypasses the array for the first request; following requests in
  // the same MSHR consume one array port each, in original accept order.
  bool busy = false;
  // A newly filled request bypasses the array, but still wins this cycle
  // over all already queued merged requests and ordinary hits.
  for (auto &m : misses_) {
    if (!filled || m.next != 0 || !m.grant_received ||
        m.source != D.get_signal().source)
      continue;
    Line &l = way(cfg_.geom.index_of(m.line), m.way);
    finish_cpu(m.requests[m.next], l, m.denied, m.corrupt);
    ++m.next;
    m.next_cycle = cycle_ + 1;
    busy = true;
    break;
  }
  if (!busy) {
    for (auto &m : misses_) {
      if (!m.grant_received || m.next >= m.requests.size() ||
          cycle_ < m.next_cycle)
        continue;
      Line &l = way(cfg_.geom.index_of(m.line), m.way);
      if (!m.denied && needs_tip(m.requests[m.next].txn.opcode) &&
          l.perm != tl::Perm::T)
        continue; // an already-issued read miss needs a later permission round
      finish_cpu(m.requests[m.next], l, m.denied, m.corrupt);
      ++m.next;
      m.next_cycle = cycle_ + 1;
      busy = true;
      break;
    }
  }
  if (!busy) {
    for (auto it = hits_.begin(); it != hits_.end(); ++it) {
      if (it->ready > cycle_)
        continue;
      Line *line = find(it->txn.address);
      assert(line != nullptr && "hit line displaced before pending CPU access");
      finish_cpu(*it, *line);
      hits_.erase(it);
      break;
    }
  }

  // The CPU-side retirement is independent of C/E cleanup. Keep the source
  // reserved through GrantAck and a victim's source through ReleaseAck.
  for (auto it = misses_.begin(); it != misses_.end();) {
    if (it->grant_received && it->grant_acked && it->release_acked &&
        it->next == it->requests.size())
      it = misses_.erase(it);
    else
      ++it;
  }

  for (auto &m : misses_) {
    if (!m.grant_received || !m.grant_acked || m.denied ||
        m.next >= m.requests.size())
      continue;
    Line &l = way(cfg_.geom.index_of(m.line), m.way);
    if (l.perm == tl::Perm::B && needs_tip(m.requests[m.next].txn.opcode)) {
      // No duplicate outstanding Acquire: finish the read's GrantAck first,
      // then upgrade the same MSHR to T without refetching its data.
      m.grow = tl::Grow::BtoT;
      m.present_at = cycle_ + 1;
      m.acquire_presented = false;
      m.acquire_sent = false;
      m.grant_received = false;
      m.grant_acked = false;
    }
  }
  present_c();
  present_a();
  if (!E.is_valid() && !grant_acks_.empty() &&
      cycle_ >= grant_acks_.front().ready) {
    ChanE e;
    e.sink = grant_acks_.front().sink;
    grant_acks_.pop_front();
    E.set_signal(e);
    E.set_valid();
  }
  accepted_this_cycle_ = false;
  ++cycle_;
}

} // namespace cache
