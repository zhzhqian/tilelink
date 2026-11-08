#include "cache/l2.h"

#include <algorithm>
#include <cassert>

namespace cache {
namespace {

bool is_acquire(OpA op) {
  return op == OpA::AcquireBlock || op == OpA::AcquirePerm;
}

Cap probe_cap(const ChanA &a) {
  if (is_acquire(a.opcode))
    return static_cast<Grow>(a.param) == Grow::NtoB ? Cap::toB : Cap::toN;
  if (a.opcode == OpA::Get ||
      (a.opcode == OpA::Intent &&
       static_cast<HintOp>(a.param) == HintOp::PrefetchRead))
    return Cap::toB;
  return Cap::toN;
}

OpD response_op(const ChanA &a) {
  switch (a.opcode) {
  case OpA::Get:
  case OpA::ArithmeticData:
  case OpA::LogicalData:
    return OpD::AccessAckData;
  case OpA::PutFullData:
  case OpA::PutPartialData:
    return OpD::AccessAck;
  case OpA::Intent:
    return OpD::HintAck;
  case OpA::AcquireBlock:
    return static_cast<Grow>(a.param) == Grow::BtoT ? OpD::Grant
                                                    : OpD::GrantData;
  case OpA::AcquirePerm:
    return OpD::Grant;
  }
  return OpD::AccessAck;
}

// ADD is performed on unsigned bit patterns; only MIN/MAX interpret signed
// operands. This avoids signed overflow for both the 32- and 64-bit ALUs.
template <typename U, typename S>
U atomic_result(U old, U operand, const ChanA &a) {
  if (a.opcode == OpA::LogicalData) {
    switch (static_cast<LogOp>(a.param)) {
    case LogOp::XOR:
      return old ^ operand;
    case LogOp::OR:
      return old | operand;
    case LogOp::AND:
      return old & operand;
    case LogOp::SWAP:
      return operand;
    }
  } else {
    switch (static_cast<AriOp>(a.param)) {
    case AriOp::MIN:
      return static_cast<S>(old) < static_cast<S>(operand) ? old : operand;
    case AriOp::MAX:
      return static_cast<S>(old) > static_cast<S>(operand) ? old : operand;
    case AriOp::MINU:
      return std::min(old, operand);
    case AriOp::MAXU:
      return std::max(old, operand);
    case AriOp::ADD:
      return static_cast<U>(old + operand);
    }
  }
  return old;
}

} // namespace
// ============================ L2Directory ============================

L2Directory::Entry &L2Directory::at(uint32_t set, uint32_t way) {
  assert(set < geom_.sets && way < geom_.ways);
  return entries_[static_cast<size_t>(set) * geom_.ways + way];
}

const L2Directory::Entry &L2Directory::at(uint32_t set, uint32_t way) const {
  assert(set < geom_.sets && way < geom_.ways);
  return entries_[static_cast<size_t>(set) * geom_.ways + way];
}

std::optional<L2Directory::Location> L2Directory::match(uint64_t addr) const {
  const uint32_t set = geom_.index_of(addr);
  const uint64_t tag = geom_.tag_of(addr);
  for (uint32_t way = 0; way < geom_.ways; ++way) {
    const Entry &entry = at(set, way);
    if (entry.valid && entry.tag == tag)
      return Location{set, way};
  }
  return std::nullopt;
}

L2Directory::Location L2Directory::allocate(uint64_t addr) {
  if (const auto hit = match(addr); hit.has_value())
    return *hit;

  const uint32_t set = geom_.index_of(addr);
  for (uint32_t way = 0; way < geom_.ways; ++way) {
    Entry &entry = at(set, way);
    if (!entry.valid) {
      entry.valid = true;
      entry.tag = geom_.tag_of(addr);
      entry.sharers = 0;
      entry.tip_owners = 0;
      return Location{set, way};
    }
  }

  // directory ways = l1.ways * n_l1。若这里耗尽，说明某个 L1 在同一 set
  // 中持有的 line 数超过了自身 ways，或 Release 尚未被纳入 per-line 串行化。
  assert(false && "perfect L1-derived L2 directory exhausted");
  return Location{set, 0};
}

void L2Directory::erase(uint64_t addr) {
  const auto hit = match(addr);
  if (hit.has_value())
    at(hit->first, hit->second).reset();
}

L2Cache::L2Cache(const LinkParams &up, const LinkParams &down,
                 const CacheParams &cfg, uint32_t up_o)
    : up_(up), down_(down), params_(cfg), up_o_(up_o != 0 ? up_o : up.o),
      lines_(static_cast<size_t>(cfg.l2.geom.lines())),
      directory_(cfg.directory_geometry()), source_pool_(1u << down.o),
      sink_pool_(1u << up.i) {
  cfg.check();
  assert(up.w == kLineBytes && down.w == kLineBytes);
  assert(up.level == Level::C && down.level == Level::UL);
  assert(up.o >= 1 && up.o <= 6 && down.o >= 1 && down.o <= 6);
  assert(up.i >= 1 && up.i <= 6 && up_o_ <= up.o);
  assert(cfg.l2.txn_slots != 0);
}

L2Cache::Line &L2Cache::way(uint32_t set, uint32_t index) {
  return lines_[static_cast<size_t>(set) * params_.l2.geom.ways + index];
}
const L2Cache::Line &L2Cache::way(uint32_t set, uint32_t index) const {
  return lines_[static_cast<size_t>(set) * params_.l2.geom.ways + index];
}
uint32_t L2Cache::find(uint64_t address) const {
  const auto &g = params_.l2.geom;
  for (uint32_t i = 0; i < g.ways; ++i) {
    const Line &l = way(g.index_of(address), i);
    if (l.valid && l.tag == g.tag_of(address))
      return i;
  }
  return UINT32_MAX;
}
uint32_t L2Cache::victim(uint32_t set) const {
  uint32_t selected = UINT32_MAX;
  for (uint32_t i = 0; i < params_.l2.geom.ways; ++i) {
    const Line &l = way(set, i);
    if (l.reserved)
      continue;
    if (!l.valid)
      return i;
    if (selected == UINT32_MAX || l.stamp < way(set, selected).stamp)
      selected = i;
  }
  return selected;
}
L2Cache::Request *L2Cache::request(uint64_t id) {
  for (auto &r : requests_)
    if (r.id == id)
      return &r;
  return nullptr;
}
bool L2Cache::line_busy(uint64_t address) const {
  const uint64_t line = params_.l2.geom.line_of(address);
  for (const auto &r : requests_)
    if (params_.l2.geom.line_of(r.a.address) == line)
      return true;
  for (const auto &r : releases_)
    if (params_.l2.geom.line_of(r.c.address) == line)
      return true;
  for (const auto &i : installs_)
    if (i.address == line || i.victim_address == line)
      return true;
  return false;
}
bool L2Cache::in_range(uint64_t address, uint64_t bytes) const {
  return address >= params_.dram_base && bytes <= params_.dram_bytes &&
         address - params_.dram_base <= params_.dram_bytes - bytes;
}
bool L2Cache::idle() const {
  return requests_.empty() && releases_.empty() && down_pending_.empty() &&
         down_inflight_.empty() && installs_.empty() && !probe_.active &&
         !up_b.is_valid() && !up_d.is_valid() && !dn_a.is_valid();
}

void L2Cache::retire_outputs() {
  if (up_b.has_fired())
    up_b.clear_fire();
  if (dn_a.has_fired()) {
    const uint32_t source = dn_a.get_signal().source;
    const auto it = down_inflight_.find(source);
    if (it != down_inflight_.end() && it->second.write) {
      for (auto &i : installs_)
        if (i.id == it->second.owner)
          i.writeback_presented = true;
    }
    dn_a.clear_fire();
  }
  if (up_d.has_fired()) {
    const ChanD d = up_d.get_signal();
    up_d.clear_fire();
    if (d.opcode == OpD::ReleaseAck) {
      auto it = std::find_if(
          releases_.begin(), releases_.end(),
          [&](const Release &r) { return r.c.source == d.source; });
      if (it != releases_.end())
        releases_.erase(it);
    } else {
      auto it = std::find_if(
          requests_.begin(), requests_.end(),
          [&](const Request &r) { return r.a.source == d.source; });
      if (it != requests_.end()) {
        if (is_acquire(it->a.opcode))
          it->awaiting_e = true;
        else
          requests_.erase(it);
      }
    }
  }
}

void L2Cache::receive_e() {
  up_e.set_ready();
  if (!up_e.fire())
    return;
  const uint32_t sink = up_e.get_signal().sink;
  auto it =
      std::find_if(requests_.begin(), requests_.end(), [&](const Request &r) {
        return r.awaiting_e && r.d.sink == sink;
      });
  if (it != requests_.end()) {
    retired_sinks_.push_back(sink);
    requests_.erase(it);
  }
}

void L2Cache::update_directory(uint64_t address, uint32_t link, Perm perm) {
  const auto hit = directory_.match(address);
  if (!hit.has_value() || link >= params_.n_l1)
    return;
  auto &e = directory_.at(hit->first, hit->second);
  if (perm == Perm::N)
    e.del_sharer(link);
  else if (perm == Perm::B) {
    e.add_sharer(link);
    e.clear_tip(link);
  } else
    e.set_tip(link);
  if (e.get_sharers() == 0)
    e.reset();
}

void L2Cache::queue_install(uint64_t address, const Beat &data, bool dirty,
                            uint64_t owner) {
  Install i;
  i.id = next_id_++;
  i.owner = owner;
  i.address = params_.l2.geom.line_of(address);
  i.data = data;
  i.dirty = dirty;
  installs_.push_back(i);
}
void L2Cache::queue_writeback(uint64_t address, const Beat &data,
                              uint64_t owner) {
  DownRequest d;
  d.id = next_id_++;
  d.owner = owner;
  d.address = address;
  d.data = data;
  d.write = true;
  d.present_at = cycle_;
  down_pending_.push_back(d);
}

void L2Cache::accept_writeback(uint64_t address, const Beat &data) {
  // A Release can race a stale-owner recall. Keep its newest bytes in the
  // reserved victim, rather than enqueueing an install behind that same lock.
  for (auto &i : installs_) {
    if (i.victim_address == address && !i.waiting_writeback) {
      Line &l = way(params_.l2.geom.index_of(address), i.way);
      l.data = data;
      l.dirty = true;
      return;
    }
  }
  queue_install(address, data, true);
}

void L2Cache::receive_c() {
  // Independent storage for Releases and ProbeAcks: a blocked A/D transaction
  // must not prevent the response that lets its Probe round complete.
  up_c.set_ready();
  if (!up_c.fire())
    return;
  const ChanC c = up_c.get_signal();
  if (c.param > static_cast<uint8_t>(Report::NtoN))
    return; // invalid wire fields belong to the monitor, not an assert helper
  const uint64_t line = params_.l2.geom.line_of(c.address);
  const uint32_t link = link_of(c.source);
  if (c.opcode == OpC::Release || c.opcode == OpC::ReleaseData) {
    releases_.push_back(Release{c, cycle_ + 1});
    update_directory(line, link, get_prune_report_perm(c.param));
    if (c.opcode == OpC::ReleaseData)
      accept_writeback(line, c.data);
    return;
  }
  if (c.opcode != OpC::ProbeAck && c.opcode != OpC::ProbeAckData)
    return;
  if (!probe_.active || probe_.address != line || probe_.source != c.source)
    return; // malformed echoes are diagnosed by the protocol monitor
  update_directory(line, link, get_prune_report_perm(c.param));
  if (probe_.for_install) {
    auto it =
        std::find_if(installs_.begin(), installs_.end(),
                     [&](const Install &i) { return i.id == probe_.owner; });
    if (it != installs_.end()) {
      if (c.opcode == OpC::ProbeAckData) {
        Line &l = way(params_.l2.geom.index_of(line), it->way);
        l.data = c.data;
        l.dirty = true;
      }
      it->probe_todo = clr_bit(it->probe_todo, probe_.link);
      it->probe_at = cycle_ + 1;
    }
    probe_.active = false;
    return;
  }
  Request *r = request(probe_.owner);
  if (r != nullptr) {
    if (c.opcode == OpC::ProbeAckData) {
      r->data = c.data;
      accept_writeback(line, c.data);
    }
    r->probe_todo = clr_bit(r->probe_todo, probe_.link);
    r->respond_at = std::max(r->respond_at, cycle_ + 1);
    r->probe_at = cycle_ + 1;
  }
  probe_.active = false;
}

void L2Cache::receive_down() {
  // Consume the previous cycle's D before changing readiness. An always-ready
  // registered input is a one-beat skid slot, including latency-zero replies.
  if (dn_d.fire()) {
    const ChanD d = dn_d.get_signal();
    auto it = down_inflight_.find(d.source);
    if (it != down_inflight_.end()) {
      const DownRequest down = it->second;
      down_inflight_.erase(it);
      source_pool_.free(d.source);
      if (!down.write) {
        Request *r = request(down.owner);
        if (r != nullptr) {
          r->respond_at = cycle_; // a miss is not gated by the hit latency
          if (d.denied) {
            r->d.opcode =
                is_acquire(r->a.opcode) ? OpD::Grant : response_op(r->a);
            r->d.source = r->a.source;
            r->d.size = r->a.size;
            r->d.denied = true;
            r->d.corrupt = denied_corrupt(r->d.opcode);
            if (is_acquire(r->a.opcode))
              r->d.sink = sink_pool_.alloc();
            r->response_ready = true;
          } else {
            r->data = d.data;
            r->data_ready = true;
            queue_install(down.address, d.data, false, r->id);
          }
        }
      }
    }
  }
  dn_d.set_ready();
}

void L2Cache::install_data() {
  const auto &g = params_.l2.geom;
  for (auto it = installs_.begin(); it != installs_.end();) {
    Install &i = *it;
    const uint32_t set = g.index_of(i.address);
    if (i.way == UINT32_MAX) {
      i.way = find(i.address);
      const bool resident = i.way != UINT32_MAX;
      if (resident && way(set, i.way).reserved) {
        i.way = UINT32_MAX;
        ++it;
        continue;
      }
      if (!resident)
        i.way = victim(set);
      if (i.way == UINT32_MAX) {
        ++it;
        continue;
      }
      Line &l = way(set, i.way);
      if (!resident && l.valid && l.dirty) {
        i.victim_address = g.addr_of(l.tag, set);
        l.reserved = true;
        const auto entry = directory_.match(i.victim_address);
        if (entry.has_value())
          i.probe_todo =
              directory_.at(entry->first, entry->second).get_tip_owners();
        i.probe_at = cycle_ + 1;
      }
    }
    if (i.victim_address != UINT64_MAX && !i.waiting_writeback) {
      // A hit/upgrade accepted before this victim was selected can still give
      // a client T. Finish that transaction before deciding which owner to
      // recall or snapshotting the dirty bytes into an immutable writeback.
      const bool busy = std::any_of(
          requests_.begin(), requests_.end(), [&](const Request &r) {
            return params_.l2.geom.line_of(r.a.address) == i.victim_address;
          });
      if (busy) {
        ++it;
        continue;
      }
      const auto entry = directory_.match(i.victim_address);
      const uint8_t tips =
          entry.has_value()
              ? directory_.at(entry->first, entry->second).get_tip_owners()
              : uint8_t{0};
      // A voluntary Release can remove a target before B is presented.
      if (!probe_.active || !probe_.for_install || probe_.owner != i.id)
        i.probe_todo = tips;
      if (i.probe_todo != 0 ||
          (probe_.active && probe_.for_install && probe_.owner == i.id)) {
        ++it;
        continue;
      }
      Line &l = way(set, i.way);
      queue_writeback(i.victim_address, l.data, i.id);
      l.valid = false;
      i.waiting_writeback = true;
    }
    if (i.waiting_writeback && !i.writeback_presented) {
      ++it;
      continue;
    }
    Line &l = way(set, i.way);
    const bool resident = l.valid && l.tag == g.tag_of(i.address);
    l.data = i.data;
    l.tag = g.tag_of(i.address);
    l.valid = true;
    l.dirty = i.dirty;
    l.reserved = false;
    // A data-bearing C updates the existing copy, not its demand-access LRU.
    if (!resident || i.owner != 0)
      l.stamp = ++stamp_;
    if (i.owner != 0) {
      Request *r = request(i.owner);
      if (r != nullptr)
        r->data_ready = true;
    }
    it = installs_.erase(it);
  }
}

void L2Cache::present_down() {
  if (dn_a.is_valid() || !source_pool_.has_free())
    return;
  for (auto it = down_pending_.begin(); it != down_pending_.end(); ++it) {
    if (cycle_ < it->present_at)
      continue;
    // A read of an evicted line cannot overtake its buffered writeback.
    const bool same_line = std::any_of(
        down_inflight_.begin(), down_inflight_.end(),
        [&](const auto &entry) { return entry.second.address == it->address; });
    if (same_line)
      continue;
    const uint32_t source = source_pool_.alloc();
    ChanA a;
    a.opcode = it->write ? OpA::PutFullData : OpA::Get;
    a.address = it->address;
    a.data = it->data;
    a.mask = full_mask(down_);
    a.size = down_.max_size();
    a.source = source;
    down_inflight_.emplace(source, *it);
    down_pending_.erase(it);
    dn_a.set_signal(a);
    dn_a.set_valid();
    return;
  }
}

void L2Cache::receive_a() {
  const bool free = requests_.size() < params_.l2.txn_slots;
  up_a.set_ready(free &&
                 (!up_a.is_valid() || !line_busy(up_a.get_signal().address)));
  if (!up_a.fire())
    return;
  Request r;
  r.id = next_id_++;
  r.a = up_a.get_signal();
  r.tag_at = cycle_ + params_.l2.tag_latency;
  r.respond_at = cycle_ + params_.l2.hit_latency;
  r.probe_at = r.tag_at + 1;
  requests_.push_back(r);
}

void L2Cache::check_tags() {
  for (auto &r : requests_) {
    if (r.tag_checked || cycle_ < r.tag_at)
      continue;
    r.tag_checked = true;
    const uint32_t w = find(r.a.address);
    r.data_hit = w != UINT32_MAX;
    // A BtoT may have waited in the xbar while an older transaction probed
    // its requester to N. It was legal when accepted by the L1 link, but it
    // is no longer permission-only: a Grant without data would revive the
    // invalidated L1's stale bytes. Re-evaluate directory ownership HERE.
    const auto dir = directory_.match(r.a.address);
    const uint32_t requester = link_of(r.a.source);
    const bool has_copy = dir.has_value() && requester < params_.n_l1 &&
        test_bit(directory_.at(dir->first, dir->second).get_sharers(), requester);
    r.permission_only = is_acquire(r.a.opcode) &&
        (r.a.opcode == OpA::AcquirePerm ||
         (static_cast<Grow>(r.a.param) == Grow::BtoT && has_copy));
    const bool permission_only = r.permission_only;
    if (w != UINT32_MAX || permission_only) {
      if (w != UINT32_MAX)
        r.data = way(params_.l2.geom.index_of(r.a.address), w).data;
      r.data_ready = true;
    } else {
      DownRequest d;
      d.id = next_id_++;
      d.owner = r.id;
      d.address = params_.l2.geom.line_of(r.a.address);
      d.present_at = cycle_ + 1;
      down_pending_.push_back(d);
    }
  }
}

void L2Cache::present_b() {
  for (const auto &i : installs_) {
    if (i.probe_todo == 0 || probe_.active || up_b.is_valid() ||
        cycle_ < i.probe_at)
      continue;
    const bool granting =
        std::any_of(requests_.begin(), requests_.end(), [&](const Request &r) {
          return params_.l2.geom.line_of(r.a.address) == i.victim_address;
        });
    if (granting)
      continue; // never recall a victim with an unanswered Grant/GrantAck
    const uint32_t link = lowest_bit_index(i.probe_todo);
    ChanB b;
    b.opcode = OpB::ProbeBlock;
    b.param = static_cast<uint8_t>(Cap::toB);
    b.address = i.victim_address;
    b.size = up_.max_size();
    b.mask = full_mask(up_);
    b.source = link << up_o_;
    probe_ = Probe{i.id, b.address, link, b.source, true, true};
    up_b.set_signal(b);
    up_b.set_valid();
  }
  for (auto &r : requests_) {
    if (!r.data_ready || r.response_ready || r.response_sent)
      continue;
    if (std::any_of(installs_.begin(), installs_.end(),
                    [&](const Install &i) { return i.owner == r.id; }))
      continue;
    if (!r.probes_started) {
      const auto hit = directory_.match(r.a.address);
      if (hit.has_value())
        r.probe_todo = directory_.at(hit->first, hit->second).get_sharers();
      if (is_acquire(r.a.opcode)) {
        const uint32_t link = link_of(r.a.source);
        r.probe_todo = link < params_.n_l1 ? clr_bit(r.probe_todo, link) : 0;
      }
      r.probes_started = true;
    }
    if (r.probe_todo == 0) {
      execute(r);
      continue;
    }
    if (probe_.active || up_b.is_valid() || cycle_ < r.probe_at)
      continue;
    const uint32_t link = lowest_bit_index(r.probe_todo);
    ChanB b;
    b.opcode =
        r.a.opcode == OpA::AcquirePerm ? OpB::ProbePerm : OpB::ProbeBlock;
    b.param = static_cast<uint8_t>(probe_cap(r.a));
    b.address = params_.l2.geom.line_of(r.a.address);
    b.size = up_.max_size();
    b.mask = full_mask(up_);
    b.source = (link << up_o_) | (r.a.source & ((1u << up_o_) - 1));
    probe_ = Probe{r.id, b.address, link, b.source, true};
    up_b.set_signal(b);
    up_b.set_valid();
  }
}

void L2Cache::execute(Request &r) {
  if (is_acquire(r.a.opcode) && !sink_pool_.has_free())
    return;
  ChanD d;
  d.opcode = response_op(r.a);
  if (r.a.opcode == OpA::AcquireBlock && !r.permission_only)
    d.opcode = OpD::GrantData;
  d.source = r.a.source;
  d.size = r.a.size;
  d.denied = r.a.size > up_.max_size() ||
             !in_range(r.a.address, uint64_t{1} << r.a.size) ||
             link_of(r.a.source) >= params_.n_l1;
  if (is_acquire(r.a.opcode)) {
    d.sink = sink_pool_.alloc();
    if (d.denied)
      d.opcode = OpD::Grant;
    else {
      const auto loc = directory_.allocate(r.a.address);
      auto &e = directory_.at(loc.first, loc.second);
      const bool tip = static_cast<Grow>(r.a.param) != Grow::NtoB;
      d.param = static_cast<uint8_t>(tip ? Cap::toT : Cap::toB);
      if (tip)
        e.set_tip(link_of(r.a.source));
      else {
        e.add_sharer(link_of(r.a.source));
        e.clear_tip(link_of(r.a.source));
      }
      if (d.opcode == OpD::GrantData)
        d.data = r.data;
    }
  } else if (!d.denied) {
    const uint32_t w = find(r.a.address);
    if (w == UINT32_MAX)
      return; // a C-channel reinstall is still waiting for its victim writeback
    Line &l = way(params_.l2.geom.index_of(r.a.address), w);
    const uint32_t off = static_cast<uint32_t>(r.a.address % kLineBytes);
    const uint32_t bytes = 1u << r.a.size;
    if (r.a.opcode == OpA::Get)
      d.data = r.data;
    else if (r.a.opcode == OpA::PutFullData ||
             r.a.opcode == OpA::PutPartialData) {
      for (uint32_t b = 0; b < kLineBytes; ++b)
        if (test_bit(r.a.mask, b))
          l.data[b] = r.a.data[b];
      l.dirty = true;
    } else if (r.a.opcode == OpA::ArithmeticData ||
               r.a.opcode == OpA::LogicalData) {
      d.denied =
          !atomic_size_ok(r.a.size) ||
          (r.a.opcode == OpA::ArithmeticData ? !is_arith_op_valid(r.a.param)
                                             : !is_logic_op_valid(r.a.param));
      if (!d.denied) {
        const uint64_t old = beat_get_u64(r.data, off, bytes);
        const uint64_t operand = beat_get_u64(r.a.data, off, bytes);
        const uint64_t result =
            bytes == 4 ? atomic_result<uint32_t, int32_t>(
                             static_cast<uint32_t>(old),
                             static_cast<uint32_t>(operand), r.a)
                       : atomic_result<uint64_t, int64_t>(old, operand, r.a);
        beat_set_u64(d.data, off, bytes, old);
        beat_set_u64(l.data, off, bytes, result);
        l.dirty = true;
      }
    }
  }
  d.corrupt = d.denied && denied_corrupt(d.opcode);
  r.d = d;
  r.response_ready = true;
}

void L2Cache::present_d() {
  if (up_d.is_valid())
    return;
  for (const auto &r : releases_) {
    if (cycle_ < r.respond_at)
      continue;
    ChanD d;
    d.opcode = OpD::ReleaseAck;
    d.source = r.c.source;
    d.size = r.c.size;
    up_d.set_signal(d);
    up_d.set_valid();
    return;
  }
  for (auto &r : requests_) {
    if (!r.response_ready || r.response_sent || cycle_ < r.respond_at)
      continue;
    if (!r.d.denied && r.data_hit) {
      const uint32_t w = find(r.a.address);
      if (w != UINT32_MAX)
        way(params_.l2.geom.index_of(r.a.address), w).stamp = ++stamp_;
    }
    up_d.set_signal(r.d);
    up_d.set_valid();
    r.response_sent = true;
    return;
  }
}

void L2Cache::tick() {
  // IDs remain occupied throughout the cycle that acknowledges them.
  for (uint32_t sink : retired_sinks_)
    sink_pool_.free(sink);
  retired_sinks_.clear();
  retire_outputs();
  receive_e();
  receive_c();
  receive_down();
  install_data();
  present_down(); // before tag decisions: downstream A generation is registered
  receive_a();
  check_tags();
  present_b();
  present_d();
  ++cycle_;
}

void L2Cache::poke(uint64_t address, const uint8_t *src, size_t n) {
  assert(src != nullptr || n == 0);
  assert(idle() && "poke must not race protocol transactions");
  for (size_t b = 0; b < n; ++b) {
    const uint64_t addr = address + b;
    const auto &g = params_.l2.geom;
    uint32_t w = find(addr);
    if (w == UINT32_MAX) {
      w = victim(g.index_of(addr));
      assert(w != UINT32_MAX);
      Line &l = way(g.index_of(addr), w);
      if (l.valid && l.dirty)
        queue_writeback(g.addr_of(l.tag, g.index_of(addr)), l.data, 0);
      l = Line{};
      l.valid = true;
      l.tag = g.tag_of(addr);
      l.stamp = ++stamp_;
    }
    way(g.index_of(addr), w).data[addr % kLineBytes] = src[b];
  }
}
void L2Cache::peek(uint64_t address, uint8_t *dst, size_t n) const {
  assert(dst != nullptr || n == 0);
  for (size_t b = 0; b < n; ++b) {
    const uint64_t addr = address + b;
    const uint32_t w = find(addr);
    assert(w != UINT32_MAX && "peek requires resident L2 data");
    dst[b] = way(params_.l2.geom.index_of(addr), w).data[addr % kLineBytes];
  }
}

} // namespace cache
