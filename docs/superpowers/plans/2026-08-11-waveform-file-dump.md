# 波形全量落盘 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 把周期波形按全量历史写进文件（默认仅失败时），终端输出保持不变，供调试翻阅与跨版本 `diff`。

**Architecture:** 新增 `tb/wave_log.{h,cc}` 承担「行累积 + 策略解析 + 落盘」三件事；`TlMonitor::wave_` 从 32 拍环形改为全量保留，`waveform()` 语义不变（返回尾部 32 拍）、新增 `waveform_full()`；7 个 test fixture 各在 `TearDown()` 加两行接入。**纯 tb 侧改动，不碰 `include/tl/`、`src/`。**

**Tech Stack:** C++17（`<filesystem>`）、googletest、CMake。

**规格：** `docs/superpowers/specs/2026-08-11-waveform-file-dump-design.md`

---

## 给执行者的前置须知

四条本仓库特有的坑，违反会浪费你半小时：

1. **`ctest` 会假绿。** 它只读已生成的测试清单。新增 `test/*.cc` 或 `tb/*.cc` 后不先 build 就跑，会在旧清单上报绿并返回 0。一律用 `cmake --build build --target check`。
2. **源文件用 `file(GLOB CONFIGURE_DEPENDS)` 收集。** 通常自动重配置；没生效时手动 `cmake -S . -B build`。本计划新增 3 个文件，每次新增后建议手动重配一次。
3. **当前基线是 351 绿 + 56 红（总 407）。** 红的全部匹配 `Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure` 前缀，这是 TDD 的预期状态（`TlXbar` DUT 未实现），**不是你的锅，也不要试图修它**。校验命令见每个 Task 的验证步骤。
4. **`test/` 是规格，默认不改。** 本计划只在 Task 4 改 `test/test_tb.cc` 一处，且是「机械改名 + 扩展断言」，理由在该 Task 里写明。除此之外任何让 `test/` 变绿的冲动都是错的。

## 文件结构

| 文件 | 职责 | Task |
|---|---|---|
| `tb/wave_log.h`（新） | `WaveLog` 累积器、`WaveSection`、`WavePolicy`、4 个自由函数的声明 | 1,2,3 |
| `tb/wave_log.cc`（新） | 上述实现；唯一读 `TL_WAVE` / `TL_WAVE_DIR` 的地方 | 1,2,3 |
| `test/test_wave_log.cc`（新） | `wave_log` 的单测，含 `setenv` 的 RAII guard | 1,2,3 |
| `CMakeLists.txt:105-107` | 注入 `TL_WAVE_DIR_DEFAULT` 宏 | 3 |
| `tb/monitor.h:72-73,109` | `kWaveDepth`→`kWaveTail`、删 `wave_head_`、加 `waveform_full()` | 4 |
| `tb/monitor.cc:229-233,318-348` | `sample()` 全量 `push_back`、抽 `waveform_range()` | 4 |
| `test/test_tb.cc:52-61` | 扩展现有守卫，覆盖 `waveform_full()` | 4 |
| `tb/multi_tb.{h,cc}` | 3 个 multi fixture：`wave_lines_`→`WaveLog`、`waveform()` 改 tail、接入转储 | 5 |
| `tb/tb.cc`、`tb/stub_tb.cc` | 4 个单 link fixture 接入转储 | 6 |
| `CLAUDE.md` | `TL_WAVE` / `TL_WAVE_DIR` 说明，撤掉「只有最近 32 周期」的暗示 | 7 |

---

### Task 1: `WaveLog` 累积器

只做纯字符串的累积与切片，零外部依赖。

**Files:**
- Create: `tb/wave_log.h`
- Create: `tb/wave_log.cc`
- Test: `test/test_wave_log.cc`（新建）

- [ ] **Step 1: 写失败的测试**

创建 `test/test_wave_log.cc`：

```cpp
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
```

- [ ] **Step 2: 跑测试确认编译失败**

```bash
cmake -S . -B build && cmake --build build -j 2>&1 | tail -5
```

Expected: 编译失败,`fatal error: wave_log.h: No such file or directory`

- [ ] **Step 3: 创建 `tb/wave_log.h`**

```cpp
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
```

- [ ] **Step 4: 创建 `tb/wave_log.cc`**

```cpp
#include "wave_log.h"

namespace tl {

std::string WaveLog::tail(size_t n) const {
  const size_t begin = lines_.size() > n ? lines_.size() - n : 0;
  std::string s;
  for (size_t i = begin; i < lines_.size(); ++i) s += lines_[i] + "\n";
  return s;
}

std::string WaveLog::all() const { return tail(lines_.size()); }

}  // namespace tl
```

- [ ] **Step 5: 重新配置并跑测试**

新文件必须重配（GLOB）：

```bash
cmake -S . -B build && cmake --build build --target check 2>&1 | tail -5
./build/tl_tests --gtest_filter='WaveLogTest.*'
```

Expected: `WaveLogTest.*` 4 条全绿;总数从 407 变为 411,失败数仍为 56

- [ ] **Step 6: Commit**

```bash
git add tb/wave_log.h tb/wave_log.cc test/test_wave_log.cc
git commit -m "feat(tb): WaveLog 周期行全量累积器"
```

---

### Task 2: `TL_WAVE` 策略解析

**Files:**
- Modify: `tb/wave_log.h`（追加 `WaveSection`、`WavePolicy`、两个函数）
- Modify: `tb/wave_log.cc`
- Test: `test/test_wave_log.cc`（追加）

