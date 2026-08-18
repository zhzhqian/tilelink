// TL-C 时序用例（设计文档 §8.2 红组，CTimingTest）：§3.3 寄存化规则的线上
// 下界 + quiescent 前进性。依赖 C DUT，填完前应全红。
//
// B/C/E 的握手周期不进 Rsp，可断言的只有 A/D 两侧。下界的推导全部是「每个
// 寄存级至少 +1」：xbar A/D/B/C/E 一律寄存转发（义务 8b/14），master 的
// ProbeAck/GrantAck 生成寄存化（§3.3）。所有断言都是**下界**——合规 DUT 只
// 能更慢，不能更快；抢跑即违规。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class CTimingTest : public MultiCTb {
 protected:
  static constexpr uint64_t kLine  = 0x1000;
  static constexpr uint64_t kLine2 = 0x1040;

  static Txn mk_acquire_block(uint64_t line, Grow g) {
    Txn t;
    t.opcode  = OpA::AcquireBlock;
    t.param   = static_cast<uint8_t>(g);
    t.address = line;
    t.size    = 3;
    return t;
  }

  void build3() {
    MultiCTbConfig cfg;
    cfg.n_masters = 3;
    build(cfg);
  }
};

// 无竞争 Acquire 的 Grant 下界：与 Get 同一条 A→D 服务路径——xbar A 寄存转发
// +1、slave 延迟 latency_n、xbar D 寄存转发 +1。
TEST_F(CTimingTest, UncontendedAcquireGrantLowerBound) {
  MultiCTbConfig cfg;
  cfg.latency_n = 1;
  build(cfg);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 1u);
  EXPECT_GE(d[0].d_cycle, d[0].a_cycle + cfg.latency_n + 2);
}

// 有竞争 Acquire 的下界：A 转发(+1) → manager 收 Acquire 后寄存发 Probe(+1)
// → B 转发(+1) → master 寄存回 ProbeAck(+1) → C 转发(+1) → Grant 生成与 D
// 转发（C→D 若组合则合一级，≥+1）→ 至少 +6。
TEST_F(CTimingTest, ContendedAcquireIncludesProbeRoundTrip) {
  MultiCTbConfig cfg;
  cfg.latency_n = 1;
  build(cfg);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(600));
  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_GE(d1[0].d_cycle, d1[0].a_cycle + 6);
}

// GrantAck 是序列化点（§9.2）：manager 收齐 m0 的 GrantAck 前不得对同 line
// 发 Probe。从 m0 的 Grant 握手（g0）起：E 生成(+1)、E 转发(+1)、Probe 寄存
// 生成(+1)、B 转发(+1)、ProbeAck 生成(+1)、C 转发(+1)、Grant/D 转发(≥+1)
// —— m1 的 Grant 握手不早于 g0 + 7。
TEST_F(CTimingTest, GrantAckSerializesSubsequentProbe) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  const auto& d0 = masters_[0]->done();
  ASSERT_EQ(d0.size(), 1u);
  const uint64_t g0 = d0[0].d_cycle;

  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(600));
  const auto& d1 = masters_[1]->done();
  ASSERT_EQ(d1.size(), 1u);
  EXPECT_GE(d1[0].d_cycle, g0 + 7);
}

// Rsp 周期语义在 C 响应上不变：retire_cycle == d_cycle + 1（D 寄存输入那一
// 拍，与 latency_n 无关）。
TEST_F(CTimingTest, AcquireResponseRetireIsGrantPlusOne) {
  build();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(400));
  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 2u);
  for (const Rsp& r : d) {
    EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
  }
}

// quiescent 前进性：混合 C 流量落地后系统回到空闲，且空闲是稳态（再跑若干
// 拍不产生新流量——防 livelock 式「假空闲」）。
TEST_F(CTimingTest, QuiescentAfterMixedTrafficStaysIdle) {
  MultiCTbConfig cfg;
  cfg.cap_lines = 1;
  cfg.n_masters = 3;
  build(cfg);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));  // 触发驱逐 Release
  ASSERT_TRUE(run_until_idle(900));

  run(20);
  for (uint32_t m = 0; m < 3; ++m) {
    EXPECT_TRUE(masters_[m]->idle()) << "master " << m;
  }
  EXPECT_TRUE(xbar_->idle());
}
