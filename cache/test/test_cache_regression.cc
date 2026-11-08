// Regression coverage for the R1 implementation. All checks use CPU responses
// or wire-level observations, never the cache's private tag/MSHR arrays.
#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <random>

#include "l1l2_tb.h"
#include "real_l2_stub_tb.h"

namespace cache {

TEST(CacheApiTest, OnlyOneCpuAcceptIsAllowedPerCycle) {
  L1Cache l1(up_link_params(), L1Config{});
  tl::Txn t;
  t.opcode = tl::OpA::Get;
  t.address = 0x10000;
  t.size = 3;
  ASSERT_TRUE(l1.can_accept());
  l1.push(t);
  EXPECT_FALSE(l1.can_accept());
}

TEST(CacheApiDeathTest, ASecondCpuPushInTheSameCycleAborts) {
  EXPECT_DEATH(
      {
        L1Cache l1(up_link_params(), L1Config{});
        tl::Txn t;
        t.opcode = tl::OpA::Get;
        t.address = 0x10000;
        t.size = 3;
        l1.push(t);
        l1.push(t);
      },
      "not ready");
}

class CacheRegressionTest : public L1L2Tb {
protected:
  void SetUp() override { build(); }
  uint64_t base() const { return cfg_.cache.dram_base; }
};

TEST_F(CacheRegressionTest, AWriteMergedBeforeAcquireRequestsTip) {
  poke_u64(base(), 0x1111);
  const size_t r = push(make_read(base()));
  const size_t w = push(make_write(base(), 0x2222));
  ASSERT_EQ(plan(w).level, HitLevel::L1Merge);
  EXPECT_EQ(plan(r).l1_grow, tl::Grow::NtoT);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_EQ(value_of(r, base()), 0x1111u);
  EXPECT_EQ(coh_->perm_of(0, base()), tl::TlCohChecker::Perm::T);
  const size_t after = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(after, base()), 0x2222u);
}

TEST_F(CacheRegressionTest, AWriteMergedAfterAcquireWaitsForTipUpgrade) {
  poke_u64(base(), 0x1111);
  const size_t r = push(make_read(base()));
  run(3); // Acquire(NtoB) has been accepted, but the DRAM fill is outstanding.
  const size_t w = push_when_ready(make_write(base(), 0x2222));
  const size_t after = push_when_ready(make_read(base()));
  ASSERT_EQ(plan(w).level, HitLevel::L1Merge);
  ASSERT_EQ(plan(after).level, HitLevel::L1Merge);
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(value_of(r, base()), 0x1111u);
  EXPECT_EQ(value_of(after, base()), 0x2222u);
  EXPECT_LT(rsp_of(r)->retire_cycle, rsp_of(w)->retire_cycle);
  EXPECT_LT(rsp_of(w)->retire_cycle, rsp_of(after)->retire_cycle);
  EXPECT_EQ(coh_->perm_of(0, base()), tl::TlCohChecker::Perm::T);
}

TEST_F(CacheRegressionTest, UpgradeDoesNotRefetchAnAbsentL2DataCopy) {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 4};
  c.cache.l2.geom = {1, 1};
  build(c);
  poke_u64(base(), 0x3456);
  push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(300));
  push_when_ready(make_read(base() + kLineBytes));
  ASSERT_TRUE(run_until_idle(300));
  ASSERT_TRUE(ref_->l1_holds(base()));
  ASSERT_FALSE(ref_->l2_holds(base()));
  const size_t w = push_when_ready(make_write(base(), 0x789A));
  EXPECT_EQ(plan(w).level, HitLevel::L1Upgrade);
  EXPECT_FALSE(plan(w).l2_fetch);
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_FALSE(ref_->l2_holds(base()));
  EXPECT_EQ(coh_->perm_of(0, base()), tl::TlCohChecker::Perm::T);
  const size_t r = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(r, base()), 0x789Au);
}

TEST_F(CacheRegressionTest,
       SameSetPressureBackpressuresBeforeWaysAreExhausted) {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 1};
  c.cache.l1.mshr_n = 4;
  build(c);
  push(make_read(base()));
  EXPECT_FALSE(can_push());
  const size_t next =
      push_when_ready(make_read(base() + c.cache.l1.geom.set_stride()), 400);
  ASSERT_NE(next, kRejectedTxn);
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_NE(rsp_of(next), nullptr);
}