- [ ] **Step 1: 写失败的测试**

在 `test/test_wave_log.cc` 的 `#include` 区补 `#include <cstdlib>`，然后在文件末尾追加：

```cpp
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
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cmake --build build -j 2>&1 | tail -5
```

Expected: 编译失败,`'wave_policy' was not declared in this scope`

- [ ] **Step 3: 在 `tb/wave_log.h` 的 `WaveLog` 类之后、`}  // namespace tl` 之前追加**

```cpp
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
```

- [ ] **Step 4: 在 `tb/wave_log.cc` 实现**

把 `#include "wave_log.h"` 下面补 `#include <cstdlib>`，并在 `WaveLog::all()` 之后追加：

```cpp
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
```

- [ ] **Step 5: 跑测试**

```bash
cmake --build build --target check 2>&1 | tail -5
./build/tl_tests --gtest_filter='WavePolicyTest.*'
```

Expected: `WavePolicyTest.*` 6 条全绿;失败数仍为 56

- [ ] **Step 6: Commit**

```bash
git add tb/wave_log.h tb/wave_log.cc test/test_wave_log.cc
git commit -m "feat(tb): TL_WAVE 三档策略解析"
```

---

### Task 3: `wave_write` / `dump_wave` 落盘

**Files:**
- Modify: `tb/wave_log.h`、`tb/wave_log.cc`
- Modify: `CMakeLists.txt:105-107`
- Test: `test/test_wave_log.cc`（追加）

**另外三处 Task 2 评审带过来的小改，一并做在同一个 commit 里**（这几个文件本 Task 反正要开）：

1. **`EnvGuard::name_` 从 `const char*` 改成 `std::string`。** 析构函数会解引用它，现在所有
   调用点都传字面量所以安全，但 `EnvGuard g(some_string.c_str(), ...)` 会变成析构时的
   heap-use-after-free——本项目强制跑 ASan，那份报告出现在析构函数里会格外难查。
   `value` 不用改：`setenv` 会立即拷贝。
2. **把 `EnvGuard` 挪进匿名 namespace。** `tl_tests` 把 `test/*.cc` 全链进一个二进制，
   将来另一个 TU 定义同名 file-scope `class EnvGuard`（这名字很好猜）就是 ODR 违反，
   ill-formed-NDR，**无诊断**。同一 TU 内的匿名 namespace 是同一个，所以挪进去之后
   下面的 `TempWaveDir` 照样能用。仓库里 `test_ops.cc`、`test_atomic.cc`、
   `test_scoreboard.cc`、`test_ready_pattern.cc`、`test_atomic_model.cc` 五个文件的
   helper 都是这么放的，这也是既有风格。
3. **`WaveSection` 的注释补一句同型相邻字段警告。** 它是 `title` / `body` 两个相邻
   `std::string`，而 Tasks 3/5/6 的每个调用点都是位置初始化（`{{"紧凑图", compact.all()}}`）。
   写反了编译干净通过，然后静默输出一个 600 行的 `=== ... ===` 标题。CLAUDE.md 对
   `WatchdogLimits` / `ReadyPattern` / `Rsp` 挂着同一条警告，这里要跟上：

```cpp
// 波形文件的一个段：标题 + 正文。
//
// title / body 同型相邻，位置初始化写反不会有编译期诊断（会静默把整块正文当标题
// 输出）。新增字段一律追加到末尾——同 WatchdogLimits / ReadyPattern / Rsp 的约定。
struct WaveSection {
  std::string title;
  std::string body;
};
```

- [ ] **Step 1: 先加 CMake 宏（否则下一步的实现无法编译）**

在 `CMakeLists.txt` 第 107 行 `target_link_libraries(tltb PUBLIC tl ${TL_GTEST})` 之后插入：

```cmake
  # 波形落盘目录。用编译期注入而非相对路径：cwd 随调用方式漂移（ctest 在 build/，
  # 而 ./build/tl_tests 在仓库根，后者会拉出一个未被 .gitignore 覆盖的 wave/）。
  # 注入还顺带让 build/ 与 build-asan/ 的波形自动分开——否则后跑的覆盖前面的，
  # 而 sanitizer 下的失败恰恰最值得留波形。TL_WAVE_DIR 可覆盖。
  target_compile_definitions(tltb PRIVATE
    TL_WAVE_DIR_DEFAULT="${CMAKE_BINARY_DIR}/wave")
```

注意缩进两格，与该 `if()` 分支内其他行一致。`else()` 那个 `INTERFACE` 分支**不要加**：它只在 `tb/` 为空时成立，那时 `wave_log.cc` 本身不存在，而且 `PRIVATE` 在 INTERFACE 库上是非法的。

- [ ] **Step 2: 写失败的测试**

在 `test/test_wave_log.cc` 的 `#include` 区补 `#include <filesystem>` 和 `#include <fstream>`，文件末尾追加：

```cpp
namespace {

// 读整个文件。测试专用小工具。
std::string slurp(const std::string& path) {
  std::ifstream f(path);
  return std::string(std::istreambuf_iterator<char>(f),
                     std::istreambuf_iterator<char>());
}

// 每条落盘测试用自己的临时目录，互不干扰，析构时清理。
class TempWaveDir {
 public:
  explicit TempWaveDir(const char* tag)
      : dir_((std::filesystem::temp_directory_path() /
              ("tl_wave_test_" + std::string(tag))).string()),
        guard_("TL_WAVE_DIR", dir_.c_str()) {
    std::filesystem::remove_all(dir_);
  }
  ~TempWaveDir() { std::filesystem::remove_all(dir_); }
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
```

