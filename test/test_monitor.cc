#include <gtest/gtest.h>

#include <memory>

#include "monitor.h"
#include "op_info.h"
#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

class MonitorTest : public ::testing::Test {
 protected:
  LinkParams p_;                              // w=8, o=4
  OutPort<ChanA> a_out_;  InPort<ChanA> a_in_;
  OutPort<ChanD> d_out_;  InPort<ChanD> d_in_;
  std::unique_ptr<TlMonitor> mon_;
  uint64_t cyc_ = 0;

  void SetUp() override {
    bind(a_out_, a_in_);
    bind(d_out_, d_in_);
    mon_ = std::make_unique<TlMonitor>(p_);
    mon_->attach(a_out_, d_out_);
  }

  // 用自定义阈值重建 monitor。注意：在途表随之清空，调用后需重新 fire_a。
  void rebuild(WatchdogLimits w) {
    mon_ = std::make_unique<TlMonitor>(p_, w);
    mon_->attach(a_out_, d_out_);
  }

  // 保持 d_valid 高、d_ready 低共 n 个周期（master 拒收）
  void stall_d(const ChanD& s, uint64_t n) {
    d_out_.set_signal(s);
    d_out_.set_valid();
    d_in_.unset_ready();
    for (uint64_t i = 0; i < n; ++i) mon_->sample(cyc_++);
  }

  // 空转 n 个周期，两侧 valid 均低
  void idle(uint64_t n) {
    a_out_.unset_valid();
    d_out_.unset_valid();
    a_in_.set_ready();
    d_in_.set_ready();
    for (uint64_t i = 0; i < n; ++i) mon_->sample(cyc_++);
  }

  // 让 A 在本周期完成一次握手，采样后回落
  void fire_a(const ChanA& s) {
    a_out_.set_signal(s);
    a_out_.set_valid();
    a_in_.set_ready();
    mon_->sample(cyc_++);
    a_out_.unset_valid();
    a_in_.unset_ready();
  }

  // A 被拒绝一周期（valid 高、ready 低）
  void reject_a(const ChanA& s) {
    a_out_.set_signal(s);
    a_out_.set_valid();
    a_in_.unset_ready();
    mon_->sample(cyc_++);
    a_out_.unset_valid();
  }

  // 让 D 在本周期完成一次握手，采样后回落
  void fire_d(const ChanD& s) {
    d_out_.set_signal(s);
    d_out_.set_valid();
    d_in_.set_ready();
    mon_->sample(cyc_++);
    d_out_.unset_valid();
    d_in_.unset_ready();
  }

  // 零延迟 slave：同一周期 A 与 D 双双握手（§4.2 明示合法）
  void fire_a_and_d(const ChanA& a, const ChanD& d) {
    a_out_.set_signal(a);  a_out_.set_valid();  a_in_.set_ready();
    d_out_.set_signal(d);  d_out_.set_valid();  d_in_.set_ready();
    mon_->sample(cyc_++);
    a_out_.unset_valid();  a_in_.unset_ready();
    d_out_.unset_valid();  d_in_.unset_ready();
  }

