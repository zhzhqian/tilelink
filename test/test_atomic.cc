#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "atomic_model.h"
#include "stub_tb.h"
#include "tb.h"
#include "tl/master.h"

using namespace tl;

namespace {

// 只保留 active lane 的位，其余置零（inactive lane 是 don't-care）。
// 与 test_ops.cc 里的同名函数刻意重复：两个文件各自持有自己的判据，
// 一处写错不会连坐另一处。
// 参数收 Beat 而不是 uint64_t（R0 加宽）：调用点两种实参都有 —— 线上的
// rsp.data（Beat）与测试自己算出来的期望值（整数，走 Beat 的隐式构造）。
// 返回值仍是 uint64_t，所以只看低 8 条 lane：这些用例全部跑在 w = 8 上，
// 而"把 64 字节塞进一个 u64"本来就不成立。
uint64_t mask_lanes(const Beat& v, mask_t am) {
  uint64_t out = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (test_bit(am, i)) out |= static_cast<uint64_t>(v[i]) << (8 * i);
  }
  return out;
}

Txn atomic_txn(OpA op, uint8_t param, uint64_t addr, uint8_t size,
               uint64_t operand) {
  Txn t;
  t.opcode  = op;
  t.param   = param;
  t.address = addr;
  t.size    = size;
  t.data    = operand;
  return t;
}

}  // namespace

// level = UH 的功能闭环。真 master + 真 slave + monitor + scoreboard。
class AtomicTest : public TlTb {
 protected:
  // 预置 [0x1000, 0x1008) 为 init，slave 与 scoreboard 同步。
  void poke8(uint64_t addr, const uint8_t (&b)[8]) { poke(addr, b, 8); }

  // 直接读 slave 内存 —— scoreboard 只有参考内存，**看不到**写回值的正确性，
  // 所以每条 atomic 用例都必须要么跟一个 Get、要么走这里。
  void expect_slave_bytes(uint64_t addr, const uint8_t (&want)[8]) {
    uint8_t out[8] = {};
    slave_->peek(addr, out, 8);
    EXPECT_EQ(std::memcmp(out, want, 8), 0)
        << "slave 内存与期望不符\n" << waveform();
  }
};

TEST_F(AtomicTest, ArithmeticDataReturnsOldValue) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, /*size=*/2, /*operand=*/1));
  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);   // Table 21
  EXPECT_EQ(r.size,   2);                    // §7.2.5 回声
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  // 响应携带的是**旧值**（§8.2.1），只比 active lane
  EXPECT_EQ(mask_lanes(r.data, active_mask(p_, 0x1000, 2)), 0x44332211ull);
}

TEST_F(AtomicTest, ArithmeticDataWritesNewValue) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, 2, 1));
  ASSERT_TRUE(run_until_idle(100));

  // 0x44332211 + 1 = 0x44332212，高 4 字节不动
  const uint8_t want[8] = {0x12, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  expect_slave_bytes(0x1000, want);
}

TEST_F(AtomicTest, LogicalDataReturnsOldValue) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                  0x1000, 2, 0xAABBCCDDull));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);
  EXPECT_EQ(mask_lanes(r.data, active_mask(p_, 0x1000, 2)), 0x44332211ull);

  const uint8_t want[8] = {0xDD, 0xCC, 0xBB, 0xAA, 0x55, 0x66, 0x77, 0x88};
  expect_slave_bytes(0x1000, want);
}