- [ ] **Step 3: 跑测试确认失败**

```bash
cmake -S . -B build && cmake --build build -j 2>&1 | tail -5
```

Expected: 编译失败,`'wave_write' was not declared in this scope`

- [ ] **Step 4: 在 `tb/wave_log.h` 的 `wave_should_write` 声明之后追加**

```cpp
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
```

- [ ] **Step 5: 在 `tb/wave_log.cc` 实现**

头部 include 区改成：

```cpp
#include "wave_log.h"

#include <gtest/gtest.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
```

在文件末尾 `}  // namespace tl` 之前追加：

```cpp
namespace {

// 文件名净化。gtest 的参数化测试名含 '/'，本项目目前没有参数化测试，但不值得赌。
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
  return path;
}

void dump_wave(const std::vector<WaveSection>& sections) {
  const std::string p = wave_write(sections);
  if (!p.empty()) std::cout << "波形已保存: " << p << "\n";
}
```

- [ ] **Step 6: 跑测试**

```bash
cmake --build build --target check 2>&1 | tail -5
./build/tl_tests --gtest_filter='WaveWriteTest.*'
```

Expected: `WaveWriteTest.*` 4 条全绿;失败数仍为 56;总数 417 → 421

- [ ] **Step 7: Commit**

```bash
git add tb/wave_log.h tb/wave_log.cc test/test_wave_log.cc CMakeLists.txt
git commit -m "feat(tb): wave_write/dump_wave 落盘 + TL_WAVE_DIR_DEFAULT 注入"
```

---

### Task 4: `TlMonitor` 全量化 + `kWaveDepth` 改名

**这个 Task 会改 `test/test_tb.cc`。** 理由必须说清，因为 CLAUDE.md 规定 `test/` 是规格、默认不改：

- `test/test_tb.cc:60` 的 `EXPECT_EQ(lines, TlMonitor::kWaveDepth + 1)` 引用了被改名的常量，**不改就编译不过**——这是机械改名，不是放松断言。
- 该断言的语义在改动后**依然成立**（`waveform()` 仍返回尾部 32 行），但它上面那句注释「环形缓冲只保留最近 kWaveDepth 个周期」会变成假话，必须改。
- 同时**新增**一条 `waveform_full()` 的断言。净效果是守卫变强，不是变弱。

**Files:**
- Modify: `tb/monitor.h:71-73`、`tb/monitor.h:109-110`
- Modify: `tb/monitor.cc:228-234`、`tb/monitor.cc:318-348`
- Modify: `tb/multi_tb.cc:52`
- Modify: `tb/tb.cc:209`、`tb/stub_tb.cc:149,215,275`（改名引用）
- Modify: `tb/tb.h:67`、`tb/multi_tb.h:96`（注释里的名字）
- Test: `test/test_tb.cc:52-61`

- [ ] **Step 1: 扩展现有守卫（失败的测试）**

把 `test/test_tb.cc:52-61` 整块替换为：

```cpp
TEST_F(TbSelfTest, WaveformIsRecordedAndBounded) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  run(100);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find("cycle"), std::string::npos);
  // 终端转储只打尾部 kWaveTail 拍：行数 = 表头 1 行 + 32 行。
  // 注意 wave_ 本身保留**全量**（供 waveform_full() 落盘），kWaveTail 只约束
  // 终端输出的长度——这两件事在 2026-08-11 那轮被拆开了。
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, TlMonitor::kWaveTail + 1);
}

// 与上一条配对：文件用的 waveform_full() 必须给出全部 100 拍，一拍不少。
// 两条一起钉住「终端输出没变」与「文件是全量」两个契约——谁把环形逻辑改回去，
// 这条立刻红。
TEST_F(TbSelfTest, WaveformFullRetainsEveryCycle) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  run(100);
  const std::string w = mon_->waveform_full();
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, 100u + 1u);  // 表头 1 行 + 100 拍
}
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cmake --build build -j 2>&1 | grep -E "error" | head -5
```

Expected: 编译失败,`'kWaveTail' is not a member of 'tl::TlMonitor'` 与 `'waveform_full'` 未声明

- [ ] **Step 3: 改 `tb/monitor.h`**

把 71-73 行：

```cpp
  // 最近 kWaveDepth 个周期的全部信号，供失败时转储（spec §10）。
  static constexpr size_t kWaveDepth = 32;
  std::string waveform() const;
```

替换为：

```cpp
  // 波形转储（spec §10）。wave_ 保留**全量**周期历史；kWaveTail 只约束终端输出的
  // 长度——名字曾是 kWaveDepth，那时它同时是环形容量，改成全量保留后继续叫 depth
  // 会让人误以为超出的数据被丢了。
  static constexpr size_t kWaveTail = 32;
  std::string waveform() const;       // 尾部 kWaveTail 拍，给终端
  std::string waveform_full() const;  // 全部周期，给 wave_write 落盘
```

把 109-110 行：

```cpp
  std::vector<Beat> wave_;   // 环形：size() <= kWaveDepth
  size_t            wave_head_ = 0;
```

替换为：

```cpp
  std::vector<Beat> wave_;   // 全量，不设上限（内存边界见设计文档 §11）
```

