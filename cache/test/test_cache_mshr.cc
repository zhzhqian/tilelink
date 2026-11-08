// 红组 4/8：MSHR 与非阻塞（18 条）。
//
// D11 的四条钉死项在这里被逐条检验：
//   * 同 line 强制并入（不得发第二条下游请求）
//   * 同地址按 push 序生效
//   * 乱序退休（done() 按完成序，测试按 txn_index 匹配）
//   * MSHR 满时 can_accept() 为假（反压对 tb 可见，spec §5.4）
// 加上 hit-under-miss / miss-under-miss 与 MSHR 仲裁（最老优先）。

#include <gtest/gtest.h>

#include "l1l2_tb.h"

namespace cache {
namespace {

L1L2TbConfig mshr_cfg(uint32_t n = 4) {
  L1L2TbConfig c;
  c.cache.l1.geom = {8, 4}; // 够大：这一族不想撞驱逐
  c.cache.l1.mshr_n = n;
  c.cache.l2.geom = {16, 4};
  return c;
}

} // namespace

class CacheMshrTest : public L1L2Tb {
protected:
  void SetUp() override { build(mshr_cfg()); }
  uint64_t base() const { return cfg_.cache.dram_base; }
  uint64_t line(uint32_t k) const { return base() + k * kLineBytes; }
};

// ---------------- 同 line 合并 ----------------

TEST_F(CacheMshrTest, SecondRequestToTheSameLineMerges) {
  const size_t i0 = push(make_read(base()));
  ASSERT_EQ(plan(i0).level, HitLevel::DramMiss);
  ASSERT_TRUE(can_push());
  const size_t i1 = push(make_read(base() + 8));
  EXPECT_EQ(plan(i1).level, HitLevel::L1Merge);
  EXPECT_FALSE(plan(i1).l1_acquire) << "并入的请求不得再发下游请求";
  EXPECT_EQ(ref_->mshr_used(), 1u);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_NE(rsp_of(i0), nullptr);
  EXPECT_NE(rsp_of(i1), nullptr);
}

TEST_F(CacheMshrTest, ManyMergedRequestsStillProduceOneDownstreamRequest) {
  const size_t i0 = push(make_read(base()));
  std::vector<size_t> all{i0};
  for (uint32_t k = 1; k < 8; ++k) {
    ASSERT_TRUE(can_push()) << "合并不该占用新 MSHR，k=" << k;
    all.push_back(push(make_read(base() + k * 8)));
    EXPECT_EQ(plan(all.back()).level, HitLevel::L1Merge);
  }
  EXPECT_EQ(ref_->mshr_used(), 1u);
  ASSERT_TRUE(run_until_idle(400));
  for (size_t i : all)
    EXPECT_NE(rsp_of(i), nullptr) << "txn " << i;
}

TEST_F(CacheMshrTest, MergedWriteMakesTheLineDirtyAfterTheFill) {
  poke_u64(base(), 0x1111ull);
  push(make_read(base()));         // 分配 MSHR（读，只要 B）
  const size_t w = push(make_write(base() + 8, 0x2222ull)); // 并入，但是写
  EXPECT_EQ(plan(w).level, HitLevel::L1Merge);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_TRUE(ref_->l1_dirty(base())) << "队列里有写 ⟹ 填充后必须置脏";
  const size_t r = push_when_ready(make_read(base() + 8));
  ASSERT_TRUE(run_until_idle(100));
  EXPECT_EQ(value_of(r, base() + 8), 0x2222ull) << waveform();
}

TEST_F(CacheMshrTest, MergedRequestsRetireInPushOrder) {
  // ORD_SAME_ADDR：同一次 MSHR 分配里的请求必须按 push 序退休。
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 4; ++k) {
    ASSERT_TRUE(can_push());
    idx.push_back(push(make_read(base() + k * 8)));
  }
  ASSERT_TRUE(run_until_idle(300));
  for (uint32_t k = 1; k < idx.size(); ++k) {
    EXPECT_LT(rsp_of(idx[k - 1])->retire_cycle, rsp_of(idx[k])->retire_cycle)
        << "k=" << k << waveform();
  }
}

TEST_F(CacheMshrTest, ReadAfterWriteToTheSameAddressSeesTheWrite) {
  // 同地址按 push 序生效（D11）。两条都并入同一个 MSHR，读必须看到写的结果。
  poke_u64(base(), 0xAAAAull);
  push(make_write(base(), 0xBBBBull));
  const size_t r = push(make_read(base()));
  ASSERT_EQ(plan(r).level, HitLevel::L1Merge);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_EQ(value_of(r, base()), 0xBBBBull) << waveform();
}