  // 按 Table 15 构造该请求的唯一合法响应
  ChanD ack_for(const ChanA& a) const {
    ChanD d;
    d.opcode = (a.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
    d.size   = a.size;
    d.source = a.source;
    return d;
  }

  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  ChanA legal_put_full(uint64_t addr, uint8_t size, uint64_t data,
                       uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::PutFullData;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.data    = data;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  ChanA legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                          uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::PutPartialData;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = mask;
    return s;
  }

  size_t nviol() const { return mon_->violations().size(); }
  const Violation& last() const { return mon_->violations().back(); }
};

TEST_F(MonitorTest, NoViolationWhenNothingFires) {
  a_out_.unset_valid();
  d_out_.unset_valid();
  a_in_.set_ready();
  d_in_.set_ready();
  mon_->sample(cyc_++);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, RejectedBeatIsNotChecked) {
  // §4.1：valid 高 ready 低时不构成交换，不应产生任何检查
  // 注意不能写 legal_get(0x1001, 2)：该 helper 内部调用 active_mask，而后者
  // 断言地址已按 size 对齐，于是测试会在 helper 里就崩掉，根本走不到 monitor。
  // 先构造合法 beat 再手工改字段——与 DetectsMisalignedAddress 同一手法。
  ChanA bad = legal_get(0x1000, 2);
  bad.address = 0x1001;              // 地址不对齐，但因被拒故不检查
  reject_a(bad);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalGetAllSizesAndOffsetsDistinctSources) {
  uint32_t src = 0;
  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes) {
      ASSERT_LT(src, 1u << p_.o) << "source pool exhausted in test";
      fire_a(legal_get(0x1000 + off, size, src++));
    }
  }
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutFullDataProducesNoViolation) {
  fire_a(legal_put_full(0x1000, 3, 0x0102030405060708ull, 0));
  fire_a(legal_put_full(0x1004, 2, 0xAABBCCDD00000000ull, 1));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutPartialAcceptsAnySubsetIncludingSparseAndEmpty) {
  // §7.2.3："the HIGH bits do not have to be contiguous"
  const uint32_t am = active_mask(p_, 0x1000, 3);  // 0xFF
  ASSERT_EQ(am, 0xFFu);
  fire_a(legal_put_partial(0x1000, 3, 0xA5, 0));   // 稀疏
  fire_a(legal_put_partial(0x1000, 3, 0x00, 1));   // 空 mask，合法
  fire_a(legal_put_partial(0x1000, 3, 0xFF, 2));   // 全置
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutPartialWithinNarrowActiveRegion) {
  // size=1 @ 0x1002 -> active lanes 0x0C，mask 只能取其子集
  fire_a(legal_put_partial(0x1002, 1, 0x04, 0));
  fire_a(legal_put_partial(0x1002, 1, 0x0C, 1));
  fire_a(legal_put_partial(0x1002, 1, 0x08, 2));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsMisalignedAddress) {
  ChanA s = legal_get(0x1000, 2);
  s.address = 0x1002;  // size=2 需 4 字节对齐
  s.mask    = 0x0F;
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAAddrAlign);
}

TEST_F(MonitorTest, DetectsSizeExceedingBusWidth) {
  ChanA s = legal_get(0x1000, 3);
  s.size = 4;  // w=8 -> max_size=3
  fire_a(s);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kASize);
}

TEST_F(MonitorTest, DetectsNonZeroAParam) {
  ChanA s = legal_get(0x1000, 3);
  s.param = 1;
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAParam);
}

TEST_F(MonitorTest, DetectsIllegalOpcodeFromHigherConformanceLevel) {
  ChanA s = legal_get(0x1000, 3);
  s.opcode = static_cast<OpA>(6);  // AcquireBlock，属 TL-C
  fire_a(s);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kAOpcode);
}

TEST_F(MonitorTest, DetectsCorruptOnGet) {
  ChanA s = legal_get(0x1000, 3);
  s.corrupt = true;  // Table 16：Get 的 a_corrupt 保留且必须为 0
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kACorruptGet);
}

TEST_F(MonitorTest, AllowsCorruptOnPuts) {
  // a_corrupt 的规则和 D 侧的 denied/corrupt 一样是**不对称**的：Table 17/18 让
  // a_corrupt 对 PutFullData / PutPartialData 有意义（"Whether this beat of data
  // is corrupt"），只有 Table 16 把它对 Get 保留为 0。
  // 缺了这条正向用例，把 kACorruptGet 的条件误写成无条件的 `if (s.corrupt)`
  // 不会被任何测试发现（变异测试实测存活）。
  ChanA wf = legal_put_full(0x1000, 3, 0x1122334455667788ull, 0);
  wf.corrupt = true;
  fire_a(wf);

  ChanA wp = legal_put_partial(0x1000, 3, 0xA5, 1);
  wp.corrupt = true;
  fire_a(wp);

  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsWrongMaskForGet) {
  ChanA s = legal_get(0x1000, 2);  // active = 0x0F
  s.mask  = 0x07;                  // 少一个 lane
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskExact);
}

TEST_F(MonitorTest, DetectsWrongMaskForPutFullData) {
  ChanA s = legal_put_full(0x1000, 2, 0x11223344, 0);  // active = 0x0F
  s.mask  = 0x1F;                                      // 多一个 lane
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskExact);
}

