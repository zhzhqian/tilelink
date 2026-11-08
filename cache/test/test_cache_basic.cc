// 红组 1/8：基础功能（15 条）。载体 `L1L2Tb`（真 L1 + 真 L2 + 真 DRAM）。
//
// 覆盖：读/写命中与未命中、填充、tag 匹配、整 line 与窄访问、Intent、atomic、
// 以及"第二次访问必须命中"这条最基本的 cache 语义。
//
// 判据来源：
//   * 命中级别 / 牺牲者 —— 参考模型（`plan(idx).level`），决定 D8
//   * 数据 —— scoreboard 自动比对（apply 点 = accept，check 点 = 退休），
//     TearDown 兜底断言 mismatches 为空；用例里再显式断言一次关键值，
//     使"这条用例到底在验什么"写在用例自己身上
//   * 协议合法性 —— 两个 monitor + coh checker，同样在 TearDown 兜底

#include <gtest/gtest.h>

#include "cache_rules.h"
#include "l1l2_tb.h"

namespace cache {
namespace {

// 默认几何（L1 16set×4way / L2 64set×8way）够大，基础功能用例不会撞驱逐。
L1L2TbConfig basic_cfg() { return L1L2TbConfig{}; }

} // namespace

class CacheBasicTest : public L1L2Tb {
protected:
  void SetUp() override { build(basic_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
};

TEST_F(CacheBasicTest, FirstReadMissesAllTheWayToDram) {
  poke_u64(base(), 0x1122334455667788ull);
  const size_t i = push(make_read(base()));
  ASSERT_NE(i, kRejectedTxn);
  EXPECT_EQ(plan(i).level, HitLevel::DramMiss);
  EXPECT_TRUE(plan(i).l1_acquire);
  EXPECT_TRUE(plan(i).l2_fetch);
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(i, base()), 0x1122334455667788ull) << waveform();
}

TEST_F(CacheBasicTest, SecondReadOfTheSameLineHitsInL1) {
  poke_u64(base(), 0xDEADBEEFull);
  push(make_read(base()));
  ASSERT_TRUE(run_until_idle(200));
  const size_t i = push(make_read(base()));
  EXPECT_EQ(plan(i).level, HitLevel::L1Hit);
  EXPECT_FALSE(plan(i).l1_acquire) << "命中不该产生任何下游流量";
  ASSERT_TRUE(run_until_idle(50));
  EXPECT_EQ(value_of(i, base()), 0xDEADBEEFull) << waveform();
}

TEST_F(CacheBasicTest, ReadAnotherWordInTheSameLineAlsoHits) {
  // line = 64B：同一条 line 里的第二个字必须命中（这是 line 粒度存在的意义）。
  poke_u64(base() + 8, 0xAAAAull);
  push(make_read(base()));
  ASSERT_TRUE(run_until_idle(200));
  const size_t i = push(make_read(base() + 8));
  EXPECT_EQ(plan(i).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(50));
  EXPECT_EQ(value_of(i, base() + 8), 0xAAAAull) << waveform();
}

TEST_F(CacheBasicTest, WriteMissAcquiresTipAndThenReadsBackLocally) {
  const size_t w = push(make_write(base(), 0x5555ull));
  EXPECT_EQ(plan(w).level, HitLevel::DramMiss);
  EXPECT_EQ(plan(w).l1_grow, tl::Grow::NtoT) << "写要 T（Table 29）";
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(ref_->l1_perm(base()), tl::Perm::T);
  EXPECT_TRUE(ref_->l1_dirty(base()));

  const size_t r = push(make_read(base()));
  EXPECT_EQ(plan(r).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(50));
  EXPECT_EQ(value_of(r, base()), 0x5555ull) << waveform();
}

TEST_F(CacheBasicTest, ReadThenWriteToTheSameLineIsAnUpgradeNotARefill) {
  // 读 miss 拿到 B，再写同一条 line ⟹ 升级（BtoT），**不搬数据**。
  poke_u64(base(), 0x1234ull);
  push(make_read(base()));
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(ref_->l1_perm(base()), tl::Perm::B);

  const size_t w = push(make_write(base(), 0x9999ull));
  EXPECT_EQ(plan(w).level, HitLevel::L1Upgrade);
  EXPECT_EQ(plan(w).l1_grow, tl::Grow::BtoT);
  EXPECT_FALSE(plan(w).l2_fetch)
      << "升级只依赖 directory 权限状态，不要求 L2 data 驻留";
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(ref_->l1_perm(base()), tl::Perm::T);

  const size_t r = push(make_read(base()));
  ASSERT_TRUE(run_until_idle(50));
  EXPECT_EQ(value_of(r, base()), 0x9999ull) << waveform();
}

TEST_F(CacheBasicTest, WholeLineReadReturnsEveryByte) {
  uint8_t src[kLineBytes];
  for (uint32_t k = 0; k < kLineBytes; ++k)
    src[k] = static_cast<uint8_t>(k ^ 0x5A);
  poke(base(), src, kLineBytes);

  const size_t i = push(make_read(base(), /*size=*/6)); // 整 line 一拍
  ASSERT_TRUE(run_until_idle(200));
  const tl::Rsp *r = rsp_of(i);
  ASSERT_NE(r, nullptr);
  for (uint32_t k = 0; k < kLineBytes; ++k)
    EXPECT_EQ(r->data[k], src[k]) << "byte " << k << waveform();
}

TEST_F(CacheBasicTest, WholeLineWriteThenNarrowReadsSeeIt) {
  tl::Txn t = make_read(base(), 6);
  t.opcode = tl::OpA::PutFullData;
  for (uint32_t k = 0; k < kLineBytes; ++k)
    t.data[k] = static_cast<uint8_t>(0xC0 + k);
  push(t);
  ASSERT_TRUE(run_until_idle(200));

  for (uint32_t word = 0; word < 8; ++word) {
    const uint64_t addr = base() + word * 8;
    const size_t i = push_when_ready(make_read(addr));
    ASSERT_TRUE(run_until_idle(100));
    uint64_t want = 0;
    for (uint32_t b = 0; b < 8; ++b)
      want |= static_cast<uint64_t>(0xC0 + word * 8 + b) << (8u * b);
    EXPECT_EQ(value_of(i, addr), want) << "word " << word << waveform();
  }
}

TEST_F(CacheBasicTest, NarrowWritesInOneLineDoNotDisturbNeighbours) {
  poke_u64(base(), 0x1111111111111111ull);
  poke_u64(base() + 8, 0x2222222222222222ull);
  push(make_write(base(), 0xFFFFull, /*size=*/1)); // 只改 2 字节
  ASSERT_TRUE(run_until_idle(200));
  const size_t r0 = push_when_ready(make_read(base()));
  const size_t r1 = push_when_ready(make_read(base() + 8));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(r0, base()), 0x111111111111FFFFull) << waveform();
  EXPECT_EQ(value_of(r1, base() + 8), 0x2222222222222222ull) << waveform();
}

TEST_F(CacheBasicTest, PutPartialOnlyWritesTheSelectedLanes) {
  poke_u64(base(), 0xAABBCCDDEEFF0011ull);
  tl::Txn t = make_write(base(), 0x0000000000000099ull);
  t.opcode = tl::OpA::PutPartialData;
  // active 区间是 lane 0..7；只让最低那条 lane 生效。
  t.mask = 0x1;
  push(t);
  ASSERT_TRUE(run_until_idle(200));
  const size_t r = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(r, base()), 0xAABBCCDDEEFF0099ull) << waveform();
}

