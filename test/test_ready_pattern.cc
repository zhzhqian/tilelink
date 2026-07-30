#include <gtest/gtest.h>

#include <vector>

#include "ready_pattern.h"

using namespace tl;

namespace {

// 连续取 n 个周期的 ready 序列
std::vector<bool> take(ReadyGen& g, size_t n) {
  std::vector<bool> v;
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) v.push_back(g.next());
  return v;
}

size_t count_true(const std::vector<bool>& v) {
  size_t c = 0;
  for (bool b : v) c += b ? 1 : 0;
  return c;
}

}  // namespace

TEST(ReadyGen, AlwaysIsTheDefault) {
  ReadyGen g;
  const auto v = take(g, 20);
  EXPECT_EQ(count_true(v), 20u);
}

TEST(ReadyGen, NeverIsAlwaysLow) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  ReadyGen g(p);
  EXPECT_EQ(count_true(take(g, 20)), 0u);
}

TEST(ReadyGen, EveryKAssertsOnceEveryKCycles) {
  for (uint32_t k : {1u, 2u, 3u, 8u}) {
    ReadyPattern p;
    p.kind = ReadyPattern::EveryK;
    p.k    = k;
    ReadyGen g(p);
    const auto v = take(g, 24);
    SCOPED_TRACE("k=" + std::to_string(k));
    for (size_t i = 0; i < v.size(); ++i) {
      EXPECT_EQ(v[i], (i % k) == 0) << "cycle " << i;
    }
  }
}

TEST(ReadyGen, EveryKDefaultsToHighOnCycleZero) {
  // 这个默认相位很容易踩：想制造"beat 一出现就被拒"的场景时 offset=0 做不到。
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 4;
  ReadyGen g(p);
  EXPECT_TRUE(g.next()) << "offset=0 时第 0 周期就是高";
}

TEST(ReadyGen, EveryKOffsetShiftsThePhase) {
  ReadyPattern p;
  p.kind   = ReadyPattern::EveryK;
  p.k      = 4;
  p.offset = 1;
  ReadyGen g(p);
  const auto v = take(g, 12);
  // (cycle + 1) % 4 == 0 -> cycle 3, 7, 11
  for (size_t i = 0; i < v.size(); ++i) {
    EXPECT_EQ(v[i], ((i + 1) % 4) == 0) << "cycle " << i;
  }
  EXPECT_FALSE(v[0]) << "offset=1 的用途正是让第 0 周期为低";
}

TEST(ReadyGen, EveryKWithKOneIsAlwaysHigh) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 1;
  ReadyGen g(p);
  EXPECT_EQ(count_true(take(g, 16)), 16u);
}

TEST(ReadyGen, RandomIsReproducibleForTheSameSeed) {
  // 可复现是硬要求：随机背压下的失败必须能原样重放。
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = 42;
  p.percent = 50;
  ReadyGen a(p), b(p);
  EXPECT_EQ(take(a, 200), take(b, 200));
}

TEST(ReadyGen, RandomDiffersAcrossSeeds) {
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.percent = 50;
  p.seed    = 1;
  ReadyGen a(p);
  p.seed = 7;
  ReadyGen b(p);
  EXPECT_NE(take(a, 200), take(b, 200));
}

TEST(ReadyGen, RandomHonoursPercentApproximately) {
  // 不追求统计严格，只要求 0 和 100 是确定的、中间档大致成比例。
  for (uint32_t pct : {0u, 10u, 50u, 90u, 100u}) {
    ReadyPattern p;
    p.kind    = ReadyPattern::Random;
    p.seed    = 1234;
    p.percent = pct;
    ReadyGen g(p);
    const size_t n = 4000;
    const size_t hi = count_true(take(g, n));
    SCOPED_TRACE("percent=" + std::to_string(pct));
    if (pct == 0) {
      EXPECT_EQ(hi, 0u);
    } else if (pct == 100) {
      EXPECT_EQ(hi, n);
    } else {
      const double frac = static_cast<double>(hi) / static_cast<double>(n);
      EXPECT_NEAR(frac, pct / 100.0, 0.05);
    }
  }
}

TEST(ReadyGen, ResetRestartsTheSequence) {
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = 99;
  p.percent = 40;
  ReadyGen g(p);
  const auto first = take(g, 50);
  g.reset(p);
  EXPECT_EQ(take(g, 50), first);
}

TEST(ReadyGen, ResetSwitchesPattern) {
  ReadyGen g;                                  // Always
  EXPECT_TRUE(g.next());
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  g.reset(p);
  EXPECT_FALSE(g.next());
}
