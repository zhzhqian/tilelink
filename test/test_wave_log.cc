// tb/wave_log 的单测。这个组件是 testbench 的报告基础设施，它自己坏了会让所有
// 失败报告静默失效，故负向路径也要覆盖。
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>  // ::getpid()，POSIX 而非标准库，单独一组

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

namespace {

// setenv 会污染后续测试：残留的 TL_WAVE=all 会让后面 400 个测试全写文件。用 RAII
// 在析构里恢复原值，包括「原本未设置」这种情况。
//
// 放匿名 namespace：tl_tests 把全部 test/*.cc 链成一个二进制，EnvGuard 这个名字太好
// 猜，将来另一个 TU 定义同名文件作用域类就是 ODR 违规（ill-formed NDR，可能静默出错）。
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
      ::setenv(name_.c_str(), old_.c_str(), 1);
    } else {
      ::unsetenv(name_.c_str());
    }
  }
  EnvGuard(const EnvGuard&) = delete;
  EnvGuard& operator=(const EnvGuard&) = delete;

 private:
  // 存拷贝而非 const char*：析构里要解引用，EnvGuard g(s.c_str(), ...) 会变成作用域
  // 退出时的 heap-use-after-free，而 ASan 把这种报告指到析构函数里格外难查。
  // value 不需要拷贝——setenv 当场就复制了。
  std::string name_;
  bool        had_ = false;
  std::string old_;
};

}  // namespace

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

namespace {

// 读整个文件。测试专用小工具。
std::string slurp(const std::string& path) {
  std::ifstream f(path);
  return std::string(std::istreambuf_iterator<char>(f),
                     std::istreambuf_iterator<char>());
}

// 每条落盘测试用自己的临时目录，互不干扰，析构时清理。
//
// 两处刻意的选择：
//   * 路径带 pid——固定路径会让并行跑的两个 tl_tests（普通构建与 sanitizer 构建）
//     互删对方的文件，表现为随机红
//   * 一律用 error_code 重载，绝不用会抛的那个——析构函数隐式 noexcept，一次
//     filesystem_error 就会 std::terminate 掉整个测试二进制。/tmp 是 sticky 的，
//     在共享机器上删到别人的目录就会抛
class TempWaveDir {
 public:
  explicit TempWaveDir(const char* tag)
      : dir_((std::filesystem::temp_directory_path() /
              ("tl_wave_test_" + std::string(tag) + "_" +
               std::to_string(::getpid())))
                 .string()),
        guard_("TL_WAVE_DIR", dir_.c_str()) {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  ~TempWaveDir() {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  const std::string& dir() const { return dir_; }

 private:
  std::string dir_;
  EnvGuard    guard_;
};

}  // namespace

TEST(WaveWriteTest, WritesSectionsAndReturnsPath) {
  TempWaveDir tmp("write");
  EnvGuard    pol("TL_WAVE", "all");

  const std::string p = wave_write({{"紧凑图", "  0  L0:10/00\n"},
                                    {"L0 完整信号图", "cycle a_val\n"}});
  ASSERT_FALSE(p.empty());
  EXPECT_TRUE(std::filesystem::exists(p));
  // 文件名带 suite 与 test 名，便于在几百份产物里定位
  EXPECT_NE(p.find("WaveWriteTest"), std::string::npos);
  EXPECT_NE(p.find("WritesSectionsAndReturnsPath"), std::string::npos);

  const std::string body = slurp(p);
  EXPECT_NE(body.find("=== 紧凑图 ==="), std::string::npos);
  EXPECT_NE(body.find("=== L0 完整信号图 ==="), std::string::npos);
  EXPECT_NE(body.find("L0:10/00"), std::string::npos);

  // 段序是「先全局后细节」，design §4/§10 靠它：紧凑图定位到第几拍不对，再翻
  // 对应 link 的完整信号图。上面两条 find != npos 在任意顺序下都通过，钉不住这个。
  EXPECT_EQ(body.find("# WaveWriteTest"), 0u);
  EXPECT_LT(body.find("=== 紧凑图 ==="), body.find("=== L0 完整信号图 ==="));

  // 重跑必须覆盖而不是追加——跨版本 diff 是这个功能的主要动机，万一哪天误用了
  // std::ios::app，文件会越跑越长而没人察觉。
  const std::string p2 = wave_write({{"紧凑图", "  0  L0:10/00\n"},
                                     {"L0 完整信号图", "cycle a_val\n"}});
  EXPECT_EQ(p2, p);
  EXPECT_EQ(slurp(p2), body);
}

// 一份都没跑过周期时不该产生空文件——几百个空文件会把真正有内容的埋掉。
TEST(WaveWriteTest, AllEmptyBodiesWritesNothing) {
  TempWaveDir tmp("empty");
  EnvGuard    pol("TL_WAVE", "all");

  EXPECT_EQ(wave_write({{"紧凑图", ""}}), "");
  EXPECT_EQ(wave_write({}), "");
  EXPECT_FALSE(std::filesystem::exists(tmp.dir()));
}

// 空 body 的段被跳过，不留下一个孤零零的标题。
TEST(WaveWriteTest, EmptySectionsAreSkipped) {
  TempWaveDir tmp("skip");
  EnvGuard    pol("TL_WAVE", "all");

  const std::string p = wave_write({{"有内容", "x\n"}, {"没内容", ""}});
  ASSERT_FALSE(p.empty());
  const std::string body = slurp(p);
  EXPECT_NE(body.find("=== 有内容 ==="), std::string::npos);
  EXPECT_EQ(body.find("=== 没内容 ==="), std::string::npos);
}

// off 下一份都不写。这一条把「off 不产文件」从 7 处 fixture 调用点的约定变成
// wave_write 自己的保证——将来谁漏包一个 if (wave_should_write(...))，off 不会
// 静默失效。同时它让上面三条里的 EnvGuard pol("TL_WAVE","all") 变成真正起作用的
// setup（否则那几行是死代码，还会让人误以为 wave_write 本来就不看策略）。
TEST(WaveWriteTest, OffPolicyWritesNothing) {
  TempWaveDir tmp("off");
  EnvGuard    pol("TL_WAVE", "off");

  EXPECT_EQ(wave_write({{"有内容", "x\n"}}), "");
  EXPECT_FALSE(std::filesystem::exists(tmp.dir()));
}
