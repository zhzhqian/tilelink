#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "tb.h"

using namespace tl;

// 这些用例只验证 fixture 自身的连线与报告，不依赖 DUT 行为，故应通过。
class TbSelfTest : public TlTb {};

TEST_F(TbSelfTest, BuildWiresPortsBothDirections) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  // A: master.A(out) -> slave.A(in)
  ASSERT_NE(slave_->A.sig, nullptr);
  ASSERT_NE(slave_->A.valid, nullptr);
  ASSERT_NE(master_->A.ready, nullptr);
  master_->A.sig.address = 0xABCD;
  EXPECT_EQ(slave_->A.sig->address, 0xABCDull);

  // D: slave.D(out) -> master.D(in)
  ASSERT_NE(master_->D.sig, nullptr);
  ASSERT_NE(master_->D.valid, nullptr);
  ASSERT_NE(slave_->D.ready, nullptr);
  slave_->D.sig.source = 7;
  EXPECT_EQ(master_->D.sig->source, 7u);
}

TEST_F(TbSelfTest, RunAdvancesCycleCounter) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  EXPECT_EQ(cycle(), 0u);
  run(5);
  EXPECT_EQ(cycle(), 5u);
}

TEST_F(TbSelfTest, PokeSyncsSlaveAndScoreboard) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  const uint8_t in[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  poke(0x1000, in, 8);

  uint8_t from_slave[8] = {};
  uint8_t from_sb[8]    = {};
  slave_->peek(0x1000, from_slave, 8);
  sb_->peek(0x1000, from_sb, 8);
  EXPECT_EQ(std::memcmp(in, from_slave, 8), 0);
  EXPECT_EQ(std::memcmp(in, from_sb, 8), 0);
}

TEST_F(TbSelfTest, WaveformIsRecordedAndBounded) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  run(100);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find("cycle"), std::string::npos);
  // 环形缓冲只保留最近 kWaveDepth 个周期：行数 = 表头 1 行 + 32 行
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, TlMonitor::kWaveDepth + 1);
}

TEST_F(TbSelfTest, WaveformColumnsAlignAcrossValidAndInvalidRows) {
  // 这份转储的唯一用途是被人眼扫读，所以 valid 行与 invalid 行的分隔符必须对齐。
  // 两个分支用的是两套 snprintf 格式串，字段宽度极易写歪，而原有的
  // WaveformIsRecordedAndBounded 只数行数，对错位毫无感知。
  //
  // 骨架 DUT 不驱动任何信号，故这里手工拨一拍，制造出两种行型。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);

  run(1);  // 一行两侧皆 invalid

  master_->A.sig.opcode  = OpA::PutPartialData;
  master_->A.sig.address = 0x1234abcd;
  master_->A.sig.size    = 3;
  master_->A.sig.mask    = 0xA5;
  master_->A.sig.data    = 0xdeadbeefcafef00dull;
  master_->A.valid  = true;
  slave_->A.ready   = true;
  slave_->D.sig.opcode = OpD::AccessAckData;
  slave_->D.sig.source = 9;
  slave_->D.sig.size   = 3;
  slave_->D.sig.denied = true;
  slave_->D.sig.corrupt = true;
  slave_->D.sig.data   = 0x0123456789abcdefull;
  slave_->D.valid   = true;
  master_->D.ready  = true;
  run(1);  // 一行两侧皆 valid

  master_->A.valid = false;
  slave_->D.valid  = false;
  run(1);

  const std::string w = mon_->waveform();
  std::vector<std::string> lines;
  for (size_t s = 0, e; s < w.size(); s = e + 1) {
    e = w.find('\n', s);
    if (e == std::string::npos) break;
    lines.push_back(w.substr(s, e - s));
  }
  ASSERT_GE(lines.size(), 4u) << w;

  const size_t bar = lines[0].find('|');
  ASSERT_NE(bar, std::string::npos) << "表头没有分隔符:\n" << w;
  for (size_t i = 1; i < lines.size(); ++i) {
    EXPECT_EQ(lines[i].find('|'), bar)
        << "第 " << i << " 行分隔符与表头不对齐:\n" << w;
  }

  // a_data 必须真的出现在表头与 valid 行里：诊断 Put 数据失配时，master 实际
  // 驱动了什么值是最关键的信息，且无法从别处反推。
  EXPECT_NE(lines[0].find("a_data"), std::string::npos) << lines[0];
  EXPECT_NE(w.find("0xdeadbeefcafef00d"), std::string::npos) << w;

  // TearDown 会断言无违规/无残留，但这里手工拨过信号，需要放行
  expect_violations_ = true;
}

// ---- push 的参数守卫 ----
// 这几条守的是一条具体的假绿路径：非法 size 若被放行，会走到 active_mask 的
// assert 直接 abort 整个测试进程；而在 assert 存在之前，它会让 mask 静默变成 0，
// 于是 scoreboard "一个字节都没比" 却报通过。

TEST_F(TbSelfTest, ValidateTxnRejectsSizeGivenInBytes) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 8;  // 手误：想表达 8 字节，但 size 是 log2(bytes)，应为 3
  std::string why;
  EXPECT_FALSE(validate_txn(t, &why));
  EXPECT_NE(why.find("log2"), std::string::npos) << why;
  EXPECT_NE(why.find("大概是 3"), std::string::npos) << why;
}

TEST_F(TbSelfTest, ValidateTxnRejectsMisalignedAddress) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1002;  // size=2 需 4 字节对齐
  t.size    = 2;
  std::string why;
  EXPECT_FALSE(validate_txn(t, &why));
  EXPECT_NE(why.find("对齐"), std::string::npos) << why;
}

TEST_F(TbSelfTest, ValidateTxnRejectsPutPartialMaskOutsideActiveRegion) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 1;     // active = 0x03
  t.mask    = 0x07;  // 0x04 越界
  std::string why;
  EXPECT_FALSE(validate_txn(t, &why));
  EXPECT_NE(why.find("active"), std::string::npos) << why;
}

TEST_F(TbSelfTest, ValidateTxnAcceptsLegalTransactions) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  std::string why;

  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes) {
      Txn g;
      g.opcode  = OpA::Get;
      g.address = kBase + off;
      g.size    = size;
      EXPECT_TRUE(validate_txn(g, &why)) << "Get size=" << unsigned(size)
                                         << " off=" << off << ": " << why;
    }
  }

  // PutPartialData 的 mask 只要是 active 区间的子集就合法，含全零与不连续
  for (mask_t m : {mask_t{0x00}, mask_t{0xA5}, mask_t{0xFF}}) {
    Txn pp;
    pp.opcode  = OpA::PutPartialData;
    pp.address = kBase;
    pp.size    = 3;
    pp.mask    = m;
    EXPECT_TRUE(validate_txn(pp, &why)) << "mask=" << unsigned(m) << ": " << why;
  }
}
