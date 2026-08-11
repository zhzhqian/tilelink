#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace tl {

// 周期行的全量累积器。**testbench-only**：两个 DUT 类不得引用（同 ReadyPattern 的约定）。
//
// 终端与文件的深度刻意不同：终端只打尾部若干行免得刷屏，文件留全量——32 拍窗口在跑
// 几百拍才失败的用例上几乎必然只剩空闲态（设计文档 §1 有实例：一条第 611 拍失败的用例，
// 终端打出的 580-611 全是空闲态）。
//
// tail() 的 n 由调用方传，本头文件**不** include monitor.h：这个类只管字符串的累积与
// 切片，不该知道 TlMonitor 的存在。传 kWaveTail 是 fixture 的事。
class WaveLog {
 public:
  void clear() { lines_.clear(); }
  // 行内**不带**结尾 '\n'——由 tail() / all() 逐行补。注意 TlMonitor 那侧的
  // waveform_full() 产出的是已带 '\n' 的整块，它不走这里，别照着它接新 producer。
  void push(std::string line) { lines_.push_back(std::move(line)); }

  // 最后 n 行，每行末尾补 '\n'；不足 n 行则返回全部（不越界）。n == 0 返回空串。
  std::string tail(size_t n) const;
  std::string all() const;

  size_t size() const { return lines_.size(); }
  bool empty() const { return lines_.empty(); }

 private:
  std::vector<std::string> lines_;
};

// 波形文件的一个段：标题 + 正文。
struct WaveSection {
  std::string title;
  std::string body;
};

// TL_WAVE 的三档策略。
enum class WavePolicy {
  FailureOnly,  // 默认：只在 HasFailure() 时写
  All,          // TL_WAVE=all：每个测试都写（拿绿的当 diff 基线）
  Off,          // TL_WAVE=off：一份不写
};

// 读 TL_WAVE。**刻意不缓存**解析结果：单测要能在同一进程内切换策略。
// 无法识别的值按 FailureOnly 处理——拼错 TL_WAVE=alll 时退化成默认行为，比让 407 个
// 测试全部 abort 好。
WavePolicy wave_policy();

// failed 传 ::testing::Test::HasFailure() 的结果。
//
// 调用方应当先问这个函数、为真才组装 sections：TL_WAVE=off 下几百拍的 snprintf
// 一次都不该跑。
bool wave_should_write(bool failed);

}  // namespace tl