TEST_F(AtomicTest, AllArithParams) {
  // MIN / MAX / MINU / MAXU / ADD × size{2,3} × 全部合法 offset。
  // 每条都用 atomic_apply 独立算一遍期望值 —— slave 与参考 ALU 是两份实现。
  for (uint8_t param = 0; param <= 4; ++param) {
    for (uint8_t size = 2; size <= 3; ++size) {
      for (uint64_t off = 0; off < 8; off += (1ull << size)) {
        SCOPED_TRACE("param=" + std::to_string(param) +
                     " size=" + std::to_string(size) +
                     " off=" + std::to_string(off));
        build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
        const uint8_t init[8] = {0x11, 0x22, 0x33, 0x84,
                                 0x55, 0x66, 0x77, 0x88};
        poke8(0x1000, init);   // 0x84 让高位为 1，MIN 与 MINU 会分歧

        const uint64_t addr = 0x1000 + off;
        const uint64_t operand = 0x0F0F0F0F0F0F0F0Full;
        push(atomic_txn(OpA::ArithmeticData, param, addr, size, operand));
        ASSERT_TRUE(run_until_idle(100));
        ASSERT_EQ(master_->done().size(), 1u);

        const uint32_t bits = 8u * (1u << size);
        const uint64_t   wm   = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
        uint64_t old_aligned = 0;
        for (uint32_t i = 0; i < (1u << size); ++i) {
          old_aligned |= static_cast<uint64_t>(init[off + i]) << (8 * i);
        }
        const uint32_t am = active_mask(p_, addr, size);
        EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
                  mask_lanes(old_aligned << (8 * off), am));

        const uint64_t nv = atomic_apply(OpA::ArithmeticData, param, size,
                                       old_aligned, (operand >> (8 * off)) & wm);
        uint8_t want[8];
        std::memcpy(want, init, 8);
        for (uint32_t i = 0; i < (1u << size); ++i) {
          want[off + i] = static_cast<uint8_t>((nv >> (8 * i)) & 0xFF);
        }
        expect_slave_bytes(0x1000, want);
      }
    }
  }
}

TEST_F(AtomicTest, AllLogicalParams) {
  // XOR / OR / AND / SWAP × size{2,3} × 全部合法 offset。
  for (uint8_t param = 0; param <= 3; ++param) {
    for (uint8_t size = 2; size <= 3; ++size) {
      for (uint64_t off = 0; off < 8; off += (1ull << size)) {
        SCOPED_TRACE("param=" + std::to_string(param) +
                     " size=" + std::to_string(size) +
                     " off=" + std::to_string(off));
        build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
        const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44,
                                 0x55, 0x66, 0x77, 0x88};
        poke8(0x1000, init);

        const uint64_t addr = 0x1000 + off;
        const uint64_t operand = 0xF0F0F0F0F0F0F0F0ull;
        push(atomic_txn(OpA::LogicalData, param, addr, size, operand));
        ASSERT_TRUE(run_until_idle(100));
        ASSERT_EQ(master_->done().size(), 1u);

        const uint32_t bits = 8u * (1u << size);
        const uint64_t   wm   = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
        uint64_t old_aligned = 0;
        for (uint32_t i = 0; i < (1u << size); ++i) {
          old_aligned |= static_cast<uint64_t>(init[off + i]) << (8 * i);
        }
        const uint32_t am = active_mask(p_, addr, size);
        EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
                  mask_lanes(old_aligned << (8 * off), am));

        const uint64_t nv = atomic_apply(OpA::LogicalData, param, size,
                                       old_aligned, (operand >> (8 * off)) & wm);
        uint8_t want[8];
        std::memcpy(want, init, 8);
        for (uint32_t i = 0; i < (1u << size); ++i) {
          want[off + i] = static_cast<uint8_t>((nv >> (8 * i)) & 0xFF);
        }
        expect_slave_bytes(0x1000, want);
      }
    }
  }
}

TEST_F(AtomicTest, AtomicOnlyTouchesActiveLanes) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  // 操作数在**全部** 8 个 lane 上都是 0xFF，但 size=2 @ off=0 只许碰低 4 字节
  push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                  0x1000, /*size=*/2, /*operand=*/~0ull));
  ASSERT_TRUE(run_until_idle(100));

  const uint8_t want[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x66, 0x77, 0x88};
  expect_slave_bytes(0x1000, want);   // 高 4 字节**逐字节**不变
}

TEST_F(AtomicTest, AtomicThenGetSeesNewValue) {
  // §6.5："slaves only send a response message once the effect of the
  // operation is completed" —— 响应发出后的 Get 必须看到新值。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, 3, 0x1234ull));
  ASSERT_TRUE(run_until_idle(100));

  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  push(g);
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 2u);
  EXPECT_EQ(master_->done()[1].data, 0x1234ull);
}