TEST_F(MonitorTest, DetectsPutPartialMaskOutsideActiveRegion) {
  // size=1 @ 0x1000 -> active = 0x03；0x04 越界
  fire_a(legal_put_partial(0x1000, 1, 0x07, 0));
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskSubset);
}

TEST_F(MonitorTest, DetectsSourceOutOfRange) {
  ChanA s = legal_get(0x1000, 3, /*src=*/16);  // o=4 -> 合法范围 [0,16)
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kASource);
}

TEST_F(MonitorTest, DetectsSourceReuseWhileOutstanding) {
  fire_a(legal_get(0x1000, 3, /*src=*/5));
  EXPECT_EQ(nviol(), 0u);
  fire_a(legal_get(0x1008, 3, /*src=*/5));  // 未收到响应即复用
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kASourceUnique);
}

TEST_F(MonitorTest, SourceReuseDoesNotCascadeIntoFalseBlameOnTheSlave) {
  // 非法复用 source 之后，在途表必须换成**新**请求。若保留旧条目，线上真正在飞的
  // 那个请求就不在表里了，它的合法响应会被 check_d 按旧请求比对而报出 D_SIZE，
  // 等于把 master 的错误算到 slave 头上。
  //
  // 期望：恰好 1 条违规，且是 A_SOURCE_UNIQUE（master 的错），没有第二条。
  fire_a(legal_get(0x1000, 3, /*src=*/3));   // cycle 0：req1，size=3
  fire_a(legal_get(0x1004, 2, /*src=*/3));   // cycle 1：非法复用，req2，size=2

  ChanD d;                                   // cycle 2：对 req2 的**正确**响应
  d.opcode = OpD::AccessAckData;
  d.size   = 2;
  d.source = 3;
  fire_d(d);

  ASSERT_EQ(nviol(), 1u) << "第 2 条违规说明残留状态级联出了假错误："
                         << (nviol() > 1 ? last().rule : "");
  EXPECT_STREQ(last().rule, rule::kASourceUnique);
  EXPECT_TRUE(mon_->outstanding().empty()) << "响应应当退休了新请求";
}

TEST_F(MonitorTest, OutstandingTableTracksAcceptedRequest) {
  EXPECT_TRUE(mon_->outstanding().empty());
  fire_a(legal_get(0x1020, 2, /*src=*/7));
  ASSERT_EQ(mon_->outstanding().count(7), 1u);
  const auto& o = mon_->outstanding().at(7);
  EXPECT_EQ(o.opcode, OpA::Get);
  EXPECT_EQ(o.size, 2);
  EXPECT_EQ(o.address, 0x1020ull);
  EXPECT_EQ(o.a_cycle, 0u);
}

TEST_F(MonitorTest, LegalGetResponseProducesNoViolation) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/2);
  fire_a(a);
  ChanD d = ack_for(a);
  d.data = 0x0102030405060708ull;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutResponseProducesNoViolation) {
  const ChanA a = legal_put_full(0x1000, 2, 0xAABBCCDD, /*src=*/3);
  fire_a(a);
  fire_d(ack_for(a));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, ZeroLatencySameCycleRequestAndResponseIsLegal) {
  // §4.2："a TL-UL-conforming slave interface may have connected d_valid and
  // d_ready to a_valid and a_ready respectively"
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  ChanD d = ack_for(a);
  d.data = 0xCAFEBABEDEADBEEFull;
  fire_a_and_d(a, d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, ResponseClearsOutstanding) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/9);
  fire_a(a);
  EXPECT_EQ(mon_->outstanding().count(9), 1u);
  fire_d(ack_for(a));
  EXPECT_EQ(mon_->outstanding().count(9), 0u);
}

TEST_F(MonitorTest, SourceIsReusableOnTheCycleAfterTheResponse) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  fire_a(a);            // cycle 0
  fire_d(ack_for(a));   // cycle 1
  fire_a(legal_get(0x1008, 3, /*src=*/3));  // cycle 2 —— 合法
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsSourceReuseOnTheResponseCycle) {
  // §6.4："including the cycle on which the response is received"
  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  fire_a(a);  // cycle 0
  // cycle 1：响应到达的同一周期就复用 src=3 发新请求 -> 非法
  fire_a_and_d(legal_get(0x1008, 3, /*src=*/3), ack_for(a));
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kASourceUnique);
}

