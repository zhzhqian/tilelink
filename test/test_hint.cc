#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "stub_tb.h"
#include "tb.h"
#include "tl/master.h"

using namespace tl;

// Hint 的全部语义可以压成一句：**回一个 ack，什么都不做。**
// §8："a hint may always be safely ignored ... though the recipient must
// still send an acknowledgement message"，以及 "they never modify the value
// of data"。下面每条用例都在钉这两半中的一半。
class HintTest : public TlTb {
 protected:
  void poke8(uint64_t addr, const uint8_t (&b)[8]) { poke(addr, b, 8); }

  Txn intent(uint64_t addr, uint8_t size, HintOp op) const {
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = static_cast<uint8_t>(op);
    t.address = addr;
    t.size    = size;
    // a_data 是 don't-care（Table 26 "Ignored; can be any value"），
    // 驱动 0 使波形可复现。
    t.data    = 0;
    return t;
  }
};

TEST_F(HintTest, IntentReturnsHintAck) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  push(intent(0x1000, /*size=*/3, HintOp::PrefetchRead));
  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::HintAck);   // Table 21
  EXPECT_EQ(r.size,   3);              // Table 28："2^n bytes were hinted about"
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);             // Table 28：无条件为 0
}

TEST_F(HintTest, IntentDoesNotModifyMemory) {
  // §8："they never modify the value of data"。两种 intent 各跑一遍，
  // 整段内存**逐字节**比对。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/2);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);
  poke8(0x1008, init);

  push(intent(0x1000, 3, HintOp::PrefetchRead));
  push(intent(0x1008, 3, HintOp::PrefetchWrite));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 2u);

  uint8_t out[16] = {};
  slave_->peek(0x1000, out, 16);
  EXPECT_EQ(std::memcmp(out,     init, 8), 0) << waveform();
  EXPECT_EQ(std::memcmp(out + 8, init, 8), 0) << waveform();
}

TEST_F(HintTest, OutOfRangeIsDenied) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  push(intent(kBase + kBytes, /*size=*/3, HintOp::PrefetchRead));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::HintAck);   // 仍是 HintAck，不得降级
  EXPECT_EQ(r.size,   3);
  EXPECT_TRUE(r.denied);
  // **corrupt 仍必须是 0**（Table 28 无条件），与被拒的 AccessAckData
  // 恰好相反。三条 D 消息的 corrupt 规则两两不同，这是最容易写错的一处。
  EXPECT_FALSE(r.corrupt);
}

// mask 精确性要看 master 驱动到**线上**的 a_mask，而 TlTb 看不到它
// （monitor 只在违规时才发声）。故这条换 RealMasterStubSlaveTb，用 stub
// slave 的 accepted() 直接取线上 beat —— 一个 TEST_F 只能绑一个 fixture，
// 所以它是独立的一个类。
class HintWireTest : public RealMasterStubSlaveTb {};

TEST_F(HintWireTest, IntentMaskIsExactAndCorruptIsZero) {
  build(LinkParams{8, 4, Level::UH});
  s_->set_auto_respond(1);

  size_t n = 0;
  for (uint8_t size = 0; size <= 3; ++size) {
    for (uint64_t off = 0; off < 8; off += (1ull << size)) {
      SCOPED_TRACE("size=" + std::to_string(size) +
                   " off=" + std::to_string(off));
      Txn t;
      t.opcode  = OpA::Intent;
      t.param   = static_cast<uint8_t>(HintOp::PrefetchWrite);
      t.address = 0x1000 + off;
      t.size    = size;
      m_->push(t);
      ASSERT_TRUE(run_until_idle(100));
      ASSERT_EQ(s_->accepted().size(), ++n);

      const ChanA& a = s_->accepted().back();
      EXPECT_EQ(a.mask, active_mask(p_, 0x1000 + off, size));  // Table 26
      EXPECT_EQ(a.param, static_cast<uint8_t>(HintOp::PrefetchWrite));
      EXPECT_FALSE(a.corrupt);   // Table 26："Reserved; must be 0"
    }
  }
}

TEST_F(HintTest, LatencyParametrized) {
  for (uint32_t n : {0u, 1u, 2u, 5u}) {
    SCOPED_TRACE("latency_n=" + std::to_string(n));
    build(LinkParams{8, 4, Level::UH}, /*latency_n=*/n, /*depth=*/1);
    push(intent(0x1000, 3, HintOp::PrefetchRead));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(master_->done().size(), 1u);

    const Rsp& r = master_->done()[0];
    EXPECT_EQ(r.d_cycle,      r.a_cycle + n);   // 线上事件
    EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);   // 恒差 1 拍，与 N 无关
  }
}

TEST_F(HintTest, MixedWithUlOps) {
  // hint 混在正常流量里既不能丢、也不能改数据。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/4);
  const uint8_t init[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  poke8(0x1000, init);

  Txn g;
  g.opcode = OpA::Get;  g.address = 0x1000;  g.size = 3;
  Txn pf;
  pf.opcode = OpA::PutFullData;  pf.address = 0x1008;  pf.size = 3;
  pf.data   = 0xAABBCCDDEEFF0011ull;

  push(intent(0x1000, 3, HintOp::PrefetchRead));
  push(g);
  push(intent(0x1008, 3, HintOp::PrefetchWrite));
  push(pf);
  ASSERT_TRUE(run_until_idle(/*budget=*/300));
  ASSERT_EQ(master_->done().size(), 4u);

  EXPECT_EQ(master_->done()[0].opcode, OpD::HintAck);
  EXPECT_EQ(master_->done()[1].opcode, OpD::AccessAckData);
  EXPECT_EQ(master_->done()[2].opcode, OpD::HintAck);
  EXPECT_EQ(master_->done()[3].opcode, OpD::AccessAck);
  // 那条 Get 必须看到 hint **之前**就在的原值 —— hint 不改数据
  EXPECT_EQ(master_->done()[1].data, 0x0807060504030201ull) << waveform();
}

#ifndef NDEBUG
TEST(HintDeathTest, PushIntentOnUlLinkAborts) {
  // master 义务 9。与 PushAtomicOnUlLinkAborts 同理，必须绕开 TlTb：
  // validate_txn 会先拒绝 UH-on-UL，assert 走不到（spec §6.6）。
  LinkParams p;                       // 默认 level = UL
  TlMaster m(p, /*d_buf_depth=*/1);
  Txn t;
  t.opcode  = OpA::Intent;
  t.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
  t.address = 0x1000;
  t.size    = 3;
  EXPECT_DEATH(m.push(t), "");
}
#endif  // NDEBUG
