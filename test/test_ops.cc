#include <gtest/gtest.h>

#include <cstring>
#include <set>
#include <vector>

#include "tb.h"

using namespace tl;

namespace {

// 按 §4.5 的 little-endian naturally aligned 把 8 个字节拼成一个 beat：
// byte lane 0 是最低地址，也是 uint64_t 的 LSB。
uint64_t le64(const uint8_t (&b)[8]) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(b[i]) << (8 * i);
  return v;
}

// 只保留 active lane 的位，其余置零（inactive lane 是 don't-care）。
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

}  // namespace

class OpsTest : public TlTb {};

TEST_F(OpsTest, GetReturnsAccessAckData) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);  // Table 15：Get 只能得 AccessAckData
  EXPECT_EQ(r.size, 3);                     // §7.2.5：d_size 须与 a_size 对应
  EXPECT_EQ(r.data, 0x04030201EFBEADDEull);
  EXPECT_EQ(r.data, le64(init));
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  EXPECT_EQ(r.txn_index, 0u);
}

TEST_F(OpsTest, GetNarrowerThanBusIgnoresInactiveLanes) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1004;
  t.size    = 2;            // active lanes 4..7
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const uint32_t am = active_mask(p_, 0x1004, 2);
  EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
            mask_lanes(le64(init), am));
}

TEST_F(OpsTest, PutFullDataReturnsAccessAck) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 3;
  t.data    = 0x0807060504030201ull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAck);  // Table 15：Put* 只能得 AccessAck
  EXPECT_EQ(r.size, 3);
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);              // Table 19：AccessAck 的 d_corrupt 恒 0

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutFullDataNarrowerThanBusLeavesOtherBytesUntouched) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 1;                      // 只写 lane 0..1
  t.data    = 0xFFFFFFFFFFFFBBAAull;  // 高位是垃圾，不得写入
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0xAA, 0xBB, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutPartialDataWritesOnlyMaskedLanes) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0xA5;  // lanes 0,2,5,7 —— §7.2.3 允许不连续
  t.data    = 0xF0E0D0C0B0A09080ull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);
  EXPECT_EQ(master_->done()[0].opcode, OpD::AccessAck);

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0x80, 0x22, 0xA0, 0x44, 0x55, 0xD0, 0x77, 0xF0};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutPartialDataWithZeroMaskWritesNothingButStillAcks) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0x00;  // 合法：§4.5 只要求 mask 是 active 区间的子集
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);
  EXPECT_EQ(master_->done()[0].opcode, OpD::AccessAck);

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  EXPECT_EQ(std::memcmp(got, init, 8), 0);
}

TEST_F(OpsTest, PutThenGetSameAddressSeesNewValue) {
  // §6.5："slaves only send a response message once the effect of the
  // operation is completed" —— 写响应发出后，后续读必须看到新值。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn put;
  put.opcode  = OpA::PutFullData;
  put.address = 0x1010;
  put.size    = 2;
  put.data    = 0x00000000DDCCBBAAull;
  push(put);

  Txn get;
  get.opcode  = OpA::Get;
  get.address = 0x1010;
  get.size    = 2;
  push(get);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);

  const uint32_t am = active_mask(p_, 0x1010, 2);
  EXPECT_EQ(mask_lanes(master_->done()[1].data, am),
            mask_lanes(0x00000000DDCCBBAAull, am));
}

TEST_F(OpsTest, BackToBackMixedTransactions) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  std::vector<Txn> txns;
  for (uint64_t i = 0; i < 8; ++i) {
    Txn w;
    w.opcode  = OpA::PutFullData;
    w.address = 0x1000 + i * 8;
    w.size    = 3;
    w.data    = 0x1000000000000000ull + i;
    txns.push_back(w);
  }
  for (uint64_t i = 0; i < 8; ++i) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = 0x1000 + i * 8;
    rd.size    = 3;
    txns.push_back(rd);
  }
  for (const Txn& t : txns) push(t);

  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(master_->done().size(), txns.size());

  for (uint64_t i = 0; i < 8; ++i) {
    EXPECT_EQ(master_->done()[i].opcode, OpD::AccessAck) << "write " << i;
    EXPECT_EQ(master_->done()[8 + i].opcode, OpD::AccessAckData) << "read " << i;
    EXPECT_EQ(master_->done()[8 + i].data, 0x1000000000000000ull + i)
        << "read " << i;
  }
}

TEST_F(OpsTest, DeniedGetOutOfRange) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  // §4.4 + Table 15：即使被拒，也必须返回强制配对的 opcode 与 size
  EXPECT_EQ(r.opcode, OpD::AccessAckData);
  EXPECT_EQ(r.size, 3);
  EXPECT_TRUE(r.denied);
  EXPECT_TRUE(r.corrupt);  // §7.2.5：denied 的数据响应必须 corrupt=1
}

