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
  // 终端转储只打尾部 kWaveTail 拍：行数 = 表头 1 行 + 32 行。
  // 注意 wave_ 本身保留**全量**（供 waveform_full() 落盘），kWaveTail 只约束
  // 终端输出的长度——这两件事在 2026-08-11 那轮被拆开了。
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, TlMonitor::kWaveTail + 1);
}

// 与上一条配对：文件用的 waveform_full() 必须给出全部 100 拍，一拍不少。
// 两条一起钉住「终端输出没变」与「文件是全量」两个契约——谁把环形逻辑改回去，
// 这条立刻红。
TEST_F(TbSelfTest, WaveformFullRetainsEveryCycle) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  run(100);
  const std::string w = mon_->waveform_full();
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, 100u + 1u);  // 表头 1 行 + 100 拍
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
  // 用范围内地址：本用例只关心波形的列对齐，不该顺带把流量灌给 slave。
  // 越界地址的 denied 义务由 test_ops.cc 的 DeniedPutOutOfRange* 专门覆盖。
  master_->A.sig.address = kBase + 0x0ab8;   // 在 [kBase, kBase+kBytes) 内，8 字节对齐
  master_->A.sig.size    = 3;
  // 刻意与下面的 d_source 取不同的值：两列同值时，"a_src 落在分隔符左侧" 这条
  // 断言会因为匹配到 d_src 而空绿。
  master_->A.sig.source  = 5;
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

  // a_src 同理：A_SOURCE / A_SOURCE_UNIQUE / D_SOURCE_ECHO / NO_PROGRESS 四条规则
  // 都以 source 为判定核心，而分配策略本身是被测行为，无法由 a_addr 反推。少了这
  // 一列，D_SOURCE_ECHO 的转储无从判读——violation 只给出 d_source，"该 id 有没有
  // 在 A 侧被登记过" 只能在波形里看。断言它落在分隔符**左侧**，否则一份把 a_src
  // 误接到 D 段的格式串仍会让上面的表头检查通过。
  size_t vrow = 0;
  for (size_t i = 1; i < lines.size(); ++i) {
    if (lines[i].find("PutPart") != std::string::npos) { vrow = i; break; }
  }
  ASSERT_NE(vrow, 0u) << "找不到 A 侧 valid 的那一行:\n" << w;
  EXPECT_NE(lines[0].find("a_src"), std::string::npos) << lines[0];
  EXPECT_NE(lines[vrow].substr(0, bar).find(" 5 "), std::string::npos)
      << "a_src=5 未出现在分隔符左侧:\n" << w;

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

// ---- TL-UH：level 门控与 param 范围 ----

TEST_F(TbSelfTest, ValidateTxnRejectsUhOpcodeOnUlLink) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);   // 默认 level = UL
  std::string why;
  for (OpA op : {OpA::ArithmeticData, OpA::LogicalData, OpA::Intent}) {
    SCOPED_TRACE("opcode=" + std::to_string(static_cast<int>(op)));
    Txn t;
    t.opcode  = op;
    t.address = 0x1000;
    t.size    = 2;
    EXPECT_FALSE(validate_txn(t, &why));
    EXPECT_NE(why.find("level"), std::string::npos) << why;
  }
}

TEST_F(TbSelfTest, ValidateTxnRejectsParamOutsideOpcodeNamespace) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  std::string why;

  // 三个命名空间的上限各不相同（Table 23/25/27）
  const struct { OpA op; uint8_t bad; } cases[] = {
    {OpA::ArithmeticData, 5},
    {OpA::LogicalData,    4},
    {OpA::Intent,         2},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE("opcode=" + std::to_string(static_cast<int>(c.op)));
    Txn t;
    t.opcode  = c.op;
    t.param   = c.bad;
    t.address = 0x1000;
    t.size    = 2;
    EXPECT_FALSE(validate_txn(t, &why));
    EXPECT_NE(why.find("param"), std::string::npos) << why;
  }

  // Get / Put* 的 param 是保留位，非 0 同样要挡
  Txn g;
  g.opcode  = OpA::Get;
  g.param   = 1;
  g.address = 0x1000;
  g.size    = 2;
  EXPECT_FALSE(validate_txn(g, &why));
}

TEST_F(TbSelfTest, ValidateTxnAcceptsLegalUhTransactions) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  std::string why;

  // 全 param × size{2,3} × 合法 offset，含各命名空间的上限值
  for (uint8_t param = 0; param <= 4; ++param) {
    Txn t;
    t.opcode  = OpA::ArithmeticData;
    t.param   = param;
    t.address = 0x1000;
    t.size    = 2;
    EXPECT_TRUE(validate_txn(t, &why)) << "Ari param=" << unsigned(param)
                                       << ": " << why;
  }
  for (uint8_t param = 0; param <= 3; ++param) {
    Txn t;
    t.opcode  = OpA::LogicalData;
    t.param   = param;
    t.address = 0x1008;
    t.size    = 3;
    EXPECT_TRUE(validate_txn(t, &why)) << "Log param=" << unsigned(param)
                                       << ": " << why;
  }
  for (uint8_t param = 0; param <= 1; ++param) {
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = param;
    t.address = 0x1004;
    t.size    = 2;
    EXPECT_TRUE(validate_txn(t, &why)) << "Intent param=" << unsigned(param)
                                       << ": " << why;
  }

  // UL 的三条在 UH 链路上照旧合法
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  EXPECT_TRUE(validate_txn(g, &why)) << why;
}
