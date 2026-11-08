// 多 master 背压用例（设计文档 §8.3 红组）。两个 fixture：
//   * XbarBackpressureTest = RealXbarStubTb：stub master 可拨 d_ready pattern，
//     是唯一能触发 xbar「D beat 被拒后重新 present」（§5 rule 2）的手段
//   * MultiMasterBackpressureTest = MultiMasterTb：真 master 的有机背压 +
//     slave depth × latency 矩阵
//
// EveryK 的 offset 默认 0 意味着第 0 周期就是高；想制造「第一拍就被拒」必须
// offset = 1，否则被拒/重新 present 的路径根本不会被走到（CLAUDE.md 陷阱）。

#include <gtest/gtest.h>

#include <cassert>
#include <cstring>
#include <vector>

#include "multi_tb.h"

using namespace tl;

// ===================================================================
// RealXbarStubTb 侧：任意背压 pattern
// ===================================================================

class XbarBackpressureTest : public RealXbarStubTb {
 protected:
  static ChanA mk_get(const LinkParams& p, uint64_t addr, uint32_t src) {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = 3;
    s.source  = src;
    s.mask    = active_mask(p, addr, 3);
    return s;
  }

  // present 直到被 xbar 接受（a_fired_last_cycle 捕捉握手后的那一拍）再撤回。
  //
  // 顺序是 load-bearing：**先 run(1) 再判**。a_fired_last_cycle() 是锁存值，只在
  // master 的 tick 里更新，所以进函数时它可能还带着**上一个 beat** 的 true——
  // 同一条 link 连续调用、中间没有任何 run() 时必然如此（循环只可能在它为 true
  // 时退出）。照旧「先判后跑」会让循环零次迭代，紧随的 drive_a(...,false) 立刻
  // 把 valid 撤掉，这个 beat 一拍都没上过线，对任何 DUT 都不可能被受理。
  // RandomDReadyFixedSeedReproducible 就是这么只发出 1 条（而非 3 条）的。
  void present_until_accepted(uint32_t link, const ChanA& sig,
                              uint64_t budget = 512) {
    drive_a(link, sig, true);
    for (uint64_t i = 0; i < budget; ++i) {
      run(1);
      if (m_[link]->a_fired_last_cycle()) break;
    }
    drive_a(link, ChanA{}, false);
  }

  // 跑直到每个 link 的 captured 数达标或超预算。
  //
  // want 必须给满每条 link 一个期望值：下面按 l < m_.size() 索引它。少给一个不会
  // 有编译期诊断，只会越界读——普通构建照常报绿，只有 ASan 才看得见（曾经如此：
  // XbarIdleAfterBackpressureDrains 传了 {1} 而 build() 默认 2 条 link）。
  bool run_until_captured(const std::vector<size_t>& want, uint64_t budget) {
    assert(want.size() == m_.size() &&
           "run_until_captured: want 必须每条 link 一个元素");
    for (uint64_t i = 0; i < budget; ++i) {
      bool done = true;
      for (uint32_t l = 0; l < m_.size(); ++l) {
        if (m_[l]->captured().size() < want[l]) done = false;
      }
      if (done) return true;
      run(1);
    }
    ADD_FAILURE() << "captures incomplete after budget";
    return false;
  }
};

