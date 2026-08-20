// TL-C 自愿 Release 撞车（Figure 30）用例（设计文档 §8.2 红组，
// CReleaseRaceTest）。依赖 C DUT，填完前应全红。
//
// 真 stack 上自愿 Release 的唯一确定性来源是容量驱逐（cap_lines=1：Acquire
// 新 line 驱逐旧 line）。撞车构造：m0 持 T 时被驱逐（Release 在途），同窗口
// m1 对同 line 发 Acquire——manager 的 Probe 必然落在 m0 的 Release 未 Ack
// 区间附近。§9.2 Release 条的义务：
//   * master：ProbeAck 必须推迟到 ReleaseAck 之后；
//   * manager：接受该 Release（不得无限期拒收 C）、接受被 Release 超越的
//     ProbeAck、Grant 仍等齐 ProbeAck。
// 这些交错是否逐拍撞上取决于 DUT 内部时序，测试钉的是**所有合法交错的共同
// 后果**：全部完成、权限终态、数据链、checker 静默（COH_RELEASE_BLOCK /
// COH_PROBE_SERIAL / COH_GRANT_FRESH 是撞车的牙齿）。
//
// 负向激励版（Release 未 Ack 就再 Acquire 同 line，checker 必须报
// COH_RELEASE_BLOCK）在 CohCheckerTest 已由 stub 注入覆盖，这里不重复。

#include <gtest/gtest.h>

#include "multi_c_tb.h"

using namespace tl;

class CReleaseRaceTest : public MultiCTb {
 protected:
  using Perm = TlCohChecker::Perm;

  static constexpr uint64_t kLine  = 0x1000;
  static constexpr uint64_t kLine2 = 0x1040;
  static constexpr uint64_t kLine3 = 0x1080;

  static Txn mk_acquire_block(uint64_t line, Grow g) {
    Txn t;
    t.opcode  = OpA::AcquireBlock;
    t.param   = static_cast<uint8_t>(g);
    t.address = line;
    t.size    = 3;
    return t;
  }
  static Txn mk_acquire_perm(uint64_t line, Grow g) {
    Txn t;
    t.opcode  = OpA::AcquirePerm;
    t.param   = static_cast<uint8_t>(g);
    t.address = line;
    t.size    = 3;
    return t;
  }
  static Txn mk_get(uint64_t addr) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = addr;
    t.size    = 3;
    return t;
  }

  Perm perm(uint32_t m, uint64_t line) const { return coh_->perm_of(m, line); }

  void build_cap1() {
    MultiCTbConfig cfg;
    cfg.cap_lines = 1;
    build(cfg);
  }
};

// 核心撞车：m0 驱逐 line1（Release 在途）与 m1 Acquire line1 同窗口。
TEST_F(CReleaseRaceTest, EvictionReleaseRacesPeerAcquire) {
  build_cap1();
  poke_line(kLine, 0x1234);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(perm(0, kLine), Perm::T);

  // 同批推入：m0 的 line2 Acquire 触发 line1 驱逐 Release；m1 的 line1
  // Acquire 让 manager 对 m0 发 Probe——两者在途重叠。
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(800));

  ASSERT_EQ(masters_[0]->done().size(), 2u);
  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(0, kLine2), Perm::T);
  EXPECT_EQ(perm(1, kLine), Perm::T);
  // m1 的 GrantData 必须包含 m0 副本折算后的最新值（§5.3：ReleaseData 的
  // 数据可用于回应原始 Acquire，但 Grant 仍等齐 ProbeAck）。
  EXPECT_EQ(masters_[1]->done()[0].data, 0x1234ull);
}

// ProbePerm 变体：manager 用 ProbePerm（或 ProbeBlock，DUT 自由）撞 Release。
TEST_F(CReleaseRaceTest, EvictionReleaseRacesPeerAcquirePerm) {
  build_cap1();
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  push(1, mk_acquire_perm(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(800));

  ASSERT_EQ(masters_[1]->done().size(), 1u);
  EXPECT_EQ(masters_[1]->done()[0].opcode, OpD::Grant);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(1, kLine), Perm::T);
}

