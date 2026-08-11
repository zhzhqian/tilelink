#include "wave_log.h"

#include <gtest/gtest.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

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

  size_t total = 0;
  for (const WaveSection& s : sections) total += s.body.size();
  if (total == 0) return {};  // 没跑过周期：不产生空文件

  const std::string dir = wave_dir();
  std::error_code   ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    ADD_FAILURE() << "无法创建波形目录 " << dir << ": " << ec.message();
    return {};
  }

  const std::string name =
      sanitize(std::string(info->test_suite_name()) + "." + info->name());
  const std::string path = dir + "/wave_" + name + ".txt";
  std::ofstream     f(path, std::ios::trunc);
  if (!f) {
    ADD_FAILURE() << "无法写波形文件 " << path;
    return {};
  }

  f << "# " << info->test_suite_name() << "." << info->name() << "\n\n";
  for (const WaveSection& s : sections) {
    if (s.body.empty()) continue;  // 不留孤零零的标题
    f << "=== " << s.title << " ===\n" << s.body << "\n";
  }

  // ~ofstream 会吞掉 flush/close 的错误：磁盘满时文件被截断，却照样返回路径、
  // 照样打印「波形已保存」。显式 close 并复查，让它响亮地失败。
  f.close();
  if (!f) {
    ADD_FAILURE() << "波形文件写入未完成（磁盘满？）: " << path;
    return {};
  }
  return path;
}

void dump_wave(const std::vector<WaveSection>& sections) {
  const std::string p = wave_write(sections);
  if (!p.empty()) std::cout << "波形已保存: " << p << "\n";
}

}  // namespace tl
