// tb/wave_log 的单测。这个组件是 testbench 的报告基础设施，它自己坏了会让所有
// 失败报告静默失效，故负向路径也要覆盖。
#include <gtest/gtest.h>

#include <cstdlib>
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

// setenv 会污染后续测试：残留的 TL_WAVE=all 会让后面 400 个测试全写文件。用 RAII
// 在析构里恢复原值，包括「原本未设置」这种情况。
class EnvGuard {
 public:
  EnvGuard(const char* name, const char* value) : name_(name) {
    if (const char* old = std::getenv(name)) {
      had_ = true;
      old_ = old;
    }
    if (value != nullptr) {
      ::setenv(name, value, 1);
    } else {
      ::unsetenv(name);
    }
  }
  ~EnvGuard() {
    if (had_) {
      ::setenv(name_, old_.c_str(), 1);
    } else {
      ::unsetenv(name_);
    }
  }
  EnvGuard(const EnvGuard&) = delete;
  EnvGuard& operator=(const EnvGuard&) = delete;

 private:
  const char* name_;
  bool        had_ = false;
  std::string old_;
};

TEST(WavePolicyTest, UnsetMeansFailureOnly) {
  EnvGuard g("TL_WAVE", nullptr);
  EXPECT_EQ(wave_policy(), WavePolicy::FailureOnly);
  EXPECT_TRUE(wave_should_write(/*failed=*/true));
  EXPECT_FALSE(wave_should_write(/*failed=*/false));
}

TEST(WavePolicyTest, AllWritesRegardlessOfFailure) {
  EnvGuard g("TL_WAVE", "all");
  EXPECT_EQ(wave_policy(), WavePolicy::All);
  EXPECT_TRUE(wave_should_write(true));
  EXPECT_TRUE(wave_should_write(false));
}

TEST(WavePolicyTest, OffNeverWrites) {
  EnvGuard g("TL_WAVE", "off");
  EXPECT_EQ(wave_policy(), WavePolicy::Off);
  EXPECT_FALSE(wave_should_write(true));
  EXPECT_FALSE(wave_should_write(false));
}

// 拼错的值退化成默认行为，而不是 abort：让 407 个测试因为一个 typo 全崩太蠢。
TEST(WavePolicyTest, UnrecognizedValueDegradesToFailureOnly) {
  EnvGuard g("TL_WAVE", "alll");
  EXPECT_EQ(wave_policy(), WavePolicy::FailureOnly);
  EXPECT_TRUE(wave_should_write(true));
  EXPECT_FALSE(wave_should_write(false));
}

TEST(WavePolicyTest, EmptyValueDegradesToFailureOnly) {
  EnvGuard g("TL_WAVE", "");
  EXPECT_EQ(wave_policy(), WavePolicy::FailureOnly);
}

// 策略不缓存：同一进程内切换必须立即生效，否则上面几条测试彼此干扰。
TEST(WavePolicyTest, PolicyIsNotCachedAcrossChanges) {
  {
    EnvGuard g("TL_WAVE", "off");
    EXPECT_EQ(wave_policy(), WavePolicy::Off);
  }
  EnvGuard g("TL_WAVE", "all");
  EXPECT_EQ(wave_policy(), WavePolicy::All);
}