TEST_F(MonitorTest, DetectsResponseWithoutMatchingRequest) {
  // §5.1："it is illegal to receive a response without receiving the request"
  ChanD d;
  d.opcode = OpD::AccessAckData;
  d.size   = 3;
  d.source = 6;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSourceEcho);
}

TEST_F(MonitorTest, DetectsGetAnsweredWithAccessAck) {
  // Table 15："The listed responses are the only ones possible."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;  // 应为 AccessAckData
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDPairing);
}

TEST_F(MonitorTest, DetectsPutAnsweredWithAccessAckData) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAckData;  // 应为 AccessAck
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDPairing);
}

TEST_F(MonitorTest, DetectsDSizeMismatch) {
  // §7.2.4/5："d_size and a_size must always correspond"
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.size = 2;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSize);
}

TEST_F(MonitorTest, DetectsDSizeLargerThanASize) {
  // 与 DetectsDSizeMismatch 配对，把 d_size != a_size 的**两个方向**都钉住。
  // 只测偏小的一侧时，把条件误写成 `s.size < req.size` 不会被发现（变异实测存活）。
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.size = 3;  // 比 a_size 大
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSize);
}

TEST_F(MonitorTest, DetectsNonZeroDParam) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.param = 1;  // Table 19/20：reserved, must be 0（注意该域仅 2 bit）
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDParam);
}

TEST_F(MonitorTest, DetectsIllegalDOpcodeFromHigherConformanceLevel) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(4);  // Grant，属 TL-C
  fire_d(d);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kDOpcode);
}

TEST_F(MonitorTest, DetectsCorruptOnAccessAck) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;  // Table 19：reserved, must be 0
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDCorruptAccessAck);
}

TEST_F(MonitorTest, DetectsCorruptOnAccessAckEvenWhenDenied) {
  // Table 19 的 d_corrupt 恒 0 是无条件的，denied 不构成例外
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDCorruptAccessAck);
}

TEST_F(MonitorTest, AllowsDeniedAccessAckWithoutCorrupt) {
  // 被拒的写响应形态是 {denied=1, corrupt=0}，不得套用通用的 denied=>corrupt
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsDeniedAccessAckDataWithoutCorrupt) {
  // §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDDeniedNeedsCorrupt);
}

TEST_F(MonitorTest, AllowsDeniedAccessAckDataWithCorrupt) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

// ---- A 侧停滞（slave 不接受请求）----

TEST_F(MonitorTest, DetectsSlaveStallingAReadyWithNothingOutstanding) {
  // §5 rule 3i。在途表为空时 slave 没有豁免可用，必须最终接受。
  // 缺了这条检查，A 侧死锁完全静默：NO_PROGRESS 只看已经 fire 过的请求。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/4});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  a_out_.set_signal(a);
  a_out_.set_valid();
  a_in_.unset_ready();
  for (int i = 0; i < 5; ++i) mon_->sample(cyc_++);  // 第 5 个停滞周期越限
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAStall);
}

TEST_F(MonitorTest, NoAStallViolationWithinLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/4});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  a_out_.set_signal(a);
  a_out_.set_valid();
  a_in_.unset_ready();
  for (int i = 0; i < 4; ++i) mon_->sample(cyc_++);  // 恰好容忍上限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, SlaveMayRejectAIndefinitelyWhileSomethingIsOutstanding) {
  // §5.2 "Very slow arbiter (conforming)"：D 优先级高于 A，slave 手上有未应答的
  // 请求时，无限期拒绝新 A 请求是**合规**的。这条守的是别把上面那条写成无条件检查。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/4});
  fire_a(legal_get(0x1000, 3, /*src=*/0));  // 制造一个在途请求

  const ChanA next = legal_get(0x1008, 3, /*src=*/1);
  a_out_.set_signal(next);
  a_out_.set_valid();
  a_in_.unset_ready();
  for (int i = 0; i < 50; ++i) mon_->sample(cyc_++);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, AStallCheckDisabledWhenLimitZero) {
  // a_stall_limit == 0 是禁用哨兵（设计文档 §5.4）：挂在 xbar 上游 link 的
  // monitor 看不见下游，正确的豁免判据（下游有未答复消息）无从判断，照用会误报。
  // 禁用后由 TlXbarChecker 的 XBAR_A_STALL 接管。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/0});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  a_out_.set_signal(a);
  a_out_.set_valid();
  a_in_.unset_ready();
  // 远超默认门槛 64 的停滞；哨兵生效则一条都不报。
  for (int i = 0; i < 200; ++i) mon_->sample(cyc_++);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, NoStallViolationWhenMasterAcceptsWithinLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 4);   // 恰好 4 个停滞周期：容忍上限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsMasterStallingDReadyBeyondLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 5);   // 第 5 个停滞周期越限
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDStall);
}