TEST_F(CacheRegressionTest, LowSourceWidthRecyclesIdsWithoutLosingGrantAcks) {
  L1L2TbConfig c;
  c.o = 1;
  c.i = 1;
  c.cache.l1.mshr_n = 4;
  build(c);
  for (uint32_t k = 0; k < 16; ++k)
    ASSERT_NE(
        push_when_ready(
            make_read(base() + static_cast<uint64_t>(k) * kLineBytes), 500),
        kRejectedTxn);
  ASSERT_TRUE(run_until_idle(1000));
  EXPECT_EQ(l1_->done().size(), 16u);
}

TEST_F(CacheRegressionTest,
       MixedTrafficAcrossManySeedsRetainsDataAndPermissions) {
  L1L2TbConfig c;
  c.cache.l1.geom = {4, 2};
  c.cache.l1.mshr_n = 3;
  c.cache.l2.geom = {8, 2};
  for (uint32_t seed = 20; seed < 30; ++seed) {
    build(c);
    std::mt19937_64 rng(seed);
    for (uint32_t k = 0; k < 150; ++k) {
      const uint64_t addr = base() + (rng() % 128) * 8;
      const auto t = rng() % 2 == 0 ? make_read(addr) : make_write(addr, rng());
      ASSERT_NE(push_when_ready(t, 600), kRejectedTxn)
          << "seed=" << seed << " k=" << k;
    }
    ASSERT_TRUE(run_until_idle(4000)) << "seed=" << seed << deadlock_report();
    ASSERT_TRUE(chk_->violations().empty())
        << "seed=" << seed << violations_report();
    ASSERT_TRUE(coh_->violations().empty())
        << "seed=" << seed << violations_report();
    ASSERT_TRUE(sb_->mismatches().empty())
        << "seed=" << seed << mismatches_report();
  }
}

TEST_F(CacheRegressionTest, AnL2DemandHitRefreshesItsOwnLru) {
  L1L2TbConfig c;
  c.cache.l1.geom = {2, 1};
  c.cache.l1.mshr_n = 1;
  c.cache.l2.geom = {1, 2};
  build(c);
  const uint64_t a = base();
  const uint64_t b = a + c.cache.l1.geom.set_stride();
  const uint64_t d = b + c.cache.l1.geom.set_stride();
  for (uint64_t addr : {a, b}) {
    push_when_ready(make_read(addr));
    ASSERT_TRUE(run_until_idle(300));
  }
  const size_t hit = push_when_ready(make_read(a));
  ASSERT_EQ(plan(hit).level, HitLevel::L2Hit);
  ASSERT_TRUE(run_until_idle(100));
  const size_t miss = push_when_ready(make_read(d));
  ASSERT_TRUE(plan(miss).l2_evict);
  EXPECT_EQ(plan(miss).l2_evict_line, b);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_TRUE(ref_->l2_holds(a));
  EXPECT_FALSE(ref_->l2_holds(b));
}

class CacheL2RegressionTest : public RealL2StubTb {
protected:
  uint64_t base() const { return cfg_.cache.dram_base; }
};

TEST_F(CacheL2RegressionTest, FourMissesAreAcceptedBeforeTheFirstGrant) {
  RealL2StubTbConfig c;
  c.dn_latency = 20;
  build(c);
  for (uint32_t k = 0; k < 4; ++k) {
    issue_acquire(base() + static_cast<uint64_t>(k) * kLineBytes,
                  tl::Grow::NtoB);
    run(1);
    ASSERT_TRUE(l1_->A.has_fired()) << "request " << k << waveform();
  }
  EXPECT_TRUE(captured_d().empty());
  run(3);
  ASSERT_EQ(dn_accepted().size(), 4u);
  EXPECT_TRUE(captured_d().empty());
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_EQ(captured_d().size(), 4u);
}

TEST_F(CacheL2RegressionTest, TxnSlotsBoundUpstreamAdmission) {
  RealL2StubTbConfig c;
  c.cache.l2.txn_slots = 2;
  c.dn_latency = 20;
  build(c);
  issue_acquire(base(), tl::Grow::NtoB);
  run(1);
  issue_acquire(base() + kLineBytes, tl::Grow::NtoB);
  run(1);
  issue_acquire(base() + uint64_t{2} * kLineBytes, tl::Grow::NtoB);
  run(1);
  EXPECT_FALSE(l1_->A.has_fired());
  EXPECT_FALSE(l2_->up_a.is_ready());
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_EQ(captured_d().size(), 3u);
}

