#include <gtest/gtest.h>

#include <cstring>
#include <memory>

#include "atomic_model.h"
#include "op_info.h"
#include "scoreboard.h"
#include "tl/slave.h"
#include "tl/types.h"

using namespace tl;

class ScoreboardTest : public ::testing::Test {
 protected:
  static constexpr uint64_t kBase  = 0x1000;
  static constexpr uint64_t kBytes = 0x100;

  LinkParams p_;  // w=8
  std::unique_ptr<TlScoreboard> sb_;
  size_t next_idx_ = 0;

  void SetUp() override {
    sb_ = std::make_unique<TlScoreboard>(p_, kBase, kBytes);
  }

  void poke8(uint64_t addr, const uint8_t (&b)[8]) { sb_->poke(addr, b, 8); }

  // 登记事务并返回其 index
  size_t submit(const Txn& t) {
    const size_t idx = next_idx_++;
    sb_->expect(idx, t);
    return idx;
  }

  Rsp ack(size_t idx, const Txn& t, uint64_t data = 0, bool denied = false) {
    Rsp r;
    r.txn_index = idx;
    r.source    = 0;
    // Table 15/21 的强制配对从 op_info 表取。硬编码 `Get ? AckData : Ack` 会把
    // Intent 应答成 AccessAck —— scoreboard 虽然按 Txn::opcode 分派、不读
    // Rsp::opcode，但一个自相矛盾的 Rsp 会让后来读这段代码的人误判 hint 的配对。
    r.opcode    = kAInfo[static_cast<uint8_t>(t.opcode)].response;
    r.size      = t.size;
    r.data      = data;
    r.denied    = denied;
    // §4.4：带数据的响应被 denied 时必须整条标 corrupt；不带数据的恒 0。
    r.corrupt   = denied && kDInfo[static_cast<uint8_t>(r.opcode)].carries_data;
    return r;
  }

  size_t nmis() const { return sb_->mismatches().size(); }
};

TEST_F(ScoreboardTest, PokeThenPeekRoundTrips) {
  const uint8_t in[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke8(0x1000, in);
  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(in, out, 8), 0);
}

TEST_F(ScoreboardTest, GetMatchingMemoryPasses) {
  // §4.5：little-endian naturally aligned —— byte lane 0 是最低地址，也是 LSB
  const uint8_t in[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0x04030201EFBEADDEull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, GetMismatchIsRecorded) {
  const uint8_t in[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0x04030201EFBEAD00ull));  // lane 0 错
  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("mismatch"), std::string::npos);
}

TEST_F(ScoreboardTest, GetIgnoresInactiveLanes) {
  // size=2 @ 0x1000 -> active lanes 0..3；lane 4..7 是 don't-care，
  // slave 填任何值都不得判为失配（§4.5）
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 2;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0xFFFFFFFF44332211ull));  // 高 4 lane 为垃圾值
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, GetAtNonZeroLaneOffset) {
  // size=2 @ 0x1004 -> active lanes 4..7
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1004;
  t.size    = 2;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0x88776655FFFFFFFFull));  // 低 4 lane 为垃圾值
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, PutFullDataWritesAllActiveLanes) {
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 3;
  t.data    = 0x0807060504030201ull;
  const size_t i = submit(t);
  sb_->check(ack(i, t));
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, PutFullDataLeavesBytesOutsideActiveRegionUntouched) {
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 1;                      // 只写 lane 0..1
  t.data    = 0xFFFFFFFFFFFFBBAAull;  // 高位是垃圾，不应写入
  const size_t i = submit(t);
  sb_->check(ack(i, t));

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0xAA, 0xBB, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, PutPartialWritesOnlyMaskedLanes) {
  // §7.2.3："Some subset of the contents ... will be written"
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0xA5;  // lanes 0,2,5,7
  t.data    = 0xF0E0D0C0B0A09080ull;
  const size_t i = submit(t);
  sb_->check(ack(i, t));

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0x80, 0x22, 0xA0, 0x44, 0x55, 0xD0, 0x77, 0xF0};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, PutPartialWithZeroMaskWritesNothing) {
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0x00;  // 合法：全零 mask 什么都不写
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  const size_t i = submit(t);
  sb_->check(ack(i, t));
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, in, 8), 0);
}