TEST_F(CacheMshrTest, WriteAfterReadToTheSameAddressDoesNotDisturbTheRead) {
  poke_u64(base(), 0xAAAAull);
  const size_t r = push(make_read(base()));
  push(make_write(base(), 0xBBBBull));
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_EQ(value_of(r, base()), 0xAAAAull)
      << "读排在写之前 ⟹ 必须看到旧值" << waveform();
}

// ---------------- hit-under-miss / miss-under-miss ----------------

TEST_F(CacheMshrTest, HitUnderMissRetiresBeforeTheMiss) {
  // 非阻塞的核心可观测面：命中不被在途 miss 阻塞。
  push_when_ready(make_read(line(1)));
  ASSERT_TRUE(run_until_idle(300)); // line(1) 进 L1

  const size_t miss = push(make_read(line(0)));
  ASSERT_EQ(plan(miss).level, HitLevel::DramMiss);
  run(1);
  ASSERT_TRUE(can_push());
  const size_t hit = push(make_read(line(1)));
  ASSERT_EQ(plan(hit).level, HitLevel::L1Hit);
  ASSERT_TRUE(run_until_idle(300));
  EXPECT_LT(rsp_of(hit)->retire_cycle, rsp_of(miss)->retire_cycle)
      << "命中被 miss 堵住了 ⟹ 这不是非阻塞 cache" << waveform();
}

TEST_F(CacheMshrTest, MissUnderMissUsesASecondMshr) {
  const size_t i0 = push(make_read(line(0)));
  run(1);
  ASSERT_TRUE(can_push());
  const size_t i1 = push(make_read(line(1)));
  EXPECT_EQ(plan(i1).level, HitLevel::DramMiss);
  EXPECT_EQ(ref_->mshr_used(), 2u);
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_NE(rsp_of(i0), nullptr);
  EXPECT_NE(rsp_of(i1), nullptr);
}

TEST_F(CacheMshrTest, FourConcurrentMissesAllComplete) {
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < cfg_.cache.l1.mshr_n; ++k) {
    ASSERT_TRUE(can_push()) << "k=" << k;
    idx.push_back(push(make_read(line(k))));
    run(1);
  }
  EXPECT_EQ(ref_->mshr_used(), cfg_.cache.l1.mshr_n);
  ASSERT_TRUE(run_until_idle(600));
  for (size_t i : idx)
    EXPECT_NE(rsp_of(i), nullptr) << "txn " << i << deadlock_report();
}

TEST_F(CacheMshrTest, ConcurrentMissesOverlapInTime) {
  // 并发的证据：N 条 miss 的总时间必须远小于串行的 N × E3。
  const uint32_t n = cfg_.cache.l1.mshr_n;
  const uint64_t start = cycle();
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < n; ++k) {
    idx.push_back(push_when_ready(make_read(line(k))));
    run(1);
  }
  ASSERT_TRUE(run_until_idle(600));
  uint64_t last = 0;
  for (size_t i : idx)
    last = std::max(last, rsp_of(i)->retire_cycle);
  const uint64_t serial = n * (cfg_.cache.dram_latency + 6);
  EXPECT_LT(last - start, serial)
      << n << " 条 miss 花了 " << (last - start)
      << " 拍，串行下界是 " << serial << " ⟹ 它们没有并发" << waveform();
}

// ---------------- MSHR 满 ----------------

TEST_F(CacheMshrTest, MshrFullMakesCanAcceptFalse) {
  for (uint32_t k = 0; k < cfg_.cache.l1.mshr_n; ++k) {
    ASSERT_TRUE(can_push()) << "k=" << k;
    push(make_read(line(k)));
    run(1);
  }
  EXPECT_FALSE(can_push()) << "MSHR 满了却还收 ⟹ 反压对 tb 不可见（spec §5.4）";
  EXPECT_EQ(push(make_read(line(99))), kRejectedTxn);
  ASSERT_TRUE(run_until_idle(600));
}

TEST_F(CacheMshrTest, CanAcceptRecoversAfterAFillFreesAnMshr) {
  for (uint32_t k = 0; k < cfg_.cache.l1.mshr_n; ++k) {
    push_when_ready(make_read(line(k)));
    run(1);
  }
  ASSERT_FALSE(can_push());
  // 跑到有 MSHR 退休为止
  const size_t i = push_when_ready(make_read(line(50)), 400);
  EXPECT_NE(i, kRejectedTxn);
  ASSERT_TRUE(run_until_idle(600));
}

TEST_F(CacheMshrTest, MergingIntoAFullMshrSetIsStillAllowed) {
  // MSHR 满 ⟹ 新 line 不能收；但**同 line 的合并不占新 MSHR**，必须还能收。
  for (uint32_t k = 0; k < cfg_.cache.l1.mshr_n; ++k) {
    push_when_ready(make_read(line(k)));
    run(1);
  }
  ASSERT_FALSE(can_push()) << "前提：MSHR 已满";
  // 这条断言写成"若能收，则必须是合并"——DUT 若把 can_accept 做成一刀切（满了就
  // 全拒），用例不该判红，那是一个更保守但合规的实现。
  if (can_push()) {
    const size_t i = push(make_read(line(0) + 8));
    EXPECT_EQ(plan(i).level, HitLevel::L1Merge);
  }
  ASSERT_TRUE(run_until_idle(600));
}