TEST_F(OpsTest, DeniedPutOutOfRangeLeavesCorruptLow) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAck);
  EXPECT_TRUE(r.denied);
  // Table 19 的 d_corrupt "Reserved, must be 0" 是无条件的：denied 不构成例外
  EXPECT_FALSE(r.corrupt);
}

TEST_F(OpsTest, DeniedPutDoesNotModifyMemory) {
  // §4.4："When an operation is denied, it must have no effect ... nor change
  // its contents"
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  EXPECT_EQ(std::memcmp(got, init, 8), 0);
}

// ---- 延迟：latency_n 参数化 ----

class LatencyTest : public TlTb,
                    public ::testing::WithParamInterface<uint32_t> {};

TEST_P(LatencyTest, ResponseTimingMatchesConfiguredLatency) {
  const uint32_t n = GetParam();
  SCOPED_TRACE("latency_n=" + std::to_string(n));
  build(LinkParams{}, /*latency_n=*/n, /*depth=*/1);

  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  // 两个时间点含义不同，必须分开断言：
  //   d_cycle 是线上事件，等于 a_cycle + N（N=0 时即同周期，§4.2 明示合法）
  //   retire_cycle 是 master 放入 done() 的时刻，恒比 d_cycle 晚 1 拍——
  //   这 1 拍来自 D 寄存输入（§4.2 p.22 认可的做法），与 N 无关
  EXPECT_EQ(r.d_cycle, r.a_cycle + n);
  EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
}

INSTANTIATE_TEST_SUITE_P(Latencies, LatencyTest,
                         ::testing::Values(0u, 1u, 2u, 5u));

// ---- size × 地址偏移 全组合 ----

class SizeSweepTest : public TlTb,
                      public ::testing::WithParamInterface<uint8_t> {};

TEST_P(SizeSweepTest, PutFullThenGetRoundTripsAtEveryAlignedOffset) {
  const uint8_t size = GetParam();
  SCOPED_TRACE("a_size=" + std::to_string(size));
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/4);

  const uint64_t bytes = 1ull << size;
  ASSERT_LE(bytes, p_.w) << "a_size 超出总线宽度，参数化实例配置有误";

  // 每个 (size, offset) 组合独占一个 8 字节 word，避免相互干扰。
  // word*w 是 w 的倍数、off 是 bytes 的倍数，故 addr 天然按 bytes 对齐。
  std::vector<uint64_t> addrs;
  std::vector<uint64_t>   datas;
  uint64_t word = 0;
  for (uint64_t off = 0; off < p_.w; off += bytes, ++word) {
    const uint64_t addr = 0x1000 + word * p_.w + off;
    ASSERT_EQ(addr & (bytes - 1), 0u) << "addr=0x" << std::hex << addr;

    uint64_t d = 0;
    for (uint32_t i = 0; i < p_.w; ++i) {
      d |= static_cast<uint64_t>(0x10 * (word + 1) + i) << (8 * i);
    }
    addrs.push_back(addr);
    datas.push_back(d);
  }

  for (size_t k = 0; k < addrs.size(); ++k) {
    Txn w;
    w.opcode  = OpA::PutFullData;
    w.address = addrs[k];
    w.size    = size;
    w.data    = datas[k];
    push(w);
  }
  ASSERT_TRUE(run_until_idle(2000));

  for (uint64_t addr : addrs) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = addr;
    rd.size    = size;
    push(rd);
  }
  ASSERT_TRUE(run_until_idle(2000));

  ASSERT_EQ(master_->done().size(), addrs.size() * 2);
  for (size_t k = 0; k < addrs.size(); ++k) {
    const Rsp& put_rsp = master_->done()[k];
    const Rsp& get_rsp = master_->done()[addrs.size() + k];
    SCOPED_TRACE("addr=0x" + std::to_string(addrs[k]));
    EXPECT_EQ(put_rsp.opcode, OpD::AccessAck);
    EXPECT_EQ(get_rsp.opcode, OpD::AccessAckData);
    EXPECT_EQ(get_rsp.size, size);

    const uint32_t am = active_mask(p_, addrs[k], size);
    EXPECT_EQ(mask_lanes(get_rsp.data, am), mask_lanes(datas[k], am));
  }
}

INSTANTIATE_TEST_SUITE_P(Sizes, SizeSweepTest,
                         ::testing::Values<uint8_t>(0, 1, 2, 3));

// ---- master 必须自行算出正确的 mask ----

TEST_F(OpsTest, MasterGeneratesActiveMaskForGetAndPutFullData) {
  // §4.5 中 Get / PutFullData 的 mask 被 size + address 完全决定，没有自由度，
  // 故由 master 计算而非测试提供。正确性由 monitor 的 A_MASK_EXACT 规则把关：
  // 只要 master 算错，这里就会出现违规。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/4);

  uint64_t word = 0;
  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes, ++word) {
      Txn g;
      g.opcode  = OpA::Get;
      g.address = 0x1000 + word * p_.w + off;
      g.size    = size;
      push(g);

      Txn w;
      w.opcode  = OpA::PutFullData;
      w.address = 0x1000 + word * p_.w + off;
      w.size    = size;
      w.data    = 0x0123456789ABCDEFull;
      push(w);
    }
  }

  ASSERT_TRUE(run_until_idle(4000));
  // "无违规"单独一条是空断言：一个什么都不发的 DUT 也满足它。必须先断言事务
  // 真的全部完成，"无违规"才有意义。
  EXPECT_EQ(master_->done().size(), 2u * word)
      << "事务未全部完成，下面的'无违规'断言因此不能说明任何问题";
  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
}

