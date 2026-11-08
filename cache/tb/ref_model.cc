#include "ref_model.h"

#include <algorithm>
#include <cassert>
#include <cstdio>

#include "tl/slave.h" // kMinAtomicSize / kMaxAtomicSize

namespace cache {

const char *to_string(HitLevel l) {
  switch (l) {
  case HitLevel::L1Hit:
    return "L1Hit";
  case HitLevel::L1Upgrade:
    return "L1Upgrade";
  case HitLevel::L1Merge:
    return "L1Merge";
  case HitLevel::L2Hit:
    return "L2Hit";
  case HitLevel::DramMiss:
    return "DramMiss";
  case HitLevel::Denied:
    return "Denied";
  }
  return "?";
}

// ============================ RefArray ============================

RefArray::RefArray(const CacheGeometry &g)
    : g_(g), e_(static_cast<size_t>(g.sets) * g.ways) {
  g_.check();
}

RefArray::Entry &RefArray::at(uint32_t set, uint32_t way) {
  assert(set < g_.sets && way < g_.ways);
  return e_[static_cast<size_t>(set) * g_.ways + way];
}

const RefArray::Entry &RefArray::at(uint32_t set, uint32_t way) const {
  assert(set < g_.sets && way < g_.ways);
  return e_[static_cast<size_t>(set) * g_.ways + way];
}

const RefArray::Entry &RefArray::entry_of(uint64_t line, uint32_t way) const {
  return at(g_.index_of(line), way);
}

uint32_t RefArray::find(uint64_t line) const {
  const uint32_t set = g_.index_of(line);
  const uint64_t tag = g_.tag_of(line);
  for (uint32_t w = 0; w < g_.ways; ++w) {
    const Entry &e = at(set, w);
    if (e.valid && e.tag == tag)
      return w;
  }
  return kNoWay;
}

bool RefArray::holds(uint64_t line) const { return find(line) != kNoWay; }

uint32_t RefArray::victim(uint64_t line) const {
  const uint32_t set = g_.index_of(line);
  // 空位优先。**必须同时看 reserved**：一个已经被在途 MSHR 预定、但牺牲者刚被
  // Release 掉的 way 现在 !valid，若把它当空位交给第二条 miss，两次填充会落到同一
  // 个 way，其中一条的数据凭空消失（而且现象是"数据错"，离原因很远）。
  for (uint32_t w = 0; w < g_.ways; ++w) {
    const Entry &e = at(set, w);
    if (!e.valid && !e.reserved)
      return w;
  }
  // LRU：stamp 最小的未预定 way。
  uint32_t best = kNoWay;
  uint64_t best_stamp = 0;
  for (uint32_t w = 0; w < g_.ways; ++w) {
    const Entry &e = at(set, w);
    if (e.reserved)
      continue;
    if (best == kNoWay || e.stamp < best_stamp) {
      best = w;
      best_stamp = e.stamp;
    }
  }
  return best;
}

void RefArray::touch(uint64_t line, uint64_t stamp) {
  const uint32_t w = find(line);
  if (w == kNoWay)
    return;
  at(g_.index_of(line), w).stamp = stamp;
}

void RefArray::install(uint64_t line, uint32_t way, uint64_t stamp) {
  Entry &e = at(g_.index_of(line), way);
  e.valid = true;
  e.tag = g_.tag_of(line);
  e.stamp = stamp;
  e.reserved = false;
  e.dirty = false;
  e.perm = tl::Perm::N;
}

void RefArray::invalidate(uint64_t line) {
  const uint32_t w = find(line);
  if (w == kNoWay)
    return;
  Entry &e = at(g_.index_of(line), w);
  // **保留 reserved**：牺牲者被 Release 掉时，那个 way 已经被新 line 的 MSHR 预定了。
  // 一起清掉会让 victim() 把它当空位再发给另一条 miss。
  const bool res = e.reserved;
  e = Entry{};
  e.reserved = res;
}

std::string RefArray::dump_set(uint32_t set) const {
  char b[160];
  std::string s;
  std::snprintf(b, sizeof b, "set %u (%u ways):\n", set, g_.ways);
  s += b;
  for (uint32_t w = 0; w < g_.ways; ++w) {
    const Entry &e = at(set, w);
    std::snprintf(b, sizeof b,
                  "  way %u: valid=%d tag=0x%llx dirty=%d perm=%u"
                  " stamp=%llu reserved=%d\n",
                  w, e.valid ? 1 : 0,
                  static_cast<unsigned long long>(e.tag), e.dirty ? 1 : 0,
                  static_cast<unsigned>(e.perm),
                  static_cast<unsigned long long>(e.stamp),
                  e.reserved ? 1 : 0);
    s += b;
  }
  return s;
}

// ============================ RefDirectory ============================

RefDirectory::RefDirectory(const CacheGeometry &g)
    : g_(g), e_(static_cast<size_t>(g.sets) * g.ways) {
  g_.check();
}

RefDirectory::Entry &RefDirectory::at(uint32_t set, uint32_t way) {
  assert(set < g_.sets && way < g_.ways);
  return e_[static_cast<size_t>(set) * g_.ways + way];
}

const RefDirectory::Entry &RefDirectory::at(uint32_t set,
                                             uint32_t way) const {
  assert(set < g_.sets && way < g_.ways);
  return e_[static_cast<size_t>(set) * g_.ways + way];
}

uint32_t RefDirectory::find(uint64_t line) const {
  const uint32_t set = g_.index_of(line);
  const uint64_t tag = g_.tag_of(line);
  for (uint32_t way = 0; way < g_.ways; ++way) {
    const Entry &e = at(set, way);
    if (e.valid && e.tag == tag)
      return way;
  }
  return kNoWay;
}

uint32_t RefDirectory::allocate(uint64_t line) {
  const uint32_t set = g_.index_of(line);
  for (uint32_t way = 0; way < g_.ways; ++way) {
    Entry &e = at(set, way);
    if (!e.valid) {
      e.valid = true;
      e.tag = g_.tag_of(line);
      e.sharers = 0;
      return way;
    }
  }
  assert(false && "perfect L1-derived directory exhausted");
  return kNoWay;
}

uint8_t RefDirectory::sharers(uint64_t line) const {
  const uint32_t way = find(line);
  return way == kNoWay ? 0 : at(g_.index_of(line), way).sharers;
}

void RefDirectory::add_sharer(uint64_t line, uint32_t l1) {
  uint32_t way = find(line);
  if (way == kNoWay)
    way = allocate(line);
  Entry &e = at(g_.index_of(line), way);
  e.sharers = tl::set_bit(e.sharers, l1);
}

void RefDirectory::del_sharer(uint64_t line, uint32_t l1) {
  const uint32_t way = find(line);
  if (way == kNoWay)
    return;
  Entry &e = at(g_.index_of(line), way);
  e.sharers = tl::clr_bit(e.sharers, l1);
  if (e.sharers == 0)
    e = Entry{};
}

// ============================ CacheRefModel ============================

CacheRefModel::CacheRefModel(const CacheParams &cfg)
    : cfg_(cfg), l1_(cfg.l1.geom), l2_(cfg.l2.geom),
      directory_(cfg.directory_geometry()) {
  cfg_.check();
}

bool CacheRefModel::in_dram_range(uint64_t addr, uint64_t bytes) const {
  if (addr + bytes < addr)
    return false; // 回绕：一个明显越界的地址会被算成合法（slave.cc 同一处守卫）
  return addr >= cfg_.dram_base &&
         addr + bytes <= cfg_.dram_base + cfg_.dram_bytes;
}

bool CacheRefModel::needs_tip(const tl::Txn &t) {
  // Table 29：写与 atomic 要 T，读与 hint 只要 B。
  switch (t.opcode) {
  case tl::OpA::PutFullData:
  case tl::OpA::PutPartialData:
  case tl::OpA::ArithmeticData:
  case tl::OpA::LogicalData:
    return true;
  case tl::OpA::Get:
  case tl::OpA::Intent:
    return false;
  default:
    // Acquire* 由 L1 自己生成，不该出现在 CPU 请求里（l1.h 义务 1）。
    assert(false && "CPU request must not be an Acquire (L1 generates those)");
    return true;
  }
}

bool CacheRefModel::touches_data(const tl::Txn &t) {
  // Intent 什么都不做（§8："they never modify the value of data"），所以它不置脏。
  return t.opcode != tl::OpA::Intent;
}

uint64_t CacheRefModel::next_free_array_slot(uint64_t at) const {
  uint64_t c = at;
  while (array_busy_.count(c) != 0)
    ++c;
  return c;
}

void CacheRefModel::occupy_array(uint64_t cycle) {
  const bool inserted = array_busy_.insert(cycle).second;
  assert(inserted && "array slot double-booked: next_free_array_slot 没被调用");
  (void)inserted;
}

tl::Perm CacheRefModel::l1_perm(uint64_t line) const {
  const uint32_t w = l1_.find(line);
  if (w == RefArray::kNoWay)
    return tl::Perm::N;
  return l1_.entry_of(line, w).perm;
}

bool CacheRefModel::l1_dirty(uint64_t line) const {
  const uint32_t w = l1_.find(line);
  return w != RefArray::kNoWay && l1_.entry_of(line, w).dirty;
}

bool CacheRefModel::l2_dirty(uint64_t line) const {
  const uint32_t w = l2_.find(line);
  return w != RefArray::kNoWay && l2_.entry_of(line, w).dirty;
}

bool CacheRefModel::mshr_active(uint64_t line) const {
  return mshr_.count(line) != 0;
}

bool CacheRefModel::has_plan(size_t txn_index) const {
  return plans_.count(txn_index) != 0;
}

const AccessPlan &CacheRefModel::plan(size_t txn_index) const {
  auto it = plans_.find(txn_index);
  assert(it != plans_.end() && "no plan for that txn_index (on_accept not called)");
  return it->second;
}

AccessPlan CacheRefModel::on_accept(size_t txn_index, const tl::Txn &t,
                                    uint64_t cycle) {
  assert(!has_plan(txn_index) && "on_accept called twice for one txn_index");
  if (t.opcode == tl::OpA::ArithmeticData || t.opcode == tl::OpA::LogicalData) {
    assert(t.size >= tl::kMinAtomicSize &&
           t.size <= tl::kMaxAtomicSize &&
           "atomic size out of the ALU's range (l1.h 义务 1)");
  }

  AccessPlan p;
  p.txn_index = txn_index;
  p.accept_cycle = cycle;
  p.timing_exact = timing_exact_;
  const uint64_t line = l1_.geom().line_of(t.address);
  p.line = line;
  const uint64_t bytes = 1ull << t.size;
  const bool ranged = in_dram_range(t.address, bytes);
  const bool want_tip = needs_tip(t);
  const bool writes = touches_data(t) && want_tip;
  p.needs_tip = want_tip;
  ++stamp_;

  // ---------- 1. 已有在途 MSHR：并入（D11 义务 4）----------
  auto mit = mshr_.find(line);
  if (mit != mshr_.end()) {
    Mshr &m = mit->second;
    p.level = ranged ? HitLevel::L1Merge : HitLevel::Denied;
    p.l1_way = m.l1_way;
    if (writes) {
      m.write_after_fill = true;
      AccessPlan &root = plans_.at(m.queue.front());
      if (!m.acquire_presented && root.l1_grow == tl::Grow::NtoB)
        root.l1_grow = tl::Grow::NtoT;
      else if (root.l1_grow == tl::Grow::NtoB)
        p.timing_exact = false; // permission upgrade follows the read GrantAck
    }
    // 单端口：并入的请求从填充拍之后每拍一条按 push 序退休（§4.3）。
    //
    // 偏移是 `queue.size()` 而不是 `1 + queue.size()`：**队首也在 queue 里**（它是
    // 分配这个 MSHR 的那条请求，退休于 fill_cycle 本身）。加了那个 1 会让第一条并入
    // 的请求算成 fill+2，于是每条并入请求都晚一拍 —— 12 条自测里那条
    // SecondRequestToTheSameLineMergesIntoTheMshr 就是抓这个的。
    const uint64_t slot = next_free_array_slot(m.fill_cycle + m.queue.size());
    occupy_array(slot);
    p.earliest_cycle = m.fill_cycle + m.queue.size();
    p.timing_exact = p.timing_exact && plans_.at(m.queue.front()).timing_exact;
    p.retire_cycle = p.timing_exact ? slot : p.earliest_cycle;
    array_bookings_[txn_index] = slot;
    p.mshr_episode = m.episode;
    m.queue.push_back(txn_index);
    plans_[txn_index] = p;
    return p;
  }

  const uint32_t hit_way = l1_.find(line);
  const bool resident = hit_way != RefArray::kNoWay;
  const tl::Perm cur = resident ? l1_.entry_of(line, hit_way).perm : tl::Perm::N;

  // ---------- 2. 命中且权限足够 ----------
  if (resident && cur != tl::Perm::N &&
      (!want_tip || cur == tl::Perm::T)) {
    p.level = HitLevel::L1Hit;
    p.l1_way = hit_way;
    const uint64_t slot =
        next_free_array_slot(cycle + cfg_.l1.hit_latency);
    occupy_array(slot);
    p.retire_cycle = slot;
    p.earliest_cycle = cycle + cfg_.l1.hit_latency;
    array_bookings_[txn_index] = slot;
    l1_.touch(line, stamp_);
    if (writes)
      l1_.at(l1_.set_of(line), hit_way).dirty = true;
    plans_[txn_index] = p;
    return p;
  }

  // ---------- 3. 数据在、权限不足：升级（B -> T）----------
  if (resident && cur == tl::Perm::B && want_tip) {
    p.level = HitLevel::L1Upgrade;
    p.l1_way = hit_way;
    l1_.at(l1_.set_of(line), hit_way).reserved = true;
    p.l1_acquire = true;
    p.l1_grow = tl::Grow::BtoT;
    // 升级不搬数据（L2 回 Grant 而非 GrantData，见 slave.cc plan_op）。data
    // non-inclusive 下 L2 data 可以不驻留，但独立 directory 仍知道 requester 已持 B，
    // 因而权限升级仍走 E2，不需要为数据发下游 Get。
    const uint64_t acquire_present = cycle + cfg_.l1.hit_latency + 1;
    const uint64_t grant = acquire_present + cfg_.l2.hit_latency;
    const uint64_t slot = next_free_array_slot(grant + 1);
    occupy_array(slot);
    if (!mshr_.empty()) {
      for (const auto &kv : mshr_)
        on_contention(kv.first);
      p.timing_exact = false;
    }
    p.retire_cycle = p.timing_exact ? slot : grant + 1;
    p.earliest_cycle = grant + 1;
    array_bookings_[txn_index] = slot;
    Mshr m;
    m.episode = ++episode_;
    p.mshr_episode = m.episode;
    m.line = line;
    m.l1_way = hit_way;
    m.alloc_cycle = cycle;
    m.fill_cycle = grant + 1;
    m.write_after_fill = writes;
    m.queue.push_back(txn_index);
    mshr_[line] = m;
    plans_[txn_index] = p;
    return p;
  }

  // ---------- 4. miss：分配 MSHR + 选牺牲者 ----------
  assert(!mshr_full() && "MSHR full: fixture 不该在 can_accept() 为假时 accept");
  const uint32_t way = l1_.victim(line);
  assert(way != RefArray::kNoWay &&
         "整个 set 的 way 都被在途 MSHR 预定了；mshr_n 不该大于 ways");
  RefArray::Entry &ve = l1_.at(l1_.set_of(line), way);
  p.l1_way = way;
  p.l1_acquire = true;
  p.l1_grow = want_tip ? tl::Grow::NtoT : tl::Grow::NtoB;

  if (ve.valid && ve.perm != tl::Perm::N) {
    p.l1_evict = true;
    p.l1_evict_dirty = ve.dirty;
    p.l1_evict_line = cfg_.l1.geom.addr_of(ve.tag, l1_.set_of(line));
  }
  ve.reserved = true;

  // L2 侧。allocate-on-fill（spec §6.2 义务 11）：L2 直到下游数据回来才分配 way，
  // 所以这里预测的牺牲者是"若此刻填充会换出谁"，权威判定在 checker 观察到填充那一拍。
  const bool l2_hit = l2_.holds(line);
  uint64_t acquire_present =
      cycle + cfg_.l1.hit_latency + 1 + (p.l1_evict ? 1u : 0u);
  uint64_t fill = 0;
  if (!ranged) {
    // L1 不知道地址越界（那是 DRAM 的判据），照常 Acquire；一路 denied 回来。
    p.level = HitLevel::Denied;
    p.l2_fetch = true;
    fill = acquire_present + cfg_.l2.tag_latency + 1 + cfg_.dram_latency + 1 + 1;
  } else if (l2_hit) {
    p.level = HitLevel::L2Hit;
    fill = acquire_present + cfg_.l2.hit_latency + 1;
  } else {
    p.level = HitLevel::DramMiss;
    p.l2_fetch = true;
    fill = acquire_present + cfg_.l2.tag_latency + 1 + cfg_.dram_latency + 1 + 1;
    const uint32_t l2_way = l2_.victim(line);
    if (l2_way != RefArray::kNoWay) {
      const RefArray::Entry &l2v = l2_.at(l2_.set_of(line), l2_way);
      p.l2_way = l2_way;
      if (l2v.valid) {
        p.l2_evict = true;
        p.l2_evict_dirty = l2v.dirty;
        p.l2_evict_line = cfg_.l2.geom.addr_of(l2v.tag, l2_.set_of(line));
        // data non-inclusive：L2 data way 可直接复用，directory entry 与 L1
        // 副本都继续存在。只有脏 victim 的 PutFullData 会引入额外等待。
        if (l2v.dirty)
          p.timing_exact = false;
      }
    }
  }

  if (!mshr_.empty()) {
    // Shared A/D ports, transaction slots and DRAM capacity can introduce
    // contention. E1/E2/E3 are equalities only for uncontended windows.
    for (const auto &kv : mshr_)
      on_contention(kv.first);
    p.timing_exact = false;
  }
  const uint64_t slot = next_free_array_slot(fill);
  occupy_array(slot);
  array_bookings_[txn_index] = slot;
  p.earliest_cycle = fill;
  p.retire_cycle = p.timing_exact ? slot : fill;

  Mshr m;
  m.episode = ++episode_;
  p.mshr_episode = m.episode;
  m.line = line;
  m.l1_way = way;
  m.alloc_cycle = cycle;
  m.fill_cycle = fill;
  m.write_after_fill = writes;
  m.queue.push_back(txn_index);
  mshr_[line] = m;
  plans_[txn_index] = p;
  return p;
}

void CacheRefModel::on_l1_fill(uint64_t line, tl::Perm granted, uint64_t cycle) {
  auto it = mshr_.find(line);
  assert(it != mshr_.end() && "L1 fill without a matching MSHR");
  Mshr &m = it->second;
  // Replace provisional bookings with the observed fill window. A real fill
  // has priority over a previously predicted CPU hit; prediction must not let
  // an uncertain future miss reserve a guaranteed lower bound for that hit.
  for (size_t idx : m.queue) {
    auto booking = array_bookings_.find(idx);
    if (booking != array_bookings_.end()) {
      array_busy_.erase(booking->second);
      array_bookings_.erase(booking);
    }
  }
  std::vector<size_t> hits;
  for (const auto &b : array_bookings_) {
    if (b.second >= cycle && plans_.at(b.first).level == HitLevel::L1Hit)
      hits.push_back(b.first);
  }
  for (size_t idx : hits) {
    array_busy_.erase(array_bookings_.at(idx));
    array_bookings_.erase(idx);
  }
  uint64_t at = cycle;
  for (size_t idx : m.queue) {
    if (retired_.count(idx) != 0)
      continue;
    if (granted == tl::Perm::B && plans_.at(idx).needs_tip)
      break; // the write and everything behind it wait for the BtoT round
    auto other = std::find_if(array_bookings_.begin(), array_bookings_.end(),
                             [&](const auto &b) { return b.second == at; });
    if (other != array_bookings_.end()) {
      array_busy_.erase(at);
      const uint64_t moved = next_free_array_slot(at + 1);
      other->second = moved;
      array_busy_.insert(moved);
      AccessPlan &op = plans_.at(other->first);
      if (op.level == HitLevel::L1Hit)
        op.retire_cycle = moved;
    }
    array_bookings_[idx] = at;
    array_busy_.insert(at);
    ++at;
  }
  for (size_t idx : hits) {
    AccessPlan &hp = plans_.at(idx);
    const uint64_t slot = next_free_array_slot(
        std::max(cycle, hp.accept_cycle + cfg_.l1.hit_latency));
    array_bookings_[idx] = slot;
    array_busy_.insert(slot);
    hp.retire_cycle = slot;
  }
  ++stamp_;
  // 升级（way 已经装着这条 line）与首次填充走同一条路：install 会重置 dirty，
  // 所以升级时要保留原来的脏位 —— 一条 B 且脏的 line 不存在（脏必然是 T），
  // 但一条 T 且脏的 line 升级不会发生，故这里无需特判。
  const uint32_t existing = l1_.find(line);
  if (existing == RefArray::kNoWay)
    l1_.install(line, m.l1_way, stamp_);
  else
    l1_.touch(line, stamp_);
  RefArray::Entry &e = l1_.at(l1_.set_of(line), m.l1_way);
  e.reserved = false;
  e.perm = granted;
  if (m.write_after_fill && granted == tl::Perm::T)
    e.dirty = true;
  // metadata-inclusive：holder 只记在独立 directory；L2 data 可以已经被替换。
  // R1 只有一个 L1，故位号固定为 0。
  directory_.add_sharer(line, 0);
  if (granted == tl::Perm::B && m.write_after_fill) {
    e.reserved = true; // pin the data through the serialized permission upgrade
    // A read Acquire already on the wire cannot turn into NtoT. Preserve its
    // merged writes until a serialized BtoT round grants write permission.
    plans_.at(m.queue.front()).l1_grow = tl::Grow::BtoT;
    m.acquire_presented = false;
    for (size_t idx : m.queue)
      if (retired_.count(idx) == 0 && idx != m.queue.front())
        plans_.at(idx).timing_exact = false;
    return;
  }
  mshr_.erase(it);
}

void CacheRefModel::on_contention(uint64_t line) {
  auto it = mshr_.find(line);
  if (it == mshr_.end())
    return;
  for (size_t idx : it->second.queue) {
    AccessPlan &p = plans_.at(idx);
    p.timing_exact = false;
    p.retire_cycle = p.earliest_cycle;
  }
}

void CacheRefModel::on_retire(size_t txn_index) {
  retired_.insert(txn_index);
  auto it = array_bookings_.find(txn_index);
  if (it != array_bookings_.end()) {
    array_busy_.erase(it->second);
    array_bookings_.erase(it);
  }
}

void CacheRefModel::on_l1_acquire_present(uint64_t line) {
  auto it = mshr_.find(line);
  if (it != mshr_.end())
    it->second.acquire_presented = true;
}

void CacheRefModel::on_l1_denied(uint64_t line) {
  auto it = mshr_.find(line);
  assert(it != mshr_.end() && "denied Grant without a matching MSHR");
  l1_.at(l1_.set_of(line), it->second.l1_way).reserved = false;
  mshr_.erase(it);
}

void CacheRefModel::on_l1_release(uint64_t line, tl::Perm remaining,
                                  bool with_data) {
  // 脏数据交回 ⟹ 归 L2 data array 保管。data non-inclusive 下原来的 L2
  // data way 可能已经被替换，因此 ReleaseData 必须能重新安装该 line。
  if (with_data) {
    if (!l2_.holds(line))
      on_l2_fill(line, 0);
    const uint32_t l2w = l2_.find(line);
    assert(l2w != RefArray::kNoWay);
    l2_.at(l2_.set_of(line), l2w).dirty = true;
  }
  if (remaining != tl::Perm::N) {
    directory_.add_sharer(line, 0);
    // 只收缩、不交出 line（Release(TtoB)）。数据仍在本地，但脏副本已经随
    // ReleaseData 交回 L2，所以脏位必须清 —— 留着它会让下一次驱逐再写回一遍。
    const uint32_t w = l1_.find(line);
    if (w != RefArray::kNoWay) {
      l1_.at(l1_.set_of(line), w).perm = remaining;
      l1_.at(l1_.set_of(line), w).dirty = false;
    }
    return;
  }
  l1_.invalidate(line);
  directory_.del_sharer(line, 0);
}

void CacheRefModel::on_l1_probe_ack(uint64_t line, tl::Perm reported,
                                    bool with_data) {
  // 脏数据交回 ⟹ 归 L2 data array 保管。data non-inclusive 下原来的 L2
  // data way 可能已经被替换，因此 ProbeAckData 必须能重新安装该 line。
  if (with_data) {
    if (!l2_.holds(line))
      on_l2_fill(line, 0);
    const uint32_t l2w = l2_.find(line);
    assert(l2w != RefArray::kNoWay);
    l2_.at(l2_.set_of(line), l2w).dirty = true;
  }
  const uint32_t w = l1_.find(line);
  if (w == RefArray::kNoWay)
    return; // 已经被自愿 Release 掉了（§9.2 的撞车），报 NtoN 是合规的
  if (reported == tl::Perm::N) {
    // 复用自愿 Release 那条路径的"交回 line + 清 directory 位"。数据已在上面折算过，
    // 所以这里传 with_data = false —— 传 true 会把 L2 的脏位置两次（无害但撒谎：
    // 读代码的人会以为有两份数据交回）。
    on_l1_release(line, tl::Perm::N, /*with_data=*/false);
    return;
  }
  l1_.at(l1_.set_of(line), w).perm = reported;
  directory_.add_sharer(line, 0);
  if (reported == tl::Perm::B)
    l1_.at(l1_.set_of(line), w).dirty = false; // 脏数据已随 ProbeAckData 交回
}

void CacheRefModel::on_l2_fill(uint64_t line, uint64_t cycle) {
  ++stamp_;
  if (l2_.holds(line)) {
    l2_.touch(line, stamp_);
    return;
  }
  const uint32_t way = l2_.victim(line);
  assert(way != RefArray::kNoWay && "L2 has no way to allocate");
  l2_.install(line, way, stamp_);
  l2_.at(l2_.set_of(line), way).perm = tl::Perm::T; // L2 是 manager，恒持 T
  (void)cycle;
}

void CacheRefModel::on_l2_evict(uint64_t line) {
  // 只移除 data residency。metadata-inclusive directory 与 L1 副本独立保留。
  l2_.invalidate(line);
}

} // namespace cache