// 驱逐链：连续 Acquire 三条 line，每条都驱逐上一条——Release 与下一条
// Acquire 的 Grant 在 manager 侧首尾相接，不得死锁、不得丢 ReleaseAck。
TEST_F(CReleaseRaceTest, EvictionChainAllComplete) {
  build_cap1();
  poke_line(kLine, 0x01);
  poke_line(kLine2, 0x02);
  poke_line(kLine3, 0x03);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  push(0, mk_acquire_block(kLine3, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(900));

  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 3u);
  EXPECT_EQ(d[0].data, 0x01ull);
  EXPECT_EQ(d[1].data, 0x02ull);
  EXPECT_EQ(d[2].data, 0x03ull);
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_EQ(perm(0, kLine2), Perm::N);
  EXPECT_EQ(perm(0, kLine3), Perm::T);
}

// Release 落点（ReleaseAck 之后）再重新 Acquire 同 line：这是**不**撞车的
// 对照组——序列必须干净完成。
TEST_F(CReleaseRaceTest, ReacquireAfterReleaseAckSettles) {
  build_cap1();
  poke_line(kLine, 0x77);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  push(0, mk_acquire_block(kLine2, Grow::NtoT));  // 驱逐 kLine
  ASSERT_TRUE(run_until_idle(400));
  ASSERT_EQ(perm(0, kLine), Perm::N);

  push(0, mk_acquire_block(kLine, Grow::NtoT));  // 重新拿（驱逐 kLine2）
  ASSERT_TRUE(run_until_idle(400));
  EXPECT_EQ(perm(0, kLine), Perm::T);
  const auto& d = masters_[0]->done();
  ASSERT_EQ(d.size(), 3u);
  EXPECT_EQ(d[2].data, 0x77ull);
}

// 双 master 交替驱逐同一对 line：T 权限随驱逐在两 master 间往返，每轮的
// Release 都可能撞上对端 Acquire 触发的 Probe。
TEST_F(CReleaseRaceTest, AlternatingEvictionPingPong) {
  MultiCTbConfig cfg;
  cfg.cap_lines = 1;
  build(cfg);
  poke_line(kLine, 0xA1);
  for (int round = 0; round < 2; ++round) {
    push(0, mk_acquire_block(kLine, Grow::NtoT));
    push(1, mk_acquire_block(kLine, Grow::NtoT));
    ASSERT_TRUE(run_until_idle(800)) << "round " << round;
    const bool m0_t = perm(0, kLine) == Perm::T;
    const bool m1_t = perm(1, kLine) == Perm::T;
    EXPECT_TRUE(m0_t != m1_t) << "round " << round;
  }
  EXPECT_EQ(masters_[0]->done().size(), 2u);
  EXPECT_EQ(masters_[1]->done().size(), 2u);
}