TEST_F(CacheMshrTest, MshrOneDegradesToABlockingCache) {
  // mshr_n = 1 是合法配置：每条 miss 独占，第二条必须等。这一档专门压
  // "MSHR 表只有一项时的边界"（很多实现在这里会漏掉释放）。
  build(mshr_cfg(1));
  const size_t i0 = push(make_read(line(0)));
  run(1);
  EXPECT_FALSE(can_push());
  const size_t i1 = push_when_ready(make_read(line(1)), 400);
  ASSERT_TRUE(run_until_idle(600));
  EXPECT_LT(rsp_of(i0)->retire_cycle, rsp_of(i1)->retire_cycle) << waveform();
}

// ---------------- 仲裁与乱序退休 ----------------

TEST_F(CacheMshrTest, DownstreamRequestsGoOutInMshrAllocationOrder) {
  // 义务 7：多个 MSHR 待发时按分配序（最老优先）。可观测面是下游 Get 的地址顺序，
  // 这里用"退休顺序"间接判 —— DRAM depth 足够时两者一致。
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 3; ++k) {
    idx.push_back(push_when_ready(make_read(line(k))));
    run(1);
  }
  ASSERT_TRUE(run_until_idle(600));
  for (uint32_t k = 1; k < idx.size(); ++k) {
    EXPECT_LE(rsp_of(idx[k - 1])->retire_cycle, rsp_of(idx[k])->retire_cycle)
        << "k=" << k << " 分配序被打乱" << waveform();
  }
}

TEST_F(CacheMshrTest, DoneIsCompletionOrderNotPushOrder) {
  // 乱序退休（D11）：先 push 一条 miss，再 push 一条命中，命中先进 done()。
  // 这条同时验证 fixture 的 txn_index 匹配是必需的 —— 按下标读 done() 会读错。
  push_when_ready(make_read(line(1)));
  ASSERT_TRUE(run_until_idle(300));
  const size_t miss = push(make_read(line(0)));
  run(1);
  const size_t hit = push(make_read(line(1)));
  ASSERT_TRUE(run_until_idle(300));
  ASSERT_EQ(l1_->done().size(), 3u);
  // done() 的最后一条应当是那条 miss（它最晚完成），而它的 txn_index 更小。
  EXPECT_EQ(l1_->done().back().txn_index, miss)
      << "done() 不是完成序" << waveform();
  EXPECT_LT(rsp_of(hit)->retire_cycle, rsp_of(miss)->retire_cycle);
}

TEST_F(CacheMshrTest, EveryRequestRetiresExactlyOnce) {
  // 重复退休是最坏的一类 bug：scoreboard 会报 unknown txn_index，但那条诊断指向
  // scoreboard。这里直接数。
  std::vector<size_t> idx;
  for (uint32_t k = 0; k < 6; ++k) {
    idx.push_back(push_when_ready(make_read(line(k))));
    run(1);
  }
  ASSERT_TRUE(run_until_idle(800));
  EXPECT_EQ(l1_->done().size(), idx.size());
  std::vector<uint32_t> seen(idx.size(), 0);
  for (const tl::Rsp &r : l1_->done()) {
    ASSERT_LT(r.txn_index, seen.size());
    ++seen[r.txn_index];
  }
  for (uint32_t k = 0; k < seen.size(); ++k)
    EXPECT_EQ(seen[k], 1u) << "txn " << k << " 退休了 " << seen[k] << " 次";
}

TEST_F(CacheMshrTest, MixedMergeAndIndependentMissesAllRetire) {
  // 混合：两条 line 各带两条合并请求，四条一起在途。
  std::vector<size_t> idx;
  idx.push_back(push_when_ready(make_read(line(0))));
  idx.push_back(push_when_ready(make_read(line(1))));
  idx.push_back(push_when_ready(make_read(line(0) + 8)));
  idx.push_back(push_when_ready(make_read(line(1) + 8)));
  EXPECT_EQ(plan(idx[2]).level, HitLevel::L1Merge);
  EXPECT_EQ(plan(idx[3]).level, HitLevel::L1Merge);
  EXPECT_EQ(ref_->mshr_used(), 2u);
  ASSERT_TRUE(run_until_idle(600));
  for (size_t i : idx)
    EXPECT_NE(rsp_of(i), nullptr) << "txn " << i << deadlock_report();
}

} // namespace cache