TEST_F(XbarBackpressureTest, DRejectedThenRePresented) {
  build(/*n_masters=*/1);
  ReadyPattern rp;
  rp.kind   = ReadyPattern::EveryK;
  rp.k      = 16;
  rp.offset = 1;  // 首个 ready 高拍在周期 15：无论 xbar 在周期 3（旁路，义务 7
                  // 允许）还是周期 4（寄存）首次 present，都必然先被拒若干拍。
                  // k 取小了会恰好让旁路实现的 first present 撞上 ready 高拍，
                  // 把合规实现判红。
  m_[0]->set_d_ready_pattern(rp);

  present_until_accepted(0, mk_get(up_, 0x1000, /*src=*/3));

  bool saw_reject = false;
  for (int i = 0; i < 100 && m_[0]->captured().empty(); ++i) {
    run(1);
    if (xbar_->up_d(0).is_valid() && !m_[0]->D.is_ready()) saw_reject = true;
  }
  EXPECT_TRUE(saw_reject) << "第一拍拒收未发生，重新 present 路径未被走到";
  ASSERT_EQ(m_[0]->captured().size(), 1u);
  EXPECT_EQ(m_[0]->captured()[0].source, 3u);  // 反映射还原
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarBackpressureTest, PerLinkDReadyPatternsMixed) {
  build(/*n_masters=*/3);
  m_[1]->set_d_ready_pattern(
      ReadyPattern{ReadyPattern::EveryK, 3, 1, 50, /*offset=*/1});
  m_[2]->set_d_ready_pattern(
      ReadyPattern{ReadyPattern::Random, 1, /*seed=*/42, /*percent=*/50, 0});

  for (int round = 0; round < 3; ++round) {
    for (uint32_t l = 0; l < 3; ++l) {
      present_until_accepted(l, mk_get(up_, 0x1000 + 0x40 * l, /*src=*/round));
    }
  }
  ASSERT_TRUE(run_until_captured({3, 3, 3}, 1000));
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarBackpressureTest, DownstreamAStallThenRelease) {
  // 下面故意让 stub slave 停 100 拍。这 100 不只要跟 xbar_a_forward_limit（512）比，
  // 还要跟**下游 monitor 的 a_stall_limit（默认 64）**比，否则 [dn] 必报 A_STALL
  // ——那是对 stub slave 的正确指控（§5 rule 3i），不是 xbar 的问题。
  // build() 只把这个值交给下游 monitor，上游那几个的 a_stall_limit 恒为 0
  // （见 multi_tb.cc:505，上游豁免判据由 XBAR_A_STALL 接管）。
  WatchdogLimits w;
  w.a_stall_limit = 128;
  build(/*n_masters=*/2, LinkParams{}, /*slave_latency=*/1, w);
  s_->set_a_ready_pattern(ReadyPattern{ReadyPattern::Never});
  present_until_accepted(0, mk_get(up_, 0x1000, 1));  // 收进 xbar 缓冲
  drive_a(1, mk_get(up_, 0x1040, 2), true);           // 持续 present，等待 grant

  run(100);  // 下游停滞：beat 卡在 xbar 内部（100 < xbar_a_forward_limit）
  EXPECT_TRUE(m_[0]->captured().empty());

  s_->set_a_ready_pattern(ReadyPattern{});  // Always：放行
  // link 1 被受理后必须撤回：stub master 每拍无条件 A.valid = next_valid_，不撤回
  // 就会一直重复 present 同一个 source=2，而 xbar 每空出一格 a_buf_ 就会再受理
  // 一次（实测受理于 103/105/107），L1 的 monitor 因此报 A_SOURCE_UNIQUE（§6.4：
  // 在途 id 必须唯一）。这不是 xbar 能回避的——义务 11 / §5 rule 3i 要求它在下游
  // 无未答复请求时最终受理 present 的 A；反过来「上一条没答复前不收下一条」又会
  // 让 MultiTimingTest.SequentialSameMasterPipelined 的 ≤2 拍间隔必红。
  for (int i = 0; i < 500; ++i) {
    run(1);
    if (m_[1]->a_fired_last_cycle()) break;
  }
  drive_a(1, ChanA{}, false);
  ASSERT_TRUE(run_until_captured({1, 1}, 500));
  EXPECT_EQ(m_[0]->captured()[0].source, 1u);
  EXPECT_EQ(m_[1]->captured()[0].source, 2u);
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarBackpressureTest, DownstreamABackpressureEveryK) {
  build();
  s_->set_a_ready_pattern(
      ReadyPattern{ReadyPattern::EveryK, 2, 1, 50, /*offset=*/1});
  for (int k = 0; k < 4; ++k) {
    present_until_accepted(k % 2, mk_get(up_, 0x1000 + 8 * k, k));
  }
  ASSERT_TRUE(run_until_captured({2, 2}, 800));
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarBackpressureTest, UpstreamAndDownstreamBackpressureCombined) {
  build();
  m_[0]->set_d_ready_pattern(
      ReadyPattern{ReadyPattern::Random, 1, /*seed=*/7, /*percent=*/50, 0});
  m_[1]->set_d_ready_pattern(
      ReadyPattern{ReadyPattern::Random, 1, /*seed=*/8, /*percent=*/50, 0});
  s_->set_a_ready_pattern(
      ReadyPattern{ReadyPattern::EveryK, 3, 1, 50, /*offset=*/1});
  for (int k = 0; k < 4; ++k) {
    present_until_accepted(k % 2, mk_get(up_, 0x1000 + 8 * k, k));
  }
  ASSERT_TRUE(run_until_captured({2, 2}, 1000));
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarBackpressureTest, RandomDReadyFixedSeedReproducible) {
  auto scenario = [this]() {
    build();
    m_[0]->set_d_ready_pattern(
        ReadyPattern{ReadyPattern::Random, 1, /*seed=*/42, /*percent=*/40, 0});
    std::vector<uint64_t> completion;
    for (int k = 0; k < 3; ++k) {
      present_until_accepted(0, mk_get(up_, 0x1000 + 8 * k, k));
    }
    const size_t total = 3;
    for (uint64_t i = 0; i < 1000 && m_[0]->captured().size() < total; ++i) {
      run(1);
      if (m_[0]->captured().size() > completion.size()) {
        completion.push_back(cycle());
      }
    }
    return completion;
  };

  const auto first = scenario();
  const auto second = scenario();
  ASSERT_EQ(first.size(), 3u) << "场景本身未完成（DUT 骨架下属预期红）";
  EXPECT_EQ(first, second) << "同 seed 的随机背压必须可复现";
}