并在 `private:` 区的 `void check_d(...)` 声明之后追加：

```cpp
  // wave_[begin..end) 的格式化。waveform() 与 waveform_full() 只差 begin。
  std::string waveform_range(size_t begin) const;
```

- [ ] **Step 4: 改 `tb/monitor.cc` 的 `sample()`**

把 228-234 行（`const Beat b{...}` 到环形 if/else 结束）：

```cpp
  const Beat b{cycle,   a_->valid, *a_->ready, d_->valid, *d_->ready,
               a_->sig, d_->sig};
  if (wave_.size() < kWaveDepth) {
    wave_.push_back(b);
  } else {
    wave_[wave_head_] = b;
    wave_head_ = (wave_head_ + 1) % kWaveDepth;
  }
```

替换为：

```cpp
  wave_.push_back(Beat{cycle,   a_->valid, *a_->ready, d_->valid, *d_->ready,
                       a_->sig, d_->sig});
```

- [ ] **Step 5: 改 `tb/monitor.cc` 的 `waveform()`**

把 `std::string TlMonitor::waveform() const {` 这一行（318 行）替换为下面三行，**其后那一大段表头注释与函数体原样保留**：

```cpp
std::string TlMonitor::waveform() const {
  return waveform_range(wave_.size() > kWaveTail ? wave_.size() - kWaveTail : 0);
}

std::string TlMonitor::waveform_full() const { return waveform_range(0); }

std::string TlMonitor::waveform_range(size_t begin) const {
```

然后把函数体里的循环头（原 347 行）：

```cpp
  for (size_t k = 0; k < wave_.size(); ++k) {
    const Beat& b = wave_[(wave_head_ + k) % wave_.size()];
```

替换为：

```cpp
  for (size_t k = begin; k < wave_.size(); ++k) {
    const Beat& b = wave_[k];
```

环形索引整块消失，顺带去掉了 `wave_.size() == 0` 时的除零隐患（原代码靠循环不执行侥幸避开）。

- [ ] **Step 6: 改剩下 6 处改名引用**

```bash
grep -rn "kWaveDepth" tb/ test/
```

逐处把 `kWaveDepth` 改成 `kWaveTail`：

- `tb/tb.cc:209`、`tb/stub_tb.cc:149`、`tb/stub_tb.cc:215`、`tb/stub_tb.cc:275` —— `std::cout << "\n--- 最近 " << TlMonitor::kWaveDepth << " 个周期 ---\n"`
- `tb/multi_tb.cc:52` —— `if (q.size() >= TlMonitor::kWaveDepth) q.pop_front();`
- `tb/tb.h:67` 注释「最近 kWaveDepth 个周期的信号轨迹」
- `tb/multi_tb.h:96` 注释「紧凑图环形缓冲（<= kWaveDepth 行）」

- [ ] **Step 7: 跑测试**

```bash
grep -rn "kWaveDepth" tb/ test/ ; echo "^ 应无输出"
cmake --build build --target check 2>&1 | tail -5
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'
ctest 2>&1 | grep 'Failed' | grep -cvE 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure'
```

Expected: `kWaveDepth` 0 命中;失败数仍为 56;非预期红 0;`TbSelfTest.WaveformFullRetainsEveryCycle` 绿

- [ ] **Step 8: Commit**

```bash
git add tb/monitor.h tb/monitor.cc tb/tb.h tb/tb.cc tb/stub_tb.cc tb/multi_tb.h tb/multi_tb.cc test/test_tb.cc
git commit -m "refactor(tb): monitor 波形改全量保留，kWaveDepth 更名 kWaveTail"
```

---

### Task 5: 3 个 multi fixture 接入

**Files:**
- Modify: `tb/multi_tb.h:96-97`（`MultiMasterTb`）、`:120-131`（`StubXbarTb`）、`:163-174`（`RealXbarStubTb`）
- Modify: `tb/multi_tb.cc`

- [ ] **Step 0: 先加 multi 侧的「终端有界」回归守卫，并确认它在改动前就绿**

Step 3 被本计划标为「最容易漏」，而它的验收判据是**人工**核对终端字节一致。单 link 侧早有
`TbSelfTest.WaveformIsRecordedAndBounded` 守着同一件事，multi 侧不该只靠眼睛。

在 `test/test_stub_xbar.cc` 末尾追加（`StubXbarTest` 派生自 `StubXbarTb`，不依赖 DUT，
今天 22/22 全绿）：

```cpp
// 与 TbSelfTest.WaveformIsRecordedAndBounded 配对的 multi 侧守卫。本轮把
// wave_lines_ 从 32 条上限的 deque 换成全量 WaveLog，终端那一路必须仍只打尾部
// kWaveTail 拍——漏改 waveform() 就会把几百行糊到屏幕上，而那一步的判据本来
// 只有人工核对。
TEST_F(StubXbarTest, TerminalWaveformStaysBounded) {
  build(2);
  run(100);
  const std::string w = waveform();
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, TlMonitor::kWaveTail + 1);  // 表头 1 行 + 尾部 32 行
}
```

```bash
cmake --build build --target check 2>&1 | tail -3
./build/tl_tests --gtest_filter='StubXbarTest.TerminalWaveformStaysBounded'
```

Expected: **这一条现在就绿**（改动前 deque 有 32 条上限，「遍历全部」恰好等于「尾部 32 行」）。
它是回归守卫，不是 TDD 红——绿了才说明它测的是对的东西。总数 422 → 423。