TEST_F(CacheBasicTest, TagMatchDistinguishesLinesThatShareASet) {
  const uint64_t s = cfg_.cache.l1.geom.set_stride();
  poke_u64(base(), 0xA0A0ull);
  poke_u64(base() + s, 0xB0B0ull);
  const size_t i0 = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(200));
  const size_t i1 = push_when_ready(make_read(base() + s));
  ASSERT_TRUE(run_until_idle(200));
  // 同 set、不同 tag：4 way 装得下两条，两次都不该驱逐
  EXPECT_FALSE(plan(i1).l1_evict) << l1_dump(base());
  EXPECT_EQ(value_of(i0, base()), 0xA0A0ull);
  EXPECT_EQ(value_of(i1, base() + s), 0xB0B0ull);
  // 再各读一次，两条都必须命中（tag 比对正确的直接证据）
  const size_t j0 = push_when_ready(make_read(base()));
  const size_t j1 = push_when_ready(make_read(base() + s));
  EXPECT_EQ(plan(j0).level, HitLevel::L1Hit);
  EXPECT_EQ(plan(j1).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(100));
}

TEST_F(CacheBasicTest, IntentIsAcknowledgedAndChangesNothing) {
  poke_u64(base(), 0x77ull);
  tl::Txn t = make_read(base());
  t.opcode = tl::OpA::Intent;
  t.param = static_cast<uint8_t>(tl::HintOp::PrefetchRead);
  const size_t i = push(t);
  ASSERT_TRUE(run_until_idle(200));
  const tl::Rsp *r = rsp_of(i);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(r->denied);
  // §8：hint 从不修改数据。之后读回来必须还是初值。
  const size_t j = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(j, base()), 0x77ull) << waveform();
}