TEST_F(XbarBackpressureTest, AllLinksContendForSingleDownstream) {
  build(/*n_masters=*/4, /*up=*/{}, /*slave_latency=*/3);
  for (int round = 0; round < 2; ++round) {
    for (uint32_t l = 0; l < 4; ++l) {
      present_until_accepted(l, mk_get(up_, 0x1000 + 0x40 * l, round));
    }
  }
  ASSERT_TRUE(run_until_captured({2, 2, 2, 2}, 2000));
  EXPECT_EQ(nxviol(), 0u) << report();
}

TEST_F(XbarBackpressureTest, XbarIdleAfterBackpressureDrains) {
  build();
  m_[0]->set_d_ready_pattern(
      ReadyPattern{ReadyPattern::EveryK, 3, 1, 50, /*offset=*/1});
  present_until_accepted(0, mk_get(up_, 0x1000, 1));
  ASSERT_TRUE(run_until_captured({1, 0}, 500));  // link 1 不发请求，期望 0
  run(8);  // 给 xbar 排空的余量
  EXPECT_TRUE(xbar_->idle());
  EXPECT_FALSE(xbar_->A.is_valid());
  EXPECT_FALSE(xbar_->up_d(0).is_valid());
  EXPECT_FALSE(s_->D.is_valid());
}

// ===================================================================
// MultiMasterTb 侧：真 master 的有机背压 + slave 参数矩阵
// ===================================================================

class MultiMasterBackpressureTest : public MultiMasterTb {
 protected:
  static uint64_t pattern(uint32_t master, uint64_t k) {
    return (static_cast<uint64_t>(0xA0 + master) << 56) | k;
  }
  static Txn mk_get(uint64_t addr) {
    Txn t;
    t.opcode = OpA::Get;
    t.address = addr;
    t.size = 3;
    return t;
  }
  static Txn mk_put(uint64_t addr, uint64_t data) {
    Txn t;
    t.opcode = OpA::PutFullData;
    t.address = addr;
    t.size = 3;
    t.data = data;
    return t;
  }
};

TEST_F(MultiMasterBackpressureTest, SlaveDepthLatencyMatrix) {
  for (uint32_t depth : {1u, 2u, 4u}) {
    for (uint32_t latency : {0u, 1u, 3u}) {
      SCOPED_TRACE("depth=" + std::to_string(depth) +
                   " latency=" + std::to_string(latency));
      MultiTbConfig cfg;
      cfg.n_masters = 2;
      cfg.depth     = depth;
      cfg.latency_n = latency;
      build(cfg);
      for (uint32_t i = 0; i < 2; ++i) {
        for (int k = 0; k < 4; ++k) {
          push(i, mk_put(0x1000 + 0x100 * i + 8 * k, pattern(i, k)));
          push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
        }
      }
      ASSERT_TRUE(run_until_idle(800));
      for (uint32_t i = 0; i < 2; ++i) {
        ASSERT_EQ(masters_[i]->done().size(), 8u);
        for (int k = 0; k < 4; ++k) {
          EXPECT_EQ(masters_[i]->done()[2 * k + 1].data, pattern(i, k));
        }
      }
    }
  }
}