先提交它，这样后面的实现改动能被它独立守住：

```bash
git add test/test_stub_xbar.cc
git commit -m "test(tb): multi 侧终端波形有界守卫（改动前后都必须 33 行）"
```

- [ ] **Step 1: 改 `tb/multi_tb.h`**

在 include 区加 `#include "wave_log.h"`。

三个 fixture 里的

```cpp
  std::deque<std::string> wave_lines_;
  void snap_wave();
```

各自替换为

```cpp
  WaveLog wave_;
  void snap_wave();
```

（`MultiMasterTb` 那处原有行尾注释「紧凑图环形缓冲」一并删掉——已不是环形。`<deque>` 的 include 保留：`push_fifo_` 还在用。）

- [ ] **Step 2: 改 `tb/multi_tb.cc` 的公共部分**

删掉匿名 namespace 里的 `push_wave`（Task 4 之后它是第 51-54 行附近）：

```cpp
void push_wave(std::deque<std::string>& q, const std::string& line) {
  if (q.size() >= TlMonitor::kWaveTail) q.pop_front();
  q.push_back(line);
}
```

在 `kWaveHeader` 定义之后、`}  // namespace` 之前追加：

```cpp
// 3 个 multi fixture 的段构成完全相同，收敛成一份：紧凑图看全局定位到「第几拍开始
// 不对」，再按 link 翻完整信号图看 opcode / addr / source。段序先全局后细节。
template <class Monitors>
std::vector<WaveSection> multi_sections(const WaveLog& compact,
                                        const Monitors& mon_up,
                                        const TlMonitor& mon_dn) {
  std::vector<WaveSection> secs{{kWaveTitle, compact.all()}};
  const uint32_t n = static_cast<uint32_t>(mon_up.size());
  for (uint32_t i = 0; i < n; ++i) {
    secs.push_back({"L" + dec(i) + " 完整信号图", mon_up[i]->waveform_full()});
  }
  secs.push_back({"dn 完整信号图", mon_dn.waveform_full()});
  return secs;
}
```

**`kWaveHeader` 原样保留，不要改它**，另加一个纯标题常量给段用。在 `kWaveHeader` 定义之后追加：

```cpp
// 段标题用的纯标题。**不要**改 kWaveHeader 去拼这一行——那个字面量里
// `d_ready）---` 之间没有空格，重新拼装极易多写一个，而终端输出必须与改动前
// 逐字节一致（完成判据第 2 条，且是人工核对）。两个常量，零风险。
const char* kWaveTitle = "跨 link 紧凑图";
```

- [ ] **Step 3: 改三个 fixture 的 `snap_wave` 与 `waveform()`**

三处 `snap_wave()` 的实现（`MultiMasterTb` / `StubXbarTb` / `RealXbarStubTb`）分别改为：

```cpp
void MultiMasterTb::snap_wave() {
  wave_.push(wave_line(cycle_, masters_, *xbar_, *slave_));
}
```

```cpp
void StubXbarTb::snap_wave() {
  wave_.push(wave_line(cycle_, m_, *xbar_, *s_));
}
```

```cpp
void RealXbarStubTb::snap_wave() {
  wave_.push(wave_line(cycle_, m_, *xbar_, *s_));
}
```

三处 `waveform()`（无参版）分别改为 —— **这一步最容易漏**：原实现遍历整个 `wave_lines_`，而那个 deque 有 32 条上限，所以「遍历全部」恰好等于「尾部 32 行」；换成全量 `WaveLog` 后同样的代码会把几百行糊到终端上，直接违反「终端逐字节一致」的验收标准。

```cpp
std::string MultiMasterTb::waveform() const {
  return std::string(kWaveHeader) + wave_.tail(TlMonitor::kWaveTail);
}
```

```cpp
std::string StubXbarTb::waveform() const {
  return std::string(kWaveHeader) + wave_.tail(TlMonitor::kWaveTail);
}
```

```cpp
std::string RealXbarStubTb::waveform() const {
  return std::string(kWaveHeader) + wave_.tail(TlMonitor::kWaveTail);
}
```

`kWaveHeader` 自带结尾 `\n`、`tail()` 每行自带 `\n`，故拼接结果与改动前的
`std::string s = kWaveHeader; for (auto& l : wave_lines_) s += l + "\n";` **逐字节相同**。
这是完成判据第 2 条要求的。

带参版 `waveform(uint32_t link_id)` **三处都不改**：它仍转发 `mon_up_[i]->waveform()` / `mon_dn_->waveform()`（尾部 32 拍），是手动调用看单 link 用的。

三处 `build()` 里的 `wave_lines_.clear();` 改成 `wave_.clear();`。

- [ ] **Step 4: 三个 `TearDown()` 接入转储**

`MultiMasterTb::TearDown()` 末尾的

```cpp
  if (::testing::Test::HasFailure()) {
    std::cout << "\n" << waveform();
  }
```

改为

```cpp
  if (::testing::Test::HasFailure()) {
    std::cout << "\n" << waveform();
  }
  if (mon_dn_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(multi_sections(wave_, mon_up_, *mon_dn_));
  }
```