TEST_F(ScoreboardTest, PutThenGetSeesNewValue) {
  // §6.5：响应发出后，新操作必须看到新值
  Txn put;
  put.opcode  = OpA::PutFullData;
  put.address = 0x1010;
  put.size    = 2;
  put.data    = 0x00000000DDCCBBAAull;
  const size_t pi = submit(put);
  sb_->check(ack(pi, put));

  Txn get;
  get.opcode  = OpA::Get;
  get.address = 0x1010;
  get.size    = 2;
  const size_t gi = submit(get);
  sb_->check(ack(gi, get, 0x00000000DDCCBBAAull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, DeniedOutOfRangeResponseIsAccepted) {
  // 越界地址被 deny 是 slave 的正常行为，不该记失配。
  //
  // 注意这条**不能**用来验证 §4.4 的"denied 不得改变内容"：地址在范围外，
  // 所以一个忽略 denied 的实现会写到参考内存数组之外（越界写，不是可观测的
  // 内容改变），下面的 memcmp 永远不会因为它声称的原因失败。
  // 真正覆盖 §4.4 的是下一条 DeniedInRangeLeavesMemoryUnchanged。
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/true));
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t zeros[8] = {};
  EXPECT_EQ(std::memcmp(out, zeros, 8), 0);
}

TEST_F(ScoreboardTest, DeniedInRangeLeavesMemoryUnchanged) {
  // §4.4："When an operation is denied, it must have no effect on the
  // permissions of the data block, nor change its contents"
  //
  // 用**范围内**地址才能真正测到这条：若实现忽略 denied 而照常落笔，
  // 0x1000 处的字节会被改写，memcmp 会失败。同时该响应本身不合规
  // （范围内不该被 deny），故也应记一条失配——两件事一起断言。
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;  // 在范围内
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/true));

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, init, 8), 0) << "denied 响应改动了参考内存";

  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("denied"), std::string::npos);
}

TEST_F(ScoreboardTest, DeniedForInRangeAddressIsRecorded) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;  // 在范围内，不该被 deny
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/true));
  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("denied"), std::string::npos);
  // 地址必须以十六进制出现。曾经这里写的是 "0x" + std::to_string(addr)，
  // 于是 0x1000 被打成 "0x4096"，调试时会主动误导人。
  EXPECT_NE(sb_->mismatches()[0].find("0x1000"), std::string::npos)
      << sb_->mismatches()[0];
}

TEST_F(ScoreboardTest, OutOfRangeAddressWithoutDeniedIsRecorded) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = kBase + kBytes;  // 越界，却未被 deny
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/false));
  ASSERT_EQ(nmis(), 1u);
}

TEST_F(ScoreboardTest, UnknownTxnIndexIsRecorded) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  sb_->check(ack(/*idx=*/999, t));
  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("999"), std::string::npos);
}

// ================= TL-UH：atomic 与 hint =================

TEST_F(ScoreboardTest, AtomicWrongOldValueIsReported) {
  // 未经负向验证的 scoreboard 与未经负向验证的 checker 一样等于没有。
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn t;
  t.opcode  = OpA::ArithmeticData;
  t.param   = static_cast<uint8_t>(AriOp::ADD);
  t.address = 0x1000;
  t.size    = 2;                     // 低 4 字节 -> 旧值 0x44332211
  t.data    = 1;
  const size_t i = submit(t);

  sb_->check(ack(i, t, /*data=*/0xDEADBEEFull));   // 旧值错误
  ASSERT_EQ(nmis(), 1u);
}

