#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <random>
#include <vector>

#include "cache/l1.h"
#include "cache/l2.h"
#include "coh_checker.h"
#include "monitor.h"
#include "wave_log.h"
#include "xbar_checker.h"
#include "tl/slave.h"
#include "tl/xbar.h"

namespace cache {
namespace {
class MultiCacheTest : public ::testing::Test {
protected:
  CacheParams cfg;
  tl::LinkParams local = up_link_params(3, 4);
  tl::LinkParams shared = up_link_params(5, 4);
  tl::LinkParams down = down_link_params(3);
  std::vector<std::unique_ptr<L1Cache>> l1;
  std::unique_ptr<tl::TlXbar> xbar;
  std::unique_ptr<L2Cache> l2;
  std::unique_ptr<tl::TlSlave> dram;
  std::vector<std::unique_ptr<tl::TlMonitor>> monitors;
  std::unique_ptr<tl::TlCohChecker> coh;
  std::unique_ptr<tl::TlXbarChecker> routing;
  uint64_t expected_value = 0;
  uint64_t cycle = 0;

  void build(bool tiny = false) {
    cfg.n_l1 = 4;
    if (tiny) {
      cfg.l1.geom = {2, 2};
      cfg.l2.geom = {2, 2};
    }
    xbar = std::make_unique<tl::TlXbar>(local, shared, 4, 2, 2, 2);
    l2 = std::make_unique<L2Cache>(shared, down, cfg, local.o);
    dram = std::make_unique<tl::TlSlave>(down, cfg.dram_base, cfg.dram_bytes,
                                        cfg.dram_latency, 8);
    coh = std::make_unique<tl::TlCohChecker>(4);
    routing = std::make_unique<tl::TlXbarChecker>(local, shared, 4);
    for (uint32_t i = 0; i < 4; ++i) {
      l1.push_back(std::make_unique<L1Cache>(local, cfg.l1));
      tl::bind(l1[i]->A, xbar->up_a(i));
      tl::bind(xbar->up_d(i), l1[i]->D);
      tl::bind(xbar->up_b(i), l1[i]->B);
      tl::bind(l1[i]->C, xbar->up_c(i));
      tl::bind(l1[i]->E, xbar->up_e(i));
      auto mon = std::make_unique<tl::TlMonitor>(local);
      mon->attach(l1[i]->A, xbar->up_d(i));
      mon->attach_c(xbar->up_b(i), l1[i]->C, l1[i]->E);
      monitors.push_back(std::move(mon));
      routing->attach_up(i, l1[i]->A, xbar->up_d(i));
      routing->attach_up_c(i, l1[i]->C, l1[i]->E, xbar->up_b(i));
      coh->attach_up(i, l1[i]->A, l1[i]->C, l1[i]->E,
                     xbar->up_b(i), xbar->up_d(i));
    }
    tl::bind(xbar->A, l2->up_a);
    tl::bind(l2->up_d, xbar->D);
    tl::bind(l2->up_b, xbar->B);
    tl::bind(xbar->C, l2->up_c);
    tl::bind(xbar->E, l2->up_e);
    tl::bind(l2->dn_a, dram->A);
    tl::bind(dram->D, l2->dn_d);
    coh->attach_down(xbar->A, xbar->C, xbar->E, l2->up_b, l2->up_d);
    routing->attach_down(xbar->A, l2->up_d);
    routing->attach_down_c(l2->up_b, xbar->C, xbar->E);
    auto mon = std::make_unique<tl::TlMonitor>(shared);
    mon->attach(xbar->A, l2->up_d);
    mon->attach_c(l2->up_b, xbar->C, xbar->E);
    monitors.push_back(std::move(mon));
    auto memory_mon = std::make_unique<tl::TlMonitor>(down);
    memory_mon->attach(l2->dn_a, dram->D);
    monitors.push_back(std::move(memory_mon));
    tl::wave_arm_crash_dump([this] { return waves(); });
  }
  std::vector<tl::WaveSection> waves() const {
    std::vector<tl::WaveSection> result;
    for (size_t i = 0; i < monitors.size(); ++i)
      result.push_back({"cache link " + std::to_string(i), monitors[i]->waveform_full()});
    return result;
  }
  void tick() {
    for (auto &m : l1) m->tick();
    xbar->tick();
    l2->tick();
    dram->tick();
    for (auto &m : monitors) m->sample(cycle);
    routing->sample(cycle);
    coh->sample(cycle++);
  }
  bool idle() const {
    return std::all_of(l1.begin(), l1.end(), [](const auto &m) { return m->idle(); }) &&
           xbar->idle() && l2->idle();
  }
  void drain() {
    unsigned budget = 20000;
    while (!idle() && budget-- != 0) tick();
    ASSERT_TRUE(idle()) << "cycle " << cycle;
  }
  tl::Txn request(tl::OpA op, uint64_t address, uint64_t value = 0) {
    tl::Txn t;
    t.opcode = op;
    t.address = address;
    t.size = 3;
    tl::beat_set_u64(t.data, static_cast<uint32_t>(address & 63), 8, value);
    return t;
  }
  tl::Rsp access(uint32_t m, tl::Txn t, CpuAccessKind kind = CpuAccessKind::Normal) {
    unsigned budget = 20000;
    while (!l1[m]->can_accept() && budget-- != 0) tick();
    EXPECT_TRUE(l1[m]->can_accept());
    const size_t n = l1[m]->done().size();
    l1[m]->submit(t, kind);
    do { tick(); } while (l1[m]->done().size() == n && budget-- != 0);
    EXPECT_GT(l1[m]->done().size(), n);
    return l1[m]->done().back();
  }
  uint64_t read(uint32_t m, uint64_t addr) {
    auto r = access(m, request(tl::OpA::Get, addr));
    return tl::beat_get_u64(r.data, static_cast<uint32_t>(addr & 63), 8);
  }
  void TearDown() override {
    tl::wave_disarm_crash_dump();
    if (!l2) return;
    drain();
    for (auto &m : monitors)
      for (const auto &v : m->violations()) ADD_FAILURE() << v.rule << ": " << v.detail;
    for (const auto &v : coh->violations()) ADD_FAILURE() << v.rule << ": " << v.detail;
    for (const auto &v : routing->violations()) ADD_FAILURE() << v.rule << ": " << v.detail;
    if (tl::wave_should_write(HasFailure())) tl::dump_wave(waves());
  }
};

TEST_F(MultiCacheTest, FourReadersThenExclusiveDirtyOwnerTransfers) {
  build();
  const uint64_t a = cfg.dram_base + 24;
  for (uint32_t i = 0; i < 4; ++i) EXPECT_EQ(read(i, a), 0u);
  for (uint32_t owner = 0; owner < 4; ++owner) {
    access(owner, request(tl::OpA::PutFullData, a, owner + 1));
    for (uint32_t i = 0; i < 4; ++i) EXPECT_EQ(read(i, a), owner + 1);
  }
}

TEST_F(MultiCacheTest, SimultaneousAtomicAddsReturnUniqueOldValues) {
  build();
  const uint64_t a = cfg.dram_base + 40;
  for (unsigned round = 0; round < 30; ++round) {
    drain();
    std::vector<size_t> n;
    for (uint32_t i = 0; i < 4; ++i) {
      n.push_back(l1[i]->done().size());
      auto t = request(tl::OpA::ArithmeticData, a, 1);
      t.param = static_cast<uint8_t>(tl::AriOp::ADD);
      ASSERT_TRUE(l1[i]->can_accept());
      l1[i]->push(t);
    }
    tick();
    drain();
    std::vector<uint64_t> old;
    for (uint32_t i = 0; i < 4; ++i) {
      ASSERT_EQ(l1[i]->done().size(), n[i] + 1);
      old.push_back(tl::beat_get_u64(l1[i]->done().back().data, 40, 8));
    }
    std::sort(old.begin(), old.end());
    for (uint32_t i = 0; i < 4; ++i) EXPECT_EQ(old[i], round * 4 + i);
  }
  EXPECT_EQ(read(0, a), 120u);
}

TEST_F(MultiCacheTest, DirtyEvictionsAndDirectorySurviveTinySharedL2) {
  build(true);
  std::vector<uint64_t> expected(32, 0);
  std::mt19937 rng(20261108);
  for (unsigned n = 0; n < 600; ++n) {
    const uint32_t m = rng() % 4;
    const uint32_t line = rng() % 32;
    const uint64_t a = cfg.dram_base + static_cast<uint64_t>(line) * 64 + 56;
    if (rng() % 3 == 0) {
      expected[line] = n + 1;
      access(m, request(tl::OpA::PutFullData, a, expected[line]));
    } else {
      EXPECT_EQ(read(m, a), expected[line]) << "operation " << n << " line " << line;
    }
  }
  for (uint32_t line = 0; line < 32; ++line)
    EXPECT_EQ(read(line % 4, cfg.dram_base + static_cast<uint64_t>(line) * 64 + 56), expected[line]);
}

TEST_F(MultiCacheTest, RemoteWriteInvalidatesReservationAndSCWritesExactlyOnce) {
  build();
  const uint64_t a = cfg.dram_base + 32;
  access(1, request(tl::OpA::Get, a), CpuAccessKind::LoadReserved);
  access(3, request(tl::OpA::PutFullData, a, 7));
  auto failed = access(1, request(tl::OpA::PutFullData, a, 8), CpuAccessKind::StoreConditional);
  EXPECT_EQ(tl::beat_get_u64(failed.data, 32, 8), 1u);
  EXPECT_EQ(read(3, a), 7u);
  access(1, request(tl::OpA::Get, a), CpuAccessKind::LoadReserved);
  auto success = access(1, request(tl::OpA::PutFullData, a, 9), CpuAccessKind::StoreConditional);
  EXPECT_EQ(tl::beat_get_u64(success.data, 32, 8), 0u);
  EXPECT_EQ(read(3, a), 9u);
  auto repeat = access(1, request(tl::OpA::PutFullData, a, 10), CpuAccessKind::StoreConditional);
  EXPECT_EQ(tl::beat_get_u64(repeat.data, 32, 8), 1u);
  EXPECT_EQ(read(0, a), 9u);
}

TEST_F(MultiCacheTest, CompetingStoreConditionalsCannotBothSucceed) {
  build();
  const uint64_t a = cfg.dram_base + 32;
  access(1, request(tl::OpA::Get, a), CpuAccessKind::LoadReserved);
  access(3, request(tl::OpA::Get, a), CpuAccessKind::LoadReserved);
  drain();
  const size_t n1 = l1[1]->done().size(), n3 = l1[3]->done().size();
  l1[1]->submit(request(tl::OpA::PutFullData, a, 1), CpuAccessKind::StoreConditional);
  l1[3]->submit(request(tl::OpA::PutFullData, a, 2), CpuAccessKind::StoreConditional);
  tick(); drain();
  ASSERT_EQ(l1[1]->done().size(), n1 + 1);
  ASSERT_EQ(l1[3]->done().size(), n3 + 1);
  const auto r1 = tl::beat_get_u64(l1[1]->done().back().data, 32, 8);
  const auto r3 = tl::beat_get_u64(l1[3]->done().back().data, 32, 8);
  EXPECT_EQ(r1 + r3, 1u);
  EXPECT_EQ(read(0, a), r1 == 0 ? 1u : 2u);
}

TEST_F(MultiCacheTest, InterleavedLRSCReadsSeeEverySuccessfulStore) {
  build();
  const uint64_t a = cfg.dram_base + 32;
  auto &expected = expected_value;
  for (uint32_t m : {1u, 3u}) l1[m]->set_access_observer([&, m](const CpuAccessEvent &e) {
    const uint64_t value = tl::beat_get_u64(e.response.data, 32, 8);
    if (e.kind == CpuAccessKind::LoadReserved) {
      EXPECT_EQ(value, expected) << "cycle " << cycle << " master " << m;
    } else if (value == 0) {
      EXPECT_EQ(tl::beat_get_u64(e.txn.data, 32, 8), expected + 1);
      expected = tl::beat_get_u64(e.txn.data, 32, 8);
    }
  });
  unsigned phase[4] = {}, completed[4] = {};
  bool pending[4] = {};
  size_t seen[4] = {};
  uint64_t old[4] = {};
  for (unsigned n = 0; n < 15000 && (completed[1] < 100 || completed[3] < 100); ++n) {
    for (uint32_t m : {1u, 3u}) {
      if (pending[m] && l1[m]->done().size() > seen[m]) {
        old[m] = tl::beat_get_u64(l1[m]->done().back().data, 32, 8);
        seen[m] = l1[m]->done().size(); pending[m] = false;
        if (phase[m] == 0) phase[m] = 1;
        else { phase[m] = 0; if (old[m] == 0) ++completed[m]; }
      }
      if (!pending[m] && completed[m] < 100 && l1[m]->can_accept()) {
        if (phase[m] == 0) l1[m]->submit(request(tl::OpA::Get, a), CpuAccessKind::LoadReserved);
        else l1[m]->submit(request(tl::OpA::PutFullData, a, old[m] + 1), CpuAccessKind::StoreConditional);
        pending[m] = true;
      }
    }
    tick();
  }
  EXPECT_EQ(completed[1], 100u); EXPECT_EQ(completed[3], 100u);
  EXPECT_EQ(expected, 200u);
}

TEST_F(MultiCacheTest, StreamingCompletionTagsRemainUnique) {
  build();
  for (size_t n = 0; n < 120; ++n) {
    unsigned budget = 1000;
    while (!l1[0]->can_accept() && budget-- != 0) tick();
    auto tag = l1[0]->submit(request(tl::OpA::Get, cfg.dram_base));
    EXPECT_EQ(tag, n);
    do { tick(); } while (l1[0]->done().empty() && budget-- != 0);
    auto results = l1[0]->take_done();
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].txn_index, tag);
    EXPECT_TRUE(l1[0]->done().empty());
  }
}

TEST_F(MultiCacheTest, FourIndependentColdMissesOverlap) {
  build();
  for (uint32_t i = 0; i < 4; ++i)
    l1[i]->push(request(tl::OpA::Get, cfg.dram_base + static_cast<uint64_t>(i) * 64));
  tick();
  drain();
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(l1[i]->done().size(), 1u);
    EXPECT_EQ(l1[i]->done().front().a_cycle, 0u);
  }
}
} // namespace
} // namespace cache
