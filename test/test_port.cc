#include <gtest/gtest.h>

#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

TEST(Port, DefaultsAreQuiescent) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  EXPECT_FALSE(out.valid);   // §3.2.2：reset 期间 valid 必须为 LOW
  EXPECT_FALSE(in.ready);
  EXPECT_EQ(out.ready, nullptr);
  EXPECT_EQ(in.sig, nullptr);
  EXPECT_EQ(in.valid, nullptr);
}

TEST(Port, BindWiresSignalValidAndReady) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  bind(out, in);

  ASSERT_NE(in.sig, nullptr);
  ASSERT_NE(in.valid, nullptr);
  ASSERT_NE(out.ready, nullptr);

  out.sig.address = 0xDEADBEEFull;
  out.sig.opcode  = OpA::PutFullData;
  out.valid       = true;

  EXPECT_EQ(in.sig->address, 0xDEADBEEFull);
  EXPECT_EQ(in.sig->opcode, OpA::PutFullData);
  EXPECT_TRUE(*in.valid);
}

TEST(Port, FireRequiresBothValidAndReady) {
  OutPort<ChanD> out;
  InPort<ChanD>  in;
  bind(out, in);

  out.valid = false;  in.ready = false;
  EXPECT_FALSE(out.fire());
  EXPECT_FALSE(in.fire());

  out.valid = true;   in.ready = false;   // 被拒
  EXPECT_FALSE(out.fire());
  EXPECT_FALSE(in.fire());

  out.valid = false;  in.ready = true;    // 无消息
  EXPECT_FALSE(out.fire());
  EXPECT_FALSE(in.fire());

  out.valid = true;   in.ready = true;    // §4：唯有同时为高才算交换
  EXPECT_TRUE(out.fire());
  EXPECT_TRUE(in.fire());
}

#ifndef NDEBUG
// 未 bind 的端口调用 fire() 会解引用空指针。assert 把它从一次无信息的段错误
// 变成具名诊断。InPort 更容易踩：valid 是第一个操作数，没有 && 短路可依赖。
TEST(PortDeathTest, FireOnUnboundPortAborts) {
  {
    OutPort<ChanA> out;
    out.valid = true;  // 必须先拉高，否则 && 短路会跳过对 ready 的解引用
    EXPECT_DEATH(out.fire(), "unbound port");
  }
  {
    InPort<ChanA> in;
    EXPECT_DEATH(in.fire(), "unbound port");
  }
}
#endif  // NDEBUG

TEST(Port, ReadyIsVisibleToSenderThroughPointer) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  bind(out, in);

  in.ready = true;
  EXPECT_TRUE(*out.ready);
  in.ready = false;
  EXPECT_FALSE(*out.ready);
}
