#include "wave_log.h"

#include <gtest/gtest.h>

#include <unistd.h>  // write(2)：崩溃处理器里唯一能信的输出手段

// 是否在 ASan 下编译。必须写成嵌套 #if：`defined(__has_feature) &&
// __has_feature(...)` 在 GCC 上不能通过——`#if` 不做短路，GCC 没有
// __has_feature，于是它被当成未定义标识符后跟 '('，直接报
// "missing binary operator before token"。
#if defined(__SANITIZE_ADDRESS__)
#  define TL_WAVE_UNDER_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define TL_WAVE_UNDER_ASAN 1
#  endif
#endif
#ifndef TL_WAVE_UNDER_ASAN
#  define TL_WAVE_UNDER_ASAN 0
#endif

#include <cassert>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <utility>

namespace tl {

std::string WaveLog::tail(size_t n) const {
  const size_t begin = lines_.size() > n ? lines_.size() - n : 0;
  std::string s;
  for (size_t i = begin; i < lines_.size(); ++i) {
    s += lines_[i];
    s += '\n';
  }
  return s;
}

std::string WaveLog::all() const { return tail(lines_.size()); }

WavePolicy wave_policy() {
  const char* env = std::getenv("TL_WAVE");
  if (env == nullptr) return WavePolicy::FailureOnly;
  const std::string v = env;
  if (v == "all") return WavePolicy::All;
  if (v == "off") return WavePolicy::Off;
  return WavePolicy::FailureOnly;
}

bool wave_should_write(bool failed) {
  switch (wave_policy()) {
    case WavePolicy::Off:         return false;
    case WavePolicy::All:         return true;
    case WavePolicy::FailureOnly: return failed;
  }
  return failed;  // 不可达；-Wswitch 已覆盖全部枚举，这行只为闭合返回路径
}

namespace {

// 文件名净化。gtest 的参数化测试名含 '/'，而本项目**确实有** 6 个 TEST_P 套件
// （test_ops.cc、test_backpressure.cc），名字形如
// SeedAndPercent/MasterUnderRandomAStallTest.AllTransactionsCompleteUnderRandomStall/0，
// 带两个 '/'。不净化就会被当成路径分隔符，写进不存在的子目录从而整份丢失。
std::string sanitize(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    out += ok ? c : '_';
  }
  return out;
}

std::string wave_dir() {
  if (const char* env = std::getenv("TL_WAVE_DIR")) {
    if (*env != '\0') return env;
  }
  return TL_WAVE_DIR_DEFAULT;
}

// 纯落盘。**刻意不碰 gtest**：崩溃处理器要复用它，而那条路径上不能调
// ADD_FAILURE（gtest 会去改它自己的结果状态并可能分配），也不能问
// current_test_info()。失败原因经 err 回传，由调用方决定怎么报。
//
// raw_name 是未净化的 "<Suite>.<Test>"（崩溃路径会再接 ".crash"）。
std::string write_sections(const std::string&              raw_name,
                           const std::vector<WaveSection>& sections,
                           std::string*                    err) {
  size_t total = 0;
  for (const WaveSection& s : sections) total += s.body.size();
  if (total == 0) return {};  // 没跑过周期：不产生空文件

  const std::string dir = wave_dir();
  std::error_code   ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    if (err) *err = "无法创建波形目录 " + dir + ": " + ec.message();
    return {};
  }

  const std::string path = dir + "/wave_" + sanitize(raw_name) + ".txt";
  std::ofstream     f(path, std::ios::trunc);
  if (!f) {
    if (err) *err = "无法写波形文件 " + path;
    return {};
  }

  f << "# " << raw_name << "\n\n";
  for (const WaveSection& s : sections) {
    if (s.body.empty()) continue;  // 不留孤零零的标题
    f << "=== " << s.title << " ===\n" << s.body << "\n";
  }

  // ~ofstream 会吞掉 flush/close 的错误：磁盘满时文件被截断，却照样返回路径、
  // 照样打印「波形已保存」。显式 close 并复查，让它响亮地失败。
  f.close();
  if (!f) {
    if (err) *err = "波形文件写入未完成（磁盘满？）: " + path;
    return {};
  }
  return path;
}

}  // namespace

std::string wave_write(const std::vector<WaveSection>& sections) {
  // off 时直接短路。调用方本应先问 wave_should_write()——那是为了跳过昂贵的字符串
  // 组装，仍然要做——但那个不变量分散在 7 个 fixture 的 TearDown 里，漏包一个不会
  // 有任何报错，唯一的守卫是一条人工 shell 检查。这里再兜一道，让「off 一份不写」
  // 成为本函数的结构性保证而不是调用约定。
  if (wave_policy() == WavePolicy::Off) return {};

  const ::testing::TestInfo* info =
      ::testing::UnitTest::GetInstance()->current_test_info();
  // 见头注：只能从 TearDown() 调。fixture 析构函数里这个指针是 null，静默退化会
  // 产出一堆名为 wave_. 的文件，那种失败模式远比 abort 难查。
  assert(info != nullptr &&
         "wave_write() called outside a running test; call it from TearDown()");

  const std::string raw_name =
      std::string(info->test_suite_name()) + "." + info->name();
  std::string       err;
  const std::string path = write_sections(raw_name, sections, &err);
  // 报告基础设施自己坏了应当响亮。这一步留在 wave_write 而不是 write_sections
  // 里，是因为崩溃处理器复用后者时不能调 ADD_FAILURE。
  if (!err.empty()) ADD_FAILURE() << err;
  return path;
}