**这个守卫是必需的，而且判据要写成 `mon_dn_` 而不是 `!masters_.empty()`。** 被解引用的
就是 `mon_dn_`（`build()` 之前它是空 `unique_ptr`，而 `*mon_dn_` 是作为实参求值的），
直接判它非空最准确；`masters_` 只是个代理——它在 `build()` 里更早被填（`:73` vs `:99`），
拿它当条件还得额外论证中间那段窗口不可达。`mon_dn_` 非空也蕴含 `mon_up_` 已填好，
覆盖 `multi_sections` 的另一个依赖。

上面那句终端 dump 没有守卫是因为 `waveform()` 一个指针都不碰——纯属巧合，新增这行就把
这个巧合破坏了。两条会踩中的路径：

- `TL_WAVE=all` 让 `wave_should_write(false)` 对**每个** `MultiMasterTb` 用例都为真，
  于是第一个不调 `build()` 的未来用例直接段错误——而 Task 6 Step 4 跑的正是这个命令；
- 默认策略下，任何在 `build()` **之前**就失败的用例会在 `TearDown` 里段错误，
  **连带把刚刚那条失败的报告一起吃掉**。

`StubXbarTb::TearDown()` 与 `RealXbarStubTb::TearDown()` 末尾的

```cpp
  if (!m_.empty() && ::testing::Test::HasFailure()) {
    std::cout << "\n" << waveform();
  }
```

各自改为

```cpp
  if (!m_.empty() && ::testing::Test::HasFailure()) {
    std::cout << "\n" << waveform();
  }
  if (!m_.empty() && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave(multi_sections(wave_, mon_up_, *mon_dn_));
  }
```

- [ ] **Step 5: 跑测试并人工核对产物**

```bash
cmake --build build --target check 2>&1 | tail -5
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'
ctest 2>&1 | grep 'Failed' | grep -cvE 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure'
ls build/wave/ | head
```

Expected: 失败数 56;非预期红 0;`build/wave/` 下有 56 份 `wave_*.txt`

再核对全量确实落盘了（这条用例跑到第 611 拍）：

```bash
./build/tl_tests --gtest_filter='XbarBackpressureTest.DRejectedThenRePresented' 2>&1 | tail -3
head -8 build/wave/wave_XbarBackpressureTest.DRejectedThenRePresented.txt
grep -c . build/wave/wave_XbarBackpressureTest.DRejectedThenRePresented.txt
```

Expected: 终端末尾出现 `波形已保存: .../wave_XbarBackpressureTest.DRejectedThenRePresented.txt`；文件首行是 `# XbarBackpressureTest.DRejectedThenRePresented`；行数远大于 32（约 1800 = 紧凑图 612 + 两份完整信号图各 613）

- [ ] **Step 6: Commit**

```bash
git add tb/multi_tb.h tb/multi_tb.cc
git commit -m "feat(tb): 3 个 multi fixture 接入波形落盘"
```

---

### Task 6: 4 个单 link fixture 接入

单 link 下紧凑图是完整信号图的真子集，故**只给一个段**。

**Files:**
- Modify: `tb/tb.cc:206-212`（`TlTb::TearDown`）
- Modify: `tb/stub_tb.cc:146-152`、`:212-218`、`:272-278`（三个 stub fixture 的 `TearDown`）

- [ ] **Step 1: 改 `tb/tb.cc`**

include 区加 `#include "wave_log.h"`。`TlTb::TearDown()` 里那段

```cpp
  if (mon_ && ::testing::Test::HasFailure()) {
```

所在的 if 块**之后**追加一个**独立**的 if：

```cpp
  if (mon_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave({{"完整信号图", mon_->waveform_full()}});
  }
```

**必须是第二个 if，不能折进上面那个 `if (mon_ && HasFailure())`。** 这不是风格取舍：
`TL_WAVE=all` 的整个用途是给**通过**的用例也导出波形当 diff 基线，而那个 if 的条件里有
`HasFailure()`，折进去就等于把 `all` 悄悄废掉。四个 fixture 都是同理。

- [ ] **Step 2: 改 `tb/stub_tb.cc` 的三处**

include 区加 `#include "wave_log.h"`。`StubTb`、`RealMasterStubSlaveTb`、`StubMasterRealSlaveTb` 三个 `TearDown()` 里各自那段 `if (mon_ && ::testing::Test::HasFailure()) { ... }` 之后，各追加同样的三行：

```cpp
  if (mon_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave({{"完整信号图", mon_->waveform_full()}});
  }
```

- [ ] **Step 3: 跑测试**

```bash
cmake --build build --target check 2>&1 | tail -5
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'
ctest 2>&1 | grep 'Failed' | grep -cvE 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure'
```

Expected: 失败数 56;非预期红 0

- [ ] **Step 4: 核对 `TL_WAVE=all` 与 `TL_WAVE=off` 两条路径**

```bash
rm -rf build/wave && TL_WAVE=all ./build/tl_tests > /dev/null 2>&1 ; ls build/wave/ | wc -l
rm -rf build/wave && TL_WAVE=all ./build/tl_tests > /dev/null 2>&1 ; ls build/wave/ | grep -c 'TbSelfTest'
rm -rf build/wave && TL_WAVE=off ./build/tl_tests > /dev/null 2>&1 ; ls build/wave/ 2>&1 | head -1
```

Expected: 第一条 **约 240 份**（Task 5 交付后实测多 fixture 侧是 87 份，本 Task 再加上单 link 侧的约 153 份）。**不要因为它远小于 423 就去找「丢失」的文件** —— 423 条里有 **183 条根本不经过这 7 个 fixture**，它们直接测组件、各自继承裸 `::testing::Test`，没有周期数据可转储：