TEST_F(MultiMasterBackpressureTest, FullLoadFourMastersSlaveDepthOne) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.depth     = 1;
  cfg.latency_n = 1;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 8; ++k) {
      push(i, mk_put(0x1000 + 0x100 * i + 8 * k, pattern(i, k)));
    }
  }
  ASSERT_TRUE(run_until_idle(2000));
  for (uint32_t i = 0; i < 4; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 8u);
  }
}

TEST_F(MultiMasterBackpressureTest, MasterDBufferDepthOneAbsorbsConcurrentResponses) {
  // latency 0 + depth 4：响应可能背靠背到达，master 的 depth-1 D 缓冲
  // （义务 3 的 skid buffer）必须全部吸收。
  MultiTbConfig cfg;
  cfg.n_masters   = 2;
  cfg.d_buf_depth = 1;
  cfg.depth       = 4;
  cfg.latency_n   = 0;
  build(cfg);
  for (uint32_t i = 0; i < 2; ++i) {
    for (int k = 0; k < 4; ++k) {
      const uint64_t v = pattern(i, k);
      poke(0x1000 + 0x100 * i + 8 * k,
           reinterpret_cast<const uint8_t*>(&v), 8);
      push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
    }
  }
  ASSERT_TRUE(run_until_idle(400));
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 4u);
    for (int k = 0; k < 4; ++k) {
      EXPECT_EQ(masters_[i]->done()[k].data, pattern(i, k));
    }
  }
}

TEST_F(MultiMasterBackpressureTest, BackpressureDoesNotCorruptData) {
  MultiTbConfig cfg;
  cfg.n_masters = 2;
  cfg.depth     = 1;
  cfg.latency_n = 2;
  build(cfg);
  for (uint32_t i = 0; i < 2; ++i) {
    for (int k = 0; k < 4; ++k) {
      push(i, mk_put(0x1000 + 0x100 * i + 8 * k, pattern(i, k)));
      push(i, mk_get(0x1000 + 0x100 * i + 8 * k));
    }
  }
  ASSERT_TRUE(run_until_idle(800));
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_EQ(masters_[i]->done().size(), 8u);
    for (int k = 0; k < 4; ++k) {
      EXPECT_EQ(masters_[i]->done()[2 * k + 1].data, pattern(i, k));
    }
  }
}

TEST_F(MultiMasterBackpressureTest, SoakMixedLoadN4) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.depth     = 2;
  cfg.latency_n = 2;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 16; ++k) {
      const uint64_t a = 0x1000 + 0x100 * i + 8 * (k % 8);
      if (k % 3 == 0)      push(i, mk_put(a, pattern(i, k)));
      else if (k % 3 == 1) push(i, mk_get(a));
      else                 push(i, mk_put(a, pattern(i, k)));
    }
  }
  ASSERT_TRUE(run_until_idle(4000));
  for (uint32_t i = 0; i < 4; ++i) {
    EXPECT_EQ(masters_[i]->done().size(), 16u);
  }
}

TEST_F(MultiMasterBackpressureTest, NoWatchdogViolationsUnderWorstCombo) {
  MultiTbConfig cfg;
  cfg.n_masters = 4;
  cfg.depth     = 1;
  cfg.latency_n = 3;
  build(cfg);
  for (uint32_t i = 0; i < 4; ++i) {
    for (int k = 0; k < 6; ++k) {
      push(i, mk_put(0x1000 + 0x100 * i + 8 * k, pattern(i, k)));
    }
  }
  ASSERT_TRUE(run_until_idle(3000));
  // TearDown 之外再显式断言一遍：满负荷下任何看门狗都不该响
  for (uint32_t i = 0; i < 4; ++i) {
    EXPECT_TRUE(mon_up_[i]->violations().empty()) << violations_report();
  }
  EXPECT_TRUE(mon_dn_->violations().empty()) << violations_report();
  EXPECT_TRUE(chk_->violations().empty()) << violations_report();
}
