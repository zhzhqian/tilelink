// TL-C stub 自单元（StubCTest）：B/C/E 三通道的驱动、捕获、背压与端口义务。
// 全绿组——不依赖任何 DUT（设计文档 §8.2）。
//
// 脚本约定：stub 的 drive_* 是「保持 present 直到改口」，而接收侧一旦 ready
// 拉高，每个周期都会握手一次。要造**恰好一次**握手：drive -> run(1) -> 撤回。
#include <gtest/gtest.h>

#include "multi_c_tb.h"
#include "ready_pattern.h"
#include "rules.h"

namespace tl {
namespace {

// 下游（manager 侧）看到的 source：xbar 重映射值。
uint32_t dn_src(const LinkParams& up, uint32_t link, uint32_t src) {
  return TlXbarChecker::encode(up, link, src);
}

constexpr uint64_t kLine = 0x1000;  // 8B 对齐的 line 基址

// 套件名载体（既有约定：fixture 类叫 *Tb，套件叫 *Test）。
class StubCTest : public StubCTb {};

// 1. 默认合法流：Acquire -> GrantData -> GrantAck，加一路 Probe -> ProbeAck，
//    全部 checker（monitor × (N+1)、xbar checker、coh checker）零违规。
//    这条同时是 StubCTb 全堆栈的冒烟测试。
TEST_F(StubCTest, DefaultLegalFlowIsClean) {
  build(2);
  expect_violations_ = false;  // 本用例是正向的
  poke_line(kLine, 0x1122334455667788ull);

  // L0: AcquireBlock(NtoB) line
  drive_a(0, legal_acquire(kLine, Grow::NtoB, /*src=*/3));
  run(1);
  drive_a(0, ChanA{}, false);
  run(4);   // 经 stub xbar 寄存转发到下游，被 stub slave 收下

  // manager: GrantData(toB) 回 L0 的 Acquire，sink=5
  {
    ChanD g;
    g.opcode = OpD::GrantData;
    g.param  = static_cast<uint8_t>(Cap::toB);
    g.size   = 3;
    g.source = dn_src(up(), 0, 3);
    g.sink   = 5;
    g.data   = 0x1122334455667788ull;
    drive_d(g);
    run(1);
    drive_d(ChanD{}, false);
    run(4);   // 经 xbar 回 L0
  }

  // L0: GrantAck(echo sink=5)
  {
    ChanE e;
    e.sink = 5;
    drive_e(0, e);
    run(1);
    drive_e(0, ChanE{}, false);
    run(4);
  }

  // manager: ProbeBlock(toN) 探 L1（L1 权限为 N，应回 NtoN）
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 1, 7)));
  run(1);
  drive_b(ChanB{}, false);
  run(4);   // 经 xbar 单播到 L1

  // L1: ProbeAck(NtoN)，echo 上游 source=7
  drive_c(1, legal_probeack(kLine, /*NtoN=*/5, /*src=*/7));
  run(1);
  drive_c(1, ChanC{}, false);
  run(6);

  // TearDown 兜底：四路 checker 全空（expect_violations_ == false）
  SUCCEED() << report();
}

// 2. C/E 发送侧的握手检测语义：c_fired_/e_fired_ 在「对端接受」的下一拍
//    为真，且只反映**上一拍**——断言必须卡准周期。
TEST_F(StubCTest, CEFireDetectionWorks) {
  build(2);
  drive_c(0, legal_probeack(kLine, 5, 1));
  ChanE e;
  e.sink = 9;
  drive_e(0, e);
  run(1);   // cycle 0：present；xbar 组合侧当拍接受（上游 C/E 是组合接收）
  drive_c(0, ChanC{}, false);
  drive_e(0, ChanE{}, false);
  run(1);   // cycle 1：stub master 轮询到 has_fired
  EXPECT_TRUE(fired_c(0));
  EXPECT_TRUE(fired_e(0));
}

// 3. drive_b 保持 present 直到撤回；stub xbar 收下后单播到目标 link，
//    且上游看到的 b_source 是还原后的本地值。
TEST_F(StubCTest, DriveBPersistsUntilRetracted) {
  build(2);
  drive_b(legal_probe(kLine, Cap::toB, dn_src(up(), 1, 2)));
  run(1);
  drive_b(ChanB{}, false);
  run(4);
  EXPECT_EQ(captured_b(1).size(), 1u);
  EXPECT_TRUE(captured_b(0).empty());
  EXPECT_EQ(captured_b(1)[0].source, 2u);
}

// 4. B 背压：stub master 的 b_ready pattern 控制接受节奏。
TEST_F(StubCTest, BReadyPatternBackpressure) {
  build(2);
  ReadyPattern pat;            // 逐字段按名赋值（同型相邻字段约定）
  pat.kind = ReadyPattern::EveryK;
  pat.k    = 2;
  set_b_ready_pattern(1, pat);
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 1, 4)));
  run(1);
  drive_b(ChanB{}, false);
  run(10);
  EXPECT_GE(captured_b(1).size(), 1u);
}

// 5. C 背压：stub slave 的 c_ready pattern 控制下游接受节奏。
TEST_F(StubCTest, CReadyPatternBackpressure) {
  build(2);
  ReadyPattern pat;
  pat.kind = ReadyPattern::EveryK;
  pat.k    = 3;
  set_c_ready_pattern(pat);
  drive_c(0, legal_probeack(kLine, 5, 1));
  run(1);
  drive_c(0, ChanC{}, false);
  run(12);
  EXPECT_GE(accepted_c().size(), 1u);
}

// 6. captured_b 按接受顺序记录；不同 line 的 Probe 依次投递。
TEST_F(StubCTest, CapturesAreInAcceptOrder) {
  build(2);
  drive_b(legal_probe(kLine, Cap::toN, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(4);
  drive_b(legal_probe(kLine + 8, Cap::toB, dn_src(up(), 0, 1)));
  run(1);
  drive_b(ChanB{}, false);
  run(4);
  ASSERT_EQ(captured_b(0).size(), 2u);
  EXPECT_EQ(captured_b(0)[0].address, kLine);
  EXPECT_EQ(captured_b(0)[1].address, kLine + 8);
}

// 7. E 背压 + accepted_e 捕获：sink 透传到下游被 stub slave 收下。
TEST_F(StubCTest, EReadyPatternBackpressure) {
  build(2);
  ReadyPattern pat;
  pat.kind = ReadyPattern::EveryK;
  pat.k    = 2;
  set_e_ready_pattern(pat);
  ChanE e;
  e.sink = 6;
  drive_e(1, e);
  run(1);
  drive_e(1, ChanE{}, false);
  run(8);
  ASSERT_GE(accepted_e().size(), 1u);
  EXPECT_EQ(accepted_e()[0].sink, 6u);
}

}  // namespace
}  // namespace tl
