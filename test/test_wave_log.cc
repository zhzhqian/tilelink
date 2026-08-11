// tb/wave_log 的单测。这个组件是 testbench 的报告基础设施，它自己坏了会让所有
// 失败报告静默失效，故负向路径也要覆盖。
#include <gtest/gtest.h>

#include <string>

#include "wave_log.h"

using namespace tl;

TEST(WaveLogTest, EmptyLogYieldsEmptyStrings) {
  WaveLog w;
  EXPECT_TRUE(w.empty());
  EXPECT_EQ(w.size(), 0u);
  EXPECT_EQ(w.tail(10), "");
  EXPECT_EQ(w.all(), "");
}

TEST(WaveLogTest, AllReturnsEveryLineInOrder) {
  WaveLog w;
  w.push("a");
  w.push("b");
  w.push("c");
  EXPECT_EQ(w.size(), 3u);
  EXPECT_EQ(w.all(), "a\nb\nc\n");
}

TEST(WaveLogTest, TailClampsToAvailableLines) {
  WaveLog w;
  w.push("a");
  w.push("b");
  w.push("c");
  EXPECT_EQ(w.tail(2), "b\nc\n");   // 取尾部
  EXPECT_EQ(w.tail(3), "a\nb\nc\n");
  EXPECT_EQ(w.tail(99), "a\nb\nc\n");  // 不足 n 则全部，不越界
  EXPECT_EQ(w.tail(0), "");
}

TEST(WaveLogTest, ClearResetsToEmpty) {
  WaveLog w;
  w.push("a");
  w.clear();
  EXPECT_TRUE(w.empty());
  EXPECT_EQ(w.all(), "");
}
