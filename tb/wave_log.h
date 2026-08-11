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
  void push(std::string line) { lines_.push_back(std::move(line)); }

  // 最后 n 行，每行末尾补 '\n'；不足 n 行则返回全部（不越界）。n == 0 返回空串。
  std::string tail(size_t n) const;
  std::string all() const;

  size_t size() const { return lines_.size(); }
  bool empty() const { return lines_.empty(); }

 private:
  std::vector<std::string> lines_;
};

}  // namespace tl