TEST_F(MonitorTest, StallViolationIsReportedOnlyOncePerEpisode) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/2, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 20);
  EXPECT_EQ(nviol(), 1u) << "看门狗必须每次停滞只报一次，否则日志会被淹没";
}

TEST_F(MonitorTest, StallCounterResetsAfterBeatIsAccepted) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a1 = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a1);
  stall_d(ack_for(a1), 3);   // 未越限
  fire_d(ack_for(a1));       // 接受，计数器复位
  const ChanA a2 = legal_get(0x1008, 3, /*src=*/1);
  fire_a(a2);
  stall_d(ack_for(a2), 3);   // 新一轮停滞，同样未越限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsUnansweredRequestBeyondLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/10});
  fire_a(legal_get(0x1000, 3, /*src=*/0));   // cycle 0
  idle(10);                                   // cycle 1..10
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kNoProgress);
}

TEST_F(MonitorTest, NoProgressViolationBeforeLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/10});
  fire_a(legal_get(0x1000, 3, /*src=*/0));   // cycle 0
  idle(9);                                    // cycle 1..9，elapsed=9 < 10
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, NoProgressViolationIsReportedOnlyOncePerRequest) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  fire_a(legal_get(0x1000, 3, /*src=*/0));
  idle(50);
  EXPECT_EQ(nviol(), 1u);
}

TEST_F(MonitorTest, AnsweredOnTheLimitCycleIsNotReported) {
  // 这条专门钉住 sample() 里 "NO_PROGRESS 扫描必须在 check_d 之后" 的顺序。
  // 关键是让响应恰好落在超限的那一周期：若扫描跑在 check_d 之前，该条目此刻
  // 还在表里且 elapsed 已达上限，就会误报一次 NO_PROGRESS。
  // 缺了这条测试，把扫描挪到 check_d 之前不会有任何用例失败（已实测）。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);          // cycle 0
  idle(4);            // cycle 1..4，elapsed 到 4，未超限
  fire_d(ack_for(a)); // cycle 5，elapsed 恰为 5 == limit，但同周期已被应答
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, AnsweredRequestNeverTripsProgressWatchdog) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  fire_d(ack_for(a));
  idle(50);
  EXPECT_EQ(nviol(), 0u);
}

// opcode 是 3-bit 域，取值 > 7 物理上不可表示，但 stub 能构造出来。
// 表驱动实现若用 kAInfo[op & 7] 索引，opcode 9 会被别名成 1（PutPartialData）
// 从而**漏报**违规 —— 而重构前的 `op != 0 && op != 1 && op != 4` 是会报的。
// 这两条钉住「查表前必须先挡 op > 7」。
TEST_F(MonitorTest, AOpcodeAboveSevenIsReported) {
  ChanA a = legal_get(0x1000, 3);
  a.opcode = static_cast<OpA>(9);   // 9 & 7 == 1 == PutPartialData
  fire_a(a);
  EXPECT_STREQ(last().rule, rule::kAOpcode);
}

TEST_F(MonitorTest, DOpcodeAboveSevenIsReported) {
  ChanA a = legal_get(0x1000, 3);
  fire_a(a);
  ASSERT_EQ(nviol(), 0u);           // 请求本身合法
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(9);   // 9 & 7 == 1 == AccessAckData（本该合法）
  fire_d(d);
  // 用 GE + [0] 而非 EQ(1)：opcode 9 同时也不是 Get 的强制响应，故 kDPairing
  // 一并触发，共 2 条。这与紧邻的 DetectsIllegalDOpcodeFromHigherConformanceLevel
  // 同风格 —— 断言"第一条是 D_OPCODE"，而不去钉住级联出来的条数。
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kDOpcode);
}