| 不产文件的主要来源 | 条数 |
|---|---|
| `MonitorTest`（直接测 `TlMonitor`） | 56 |
| `ScoreboardTest` | 25 |
| `StubSlaveTest` | 15 |
| `ReadyGen` / `AtomicModelTest` / `StubMasterTest` / `OpInfoTest` / `TypesTest` / `Port` / `ActiveMask` | 60 |
| `WaveLogTest` / `WavePolicyTest` / `WaveWriteTest` | 14 |
| 死亡测试与零散 | 13 |

第二条 > 0（确认通过的用例也能导出，这是 `TL_WAVE=all` 存在的理由）。第三条 `No such file or directory`

- [ ] **Step 5: 核对不污染仓库根**

这一步要验的是「产物不落到仓库根」。注意**必须带 `TL_WAVE=all`**：`TbSelfTest.*` 13 条
全绿，默认策略下一个文件都不写，那样这条检查什么也没验到。

```bash
rm -rf build/wave && TL_WAVE=all ./build/tl_tests --gtest_filter='TbSelfTest.*' > /dev/null 2>&1
git status --porcelain | grep -i wave ; echo "^ 应无输出（仓库里不该出现 wave 产物）"
find . -name 'wave_*.txt' -not -path './build*' ; echo "^ 应无输出（只许落在构建目录）"
ls build/wave/ | wc -l
```

Expected: 前两条无输出；第三条 13（`TbSelfTest` 全部导出）。

（`git status` 判据只 grep `wave`，不要用 `grep -v '^ M'`——那会打印出既有的未跟踪
`?? .vscode/`，读起来像失败。）

Expected: `git status` 无新增未跟踪项;产物落在 `build/wave/`

- [ ] **Step 6: Commit**

```bash
git add tb/tb.cc tb/stub_tb.cc
git commit -m "feat(tb): 4 个单 link fixture 接入波形落盘"
```

---

### Task 7: CLAUDE.md 同步 + 双构建终验

**Files:**
- Modify: `CLAUDE.md`（「构建与测试」小节，以及「失败报告是刻意设计的」小节）

- [ ] **Step 1: 在 `CLAUDE.md` 的构建命令块之后追加一段**

（下面用四个反引号包裹，因为内容里含三反引号的 bash 块；插入 `CLAUDE.md` 时只取内层内容。）

````markdown
### 波形落盘

失败时的波形除了打在终端（尾部 32 拍），还会**按全量周期历史**写进
`<构建目录>/wave/wave_<Suite>.<Test>.txt`。终端会回显路径。

```bash
ctest                      # 默认：只写失败的用例
TL_WAVE=all ctest          # 全写 —— 拿通过的用例当 diff 基线时用
TL_WAVE=off ctest          # 一份不写（也跳过字符串组装与落盘，省时间）
TL_WAVE_DIR=/tmp/w ctest   # 改落盘目录
```

**段的构成随 fixture 而异，别拿多 master 的形态去套单 link 的：**

| 来源 | 段 |
|---|---|
| 3 个 multi fixture（`MultiMasterTb` / `StubXbarTb` / `RealXbarStubTb`） | 跨 link 紧凑图（一行一拍，定位「第几拍开始不对」）+ 每条 link 的完整信号图 + 下游那份 |
| 4 个单 link fixture（`TlTb` / `StubTb` / `RealMasterStubSlaveTb` / `StubMasterRealSlaveTb`） | 只有一段 `完整信号图`。单 link 下紧凑图是它的真子集，加了只是噪音 |

`TL_WAVE=all` 全跑约 240 份，不是 423 份——423 条里有 183 条根本不经过这 7 个 fixture
（`MonitorTest` 56、`ScoreboardTest` 25、`StubSlaveTest` 15 等直接测组件），没有周期数据
可转储。别去找那 183 个「丢失」的文件。

定位 cycle-accurate 问题时**先读这些段再动手改代码**。两次运行的文件可以直接 `diff`
—— 定位回归比读 GUI 波形快得多。

落盘目录跟着 `CMAKE_BINARY_DIR`，所以 `build/wave/` 与 `build-asan/wave/` 天然分开，
sanitizer 那轮的波形不会被普通构建覆盖。

注意 `off` 跳过的是**组装与落盘**，不是**累积**——波形数据照样每周期存进内存
（`TlMonitor::sample()` / `snap_wave()` 都在 `tick()` 里，早于任何策略判断）。
它不是内存逃生阀。

**值只认小写精确匹配**，写错的值一律退化成默认行为（只写失败的）。两个方向的
后果不对称：`TL_WAVE=OFF` 拼错了无害（你会拿到不想要的文件，一眼看得见）；
`TL_WAVE=ALL` 拼错了则在全绿那一跑**静默什么都不给**——没有文件、没有诊断，
而通过的测试本来也不打印任何东西。拿基线时先 `ls <构建目录>/wave/ | wc -l` 确认。

**产物不会自动清理，「文件存在」不等于「这条用例失败了」。** 文件只按测试名覆盖，
所以昨天失败留下的 `wave_Foo.Bar.txt` 在 `Foo.Bar` 变绿之后照样躺在那里。要判断本次
哪些用例失败，先 `rm -rf <构建目录>/wave` 再跑，否则 `ls | wc -l` 数的是历史累积。
````