TEST_F(AtomicTest, SizeBelowMinIsDenied) {
  // spec 对 atomic 的 a_size 没有下限；kMinAtomicSize 是**本 slave 实现**的
  // 能力边界，用 denied 表达"我没处理"（§4.4）。这是一条**正向**用例：
  // monitor 与 scoreboard 都**不得**报任何问题。
  for (uint8_t size = 0; size < TlSlave::kMinAtomicSize; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
    const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    poke8(0x1000, init);

    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, size, 1));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(master_->done().size(), 1u);

    const Rsp& r = master_->done()[0];
    // Table 15 的强制配对**无 denied 例外**：仍是 AccessAckData，不得降级
    EXPECT_EQ(r.opcode, OpD::AccessAckData);
    EXPECT_EQ(r.size,   size);          // 仍必须回声
    EXPECT_TRUE(r.denied);
    EXPECT_TRUE(r.corrupt);             // §7.2.5 + §4.4：带数据被拒必须标 corrupt

    expect_slave_bytes(0x1000, init);   // §4.4："nor change its contents"
  }
}

TEST_F(AtomicTest, OutOfRangeIsDenied) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  kBase + kBytes, /*size=*/3, /*operand=*/1));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);   // **不得**降级成 AccessAck
  EXPECT_EQ(r.size,   3);
  EXPECT_TRUE(r.denied);
  EXPECT_TRUE(r.corrupt);
}

TEST_F(AtomicTest, LatencyParametrized) {
  for (uint32_t n : {0u, 1u, 2u, 5u}) {
    SCOPED_TRACE("latency_n=" + std::to_string(n));
    build(LinkParams{8, 4, Level::UH}, /*latency_n=*/n, /*depth=*/1);
    const uint8_t zero[8] = {};
    poke8(0x1000, zero);

    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, 2, 7));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(master_->done().size(), 1u);

    const Rsp& r = master_->done()[0];
    EXPECT_EQ(r.d_cycle,      r.a_cycle + n);   // 线上事件
    EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);   // D 寄存输入，恒差 1 拍，与 N 无关
  }
}