// ---- PutPartialData 的 mask 全穷举 ----

TEST_F(OpsTest, PutPartialMaskExhaustive) {
  // w=8 时 mask 共 256 种取值，全部合法（§7.2.3：只需是 active 区间的子集，
  // 且 HIGH 位不必连续；size=3 时 active 区间就是整条总线）。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/4);

  constexpr uint32_t kN = 256;
  ASSERT_LE(kN * 8, kBytes) << "地址空间不足以给每个 mask 分配独立 word";

  const uint8_t  init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  const uint64_t   wdata   = 0xF0E0D0C0B0A09080ull;
  const uint64_t   initv   = le64(init);

  for (uint32_t m = 0; m < kN; ++m) poke(0x1000 + m * 8, init, 8);

  for (uint32_t m = 0; m < kN; ++m) {
    Txn t;
    t.opcode  = OpA::PutPartialData;
    t.address = 0x1000 + m * 8;
    t.size    = 3;
    t.mask    = static_cast<mask_t>(m);
    t.data    = wdata;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));

  for (uint32_t m = 0; m < kN; ++m) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = 0x1000 + m * 8;
    rd.size    = 3;
    push(rd);
  }
  ASSERT_TRUE(run_until_idle(20000));

  ASSERT_EQ(master_->done().size(), kN * 2u);
  for (uint32_t m = 0; m < kN; ++m) {
    SCOPED_TRACE("mask=0x" + std::to_string(m));
    EXPECT_EQ(master_->done()[m].opcode, OpD::AccessAck);

    // 只有 mask 置位的 lane 被改写，其余保持初值
    uint64_t want = 0;
    for (uint32_t i = 0; i < 8; ++i) {
      const uint64_t src = (m & (1u << i)) ? wdata : initv;
      want |= src & (static_cast<uint64_t>(0xFF) << (8 * i));
    }
    EXPECT_EQ(master_->done()[kN + m].data, want);
  }
}

// ---- source 分配与复用 ----

TEST_F(OpsTest, MultipleOutstandingUsesDistinctSources) {
  // 这是对本项目 master 的**设计要求**（非 spec 要求）：slave 允许多在途时，
  // master 应当流水化而非退化成单在途，否则 source 池管理逻辑永远测不到。
  build(LinkParams{}, /*latency_n=*/4, /*depth=*/4);

  for (uint64_t i = 0; i < 8; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(master_->done().size(), 8u);

  std::set<uint32_t> used;
  for (const Rsp& r : master_->done()) used.insert(r.source);
  EXPECT_GE(used.size(), 2u)
      << "master 未流水化：8 个事务在 depth=4 的 slave 上只用了 "
      << used.size() << " 个 source";

  for (uint32_t s : used) EXPECT_LT(s, 1u << p_.o) << "source 超出位宽";
}

TEST_F(OpsTest, SourceReuseAfterCompletion) {
  // 事务数超过 source 池容量，迫使 master 复用 ID。复用时机的合法性
  // （§6.4：响应被接受的那一周期仍在途）由 monitor 的 A_SOURCE_UNIQUE 把关。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/2);

  const uint32_t pool = 1u << p_.o;   // 16
  const uint32_t n    = pool + 8;     // 24

  for (uint32_t i = 0; i < n; ++i) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = 0x1000 + i * 8;       // 24 个互不重叠的 word，全部在范围内
    t.size    = 3;
    t.data    = 0xA000000000000000ull + i;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(5000));
  ASSERT_EQ(master_->done().size(), n);

  // 有意义的断言只有这一条：24 个事务只能来自 16 个 ID，所以必然有 ID 被复用。
  // （不写 EXPECT_LT(used.size(), n)——在 used.size() <= pool < n 的前提下它恒真，
  //  是条永远不会失败的空断言。）
  std::set<uint32_t> used;
  for (const Rsp& r : master_->done()) used.insert(r.source);
  EXPECT_LE(used.size(), pool)
      << "distinct source 数超过了池容量，说明 master 用了越界的 source id";

  // 逐条核对数据，确认复用没有把响应配错事务
  for (uint32_t i = 0; i < n; ++i) {
    uint8_t got[8] = {};
    slave_->peek(0x1000 + i * 8, got, 8);
    uint64_t v = 0;
    for (int b = 0; b < 8; ++b) v |= static_cast<uint64_t>(got[b]) << (8 * b);
    EXPECT_EQ(v, 0xA000000000000000ull + i) << "第 " << i << " 个事务的数据不对";
  }

  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
}