同时改 `CLAUDE.md` 里另外四处：

0. **基线数字（`:61`、`:64`、`:72`）。** 本轮加了 16 条测试，`351 绿 + 56 红（总 407）`
   全部过期。改成 `367 绿 + 56 红（总 423）`，`:64` 的注释改 `截至 2026-08-11：367/423`，
   `:72` 的「全绿 407/407」改「全绿 423/423」。**这条不能漏** —— CLAUDE.md 自己就挂着
   「`.vscode/tasks.json` 那条已经过期，别当基线用」的警告，再留一处过期数字是同一个坑。


1. 「32 周期环形波形缓冲（`waveform()`）」→「32 周期终端波形 + 全量落盘
   （`waveform()` / `waveform_full()`）」。
2. 「失败报告是刻意设计的」那一节里的「失败时转储 ASCII 波形」——补一句指向上面新增的
   「波形落盘」小节。那一节正是告诉人「先读报告再改代码」的地方，却只提终端。
3. **修掉 sanitizer 命令的致命缺陷。** 现有文档写的是
   `(cd build-asan && ctest)`，**看不到 sanitizer 报告** —— `ctest` 不带
   `--output-on-failure` 会把测试输出整个吞掉。改成：

```bash
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j \
  && (cd build-asan && ctest --output-on-failure)
```

- [ ] **Step 2: 双构建终验**

```bash
cmake --build build --target check 2>&1 | tail -3
(cd build && ctest 2>&1 | grep -E 'tests passed|tests failed')
(cd build && ctest 2>&1 | grep 'Failed' | grep -cvE 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure')
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j 2>&1 | tail -3
(cd build-asan && ctest --output-on-failure 2>&1 | grep -E 'tests passed|tests failed')
(cd build-asan && ctest --output-on-failure 2>&1 | grep -ciE 'ERROR: AddressSanitizer|runtime error')
```

Expected: 两个构建都是 **367 绿 + 56 红，总 423**；非预期红 0；**sanitizer 报告 0 条**。

**`--output-on-failure` 不是可选的。** 不带它，那条 grep 恒为 0，门禁结构上不可能看见
任何 sanitizer 报告——本轮就靠它抓到了一个真实的 heap-buffer-overflow
（`test_multi_backpressure.cc` 的 `run_until_captured` 越界读 `want[l]`），而在错误的判据下
它已经静默存在了好几轮。判据也要 grep `ERROR: AddressSanitizer` 而非裸
`AddressSanitizer`，后者会被 ASan 自己的无害说明行匹配到。

- [ ] **Step 3: 单 link 侧的落盘必须单独验**

默认策略下只有 56 条红会写文件，而它们**全部**来自 multi fixture —— 也就是说 Task 6
接的 4 个单 link fixture 在上面那道门禁里一次都没被执行到。补这一条：

```bash
rm -rf build/wave && TL_WAVE=all ./build/tl_tests >/dev/null 2>&1; ls build/wave/ | wc -l
ls build/wave/ | grep -c 'TbSelfTest\|StubTbSelfTest'
head -3 "$(ls build/wave/wave_TbSelfTest.* | head -1)"
```

Expected: 约 **240** 份；第二条 > 0（单 link 侧确实产出了）；第三条显示
`# TbSelfTest.xxx` 且其下只有一个 `=== 完整信号图 ===` 段。

总数推导（起始 407）：Task 1 +4、Task 2 +6、Task 3 +4、Task 4 +1、Task 5 +1 = 423。红始终是 56——
本计划一条 DUT 代码都不碰，红的数量**必须**全程不变，任何变动都是回归。

- [ ] **Step 4: Commit**

```bash
git add CLAUDE.md
git commit -m "docs: CLAUDE.md 补波形落盘，并修 sanitizer 门禁缺少 --output-on-failure"
```

---

## 与规格的两处刻意偏离

写计划时发现规格有两处值得调整，都是往简单方向走，不影响任何决策：

1. **文件头不写 `# 612 cycles, 2 links`**（规格 §4 的示例里有这一行）。只写
   `# <Suite>.<Test>`。理由：cycle 数在紧凑图和完整信号图的第一列逐行都有，link 数由段
   的数量隐含——为一行纯装饰信息给 `wave_write` 加参数不划算。

2. **新增 `dump_wave()` 薄封装**（规格 §7 的接口清单里没有，§10 的样板是
   `wave_write` + 手写 `std::cout`）。理由：7 个 fixture 都要做「写 + 回显路径」这同一件
   事，封装掉可以防止某个 fixture 漏掉回显——那会让文件写了却没人知道在哪，等于这个
   功能对那个 fixture 没做。`wave_write` 仍公开并返回路径，供单测断言。

## 完成判据

| 项 | 判据 |
|---|---|
| 测试 | 普通构建与 ASan 双跑均 367 绿 + 56 红（总 423）；非预期红 0；sanitizer 报告 0 条 |
| 终端 | 与改动前逐字节一致，除了多一行 `波形已保存: ...` |
| 隔离 | `build/wave/` 与 `build-asan/wave/` 互不覆盖 |
| 洁净 | `./build/tl_tests --gtest_filter=<单条>` 不在仓库根产生任何文件 |
| 开关 | `TL_WAVE=all` 全写、`off` 不写、`TL_WAVE_DIR` 可改目录 |

56 红全部匹配 `Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure` —— 那是
`TlXbar` DUT 未实现的预期状态，与本轮无关。
