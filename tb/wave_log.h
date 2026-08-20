#pragma once

#include <cstddef>
#include <functional>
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
//
// title / body 同型相邻，位置初始化写反不会有编译期诊断（会静默把整块正文当标题
// 输出）。新增字段一律追加到末尾——同 WatchdogLimits / ReadyPattern / Rsp 的约定。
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

// 写 <dir>/wave_<Suite>.<Test>.txt，返回写入路径；空串 = 没写。三种情况会没写：
// 策略是 Off、全部 body 为空、目录或文件创建失败（后者会 ADD_FAILURE——报告基础
// 设施自己坏了应当响亮）。
//
// dir 默认编译期注入的 TL_WAVE_DIR_DEFAULT（= ${CMAKE_BINARY_DIR}/wave），
// TL_WAVE_DIR 环境变量可覆盖。
//
// **只能在 TearDown() 里调用。** 测试名取自 gtest 的 current_test_info()，而 fixture
// 析构函数里那个指针已经是 null——挪进析构函数会静默拿到空文件名。本函数用 assert
// 守这个前提，而不是静默退化。
std::string wave_write(const std::vector<WaveSection>& sections);

// wave_write + 终端回显路径。fixture 用这个，不要直接用 wave_write：
// **终端必须回显路径**，否则文件写了也没人知道在哪，整个功能等于没做。
void dump_wave(const std::vector<WaveSection>& sections);

// ---------------------------------------------------------------------------
// 崩溃波形
// ---------------------------------------------------------------------------
//
// 上面那一整套都挂在 fixture 的 TearDown() 上。而 `assert()` 会调 abort()、空指针
// 解引用会发 SIGSEGV，两者都让进程当场死：gtest 不会调 TearDown()、栈上对象不
// 析构、std::cout 攒下的输出连 flush 都没有。于是**最需要波形的那类失败**
// （ctest 报 "Subprocess aborted" 或 SEGFAULT）恰好一份波形都没有，只能靠 gdb。
//
// 这几个函数补上那条路径：fixture 把「怎么组装波形段」注册进来，信号处理器在
// 进程死之前把它写盘。
//
//   fixture build() 末尾：  wave_arm_crash_dump([this] { return <sections>; });
//   fixture TearDown() 开头：wave_disarm_crash_dump();
//
// 不需要自定义 main()：处理器在第一次 arm 时惰性安装（幂等）。没 arm 过就没有可
// 转储的东西，也就不需要处理器。
//
// 三个刻意的取向：
//
//  1. **落盘后原样重抛信号**，恢复 SIG_DFL 再 raise。转储是附加诊断，绝不能把
//     崩溃吞掉——ctest 必须照旧看到 "Subprocess aborted"，否则一次 abort 会伪装
//     成通过，那正是本仓库最反对的静默假绿。
//  2. 文件名带 `.crash` 后缀（wave_<Suite>.<Test>.crash.txt），不覆盖正常波形。
//     一次崩溃留下的两份文件语义不同：正常那份可能是上一次跑绿时留的。
//  3. **严格来说不是 async-signal-safe**：组装波形要拼字符串、要 new。这是刻意
//     的取舍——进程已经在崩溃路径上，拿到诊断比信号安全更值钱，取向同本仓库
//     「宁可响亮崩掉」。处理器自带重入保护，handler 里再崩会直接放行到默认处置。
//
// 遵循 TL_WAVE：off 时不写（判据就是 wave_should_write(true)，崩溃算失败），
// 但会往 stderr 说一句为什么没写——否则「off 生效」和「转储坏了」分不开。
using WaveSectionProducer = std::function<std::vector<WaveSection>()>;
void wave_arm_crash_dump(WaveSectionProducer producer);

// 幂等；未 arm 时调用是空操作。TearDown() 里必须调：fixture 一析构，producer
// 捕获的 this 就悬空了，留着它等于给下一个崩溃准备一次 use-after-free。
void wave_disarm_crash_dump();

}  // namespace tl