// 现有注释「a_param 刻意省略：恒 0」的前提在 UH 下失效：一条 atomic 的波形不带
// param，就分辨不出它是 ADD 还是 SWAP，而失败时最需要的恰是这个信息。
TEST_F(MonitorTest, WaveformShowsAParamColumn) {
  ChanA a = legal_get(0x1000, 3);
  fire_a(a);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find("a_prm"), std::string::npos) << w;
}

// 名字表曾经有两份（monitor.cc 的 kOpA/kOpD 与 op_info 的 name），残留的
// "?2" "?3" "?5" 就是它漂掉的证据。这条钉住只剩一份。
TEST_F(MonitorTest, WaveformUsesOpInfoNames) {
  ChanA a = legal_get(0x1000, 3);
  fire_a(a);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find(kAInfo[static_cast<uint8_t>(OpA::Get)].name),
            std::string::npos) << w;
  EXPECT_EQ(w.find("?2"), std::string::npos) << w;
  EXPECT_EQ(w.find("?3"), std::string::npos) << w;
  EXPECT_EQ(w.find("?5"), std::string::npos) << w;
}

// ---- TL-UH：param 范围 ----

TEST_F(MonitorTest, AtomicAndIntentParamRangeIsDistinctFromReservedParam) {
  p_.level = Level::UH;          // 否则 opcode 2/3/5 先被 A_OPCODE 拦下
  rebuild(WatchdogLimits{});

  // param_max > 0 的消息：越界报 A_PARAM_RANGE。
  // 每条用不同 source，避免 A_SOURCE_UNIQUE 混进来（这些请求都没有响应）。
  ChanA a = legal_get(0x1000, 2, /*src=*/0);
  a.opcode = OpA::ArithmeticData;
  a.param  = 5;                  // Table 23 只到 4
  fire_a(a);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAParamRange);

  ChanA l = legal_get(0x1000, 2, /*src=*/1);
  l.opcode = OpA::LogicalData;
  l.param  = 4;                  // Table 25 只到 3
  fire_a(l);
  ASSERT_EQ(nviol(), 2u);
  EXPECT_STREQ(last().rule, rule::kAParamRange);

  ChanA h = legal_get(0x1000, 2, /*src=*/2);
  h.opcode = OpA::Intent;
  h.param  = 2;                  // Table 27 只到 1
  fire_a(h);
  ASSERT_EQ(nviol(), 3u);
  EXPECT_STREQ(last().rule, rule::kAParamRange);

  // param_max == 0 的消息：仍报 A_PARAM（保留位），**不是** A_PARAM_RANGE。
  // 这一半是本条最重要的部分——它钉住"语义收窄"没有波及既有断言。
  ChanA g = legal_get(0x1000, 2, /*src=*/3);
  g.param = 1;
  fire_a(g);
  ASSERT_EQ(nviol(), 4u);
  EXPECT_STREQ(last().rule, rule::kAParam);
}

TEST_F(MonitorTest, LegalUhParamsAtUpperBoundProduceNoViolation) {
  // 边界值必须合法（**含**上限）：Table 23 的 4、Table 25 的 3、Table 27 的 1。
  // 少了这条，把判据写成 `param >= param_max` 的差一错误不会被发现。
  p_.level = Level::UH;
  rebuild(WatchdogLimits{});

  ChanA a = legal_get(0x1000, 2, /*src=*/0);
  a.opcode = OpA::ArithmeticData;
  a.param  = 4;
  fire_a(a);

  ChanA l = legal_get(0x1000, 2, /*src=*/1);
  l.opcode = OpA::LogicalData;
  l.param  = 3;
  fire_a(l);

  ChanA h = legal_get(0x1000, 2, /*src=*/2);
  h.opcode = OpA::Intent;
  h.param  = 1;
  fire_a(h);

  EXPECT_EQ(nviol(), 0u);
}