TEST_F(AtomicTest, MixedWithUlOps) {
  // Get / Put / Atomic 背靠背，多 source 在途。scoreboard 负责全部数据核对。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/4);
  const uint8_t init[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  poke8(0x1000, init);
  poke8(0x1008, init);

  Txn g;
  g.opcode = OpA::Get;      g.address = 0x1000; g.size = 3;
  Txn pf;
  pf.opcode = OpA::PutFullData; pf.address = 0x1008; pf.size = 3;
  pf.data = 0xAABBCCDDEEFF0011ull;
  const Txn a1 = atomic_txn(OpA::ArithmeticData,
                            static_cast<uint8_t>(AriOp::ADD), 0x1000, 2, 1);
  const Txn a2 = atomic_txn(OpA::LogicalData,
                            static_cast<uint8_t>(LogOp::XOR), 0x1004, 2, 0xFF);

  push(g);
  push(a1);
  push(pf);
  push(a2);
  ASSERT_TRUE(run_until_idle(/*budget=*/300));
  EXPECT_EQ(master_->done().size(), 4u);
  // 数据正确性由 scoreboard 在 TearDown 断言；这里只确认全部完成
}

TEST_F(AtomicTest, UnderBackpressure) {
  // 有机背压：latency_n × depth 的组合。TlTb 上没有测试专用旋钮，
  // 背压来自这两个参数本身（见 CLAUDE.md 的 fixture 表）。
  for (uint32_t n : {0u, 1u, 5u}) {
    for (uint32_t d : {1u, 2u, 4u}) {
      SCOPED_TRACE("latency_n=" + std::to_string(n) +
                   " depth=" + std::to_string(d));
      build(LinkParams{8, 4, Level::UH}, n, d);
      const uint8_t zero[8] = {};
      poke8(0x1000, zero);

      for (int i = 0; i < 8; ++i) {
        push(atomic_txn(OpA::ArithmeticData,
                        static_cast<uint8_t>(AriOp::ADD), 0x1000, 2, 1));
      }
      ASSERT_TRUE(run_until_idle(/*budget=*/500));
      ASSERT_EQ(master_->done().size(), 8u);

      uint8_t out[8] = {};
      slave_->peek(0x1000, out, 8);
      EXPECT_EQ(out[0], 8) << waveform();   // 8 次 +1
    }
  }
}

#ifndef NDEBUG
TEST(AtomicDeathTest, PushAtomicOnUlLinkAborts) {
  // master 义务 9：level == UL 时 push 一个 UH opcode 必须 assert 崩掉。
  //
  // **必须绕开 TlTb**：Task 12 之后 validate_txn 会先拒绝 UH-on-UL 并
  // ADD_FAILURE，assert 根本走不到（spec §6.6 已记录这个副作用）。
  //
  // 死亡消息不做精确匹配：master.h 的义务 9 只规定"必须 assert"，没规定
  // 措辞，钉死文本会让一次合理的措辞调整变成假失败。
  LinkParams p;                       // 默认 level = UL
  TlMaster m(p, /*d_buf_depth=*/1);
  Txn t;
  t.opcode  = OpA::ArithmeticData;
  t.param   = static_cast<uint8_t>(AriOp::ADD);
  t.address = 0x1000;
  t.size    = 2;
  t.data    = 1;
  EXPECT_DEATH(m.push(t), "");
}
#endif  // NDEBUG

// ============ 同地址串行化（§6.5）============
//
// §6.5："there are only three visible states"。实现上的含义：效果必须在
// **accept 时**生效，不能推迟到响应发出时 —— 否则两条同地址 ADD 1 会都返回
// 旧值 0、内存终值 1 而非 2。
//
// **这 5 条每一条都必须先断言重叠真的发生了。** 少了那一行，用例在一个从不
// 并发的链路上也会绿：第二条请求在第一条响应之后才发出时，串行化是平凡成立的，
// 测试什么都没证明。这与 EveryK 背压的 offset 默认 0 是同一类陷阱。
//
// **选 latency_n 时必须满足 latency_n >= 请求条数。** A 通道一周期最多握手一次，
// 故最快也只能 a_cycle[i] = a0 + i，而 d_cycle[0] = a0 + N：K 条请求要让
// done()[K-1].a_cycle < done()[0].d_cycle 成立，需要 N > K-1。取 N == K-1 时两者
// 恒等，守卫对**任何**合规 DUT 都永假 —— 交付时 ChainOfFour 与 SwapChain 就是
// 这么写的（K=4, N=3），把两条正确的 DUT 行为判成了红。加请求条数时记得一起抬 N。

TEST_F(AtomicTest, ConcurrentAtomicsSameAddressSerialize) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/2);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  for (int i = 0; i < 2; ++i) {
    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, /*size=*/2, /*operand=*/1));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);

  const Rsp& r0 = master_->done()[0];
  const Rsp& r1 = master_->done()[1];
  ASSERT_LT(r1.a_cycle, r0.d_cycle)
      << "两条请求并未重叠在途，本用例什么都没验证\n" << waveform();

  const uint32_t am = active_mask(p_, 0x1000, 2);
  EXPECT_EQ(mask_lanes(r0.data, am), 0ull) << waveform();
  EXPECT_EQ(mask_lanes(r1.data, am), 1ull) << waveform();   // **不得**也是 0

  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 2) << waveform();
}

TEST_F(AtomicTest, ConcurrentAtomicsChainOfFour) {
  // latency_n >= 4：见上方 N >= K 的说明，N=3 时下面那条守卫恒假
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/4, /*depth=*/4);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  for (int i = 0; i < 4; ++i) {
    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, 2, 1));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 4u);

  ASSERT_LT(master_->done()[3].a_cycle, master_->done()[0].d_cycle)
      << "四条请求并未重叠在途\n" << waveform();

  const uint32_t am = active_mask(p_, 0x1000, 2);
  for (uint64_t i = 0; i < 4; ++i) {
    SCOPED_TRACE("rsp[" + std::to_string(i) + "]");
    EXPECT_EQ(mask_lanes(master_->done()[i].data, am), i) << waveform();
  }

  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 4) << waveform();
}

