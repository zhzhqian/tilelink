#include <gtest/gtest.h>

#include "ready_pattern.h"
#include "stub_tb.h"
#include "tb.h"

using namespace tl;

class TimingTest : public StubTb {
 protected:
  void SetUp() override { build(); }
};

TEST_F(TimingTest, ZeroLatencySlaveRespondsInTheSameCycle) {
  // §4.2 (p.21)："a TL-UL-conforming slave interface may have connected
  // d_valid and d_ready to a_valid and a_ready respectively"
  //
  // 断言四个信号在**同一周期**同时为高。这是 spec 明确允许、而单相 tick 模型
  // 最容易建模不出来的情形——tick 顺序若写反，这条必然失败。
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);

  m_->tick();                 // master 驱动 A.valid、D.ready
  s_->tick();                 // slave 组合地算出 A.ready 与 D.valid
  EXPECT_TRUE(m_->A.is_valid());
  EXPECT_TRUE(s_->A.is_ready());
  EXPECT_TRUE(s_->D.is_valid()) << "N=0 时响应必须与请求同周期";
  EXPECT_TRUE(m_->D.is_ready());
  mon_->sample(0);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, RetractingValidAfterRejectionIsLegal) {
  // §4.1 (p.19)："the sender may change the contents of the control and data
  // signals when a message was not accepted"
  // §5.1 (p.28)："the sender may retract that beat by lowering valid or
  // modifying the control or data signals on the next cycle"
  //
  // TileLink 的 valid **不是** irrevocable。照 AXI 习惯断言"valid 拉高后必须
  // 保持到 ready"会把合法实现判成失败——本用例守的就是 checker 没有这么做。
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  const ChanA first = legal_get(0x1000, 3, /*src=*/0);
  m_->drive_a(first, true);
  run(1);                                   // 被拒
  ASSERT_TRUE(s_->accepted().empty());

  // 下一周期换成完全不同的请求
  m_->drive_a(legal_put_full(0x1008, 2, 0xAABBCCDD, /*src=*/7), true);
  run(1);

  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_TRUE(s_->accepted().empty()) << "ready 恒低，不该有请求被接受";
}

TEST_F(TimingTest, ChangingPayloadWhileRejectedIsLegal) {
  // 同上，但保持 valid 高、只改 payload——也是合法的。
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  for (uint32_t i = 0; i < 5; ++i) {
    m_->drive_a(legal_get(0x1000 + i * 8, 3, /*src=*/i), true);
    run(1);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, AReadyMayDependOnAValid) {
  // §4.1 (p.19)："It is acceptable for a receiver to drive ready in response
  // to valid"。反方向（valid 依赖 ready）才是被禁止的。
  s_->set_a_ready_only_when_valid(true);
  s_->set_auto_respond(1);

  run(3);                                   // 无请求：ready 应保持低
  EXPECT_FALSE(s_->A.is_ready());

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  EXPECT_TRUE(s_->A.is_ready());
  ASSERT_EQ(s_->accepted().size(), 1u);
  m_->drive_a(ChanA{}, false);
  run(5);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, NoResponseWhileTheRequestIsStillRejected) {
  // §4.2："valid high and ready low on the request channel is illegal if
  // valid high and ready high are on the response channel"
  //
  // 该情形无独立规则常量，由 D_SOURCE_ECHO 覆盖：请求还没被接受，在途表里
  // 就没有条目，响应因此找不到对应请求。这条用例验证那个覆盖真的成立。
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  m_->drive_a(a, true);                     // 一直被拒
  s_->drive_d(ack_for(a), true);            // 却给出响应
  run(2);

  EXPECT_TRUE(has_rule(rule::kDSourceEcho)) << report();
}

TEST_F(TimingTest, SlaveRePresentsARejectedDBeat) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  // 被拒不等于可以丢弃。
  //
  // offset=1 是**必需的**，不是随手写的：ReadyGen 的 EveryK 先判 (cycle+offset)%k
  // 再自增，offset=0 时第 0 周期就是高。而 auto_respond(0) 会让响应在第 0 周期就
  // 出现——于是 beat 一露面就被接受，被拒/重新 present 的路径一次都不会走到，
  // 测试照绿却什么也没测。offset=1 把第一次 ready 推到第 3 周期。
  ReadyPattern k4;
  k4.kind   = ReadyPattern::EveryK;
  k4.k      = 4;
  k4.offset = 1;
  m_->set_d_ready_pattern(k4);
  s_->set_auto_respond(0);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);

  // 显式统计"被拒但仍在 present"的周期数。只断言最终收到是不够的：
  // 那在 beat 从未被拒的情况下同样成立。
  int rejected_cycles = 0;
  for (int i = 0; i < 12; ++i) {
    run(1);
    if (s_->D.is_valid() && !m_->D.is_ready()) ++rejected_cycles;
  }
  EXPECT_GT(rejected_cycles, 0)
      << "D beat 从未被拒，本用例没有测到重新 present 的路径\n" << report();

  ASSERT_EQ(m_->captured().size(), 1u) << report();
  EXPECT_EQ(m_->captured()[0].source, 0u);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, SourceIsReusableOnTheCycleAfterTheResponse) {
  // §6.4："including the cycle on which the response is received" ——
  // 响应被接受的那一周期 ID 仍在途，下一周期才可复用。这条测的是"下一周期"合法。
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/3), true);
  run(1);                                   // 请求与响应同周期完成
  m_->drive_a(ChanA{}, false);
  run(1);
  m_->drive_a(legal_get(0x1008, 3, /*src=*/3), true);   // 复用，合法
  run(1);
  m_->drive_a(ChanA{}, false);
  run(3);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, BackToBackZeroLatencyTrafficStaysClean) {
  // 连续多拍零延迟往返，每拍都换 source。压的是 A-before-D 采样顺序：
  // 顺序写反时同周期的请求/响应会互相看不见。
  s_->set_auto_respond(0);
  for (uint32_t i = 0; i < 12; ++i) {
    m_->drive_a(legal_get(0x1000 + (i % 4) * 8, 3, /*src=*/i % 16), true);
    run(1);
  }
  m_->drive_a(ChanA{}, false);
  run(2);
  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_EQ(m_->captured().size(), 12u) << report();
}

// ================= 依赖真 master：终态为红 =================

class RealMasterTimingTest : public TlTb {};

TEST_F(RealMasterTimingTest, MasterAbsorbsAConcurrentResponse) {
  // §4.2 (p.22)："either proactively deal with the possibility of a concurrent
  // response, or place a buffer on the receiving input port to absorb it"
  //
  // latency_n=0 时 slave 与请求同周期给出响应，而 master 处于寄存侧、要到下一个
  // tick() 才看得到。若 master 没有 D 输入缓冲，这个响应就丢了。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u) << "零延迟响应被丢弃了（缺 D 输入缓冲）";

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.data, 0x04030201EFBEADDEull);
  // 线上同周期，但 master 观察到的最小往返仍是 1 拍——这 1 拍来自寄存输入。
  EXPECT_EQ(r.d_cycle, r.a_cycle);
  EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
}
