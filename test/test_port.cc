#include <gtest/gtest.h>

#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

// 握手的记录方式是**接收侧落锁、发送侧轮询并清除**，不是发送侧自己算：
//
//   接收侧每周期调 InPort::fire()  -> 返回 *valid && ready，为真时把对侧的
//                                     OutPort::fired 置位（跨端口的副作用）
//   发送侧稍后调 OutPort::has_fired() 得知上一次握手成立，再调 clear_fire()
//                                     退休该 beat（同时清 fired 与 valid）
//
// 这个形状是为单相 tick 模型服务的：slave 处于组合侧、当拍就能 fire()，
// 而 master 处于寄存侧、下一拍才看到 has_fired()。
//
// 关键差别在于 fired 是**锁存**的，不是 valid && ready 的组合函数——
// 它会一直保持到 clear_fire()，即便 valid/ready 早已落下。下面的
// FiredIsLatchedUntilCleared 专门钉这一条。
//
// 本文件是**全仓库唯一**直接读写端口裸成员的地方，而且只在两处这么做：
// DefaultsAreQuiescent 与 BindWiresSignalValidReadyAndFired —— 它们要断言的
// 恰恰是那四根指针本身的接线状态，用 is_bound() 表达不出"每一根都为空"
// （is_bound() 只看其中一根）。其余用例一律走访问器，与 tb/ 和 src/ 保持一致。

TEST(Port, DefaultsAreQuiescent) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  EXPECT_FALSE(out.is_valid());  // §3.2.2：reset 期间 valid 必须为 LOW
  EXPECT_FALSE(out.has_fired());
  EXPECT_FALSE(in.is_ready());
  EXPECT_FALSE(out.is_bound());
  EXPECT_FALSE(in.is_bound());
  // 逐根检查：is_bound() 只看一根，漏接其余任意一根都是 bind() 的 bug
  EXPECT_EQ(out.ready, nullptr);
  EXPECT_EQ(in.sig, nullptr);
  EXPECT_EQ(in.valid, nullptr);
  EXPECT_EQ(in.fired, nullptr);
}

TEST(Port, BindWiresSignalValidReadyAndFired) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  bind(out, in);

  ASSERT_NE(in.sig, nullptr);
  ASSERT_NE(in.valid, nullptr);
  ASSERT_NE(out.ready, nullptr);
  ASSERT_NE(in.fired, nullptr);
  EXPECT_TRUE(out.is_bound());
  EXPECT_TRUE(in.is_bound());
  // fired 必须指向发送侧那一个标志位，否则两侧看到的握手结果会不一致
  EXPECT_EQ(in.fired, &out.fired);

  out.signal().address = 0xDEADBEEFull;
  out.signal().opcode  = OpA::PutFullData;
  out.set_valid();

  EXPECT_EQ(in.get_signal().address, 0xDEADBEEFull);
  EXPECT_EQ(in.get_signal().opcode, OpA::PutFullData);
  EXPECT_TRUE(in.is_valid());
}

TEST(Port, FireRequiresBothValidAndReady) {
  // §4："Only when both ready and valid are raised concurrently is the
  // content of the beat considered exchanged."
  OutPort<ChanD> out;
  InPort<ChanD>  in;
  bind(out, in);

  out.unset_valid();  in.unset_ready();
  EXPECT_FALSE(in.fire());
  EXPECT_FALSE(out.has_fired());

  out.set_valid();    in.unset_ready();  // 被拒
  EXPECT_FALSE(in.fire());
  EXPECT_FALSE(out.has_fired());

  out.unset_valid();  in.set_ready();    // 无消息
  EXPECT_FALSE(in.fire());
  EXPECT_FALSE(out.has_fired());

  out.set_valid();    in.set_ready();    // 唯有同时为高才算交换
  EXPECT_TRUE(in.fire());
  EXPECT_TRUE(out.has_fired());
  EXPECT_TRUE(in.has_fired());           // 两侧读的是同一个标志位
}

TEST(Port, FiredIsLatchedUntilCleared) {
  // fired 是锁存的，不是 valid && ready 的组合函数。这正是新接口与旧
  // fire() 的本质差别：发送侧处于寄存侧，要到**下一拍**才来查，
  // 那时 valid/ready 可能早已落下——若不锁存，握手就丢了。
  OutPort<ChanD> out;
  InPort<ChanD>  in;
  bind(out, in);

  out.set_valid();  in.set_ready();
  ASSERT_TRUE(in.fire());
  ASSERT_TRUE(out.has_fired());

  in.unset_ready();  // 两侧信号都落下
  EXPECT_TRUE(out.has_fired()) << "fired 不应随 ready 落下而消失";
  out.unset_valid();
  EXPECT_TRUE(out.has_fired()) << "fired 不应随 valid 落下而消失";

  // 再调 fire()（此时不成立）也不该把已锁存的结果抹掉
  EXPECT_FALSE(in.fire());
  EXPECT_TRUE(out.has_fired()) << "一次失败的 fire() 不该清掉已锁存的握手";
}

TEST(Port, ClearFireRetiresTheBeat) {
  OutPort<ChanD> out;
  InPort<ChanD>  in;
  bind(out, in);

  out.set_valid();  in.set_ready();
  ASSERT_TRUE(in.fire());
  ASSERT_TRUE(out.has_fired());

  out.clear_fire();
  EXPECT_FALSE(out.has_fired());
  EXPECT_FALSE(in.has_fired());
  // clear_fire() 同时撤下 valid：beat 已被接受，不该继续 present
  EXPECT_FALSE(out.is_valid()) << "clear_fire() 应当一并撤下 valid";
}

TEST(Port, ConsecutiveHandshakesEachNeedAClear) {
  // 发送侧不清就再发，第二次握手会与第一次混淆——has_fired() 分不出
  // "上一拍那次" 和 "这一拍这次"。这条固化「每次握手后必须 clear_fire()」。
  OutPort<ChanD> out;
  InPort<ChanD>  in;
  bind(out, in);

  for (int i = 0; i < 3; ++i) {
    out.signal().source = static_cast<uint32_t>(i);
    out.set_valid();
    in.set_ready();
    ASSERT_TRUE(in.fire()) << "第 " << i << " 次";
    ASSERT_TRUE(out.has_fired()) << "第 " << i << " 次";
    EXPECT_EQ(in.get_signal().source, static_cast<uint32_t>(i));
    out.clear_fire();
    ASSERT_FALSE(out.has_fired()) << "第 " << i << " 次清除后";
  }
}

TEST(Port, ReadyIsVisibleToSenderThroughPointer) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  bind(out, in);

  in.set_ready();
  EXPECT_TRUE(out.is_ready());
  in.unset_ready();
  EXPECT_FALSE(out.is_ready());
}

#ifndef NDEBUG
// 未 bind 的 InPort 调 fire() 会解引用空指针。assert 把它从一次无信息的段错误
// 变成具名诊断。
//
// 注意本组在 -DNDEBUG（Release / RelWithDebInfo）下会整体消失，assert 也一并
// 失效——那正是本项目坚持用 Debug 构建的原因：这里的 assert 不是可有可无的
// 调试辅助，而是把静默假绿变成响亮崩溃的主要手段。
TEST(PortDeathTest, FireOnUnboundPortAborts) {
  InPort<ChanA> in;
  EXPECT_DEATH(in.fire(), "unbound port");
}
#endif  // NDEBUG