void dump_wave(const std::vector<WaveSection>& sections) {
  const std::string p = wave_write(sections);
  if (!p.empty()) std::cout << "波形已保存: " << p << "\n";
}

// ---------------------------------------------------------------------------
// 崩溃波形（设计取向见 wave_log.h 的头注）
// ---------------------------------------------------------------------------

namespace {

WaveSectionProducer g_producer;
// 测试名在 arm 时抓好。处理器里**不**问 gtest：current_test_info() 在崩溃路径上
// 未必还可信，而且这样处理器对 gtest 零依赖。
std::string g_test_name;
// 重入保护。用 volatile sig_atomic_t 而非 bool：这是唯一被处理器与正常流程共享
// 的标志，标准只保证这个类型的读改写在信号语境下有意义。
volatile std::sig_atomic_t g_in_handler = 0;

// 只用 write(2)：崩溃路径上 iostream 的内部状态不可信，而且它的缓冲很可能永远
// 等不到 flush（进程马上被信号杀掉）。stderr 无缓冲，直写 fd 2 最稳。
void emit(const std::string& s) {
  const ssize_t n = ::write(2, s.data(), s.size());
  (void)n;  // 崩溃路径上写失败没有补救手段，也不值得再报一次
}

void crash_dump_handler(int sig) {
  // 处理器里再崩（producer 自己解引用了野指针、或落盘时又踩一次）就直接放行到
  // 默认处置，否则会在同一个信号上无限递归，把真正的崩因埋掉。
  if (g_in_handler) {
    std::signal(sig, SIG_DFL);
    std::raise(sig);
    return;
  }
  g_in_handler = 1;

  if (g_producer) {
    // 崩溃算一次失败，所以判据是 wave_should_write(true)：All 与 FailureOnly
    // 都写，只有 TL_WAVE=off 不写。off 时也要说一句，否则「off 生效」与
    // 「转储坏了」在现象上完全一样。
    if (wave_should_write(/*failed=*/true)) {
      std::string       err;
      const std::string path =
          write_sections(g_test_name + ".crash", g_producer(), &err);
      if (!path.empty())
        emit("\n崩溃波形已保存: " + path + "\n");
      else if (!err.empty())
        emit("\n崩溃波形落盘失败: " + err + "\n");
      else
        emit("\n崩溃波形为空（该用例还没跑过任何周期）\n");
    } else {
      emit("\n崩溃波形未落盘：TL_WAVE=off。取消该变量后重跑可拿到波形。\n");
    }
  }

  // 原样重抛：转储只是附加诊断，绝不能把崩溃吞掉。ctest 必须照旧看到
  // "Subprocess aborted" / SEGFAULT，否则一次 abort 会伪装成通过。
  std::signal(sig, SIG_DFL);
  std::raise(sig);
}

}  // namespace

void wave_arm_crash_dump(WaveSectionProducer producer) {
  // 惰性安装、只装一次。这样不必替换 gtest 自带的 main（test/*.cc 是 GLOB 进
  // tl_tests 的，再加一个 main 会与 gtest_main 撞符号）。
  static const bool installed = [] {
    // SIGABRT 覆盖 assert()。ASan **不**接管这个信号（它自己出错时走 _exit），
    // 所以两者不打架，sanitizer 构建下 assert 一样有崩溃波形。
    std::signal(SIGABRT, crash_dump_handler);

    // 内存类信号只在非 sanitizer 构建下接管。
    //
    // ASan 自己装了 SIGSEGV 处理器，那份报告（精确的越界地址、分配栈、释放栈）
    // 比一张波形有用得多。在这里 std::signal() 会把它顶掉，重抛时又只剩
    // SIG_DFL —— 净效果是拿一份波形换掉了本项目最值钱的诊断工具，而
    // CLAUDE.md 明写着「sanitizer 构建必须一起跑，它不是可选项」。
#if !TL_WAVE_UNDER_ASAN
    std::signal(SIGSEGV, crash_dump_handler);
    std::signal(SIGBUS, crash_dump_handler);
    std::signal(SIGFPE, crash_dump_handler);
#endif
    return true;
  }();
  (void)installed;

  g_in_handler = 0;  // 同一进程内跑几百个用例，上一个崩过不该让后面的失去转储
  g_producer   = std::move(producer);

  const ::testing::TestInfo* info =
      ::testing::UnitTest::GetInstance()->current_test_info();
  // fixture 的 build() 是从用例体里调的，这个指针必然非空。为空说明有人在
  // TearDown 之后或全局初始化期 arm，那时名字会退化成 "unknown"——宁可 assert。
  assert(info != nullptr && "wave_arm_crash_dump() must be called from a test");
  g_test_name = std::string(info->test_suite_name()) + "." + info->name();
}

void wave_disarm_crash_dump() {
  g_producer = nullptr;  // 释放对 fixture this 的捕获，见头注
  g_test_name.clear();
}

}  // namespace tl