TEST_F(CacheL2RegressionTest, SameLineWaitsForGrantAckButOtherLinesProceed) {
  RealL2StubTbConfig c;
  c.dn_latency = 1;
  build(c);
  set_auto_grant_ack(false);
  issue_acquire(base(), tl::Grow::NtoB);
  run(12);
  ASSERT_EQ(captured_d().size(), 1u);
  issue_acquire(base() + kLineBytes, tl::Grow::NtoB);
  run(12);
  ASSERT_EQ(captured_d().size(), 2u);
  issue_acquire(base(), tl::Grow::BtoT);
  run(3);
  EXPECT_FALSE(l1_->A.has_fired());
  const auto acks = captured_d();
  for (const auto &d : acks) {
    tl::ChanE e;
    e.sink = d.sink;
    l1_->drive_e(e, true);
    run(1);
  }
  set_auto_grant_ack(true);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_EQ(captured_d().size(), 3u);
}

TEST_F(CacheL2RegressionTest, DirtyVictimRecallsTipBeforeWritingBack) {
  RealL2StubTbConfig c;
  c.cache.l1.geom = {2, 4};
  c.cache.l2.geom = {1, 1};
  build(c);
  issue_acquire(base(), tl::Grow::NtoT);
  ASSERT_TRUE(run_until_idle(100));

  tl::ChanC release;
  release.opcode = tl::OpC::ReleaseData;
  release.param = static_cast<uint8_t>(tl::Prune::TtoB);
  release.size = up_.max_size();
  release.source = next_src_++;
  release.address = base();
  tl::beat_set_u64(release.data, 0, 8, 0x1111);
  l1_->drive_c(release, true);
  ASSERT_TRUE(run_until_idle(100));
  issue_acquire(base(), tl::Grow::BtoT);
  ASSERT_TRUE(run_until_idle(100));

  set_auto_probe_ack(false);
  issue_acquire(base() + kLineBytes, tl::Grow::NtoB);
  for (uint32_t k = 0; k < 80 && captured_b().empty(); ++k)
    run(1);
  ASSERT_EQ(captured_b().size(), 1u) << waveform();
  const auto b = captured_b().back();
  EXPECT_EQ(b.address, base());
  EXPECT_EQ(b.param, static_cast<uint8_t>(tl::Cap::toB));
  EXPECT_TRUE(std::none_of(
      dn_accepted().begin(), dn_accepted().end(), [&](const tl::ChanA &a) {
        return a.opcode == tl::OpA::PutFullData && a.address == base();
      }));

  tl::ChanC ack;
  ack.opcode = tl::OpC::ProbeAckData;
  ack.param = static_cast<uint8_t>(tl::Prune::TtoB);
  ack.source = b.source;
  ack.address = b.address;
  ack.size = b.size;
  tl::beat_set_u64(ack.data, 0, 8, 0x2222);
  l1_->drive_c(ack, true);
  ASSERT_TRUE(run_until_idle(200)) << deadlock_report();
  auto wb = std::find_if(
      dn_accepted().begin(), dn_accepted().end(), [&](const tl::ChanA &a) {
        return a.opcode == tl::OpA::PutFullData && a.address == base();
      });
  ASSERT_NE(wb, dn_accepted().end());
  EXPECT_EQ(tl::beat_get_u64(wb->data, 0, 8), 0x2222u);
}

TEST_F(CacheL2RegressionTest, ArithmeticAddWrapsAtBothAluWidths) {
  for (uint8_t size : {uint8_t{2}, uint8_t{3}}) {
    build();
    tl::Beat initial;
    const uint64_t max = size == 2 ? 0x7FFFFFFFull : 0x7FFFFFFFFFFFFFFFull;
    const uint32_t off = 56;
    tl::beat_set_u64(initial, off, 1u << size, max);
    l2_->poke(base(), initial.b, kLineBytes);
    tl::ChanA a;
    a.opcode = tl::OpA::ArithmeticData;
    a.address = base() + off;
    a.source = next_src_++;
    a.size = size;
    a.param = static_cast<uint8_t>(tl::AriOp::ADD);
    a.mask = tl::active_mask(up_, a.address, size);
    tl::beat_set_u64(a.data, off, 1u << size, 1);
    l1_->drive_a(a, true);
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(captured_d().size(), 1u);
    EXPECT_EQ(tl::beat_get_u64(captured_d()[0].data, off, 1u << size), max);
    tl::Beat result;
    l2_->peek(base(), result.b, kLineBytes);
    EXPECT_EQ(tl::beat_get_u64(result, off, 1u << size), max + 1);
  }
}

} // namespace cache