TEST_F(AtomicTest, SwapChainSameAddress) {
  // **本组最值钱的一条。** ADD 可交换，顺序错了有时仍巧合正确；SWAP 不可
  // 交换，顺序一错立刻暴露：每条返回的旧值必须恰是上一条写入的值。
  // latency_n >= 4：同 ChainOfFour，N=3 时重叠守卫恒假
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/4, /*depth=*/4);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  const uint64_t vals[4] = {0x11111111ull, 0x22222222ull,
                          0x33333333ull, 0x44444444ull};
  for (uint64_t v : vals) {
    push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                    0x1000, 2, v));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 4u);

  ASSERT_LT(master_->done()[3].a_cycle, master_->done()[0].d_cycle)
      << "四条请求并未重叠在途\n" << waveform();

  const uint32_t am = active_mask(p_, 0x1000, 2);
  EXPECT_EQ(mask_lanes(master_->done()[0].data, am), 0ull)     << waveform();
  EXPECT_EQ(mask_lanes(master_->done()[1].data, am), vals[0])  << waveform();
  EXPECT_EQ(mask_lanes(master_->done()[2].data, am), vals[1])  << waveform();
  EXPECT_EQ(mask_lanes(master_->done()[3].data, am), vals[2])  << waveform();

  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 0x44) << waveform();
  EXPECT_EQ(out[3], 0x44) << waveform();
}

TEST_F(AtomicTest, AtomicThenPutSameAddressInFlight) {
  // atomic 与 PutFullData 同地址重叠在途：按 FIFO 顺序，只允许出现 §6.5 的
  // 三个可见状态 —— 原值、atomic 之后、Put 之后。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/3, /*depth=*/2);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, /*size=*/3, /*operand=*/5));
  Txn pf;
  pf.opcode  = OpA::PutFullData;
  pf.address = 0x1000;
  pf.size    = 3;
  pf.data    = 0x99ull;
  push(pf);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);
  ASSERT_LT(master_->done()[1].a_cycle, master_->done()[0].d_cycle)
      << "两条请求并未重叠在途\n" << waveform();

  EXPECT_EQ(master_->done()[0].data, 0ull) << waveform();  // atomic 看到原值
  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 0x99) << waveform();                   // Put 最后落地
  EXPECT_EQ(out[1], 0x00) << waveform();
}

TEST_F(AtomicTest, AtomicThenGetSameAddressInFlight) {
  // 重叠的 Get 必须返回 atomic **之后**的完整值，不得出现半新半旧的撕裂字节。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/3, /*depth=*/2);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                  0x1000, /*size=*/3, /*operand=*/0x0102030405060708ull));
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  push(g);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);
  ASSERT_LT(master_->done()[1].a_cycle, master_->done()[0].d_cycle)
      << "两条请求并未重叠在途\n" << waveform();

  EXPECT_EQ(master_->done()[0].data, 0ull) << waveform();
  EXPECT_EQ(master_->done()[1].data, 0x0102030405060708ull) << waveform();
}

// 直接检视 master 驱动到线上的 a_mask / a_param。
// TlTb 看不到这些（monitor 只在违规时才发声），而 Table 22/24 要求的是
// **精确相等**而非子集，值得正面钉一次。
class AtomicWireTest : public RealMasterStubSlaveTb {};

TEST_F(AtomicWireTest, AtomicMaskIsExactAndParamIsPassedThrough) {
  build(LinkParams{8, 4, Level::UH});
  s_->set_auto_respond(1);

  size_t n = 0;
  for (uint8_t size = 2; size <= 3; ++size) {
    for (uint64_t off = 0; off < 8; off += (1ull << size)) {
      SCOPED_TRACE("size=" + std::to_string(size) +
                   " off=" + std::to_string(off));
      Txn t;
      t.opcode  = OpA::ArithmeticData;
      t.param   = static_cast<uint8_t>(AriOp::MAXU);
      t.address = 0x1000 + off;
      t.size    = size;
      t.data    = 0x1122334455667788ull;
      m_->push(t);
      ASSERT_TRUE(run_until_idle(100));
      ASSERT_EQ(s_->accepted().size(), ++n);

      const ChanA& a = s_->accepted().back();
      // Table 22：a_size/a_address/a_mask 相互对应且 HIGH 位自然对齐连续
      // -> 唯一解就是 active_mask（附录 B-i）
      EXPECT_EQ(a.mask, active_mask(p_, 0x1000 + off, size));
      EXPECT_EQ(a.param, static_cast<uint8_t>(AriOp::MAXU));
      EXPECT_EQ(a.opcode, OpA::ArithmeticData);
      EXPECT_FALSE(a.corrupt);
    }
  }
}