TEST_F(ScoreboardTest, AtomicAppliesWriteBack) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = static_cast<uint8_t>(AriOp::ADD);
  a.address = 0x1000;
  a.size    = 2;
  a.data    = 1;
  const size_t ia = submit(a);
  sb_->check(ack(ia, a, /*data=*/0x44332211ull));  // 响应必须是**旧值**
  ASSERT_EQ(nmis(), 0u);

  // 参考内存现在必须是 0x44332212
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 2;
  const size_t ig = submit(g);
  sb_->check(ack(ig, g, /*data=*/0x44332212ull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, AtomicOnlyWritesActiveLanes) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn a;
  a.opcode  = OpA::LogicalData;
  a.param   = static_cast<uint8_t>(LogOp::SWAP);
  a.address = 0x1000;
  a.size    = 2;                     // 只碰 lane 0..3
  a.data    = 0xFFFFFFFFull;
  const size_t ia = submit(a);
  sb_->check(ack(ia, a, /*data=*/0x44332211ull));
  ASSERT_EQ(nmis(), 0u);

  // 高 4 字节必须**逐字节**不变
  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, DeniedAtomicDoesNotWrite) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = static_cast<uint8_t>(AriOp::ADD);
  a.address = kBase + kBytes;        // 越界 -> 合法地被 denied
  a.size    = 2;
  a.data    = 1;
  const size_t ia = submit(a);
  sb_->check(ack(ia, a, /*data=*/0, /*denied=*/true));
  ASSERT_EQ(nmis(), 0u);             // §4.4：被拒不改内存，也不比对数据

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, init, 8), 0);
}

TEST_F(ScoreboardTest, InRangeNarrowAtomicMayBeDenied) {
  // spec 对 atomic 的 a_size 没有下限；kMinAtomicSize 是**这个 slave 实现**的
  // 能力边界，它用 denied 表达"我没处理"（§4.4）。这条链路完全合规，
  // scoreboard **不得**因"in-range 却被拒"记失配。
  //
  // 少了这条例外，test_atomic.cc::SizeBelowMinIsDenied（一条**正向**用例）会被
  // TearDown 判红，且失败信息指向 slave —— 而实际错的是参考模型。这与 spec
  // 文档 §6.3 对 monitor 的要求是同一件事的另一半。
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  for (uint8_t size = 0; size < TlSlave::kMinAtomicSize; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    Txn a;
    a.opcode  = OpA::ArithmeticData;
    a.param   = static_cast<uint8_t>(AriOp::ADD);
    a.address = 0x1000;              // **in range**
    a.size    = size;
    a.data    = 1;
    const size_t ia = submit(a);
    sb_->check(ack(ia, a, /*data=*/0, /*denied=*/true));
  }
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, init, 8), 0);

  // 对照：in-range 的 **Get** 被拒仍必须记失配，这条例外不能扩大化
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  const size_t ig = submit(g);
  sb_->check(ack(ig, g, /*data=*/0, /*denied=*/true));
  EXPECT_EQ(nmis(), 1u);
}

TEST_F(ScoreboardTest, HintIgnoresGarbageData) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn t;
  t.opcode  = OpA::Intent;
  t.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
  t.address = 0x1000;
  t.size    = 3;
  const size_t i = submit(t);
  // Table 28："d_data is ignored; can be any value"。喂垃圾也**不得**记失配。
  sb_->check(ack(i, t, /*data=*/0xDEADBEEFCAFEBABEull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, HintDoesNotWrite) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  for (HintOp h : {HintOp::PrefetchRead, HintOp::PrefetchWrite}) {
    SCOPED_TRACE("param=" + std::to_string(static_cast<int>(h)));
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = static_cast<uint8_t>(h);
    t.address = 0x1000;
    t.size    = 3;
    const size_t i = submit(t);
    sb_->check(ack(i, t, /*data=*/0xDEADBEEFCAFEBABEull));
  }
  ASSERT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  // §8："they never modify the value of data"
  EXPECT_EQ(std::memcmp(out, init, 8), 0);
}

// ---- 多 master / accept-order 路径（设计文档 §7）----

namespace {
Txn put_full(uint64_t addr, uint64_t data) {
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = addr;
  t.size    = 3;
  t.data    = data;
  return t;
}
Txn get_txn(uint64_t addr) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = addr;
  t.size    = 3;
  return t;
}
Rsp rsp_for(size_t idx, uint64_t data, bool denied = false) {
  Rsp r;
  r.txn_index = idx;
  r.data      = data;
  r.denied    = denied;
  r.opcode    = OpD::AccessAckData;
  r.size      = 3;
  return r;
}
}  // namespace