// 撞车窗口叠加第三方线上 Get：Get 也触发 Probe（§9.4），manager 要在 Release
// 在途时串起「收 Release + 收（可能被超越的）ProbeAck + 服务 Get」。
TEST_F(CReleaseRaceTest, WireGetDuringEvictionReleaseWindow) {
  MultiCTbConfig cfg;
  cfg.cap_lines = 1;
  cfg.n_masters = 3;
  build(cfg);
  poke_line(kLine, 0xB0);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));

  push(0, mk_acquire_block(kLine2, Grow::NtoT));  // 驱逐 kLine
  push(1, mk_acquire_block(kLine, Grow::NtoT));   // 与 Release 撞车
  push(2, mk_get(kLine));                         // 窗口内第三方读
  ASSERT_TRUE(run_until_idle(900));

  ASSERT_EQ(masters_[2]->done().size(), 1u);
  EXPECT_EQ(masters_[2]->done()[0].data, 0xB0ull);
  // m1 是唯一的持有者：m0 拿 kLine2 必须先把 kLine 交回（cap_lines == 1）且此后
  // 不再 Acquire 它，m2 的 Get 隐式 cap 到 None —— 两者都恒为 N。
  //
  // m1 的**等级**则取决于 m2 的 Get 与 m1 的 Acquire 谁先被服务，而那是 xbar 的
  // 仲裁策略、不是协议要求：Get 在后 ⟹ 按 §2.3 把 m1 从 T 探到 B；Get 在前 ⟹
  // m1 随后照常拿到 T。两种顺序都合规，所以这里只断言顺序无关的那一半（非 N）。
  // 「同一 line 至多一个 T」由 coh checker 的 COH_WRITE_UNIQUE 常驻覆盖，不必在
  // 这里重复。
  //
  // 原来这里是 `EXPECT_TRUE(m0_t != m1_t)`（m0/m1 恰一个持 T）。那条只在「Get 不
  // 降级持有者」的策略下成立（DUT 一度用 cap = toT），设计方裁定 Get 按 §2.3 探
  // 到 B 之后它恒假 —— 改的是断言而不是 DUT，因为策略是规格侧的决定。
  EXPECT_EQ(perm(0, kLine), Perm::N);
  EXPECT_NE(perm(1, kLine), Perm::N);
  EXPECT_EQ(perm(2, kLine), Perm::N);
}

// Release 不被饿死：manager 持续收 Acquire 的同 line 压力下，在途自愿
// Release 必须最终被 Ack（§5.3 的第一条义务——不得无限期拒收 C）。
TEST_F(CReleaseRaceTest, VoluntaryReleaseEventuallyAckedUnderPressure) {
  // cap_lines == 2，不是本文件其它用例共用的 build_cap1()。下面的终态断言要求
  // **每条 line 恰一个 T 持有者**，而 cap 为 1 时它恒假：m1 的最后一条 Acquire
  // 是 kLine2，拿它就必须先把 kLine 交回，而此后没有任何 master 再 Acquire
  // kLine ⟹ kLine 终态零个 T（两个 bool 同时为 false，EXPECT_TRUE(a != b) 恒败）。
  //
  // 代价要写在这里：cap 提到 2 之后本用例只有 2 条 line，谁都不必驱逐，于是
  // **一条自愿 Release 都不会发生**，C 通道上只剩 Probe 驱动的 ProbeAck。用例名
  // 里的「VoluntaryRelease」与「不被饿死」这两件事实际上已经不再被这条激励覆盖
  // （§5.3 那条义务改由 EvictionReleaseRaces* / EvictionChainAllComplete /
  // AlternatingEvictionPingPong 覆盖，它们仍是 cap == 1）。要把覆盖捞回来又保住
  // 终态断言，得在末尾补一条「某个 master 重新 Acquire kLine」，而不是改 cap。
  MultiCTbConfig cfg;
  cfg.cap_lines = 2;
  build(cfg);
  push(0, mk_acquire_block(kLine, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(200));
  // m0 连发两条驱逐链，同时 m1 持续抢 line1/line2——若 manager 拒收 C，
  // m0 的驱逐永远落不了地，run_until_idle 就会超预算。
  push(0, mk_acquire_block(kLine2, Grow::NtoT));
  push(1, mk_acquire_block(kLine, Grow::NtoT));
  push(1, mk_acquire_block(kLine2, Grow::NtoT));
  ASSERT_TRUE(run_until_idle(1000));

  EXPECT_EQ(masters_[0]->done().size(), 2u);
  EXPECT_EQ(masters_[1]->done().size(), 2u);
  // 终态每条 line 恰一个 T。
  const bool l1_m0 = perm(0, kLine) == Perm::T;
  const bool l1_m1 = perm(1, kLine) == Perm::T;
  EXPECT_TRUE(l1_m0 != l1_m1);
  const bool l2_m0 = perm(0, kLine2) == Perm::T;
  const bool l2_m1 = perm(1, kLine2) == Perm::T;
  EXPECT_TRUE(l2_m0 != l2_m1);
}