TEST_F(CacheBasicTest, AtomicAddReturnsTheOldValueAndStoresTheSum) {
  poke_u64(base(), 7);
  const size_t i = push(make_atomic(base(), tl::AriOp::ADD, 0x35));
  EXPECT_EQ(plan(i).l1_grow, tl::Grow::NtoT) << "atomic 要 T（Table 29）";
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(i, base()), 7ull) << "响应带**旧值**（§8.2.1）" << waveform();
  const size_t j = push_when_ready(make_read(base()));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(j, base()), 0x3Cull) << "7 + 0x35" << waveform();
}

TEST_F(CacheBasicTest, AtomicOnAHitLineDoesNotGoDownstream) {
  poke_u64(base(), 1);
  push(make_write(base(), 1)); // 先拿到 T
  ASSERT_TRUE(run_until_idle(200));
  const size_t i = push(make_atomic(base(), tl::AriOp::ADD, 1));
  EXPECT_EQ(plan(i).level, HitLevel::L1Hit) << "已持 T ⟹ 本地做完";
  EXPECT_FALSE(plan(i).l1_acquire);
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(i, base()), 1ull);
}

TEST_F(CacheBasicTest, TwoIndependentLinesBothLandInL1) {
  poke_u64(base(), 0x11ull);
  poke_u64(base() + kLineBytes, 0x22ull);
  const size_t i0 = push_when_ready(make_read(base()));
  const size_t i1 = push_when_ready(make_read(base() + kLineBytes));
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_TRUE(ref_->l1_holds(base()));
  EXPECT_TRUE(ref_->l1_holds(base() + kLineBytes));
  EXPECT_EQ(value_of(i0, base()), 0x11ull);
  EXPECT_EQ(value_of(i1, base() + kLineBytes), 0x22ull);
}

TEST_F(CacheBasicTest, L2RetainsTheLineAfterL1ReleasesIt) {
  // L1 交回之后 L2 仍持有 ⟹ 下一次访问是 L2Hit 而不是穿到 DRAM。
  // 这条是“两级各自有用”的最小证据。
  poke_u64(base(), 0x1357ull);
  push(make_read(base()));
  ASSERT_TRUE(run_until_idle(200));

  // 用同 set 的 4 条新 line 把它挤出 L1（默认 4 way）。
  const uint64_t s = cfg_.cache.l1.geom.set_stride();
  for (uint32_t k = 1; k <= cfg_.cache.l1.geom.ways; ++k) {
    push_when_ready(make_read(base() + k * s));
    ASSERT_TRUE(run_until_idle(300));
  }
  ASSERT_FALSE(ref_->l1_holds(base())) << l1_dump(base());
  ASSERT_TRUE(ref_->l2_holds(base())) << "L2 容量大得多，不该跟着掉";

  const size_t i = push_when_ready(make_read(base()));
  EXPECT_EQ(plan(i).level, HitLevel::L2Hit);
  EXPECT_FALSE(plan(i).l2_fetch) << "L2 命中 ⟹ 不该有下游 Get";
  ASSERT_TRUE(run_until_idle(200));
  EXPECT_EQ(value_of(i, base()), 0x1357ull) << waveform();
}

} // namespace cache