TEST_F(ScoreboardTest, MultiMasterKeysDoNotCollide) {
  // 同 txn_index、不同 master_id 不得互相覆盖：内部 key 是
  // (master_id << 32) | txn_index（设计文档 §7.1）。
  sb_->apply(0, 5, put_full(0x1000, 0xAAAAAAAAAAAAAAAAull));
  sb_->apply(1, 5, put_full(0x1008, 0xBBBBBBBBBBBBBBBBull));
  EXPECT_EQ(sb_->pending(), 2u);

  sb_->check(1, rsp_for(5, 0));
  EXPECT_EQ(sb_->pending(), 1u);
  sb_->check(0, rsp_for(5, 0));
  EXPECT_EQ(sb_->pending(), 0u);
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[16] = {};
  sb_->peek(0x1000, out, 16);
  const uint8_t exp[16] = {0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,
                           0xBB,0xBB,0xBB,0xBB,0xBB,0xBB,0xBB,0xBB};
  EXPECT_EQ(std::memcmp(out, exp, 16), 0);
}

TEST_F(ScoreboardTest, AcceptOrderEvaluationSurvivesReversedRetire) {
  // spec §7.2 的核心场景：两个 master 写同一地址，上游 retire 顺序与下游
  // accept 顺序相反。求值在 apply（下游 A 握手）时刻完成，故反序 check 不得失配。
  sb_->apply(0, 0, put_full(0x1000, 0x1111111111111111ull));
  sb_->apply(1, 0, put_full(0x1000, 0x2222222222222222ull));

  // 反序 retire：master1 的响应先到
  sb_->check(1, rsp_for(0, 0));
  sb_->check(0, rsp_for(0, 0));
  EXPECT_EQ(nmis(), 0u);

  // 参考内存终值 == 后 accept 的那条（与 slave 一致）
  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t exp[8] = {0x22,0x22,0x22,0x22,0x22,0x22,0x22,0x22};
  EXPECT_EQ(std::memcmp(out, exp, 8), 0);
}

TEST_F(ScoreboardTest, AcceptOrderGetReadsApplyTimeMemory) {
  // Get 的期望数据在 apply 时刻冻结：先 accept 的 Put 写入 X，随后 accept 的
  // Get 必须期望读到 X，即使 check 顺序相反。
  sb_->apply(1, 0, put_full(0x1000, 0xC3C3C3C3C3C3C3C3ull));
  sb_->apply(0, 0, get_txn(0x1000));

  sb_->check(0, rsp_for(0, 0xC3C3C3C3C3C3C3C3ull));
  sb_->check(1, rsp_for(0, 0));
  EXPECT_EQ(nmis(), 0u);

  // 对照相：喂旧值（apply 之前的内存）必须恰好失配一次
  auto sb2 = std::make_unique<TlScoreboard>(p_, kBase, kBytes);
  sb2->apply(1, 0, put_full(0x1000, 0xC3C3C3C3C3C3C3C3ull));
  sb2->apply(0, 0, get_txn(0x1000));
  sb2->check(0, rsp_for(0, 0x0000000000000000ull));  // 过期数据
  ASSERT_EQ(sb2->mismatches().size(), 1u);
  sb2->check(1, rsp_for(0, 0));
}

#ifndef NDEBUG
TEST(ScoreboardPathDeathTest, MixingLegacyAndAcceptOrderPathsAsserts) {
  LinkParams p;
  // legacy 之后调 accept-order：崩
  EXPECT_DEATH({
    TlScoreboard sb(p, 0x1000, 0x100);
    sb.expect(0, put_full(0x1000, 1));
    sb.apply(0, 0, put_full(0x1000, 1));
  }, "mixing");
  // accept-order 之后调 legacy check：崩
  EXPECT_DEATH({
    TlScoreboard sb(p, 0x1000, 0x100);
    sb.apply(0, 0, put_full(0x1000, 1));
    Rsp r;
    r.txn_index = 0;
    sb.check(r);
  }, "mixing");
}
#endif
