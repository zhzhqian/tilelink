# TL-UL Testbench 实施计划（第 2 部分：stub、背压、时序角落、checker 自检）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 补齐 spec 中计划 1 未做的部分——信号级 stub、背压激励、时序角落用例，以及 checker 的负向自检。

**Architecture:** 两个 stub（`TlStubMaster` / `TlStubSlave`）替代 DUT 占位，可注入任意信号包括非法值。它们和 monitor 组成独立 fixture `StubTb`，使 checker 能在 DUT 实现之前被完整验证。

**Tech Stack:** C++17、CMake ≥ 3.20、GoogleTest。

**前置：** 计划 1（`docs/superpowers/plans/2026-07-29-tl-ul-testbench-part1.md`）已完成。当前 92 个 testbench 自测通过、23 个集成测试按预期失败、零告警。

**Spec:** `docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md`（§8.3 stub、§8.4 背压矩阵、§9.2-9.4 用例清单）。`§x.y` / `Table n` 指 `tilelink_spec_1.8.1.pdf`。

---

## 阅读前必读

### 终态：本计划大部分跑绿

| 任务 | 终态 | 依赖 DUT？ |
|---|---|---|
| Task 1-4：`ReadyGen`、两个 stub、`StubTb` fixture | **绿** | 否 |
| Task 5：`test_checker.cc`（经 stub 路径的负向自检） | **绿** | 否 |
| Task 6：`test_timing.cc`（stub-only 的时序角落） | **绿** | 否 |
| Task 7：`test_backpressure.cc` + 两个混合 fixture + 依赖 DUT 的时序用例 | **红** | 是 |

这个分布不是巧合，而是方案 C 的核心收益：**checker 的 20 条不变式在 DUT 写出来之前就被负向验证过**。等你填实现时，红灯的含义没有二义性——不会出现"到底是 DUT 错了还是 checker 错了"。

> **⚠️ 与计划 1 相同的强制要求：不得实现 `src/master.cc` 与 `src/slave.cc` 的任何逻辑。**
> Task 7 的测试**预期失败**。每个任务末尾的 `grep -c "TODO(impl)" src/master.cc src/slave.cc` 是门禁，两个计数必须均 > 0。

### 版本控制

本项目**不是 git 仓库**，用户明确要求暂不做版本控制。每个任务以构建+测试验证收尾，而非 `git commit`。不要运行 `git init`。

### 已有的可复用设施

- `include/tl/types.h` — `OpA`/`OpD`、`LinkParams`、`ChanA`/`ChanD`、`active_mask()`（返回 `mask_t`，**带 assert**：总线宽为 2 的幂、`w <= 8`、`size <= max_size()`、地址对齐）、`Txn`、`Rsp`
- `include/tl/port.h` — `OutPort`/`InPort`/`bind()`/`fire()`（`fire()` 断言端口已 bind）
- `tb/monitor.h` / `.cc` — 20 条不变式 + 3 个看门狗（`A_STALL` / `D_STALL` / `NO_PROGRESS`）+ 32 周期波形环形缓冲。规则以 `namespace tl::rule` 的具名常量导出，测试用 `EXPECT_STREQ` 精确比对
- `tb/scoreboard.h` / `.cc` — 参考内存模型
- `tb/tb.h` / `.cc` — `TlTb`（基于**真** DUT 的 fixture）
- `CMakeLists.txt` — GLOB 自动纳入 `tb/*.cc` 与 `test/*.cc`，**不要编辑它**。用 `cmake --build build --target check` 跑测试（裸 `ctest` 读旧清单会假绿）

### 反复出现的两个陷阱

计划 1 执行过程中这两类问题各出现过多次，本计划的代码已规避，改动时务必留意：

1. **`active_mask()` 的 assert**。想构造**非法** beat 时，不要把非法参数传给会调用 `active_mask` 的 helper——那会在 helper 里就 abort，根本走不到 monitor。正确做法是先构造合法 beat，再手工覆写目标字段。
2. **同型相邻字段的位置聚合初始化**。`ReadyPattern` 有多个 `uint32_t`，`WatchdogLimits` 有三个 `uint64_t`。新增字段一律**追加到末尾**，插到中间会静默改变所有已有位置初始化的含义。

---

## 文件结构

| 文件 | 职责 | 任务 |
|---|---|---|
| `tb/ready_pattern.h` / `.cc` | `ReadyPattern` 配置 + `ReadyGen` 可复现随机源 | 1 |
| `tb/stub_slave.h` / `.cc` | `TlStubSlave`：可编程 `a_ready`、自动应答、任意 D 注入 | 2 |
| `tb/stub_master.h` / `.cc` | `TlStubMaster`：手工驱动 A、可编程 `d_ready` | 3 |
| `tb/stub_tb.h` / `.cc` | `StubTb`（stub↔stub）+ 两个混合 fixture | 4,7 |
| `test/test_ready_pattern.cc` | `ReadyGen` 单测 | 1 |
| `test/test_stubs.cc` | 两个 stub 与 `StubTb` 的自测 | 2,3,4 |
| `test/test_checker.cc` | checker 经 stub 路径的负向自检 | 5 |
| `test/test_timing.cc` | 时序角落（stub-only + 依赖 DUT） | 6,7 |
| `test/test_backpressure.cc` | 背压 | 7 |

---

## Task 1: `ReadyGen` —— 可复现的背压激励源

**Files:**
- Create: `tb/ready_pattern.h`
- Create: `tb/ready_pattern.cc`
- Test: `test/test_ready_pattern.cc`

激励与被测行为分离是 spec 的明确决定（§3 决策记录）：`ReadyPattern` 只存在于 `tb/`，两个 DUT 类里没有任何 testbench 旋钮。随机源必须**可复现**，否则失败无法重放。

- [ ] **Step 1: 写失败的测试**

Create `test/test_ready_pattern.cc`:

```cpp
#include <gtest/gtest.h>

#include <vector>

#include "ready_pattern.h"

using namespace tl;

namespace {

// 连续取 n 个周期的 ready 序列
std::vector<bool> take(ReadyGen& g, size_t n) {
  std::vector<bool> v;
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) v.push_back(g.next());
  return v;
}

size_t count_true(const std::vector<bool>& v) {
  size_t c = 0;
  for (bool b : v) c += b ? 1 : 0;
  return c;
}

}  // namespace

TEST(ReadyGen, AlwaysIsTheDefault) {
  ReadyGen g;
  const auto v = take(g, 20);
  EXPECT_EQ(count_true(v), 20u);
}

TEST(ReadyGen, NeverIsAlwaysLow) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  ReadyGen g(p);
  EXPECT_EQ(count_true(take(g, 20)), 0u);
}

TEST(ReadyGen, EveryKAssertsOnceEveryKCycles) {
  for (uint32_t k : {1u, 2u, 3u, 8u}) {
    ReadyPattern p;
    p.kind = ReadyPattern::EveryK;
    p.k    = k;
    ReadyGen g(p);
    const auto v = take(g, 24);
    SCOPED_TRACE("k=" + std::to_string(k));
    for (size_t i = 0; i < v.size(); ++i) {
      EXPECT_EQ(v[i], (i % k) == 0) << "cycle " << i;
    }
  }
}

TEST(ReadyGen, EveryKDefaultsToHighOnCycleZero) {
  // 这个默认相位很容易踩：想制造"beat 一出现就被拒"的场景时 offset=0 做不到。
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 4;
  ReadyGen g(p);
  EXPECT_TRUE(g.next()) << "offset=0 时第 0 周期就是高";
}

TEST(ReadyGen, EveryKOffsetShiftsThePhase) {
  ReadyPattern p;
  p.kind   = ReadyPattern::EveryK;
  p.k      = 4;
  p.offset = 1;
  ReadyGen g(p);
  const auto v = take(g, 12);
  // (cycle + 1) % 4 == 0 -> cycle 3, 7, 11
  for (size_t i = 0; i < v.size(); ++i) {
    EXPECT_EQ(v[i], ((i + 1) % 4) == 0) << "cycle " << i;
  }
  EXPECT_FALSE(v[0]) << "offset=1 的用途正是让第 0 周期为低";
}

TEST(ReadyGen, EveryKWithKOneIsAlwaysHigh) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 1;
  ReadyGen g(p);
  EXPECT_EQ(count_true(take(g, 16)), 16u);
}

TEST(ReadyGen, RandomIsReproducibleForTheSameSeed) {
  // 可复现是硬要求：随机背压下的失败必须能原样重放。
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = 42;
  p.percent = 50;
  ReadyGen a(p), b(p);
  EXPECT_EQ(take(a, 200), take(b, 200));
}

TEST(ReadyGen, RandomDiffersAcrossSeeds) {
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.percent = 50;
  p.seed    = 1;
  ReadyGen a(p);
  p.seed = 7;
  ReadyGen b(p);
  EXPECT_NE(take(a, 200), take(b, 200));
}

TEST(ReadyGen, RandomHonoursPercentApproximately) {
  // 不追求统计严格，只要求 0 和 100 是确定的、中间档大致成比例。
  for (uint32_t pct : {0u, 10u, 50u, 90u, 100u}) {
    ReadyPattern p;
    p.kind    = ReadyPattern::Random;
    p.seed    = 1234;
    p.percent = pct;
    ReadyGen g(p);
    const size_t n = 4000;
    const size_t hi = count_true(take(g, n));
    SCOPED_TRACE("percent=" + std::to_string(pct));
    if (pct == 0) {
      EXPECT_EQ(hi, 0u);
    } else if (pct == 100) {
      EXPECT_EQ(hi, n);
    } else {
      const double frac = static_cast<double>(hi) / static_cast<double>(n);
      EXPECT_NEAR(frac, pct / 100.0, 0.05);
    }
  }
}

TEST(ReadyGen, ResetRestartsTheSequence) {
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = 99;
  p.percent = 40;
  ReadyGen g(p);
  const auto first = take(g, 50);
  g.reset(p);
  EXPECT_EQ(take(g, 50), first);
}

TEST(ReadyGen, ResetSwitchesPattern) {
  ReadyGen g;                                  // Always
  EXPECT_TRUE(g.next());
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  g.reset(p);
  EXPECT_FALSE(g.next());
}
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | tail -10`
Expected: 编译失败，`fatal error: ready_pattern.h: No such file or directory`。

- [ ] **Step 3: 写 `tb/ready_pattern.h`**

```cpp
#pragma once

#include <cstdint>

namespace tl {

// 背压激励配置。**testbench-only**：spec §3 明确把激励排除在 DUT 之外，
// 两个 DUT 类的行为完全由构造参数决定，没有任何测试专用旋钮。
//
// 字段同型相邻，位置聚合初始化写错顺序不会有编译期诊断。**新增字段一律追加到
// 末尾**，插到中间会静默改变所有已有 `ReadyPattern{...}` 的含义。
struct ReadyPattern {
  enum Kind {
    Always,  // 恒高
    Never,   // 恒低。用于验证看门狗本身有效（负向用例）
    EveryK,  // 每 k 个周期高一次：cycle % k == 0
    Random   // 固定 seed 的 LCG，可复现
  };

  Kind     kind    = Always;
  uint32_t k       = 1;   // EveryK
  uint32_t seed    = 1;   // Random
  uint32_t percent = 50;  // Random，取值 [0, 100]

  // EveryK 的相位：ready 高发生在 (cycle + offset) % k == 0 的周期。
  //
  // 默认 0 意味着**第 0 周期就是高**。这一点很容易踩：想用 EveryK 制造"第一拍
  // 就被拒"的场景时，offset=0 做不到——beat 一出现就被接受，被拒/重新 present
  // 的路径根本不会被走到，测试会绿得毫无意义。那种场景要 offset=1。
  //
  // 本字段是后加的，故排在末尾——插到中间会静默改变所有已有位置初始化的含义。
  uint32_t offset = 0;
};

// 每周期调用一次 next()。序列完全由 ReadyPattern 决定，同 seed 必然同序列——
// 随机背压下的失败必须能原样重放，否则这类测试没有调试价值。
class ReadyGen {
 public:
  explicit ReadyGen(ReadyPattern p = {});

  bool next();
  void reset(ReadyPattern p);

  uint64_t cycle() const { return cycle_; }

 private:
  ReadyPattern p_;
  uint64_t     cycle_ = 0;
  uint32_t     lcg_   = 0;
};

}  // namespace tl
```

- [ ] **Step 4: 写 `tb/ready_pattern.cc`**

```cpp
#include "ready_pattern.h"

#include <cassert>

namespace tl {

ReadyGen::ReadyGen(ReadyPattern p) { reset(p); }

void ReadyGen::reset(ReadyPattern p) {
  assert(p.k > 0 && "EveryK requires k > 0");
  assert(p.percent <= 100 && "percent must be in [0, 100]");
  p_      = p;
  cycle_  = 0;
  // seed 为 0 时 LCG 仍能正常推进（加法常数非零），但显式偏移一下更省心。
  lcg_    = p.seed * 2654435761u + 1u;
}

bool ReadyGen::next() {
  bool r = false;
  switch (p_.kind) {
    case ReadyPattern::Always:
      r = true;
      break;
    case ReadyPattern::Never:
      r = false;
      break;
    case ReadyPattern::EveryK:
      r = ((cycle_ + p_.offset) % p_.k) == 0;
      break;
    case ReadyPattern::Random:
      // Numerical Recipes 的 LCG 参数。取高位而非低位：LCG 低位的周期很短。
      lcg_ = lcg_ * 1664525u + 1013904223u;
      r    = ((lcg_ >> 16) % 100u) < p_.percent;
      break;
  }
  ++cycle_;
  return r;
}

}  // namespace tl
```

- [ ] **Step 5: 跑测试确认通过**

Run: `cmake -S . -B build && cmake --build build --target check 2>&1 | tail -5`
Expected: 新增 9 个 `ReadyGen.*` 全部 PASS；计划 1 的 92 个自测仍绿；23 个集成测试仍红。

- [ ] **Step 6: 门禁**

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

## Task 2: `TlStubSlave` —— 信号级 slave

**Files:**
- Create: `tb/stub_slave.h`
- Create: `tb/stub_slave.cc`
- Test: `test/test_stubs.cc`

`TlStubSlave` 站在 tick 契约的**组合侧**（在 master 之后 tick），可组合依赖本周期的 `*A.valid`。三种用法：

1. `set_a_ready_pattern()` —— 给**真** master 施加任意 A 侧背压
2. `set_auto_respond(n)` —— 按 Table 15 自动应答，延迟 n（含 0）
3. `drive_d()` —— 手工注入**任意** D beat，包括非法值。这是 checker D 侧负向自检的唯一手段

- [ ] **Step 1: 写失败的测试**

Create `test/test_stubs.cc`:

```cpp
#include <gtest/gtest.h>

#include <vector>

#include "ready_pattern.h"

using namespace tl;

namespace {

// 连续取 n 个周期的 ready 序列
std::vector<bool> take(ReadyGen& g, size_t n) {
  std::vector<bool> v;
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) v.push_back(g.next());
  return v;
}

size_t count_true(const std::vector<bool>& v) {
  size_t c = 0;
  for (bool b : v) c += b ? 1 : 0;
  return c;
}

}  // namespace

TEST(ReadyGen, AlwaysIsTheDefault) {
  ReadyGen g;
  const auto v = take(g, 20);
  EXPECT_EQ(count_true(v), 20u);
}

TEST(ReadyGen, NeverIsAlwaysLow) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  ReadyGen g(p);
  EXPECT_EQ(count_true(take(g, 20)), 0u);
}

TEST(ReadyGen, EveryKAssertsOnceEveryKCycles) {
  for (uint32_t k : {1u, 2u, 3u, 8u}) {
    ReadyPattern p;
    p.kind = ReadyPattern::EveryK;
    p.k    = k;
    ReadyGen g(p);
    const auto v = take(g, 24);
    SCOPED_TRACE("k=" + std::to_string(k));
    for (size_t i = 0; i < v.size(); ++i) {
      EXPECT_EQ(v[i], (i % k) == 0) << "cycle " << i;
    }
  }
}

TEST(ReadyGen, EveryKWithKOneIsAlwaysHigh) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 1;
  ReadyGen g(p);
  EXPECT_EQ(count_true(take(g, 16)), 16u);
}

TEST(ReadyGen, RandomIsReproducibleForTheSameSeed) {
  // 可复现是硬要求：随机背压下的失败必须能原样重放。
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = 42;
  p.percent = 50;
  ReadyGen a(p), b(p);
  EXPECT_EQ(take(a, 200), take(b, 200));
}

TEST(ReadyGen, RandomDiffersAcrossSeeds) {
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.percent = 50;
  p.seed    = 1;
  ReadyGen a(p);
  p.seed = 7;
  ReadyGen b(p);
  EXPECT_NE(take(a, 200), take(b, 200));
}

TEST(ReadyGen, RandomHonoursPercentApproximately) {
  // 不追求统计严格，只要求 0 和 100 是确定的、中间档大致成比例。
  for (uint32_t pct : {0u, 10u, 50u, 90u, 100u}) {
    ReadyPattern p;
    p.kind    = ReadyPattern::Random;
    p.seed    = 1234;
    p.percent = pct;
    ReadyGen g(p);
    const size_t n = 4000;
    const size_t hi = count_true(take(g, n));
    SCOPED_TRACE("percent=" + std::to_string(pct));
    if (pct == 0) {
      EXPECT_EQ(hi, 0u);
    } else if (pct == 100) {
      EXPECT_EQ(hi, n);
    } else {
      const double frac = static_cast<double>(hi) / static_cast<double>(n);
      EXPECT_NEAR(frac, pct / 100.0, 0.05);
    }
  }
}

TEST(ReadyGen, ResetRestartsTheSequence) {
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = 99;
  p.percent = 40;
  ReadyGen g(p);
  const auto first = take(g, 50);
  g.reset(p);
  EXPECT_EQ(take(g, 50), first);
}

TEST(ReadyGen, ResetSwitchesPattern) {
  ReadyGen g;                                  // Always
  EXPECT_TRUE(g.next());
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  g.reset(p);
  EXPECT_FALSE(g.next());
}
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake --build build -j 2>&1 | tail -10`
Expected: `fatal error: stub_slave.h: No such file or directory`。

- [ ] **Step 3: 写 `tb/stub_slave.h`**

```cpp
#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "ready_pattern.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 信号级 slave。**不是** DUT，不建模内存，只按指令拨信号。
//
// tick 契约：处于组合侧，在 master 之后 tick，可组合依赖本周期的 *A.valid。
//
// 三种用途：
//   1. set_a_ready_pattern()  给真 master 施加任意 A 侧背压
//   2. set_auto_respond(n)    按 Table 15 自动应答，延迟 n（含 0）
//   3. drive_d()              手工注入任意 D beat（含非法值）——checker D 侧
//                             负向自检的唯一手段
// 2 和 3 互斥：调用 drive_d() 会关掉自动应答。
class TlStubSlave {
 public:
  explicit TlStubSlave(const LinkParams& p);

  InPort<ChanA>  A;
  OutPort<ChanD> D;

  void set_a_ready_pattern(ReadyPattern p);

  // ready 是否只在 *A.valid 为真时才拉高。§4.1 允许 ready 组合依赖 valid。
  void set_a_ready_only_when_valid(bool on);

  // 开启自动应答（关闭手工注入）。响应在请求被接受后第 n 个周期出现在 D 上。
  void set_auto_respond(uint32_t latency_n);

  // 手工注入（关闭自动应答）。下一次 tick() 起生效；valid=false 表示撤回。
  void drive_d(const ChanD& sig, bool valid);

  const std::vector<ChanA>& accepted() const { return accepted_; }

  void tick();

 private:
  struct Pending {
    ChanD    rsp;
    uint64_t ready_cycle;
  };

  LinkParams p_;
  ReadyGen   a_gen_;
  bool       ready_only_when_valid_ = false;

  bool     auto_respond_ = false;
  uint32_t latency_n_    = 0;
  std::deque<Pending> queue_;

  bool  manual_        = false;
  ChanD manual_sig_{};
  bool  manual_valid_  = false;

  std::vector<ChanA> accepted_;
  uint64_t cycle_ = 0;
};

}  // namespace tl
```

- [ ] **Step 4: 写 `tb/stub_slave.cc`**

```cpp
#include "stub_slave.h"

namespace tl {

TlStubSlave::TlStubSlave(const LinkParams& p) : p_(p), a_gen_(ReadyPattern{}) {}

void TlStubSlave::set_a_ready_pattern(ReadyPattern p) { a_gen_.reset(p); }

void TlStubSlave::set_a_ready_only_when_valid(bool on) {
  ready_only_when_valid_ = on;
}

void TlStubSlave::set_auto_respond(uint32_t latency_n) {
  auto_respond_ = true;
  manual_       = false;
  latency_n_    = latency_n;
  queue_.clear();   // 切换模式时清空：否则旧模式遗留的 beat 会在之后忽然冒出来
}

void TlStubSlave::drive_d(const ChanD& sig, bool valid) {
  manual_       = true;
  auto_respond_ = false;
  manual_sig_   = sig;
  manual_valid_ = valid;
  queue_.clear();
}

void TlStubSlave::tick() {
  // ---- A 侧：算 ready，检测握手 ----
  // 组合侧：可以读本周期的 *A.valid（§4.1 允许 ready 依赖 valid）。
  bool ready = a_gen_.next();
  if (ready_only_when_valid_ && !*A.valid) ready = false;
  A.ready = ready;

  // 用 A.fire() 而非手写 *A.valid && A.ready：前者带"端口未 bind"的具名断言，
  // 手写版在未 bind 时只会是一次无信息的段错误。
  const bool a_fire = A.fire();
  if (a_fire) {
    accepted_.push_back(*A.sig);
    if (auto_respond_) {
      ChanD r;
      // Table 15：配对是唯一的
      r.opcode = (A.sig->opcode == OpA::Get) ? OpD::AccessAckData
                                             : OpD::AccessAck;
      r.size   = A.sig->size;     // §7.2.4/5 回声
      r.source = A.sig->source;   // §6.4 回声
      r.param  = 0;               // Table 19/20 恒 0
      queue_.push_back(Pending{r, cycle_ + latency_n_});
    }
  }

  // ---- D 侧 ----
  if (manual_) {
    D.sig   = manual_sig_;
    D.valid = manual_valid_;
  } else {
    // 顺序是 load-bearing：**先 present，再判握手**。
    //
    // 反过来写（先拿上一拍的 D.valid 去和本拍的 *D.ready 比、再重算 D.valid）会
    // 让 d_ready 拉高的那一拍同时 pop 掉 beat 并落下 d_valid。而 monitor 在
    // slave.tick() 之后采样、以 `d_valid && *d_ready` 判握手，于是它看到的永远是
    // "停滞时 valid=1/ready=0，接受时 valid=0/ready=1"——一次握手都观测不到，
    // 在途条目永不退休，跑久了还会误报 NO_PROGRESS / D_STALL。
    // 只有 d_ready 一开始就为高时才碰巧正确，所以这个 bug 在无背压时是隐形的。
    //
    // §5 rule 2：被拒的 beat 必须继续 present 且内容不变，故 present 分支不看
    // ready，只看队首是否到期。
    if (!queue_.empty() && queue_.front().ready_cycle <= cycle_) {
      D.sig   = queue_.front().rsp;
      D.valid = true;
    } else {
      D.valid = false;
    }

    // 此刻 D.valid 是本拍新写的值，*D.ready 是本拍 master 写的值——两者相与
    // 正是**本拍**的握手，与 monitor 采样到的完全一致。
    // 注意 pop 之后 D.valid 仍保持为真：d_valid 必须贯穿被接受的那一拍，
    // 下一拍才落下。
    if (D.valid && *D.ready) queue_.pop_front();
  }

  ++cycle_;
}

}  // namespace tl
```

延迟语义的细节：`ready_cycle = cycle_ + latency_n_`，而 `D.valid` 在 `ready_cycle <= cycle_` 时拉高。`n=0` 时请求被接受的那一周期 `ready_cycle == cycle_`，同一次 `tick()` 内 D 就被拉高——这正是 §4.2 允许的零延迟 slave。

- [ ] **Step 5: 跑测试确认通过**

Run: `cmake -S . -B build && cd build && ctest --output-on-failure -R 'StubSlaveTest' 2>&1 | tail -5`
Expected: 12 个测试全部 PASS。

- [ ] **Step 6: 确认无回归 + 门禁**

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -3`
Expected: `100% tests passed`。

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

## Task 3: `TlStubMaster` —— 信号级 master

**Files:**
- Create: `tb/stub_master.h`
- Create: `tb/stub_master.cc`
- Test: `test/test_stubs.cc`（追加）

`TlStubMaster` 站在 tick 契约的**寄存侧**（先 tick），与真 master 的时序位置一致：算 `A.valid`/`A.sig`/`D.ready` 时只读自身状态，在 `tick()` 开头检测上周期的握手。

两种用途：给**真** slave 施加 D 侧背压（唯一能触发 slave"被拒后重新 present"义务的手段），以及为 checker A 侧负向自检注入任意 beat。

- [ ] **Step 1: 追加失败的测试**

在 `test/test_stubs.cc` 顶部 include 区加上 `#include "stub_master.h"`，然后追加到文件末尾：

```cpp
// ---- stub master 单独测：手工扮演 slave 侧的端口 ----

class StubMasterTest : public ::testing::Test {
 protected:
  LinkParams p_;
  InPort<ChanA>  a_in_;                  // 扮演 slave 的 A 输入
  OutPort<ChanD> d_out_;                 // 扮演 slave 的 D 输出
  std::unique_ptr<TlStubMaster> m_;

  void SetUp() override {
    m_ = std::make_unique<TlStubMaster>(p_);
    bind(m_->A, a_in_);
    bind(d_out_, m_->D);
    a_in_.ready = true;
  }

  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  void tick() { m_->tick(); }
};

TEST_F(StubMasterTest, DriveATakesEffectOnTheNextTick) {
  EXPECT_FALSE(m_->A.valid);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/4), true);
  EXPECT_FALSE(m_->A.valid) << "drive_a 不应立即改变端口";
  tick();
  EXPECT_TRUE(m_->A.valid);
  EXPECT_EQ(m_->A.sig.source, 4u);
  EXPECT_EQ(m_->A.sig.address, 0x1000ull);
}

TEST_F(StubMasterTest, DrivenBeatPersistsUntilChanged) {
  // 不再调用 drive_a 时 beat 保持——用于测 slave 在背压下的行为
  m_->drive_a(legal_get(0x1000, 3), true);
  for (int i = 0; i < 5; ++i) {
    tick();
    EXPECT_TRUE(m_->A.valid);
    EXPECT_EQ(m_->A.sig.address, 0x1000ull);
  }
}

TEST_F(StubMasterTest, ValidCanBeRetracted) {
  // §4.1：TileLink 的 valid **不是** irrevocable，被拒后下一周期可撤回
  m_->drive_a(legal_get(0x1000, 3), true);
  tick();
  EXPECT_TRUE(m_->A.valid);
  m_->drive_a(ChanA{}, false);
  tick();
  EXPECT_FALSE(m_->A.valid);
}

TEST_F(StubMasterTest, AFiredLastCycleReflectsTheHandshake) {
  m_->drive_a(legal_get(0x1000, 3), true);
  a_in_.ready = true;
  tick();                                 // 本拍才开始驱动 valid
  EXPECT_FALSE(m_->a_fired_last_cycle()) << "上一拍还没驱动 valid";
  tick();
  EXPECT_TRUE(m_->a_fired_last_cycle());
}

TEST_F(StubMasterTest, AFiredIsFalseWhenRejected) {
  m_->drive_a(legal_get(0x1000, 3), true);
  a_in_.ready = false;
  tick();
  tick();
  EXPECT_FALSE(m_->a_fired_last_cycle());
}

TEST_F(StubMasterTest, DReadyFollowsThePattern) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 4;
  m_->set_d_ready_pattern(p);
  for (int i = 0; i < 12; ++i) {
    tick();
    EXPECT_EQ(m_->D.ready, (i % 4) == 0) << "cycle " << i;
  }
}

TEST_F(StubMasterTest, CapturedRecordsAcceptedResponses) {
  ChanD r;
  r.opcode = OpD::AccessAckData;
  r.source = 6;
  r.size   = 3;
  r.data   = 0xfeedfacecafebeefull;
  d_out_.sig   = r;
  d_out_.valid = true;
  tick();                       // 本拍 m_ 把 D.ready 拉高
  ASSERT_TRUE(m_->D.ready);
  tick();                       // 下一拍开头检测到上周期的握手
  ASSERT_EQ(m_->captured().size(), 1u);
  EXPECT_EQ(m_->captured()[0].source, 6u);
  EXPECT_EQ(m_->captured()[0].data, 0xfeedfacecafebeefull);
}

TEST_F(StubMasterTest, RejectedResponsesAreNotCaptured) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  m_->set_d_ready_pattern(p);
  d_out_.sig.opcode = OpD::AccessAck;
  d_out_.valid      = true;
  for (int i = 0; i < 10; ++i) tick();
  EXPECT_TRUE(m_->captured().empty());
}

TEST_F(StubMasterTest, DReadyNeverDependsOnAValid) {
  // §4.2 (p.21) 点名 "holds d_ready LOW while a_valid is HIGH" 是死锁源。
  // stub 的 d_ready 只由 pattern 决定，与 A 侧无关——这条守的是别把它写歪。
  m_->drive_a(legal_get(0x1000, 3), true);
  tick();
  ASSERT_TRUE(m_->A.valid);
  EXPECT_TRUE(m_->D.ready) << "d_ready 不得因 a_valid 为高而拉低";
}
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake --build build -j 2>&1 | tail -8`
Expected: `fatal error: stub_master.h: No such file or directory`。

- [ ] **Step 3: 写 `tb/stub_master.h`**

```cpp
#pragma once

#include <cstdint>
#include <vector>

#include "ready_pattern.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 信号级 master。**不是** DUT，没有事务层、不管 source 分配、不算 mask。
//
// tick 契约：处于寄存侧，先 tick。算 A.valid / A.sig / D.ready 时只读自身状态
// （§4.1 禁止 ready -> valid 的组合路径），在 tick() 开头检测**上周期**的握手。
//
// 两种用途：
//   1. set_d_ready_pattern()  给真 slave 施加 D 侧背压。这是唯一能触发 slave
//      "被拒后必须重新 present"（§5 rule 2）义务的手段
//   2. drive_a()              注入任意 A beat（含非法值）——checker A 侧负向
//      自检的唯一手段
class TlStubMaster {
 public:
  explicit TlStubMaster(const LinkParams& p);

  OutPort<ChanA> A;
  InPort<ChanD>  D;

  // 自**下一次** tick() 起驱动该 beat；不再调用则保持。valid=false 表示撤回
  // （§4.1 允许：TileLink 的 valid 不是 irrevocable）。
  void drive_a(const ChanA& sig, bool valid);

  void set_d_ready_pattern(ReadyPattern p);

  // 上一周期 A 是否完成握手。
  bool a_fired_last_cycle() const { return a_fired_; }

  // 已接受的 D beat，按接受顺序。
  const std::vector<ChanD>& captured() const { return captured_; }

  void tick();

 private:
  LinkParams p_;
  ReadyGen   d_gen_;

  ChanA next_sig_{};
  bool  next_valid_ = false;
  bool  a_fired_    = false;

  std::vector<ChanD> captured_;
  uint64_t cycle_ = 0;
};

}  // namespace tl
```

- [ ] **Step 4: 写 `tb/stub_master.cc`**

```cpp
#include "stub_master.h"

namespace tl {

TlStubMaster::TlStubMaster(const LinkParams& p) : p_(p), d_gen_(ReadyPattern{}) {}

void TlStubMaster::drive_a(const ChanA& sig, bool valid) {
  next_sig_   = sig;
  next_valid_ = valid;
}

void TlStubMaster::set_d_ready_pattern(ReadyPattern p) { d_gen_.reset(p); }

void TlStubMaster::tick() {
  // ---- 先检测上周期的握手 ----
  // 此刻 A.valid / D.ready 还是自己上周期驱动的值，*A.ready / *D.valid 还是
  // slave 上周期算出的值（slave 在我们之后 tick，本周期尚未运行）。
  // 两两相与，得到的正是上周期的握手结果——这就是寄存侧的语义。
  a_fired_ = A.valid && *A.ready;
  if (D.ready && *D.valid) captured_.push_back(*D.sig);

  // ---- 再驱动本周期的输出 ----
  A.sig   = next_sig_;
  A.valid = next_valid_;
  // d_ready 只由 pattern 决定：绝不能因 A.valid 为高而拉低，§4.2 (p.21) 点名
  // 那是死锁源。
  D.ready = d_gen_.next();

  ++cycle_;
}

}  // namespace tl
```

- [ ] **Step 5: 跑测试确认通过**

Run: `cmake -S . -B build && cd build && ctest --output-on-failure -R 'StubMasterTest' 2>&1 | tail -5`
Expected: 9 个测试全部 PASS。

- [ ] **Step 6: 确认无回归 + 门禁**

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -3`
Expected: `100% tests passed`。

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

## Task 4: `StubTb` fixture —— stub ↔ stub + monitor

**Files:**
- Create: `tb/stub_tb.h`
- Create: `tb/stub_tb.cc`
- Test: `test/test_stubs.cc`（追加）

这个 fixture 是本计划的关键设施：把两个 stub 对接、挂上 monitor，于是**任意**信号组合都能构造出来，checker 的每一条规则都能被单独触发验证——而这一切不需要 DUT 存在。

- [ ] **Step 1: 追加失败的测试**

顶部 include 加 `#include "stub_tb.h"`，然后追加到 `test/test_stubs.cc` 末尾：

```cpp
// ---- StubTb：两个 stub 对接 + monitor ----

class StubTbSelfTest : public StubTb {};

TEST_F(StubTbSelfTest, BuildWiresBothDirections) {
  build();
  ASSERT_NE(s_->A.sig, nullptr);
  ASSERT_NE(m_->A.ready, nullptr);
  ASSERT_NE(m_->D.sig, nullptr);
  ASSERT_NE(s_->D.ready, nullptr);
}

TEST_F(StubTbSelfTest, LegalTrafficProducesNoViolations) {
  build();
  s_->set_auto_respond(1);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(10);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(StubTbSelfTest, ZeroLatencyRequestAndResponseRetireInTheSameCycle) {
  build();
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(5);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(StubTbSelfTest, HasRuleFindsAReportedViolation) {
  build();
  expect_violations_ = true;
  ChanA bad = legal_get(0x1000, 2);
  bad.address = 0x1002;             // size=2 需 4 字节对齐
  m_->drive_a(bad, true);
  run(2);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
  EXPECT_FALSE(has_rule(rule::kDPairing));
}

TEST_F(StubTbSelfTest, CycleCounterAdvances) {
  build();
  EXPECT_EQ(cycle(), 0u);
  run(7);
  EXPECT_EQ(cycle(), 7u);
}

TEST_F(StubTbSelfTest, ReportIncludesWaveform) {
  build();
  run(3);
  EXPECT_NE(report().find("cycle"), std::string::npos);
  EXPECT_NE(report().find("a_data"), std::string::npos);
}
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake --build build -j 2>&1 | tail -8`
Expected: `fatal error: stub_tb.h: No such file or directory`。

- [ ] **Step 3: 写 `tb/stub_tb.h`**

```cpp
#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include "monitor.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 两个 stub 对接 + monitor。DUT 完全不参与，故本 fixture 上的测试**全部跑绿**。
//
// 存在意义：checker 的 20 条不变式需要被负向验证（"注入违规，断言 checker 报出
// 对应规则"），而这要求能构造任意信号组合，包括真 DUT 永远不会产生的非法值。
// 未经负向验证的 checker 等于没有——若某条规则写反了，正向测试全绿也发现不了。
class StubTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, WatchdogLimits w = {});

  // 推进 n 个周期，顺序与真 DUT 一致：master -> slave -> monitor.sample()
  void run(uint64_t cycles);

  uint64_t cycle() const { return cycle_; }

  size_t nviol() const { return mon_->violations().size(); }
  const Violation& last() const { return mon_->violations().back(); }

  // 是否报出过该规则。负向用例用它断言"恰好这条规则被触发"。
  bool has_rule(const char* r) const;

  // 违规清单 + 波形转储，供失败信息使用。
  std::string report() const;

  // 构造一个合法的 beat。
  //
  // 想构造**非法** beat 时，先用这些 helper 建一个合法的，再手工覆写目标字段。
  // 不要直接给 helper 传非法参数：它们内部调用 active_mask，而后者断言 size 与
  // 对齐，会在 helper 里就 abort，根本走不到 monitor。
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const;
  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
                       uint32_t src = 0) const;
  ChanA legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                          uint32_t src = 0) const;

  // 按 Table 15 构造该请求的唯一合法响应。
  ChanD ack_for(const ChanA& a) const;

  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlStubMaster> m_;
  std::unique_ptr<TlStubSlave>  s_;
  std::unique_ptr<TlMonitor>    mon_;

  bool     expect_violations_ = false;  // 负向用例置 true 以关闭 TearDown 断言
  uint64_t cycle_ = 0;
};

}  // namespace tl
```

- [ ] **Step 4: 写 `tb/stub_tb.cc`**

```cpp
#include "stub_tb.h"

#include <cstring>

namespace tl {

void StubTb::build(const LinkParams& p, WatchdogLimits w) {
  p_  = p;
  m_  = std::make_unique<TlStubMaster>(p);
  s_  = std::make_unique<TlStubSlave>(p);
  bind(m_->A, s_->A);   // A: master -> slave
  bind(s_->D, m_->D);   // D: slave  -> master
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;
}

void StubTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    // 与 TlTb::run 完全相同的顺序：master 是寄存侧、slave 是组合侧，
    // monitor 在两者之后采样。
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool StubTb::has_rule(const char* r) const {
  for (const Violation& v : mon_->violations()) {
    // 指针相等只作为快路径，**不能**作为唯一判据。
    //
    // 计划原文写的是「规则是具名常量，指针比较即精确」，但那个前提不成立：
    // `rule::kX` 是 `inline constexpr const char*`，其初值是**读取它的那个翻译
    // 单元自己那份**字符串字面量的地址。字面量不保证跨 TU 合并，而 constexpr 的
    // 读取又会被就地常量折叠，于是 monitor.cc 里 fail() 存下的指针，和 test_*.cc
    // 里传进来的指针是两个不同的地址（g++ -O0 实测不等）。
    //
    // 后果比「漏报」严重得多：`EXPECT_TRUE(has_rule(x))` 恒红，而
    // `EXPECT_FALSE(has_rule(x))` 恒绿——负向自检会静默假绿，正是本 fixture
    // 存在的目的所要消灭的失败模式。故以文本比较兜底。
    if (v.rule == r || std::strcmp(v.rule, r) == 0) return true;
  }
  return false;
}

std::string StubTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s + mon_->waveform();
}

ChanA StubTb::legal_get(uint64_t addr, uint8_t size, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Get;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_put_full(uint64_t addr, uint8_t size, data_t data,
                             uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::PutFullData;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                                uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::PutPartialData;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = mask;
  return a;
}

ChanD StubTb::ack_for(const ChanA& a) const {
  ChanD d;
  d.opcode = (a.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
  d.size   = a.size;
  d.source = a.source;
  return d;
}

void StubTb::TearDown() {
  if (expect_violations_ || !mon_) return;
  EXPECT_TRUE(mon_->violations().empty()) << report();
}

}  // namespace tl
```

`has_rule` **必须做文本比较**，指针相等只能当快路径。

看起来「规则是具名常量，`fail()` 存的就是同一个指针」很自然，但这个前提**不成立**：`rule::kX` 是 `inline constexpr const char*`，其初值是**读取它的那个翻译单元自己那份**字符串字面量的地址；字面量不保证跨 TU 合并，而 constexpr 读取又会被就地常量折叠。于是 `monitor.cc` 里 `fail()` 存下的指针，与 `test_*.cc` 里传进来的可能是两个不同地址（`g++ -O0` 实测不等）。

后果比「漏报」严重得多：`EXPECT_TRUE(has_rule(x))` **恒红**，而 `EXPECT_FALSE(has_rule(x))` **恒空绿**——负向自检会静默假绿，恰恰是本 fixture 存在的目的所要消灭的失败模式。计划 1 的 `test_monitor.cc` 一直用 `EXPECT_STREQ`，那才是对的。

- [ ] **Step 5: 跑测试确认通过**

Run: `cmake -S . -B build && cd build && ctest --output-on-failure -R 'StubTbSelfTest' 2>&1 | tail -5`
Expected: 6 个测试全部 PASS。

- [ ] **Step 6: 确认无回归 + 门禁**

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -3`
Expected: `100% tests passed`。

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

## Task 5: `test_checker.cc` —— 经 stub 路径的 checker 负向自检

**Files:**
- Create: `test/test_checker.cc`

### 范围说明：为什么不是 20 条规则各来一遍

计划 1 的 `test/test_monitor.cc` 已经逐条负向验证过全部 20 条不变式，并做过变异测试确认每条测试都真的会因对应规则被破坏而失败。那些测试**直接**驱动 monitor 挂着的端口，测的是 `check_a` / `check_d` 本身。

本文件测的是**另一件事**：经过真实的 stub → monitor 路径，违规仍然能被注入并报出。它回答的问题是"stub 的表达能力够不够"，而不是"规则写对了没有"。因此这里每**类**规则取一个代表即可；把 20 条重做一遍只是把 `test_monitor.cc` 抄一遍，成本大于收益。

三个看门狗（`A_STALL` / `D_STALL` / `NO_PROGRESS`）例外，全部覆盖：它们依赖跨周期的 `valid`/`ready` 模式，而 stub 的 `ReadyPattern` 才是产生这种模式的自然手段——`test_monitor.cc` 里是手工拨信号模拟的。

- [ ] **Step 1: 写测试**

Create `test/test_checker.cc`:

```cpp
#include <gtest/gtest.h>

#include "ready_pattern.h"
#include "stub_tb.h"

using namespace tl;

// 负向自检：默认打开 expect_violations_，因为每个用例都刻意制造违规。
// 正向对照用例会显式关掉它。
class CheckerTest : public StubTb {
 protected:
  void SetUp() override {
    build();
    expect_violations_ = true;
  }

  // 注入一个 A beat 让它完成一次握手，随后撤回（避免下一拍重复 fire）。
  // 默认 a_ready 恒高，故 run(1) 之内就会握手成立并被 monitor 采样到。
  void inject_a(const ChanA& a) {
    m_->drive_a(a, true);
    run(1);
    m_->drive_a(ChanA{}, false);
  }

  // 注入一个 D beat 让它完成一次握手，随后撤回。
  // drive_d 会关掉自动应答，故这里注入的值原样上线，包括非法值。
  void inject_d(const ChanD& d) {
    s_->drive_d(d, true);
    run(1);
    s_->drive_d(ChanD{}, false);
  }
};

// ================= 正向对照 =================

TEST_F(CheckerTest, LegalTrafficProducesNoViolations) {
  expect_violations_ = false;
  s_->set_auto_respond(1);
  for (uint32_t src = 0; src < 4; ++src) {
    m_->drive_a(legal_get(0x1000 + src * 8, 3, src), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(CheckerTest, CorruptOnPutsIsLegal) {
  // a_corrupt 的规则不对称：Table 17/18 让它对 Put 有意义，只有 Table 16 把它
  // 对 Get 保留为 0。这条对照防止 A_CORRUPT_GET 被写成无条件检查。
  expect_violations_ = false;
  ChanA a = legal_put_full(0x1000, 3, 0x1122334455667788ull, 0);
  a.corrupt = true;
  inject_a(a);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(CheckerTest, DeniedAccessAckWithoutCorruptIsLegal) {
  // 被拒的**写**响应形态是 {denied=1, corrupt=0}（Table 19 的 d_corrupt 恒 0
  // 是无条件的）。这条对照防止 denied => corrupt 被写成通用规则。
  expect_violations_ = false;
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/0);
  inject_a(a);
  ChanD d  = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  inject_d(d);
  EXPECT_EQ(nviol(), 0u) << report();
}

// ================= A 侧：每类规则一个代表 =================

TEST_F(CheckerTest, DetectsMisalignedAddress) {
  // 构造非法 beat 的正确手法：先建合法的，再覆写目标字段。
  // 直接写 legal_get(0x1002, 2) 会在 helper 内的 active_mask assert 处 abort。
  ChanA a = legal_get(0x1000, 2);
  a.address = 0x1002;                 // size=2 需 4 字节对齐
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
}

TEST_F(CheckerTest, DetectsSizeExceedingBusWidth) {
  ChanA a = legal_get(0x1000, 3);
  a.size = 4;                         // w=8 -> max_size=3
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kASize)) << report();
}

TEST_F(CheckerTest, DetectsReservedFieldViolation) {
  ChanA a = legal_get(0x1000, 3);
  a.param = 1;                        // Table 16-18：保留，必须为 0
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParam)) << report();
}

TEST_F(CheckerTest, DetectsOpcodeFromHigherConformanceLevel) {
  ChanA a = legal_get(0x1000, 3);
  a.opcode = static_cast<OpA>(6);     // AcquireBlock，属 TL-C
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(CheckerTest, DetectsCorruptOnGet) {
  ChanA a = legal_get(0x1000, 3);
  a.corrupt = true;                   // Table 16：Get 的 a_corrupt 恒 0
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kACorruptGet)) << report();
}

TEST_F(CheckerTest, DetectsExactMaskViolation) {
  ChanA a = legal_get(0x1000, 2);     // active = 0x0F
  a.mask = 0x07;                      // 少一个 lane
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAMaskExact)) << report();
}

TEST_F(CheckerTest, DetectsSubsetMaskViolation) {
  // size=1 @ 0x1000 -> active = 0x03；0x04 越界
  inject_a(legal_put_partial(0x1000, 1, 0x07, 0));
  EXPECT_TRUE(has_rule(rule::kAMaskSubset)) << report();
}

TEST_F(CheckerTest, DetectsSourceOutOfRange) {
  inject_a(legal_get(0x1000, 3, /*src=*/16));   // o=4 -> [0,16)
  EXPECT_TRUE(has_rule(rule::kASource)) << report();
}

TEST_F(CheckerTest, DetectsSourceReuseWhileOutstanding) {
  inject_a(legal_get(0x1000, 3, /*src=*/5));    // 无响应，仍在途
  inject_a(legal_get(0x1008, 3, /*src=*/5));    // 复用
  EXPECT_TRUE(has_rule(rule::kASourceUnique)) << report();
}

// ================= D 侧：每类规则一个代表 =================

TEST_F(CheckerTest, DetectsResponseWithoutRequest) {
  // §5.1："it is illegal to receive a response without receiving the request"
  ChanD d;
  d.opcode = OpD::AccessAckData;
  d.size   = 3;
  d.source = 6;
  d.data   = 0xdeadbeef;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDSourceEcho)) << report();
}

TEST_F(CheckerTest, DetectsWrongPairing) {
  // Table 15："The listed responses are the only ones possible."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;          // Get 应得 AccessAckData
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(CheckerTest, DetectsSizeMismatch) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.size = 2;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDSize)) << report();
}

TEST_F(CheckerTest, DetectsReservedDFieldViolation) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.param = 1;                        // Table 19/20：保留，必须为 0（2-bit 域）
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDParam)) << report();
}

TEST_F(CheckerTest, DetectsDOpcodeFromHigherConformanceLevel) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(4);     // Grant，属 TL-C
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

TEST_F(CheckerTest, DetectsCorruptOnAccessAck) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;                   // Table 19：保留，必须为 0
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDCorruptAccessAck)) << report();
}

TEST_F(CheckerTest, DetectsDeniedDataResponseWithoutCorrupt) {
  // §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDDeniedNeedsCorrupt)) << report();
}

// ================= 三个看门狗：全部覆盖 =================
// 这三条依赖跨周期的 valid/ready 模式，ReadyPattern 是产生它的自然手段。

TEST_F(CheckerTest, DetectsSlaveStallingAReadyWithNothingOutstanding) {
  // §5 rule 3i。在途表为空时 slave 没有豁免可用，必须最终接受。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/64,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/4});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(10);
  EXPECT_TRUE(has_rule(rule::kAStall)) << report();
}

TEST_F(CheckerTest, SlaveMayRejectAIndefinitelyWhileSomethingIsOutstanding) {
  // §5.2 "Very slow arbiter (conforming)"：D 优先级高于 A，slave 手上有未应答的
  // 请求时无限期拒绝新 A 请求是**合规**的。这条对照防止上面那条被写成无条件检查。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/64,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/4});
  expect_violations_ = false;
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);                                    // 制造一个在途请求
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  m_->drive_a(legal_get(0x1008, 3, /*src=*/1), true);
  run(50);
  EXPECT_FALSE(has_rule(rule::kAStall)) << report();
}

TEST_F(CheckerTest, DetectsMasterStallingDReady) {
  // §5 rule 3：master 在 TL-UL 中没有更高优先级通道，故无豁免，必须最终接受。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/4,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/64});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  m_->set_d_ready_pattern(never);
  s_->set_auto_respond(0);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(10);                                   // slave 一直 present，master 一直拒
  EXPECT_TRUE(has_rule(rule::kDStall)) << report();
}

TEST_F(CheckerTest, DetectsUnansweredRequest) {
  // §5 forward progress
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/64,
                                     /*outstanding_limit=*/10,
                                     /*a_stall_limit=*/64});
  expect_violations_ = true;
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(20);                                   // 从不应答
  EXPECT_TRUE(has_rule(rule::kNoProgress)) << report();
}

TEST_F(CheckerTest, EachWatchdogReportsOnlyOncePerEpisode) {
  // 看门狗每次停滞只报一次，否则日志会被淹没。
  build(LinkParams{}, WatchdogLimits{/*d_stall_limit=*/2,
                                     /*outstanding_limit=*/1000,
                                     /*a_stall_limit=*/2});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(60);
  EXPECT_EQ(nviol(), 1u) << report();
}
```

- [ ] **Step 2: 跑测试确认通过**

Run: `cmake -S . -B build && cd build && ctest --output-on-failure -R 'CheckerTest' 2>&1 | tail -6`
Expected: 24 个测试全部 **PASS**（3 正向对照 + 9 条 A 侧 + 7 条 D 侧 + 5 条看门狗）。本任务不产生红灯——它不依赖 DUT。

若某条 `Detects*` 失败，说明**注入路径**有问题（stub 表达能力不足，或 `inject_*` 的时序不对），而不是规则写错了——规则本身已由 `test_monitor.cc` 逐条验证过。

- [ ] **Step 3: 确认无回归 + 门禁**

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -3`
Expected: `100% tests passed`。

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

## Task 6: `test_timing.cc` —— stub-only 的时序角落

**Files:**
- Create: `test/test_timing.cc`

这些是 spec §9.3 里不依赖 DUT 的部分，**全部跑绿**。它们覆盖的是最容易照 AXI 习惯写错的几条 TileLink 规则。

- [ ] **Step 1: 写测试**

Create `test/test_timing.cc`:

```cpp
#include <gtest/gtest.h>

#include "ready_pattern.h"
#include "stub_tb.h"

using namespace tl;

class TimingTest : public StubTb {
 protected:
  void SetUp() override { build(); }
};

TEST_F(TimingTest, ZeroLatencySlaveRespondsInTheSameCycle) {
  // §4.2 (p.21)："a TL-UL-conforming slave interface may have connected
  // d_valid and d_ready to a_valid and a_ready respectively"
  //
  // 断言四个信号在**同一周期**同时为高。这是 spec 明确允许、而单相 tick 模型
  // 最容易建模不出来的情形——tick 顺序若写反，这条必然失败。
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);

  m_->tick();                 // master 驱动 A.valid、D.ready
  s_->tick();                 // slave 组合地算出 A.ready 与 D.valid
  EXPECT_TRUE(m_->A.valid);
  EXPECT_TRUE(s_->A.ready);
  EXPECT_TRUE(s_->D.valid) << "N=0 时响应必须与请求同周期";
  EXPECT_TRUE(m_->D.ready);
  mon_->sample(0);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, RetractingValidAfterRejectionIsLegal) {
  // §4.1 (p.19)："the sender may change the contents of the control and data
  // signals when a message was not accepted"
  // §5.1 (p.28)："the sender may retract that beat by lowering valid or
  // modifying the control or data signals on the next cycle"
  //
  // TileLink 的 valid **不是** irrevocable。照 AXI 习惯断言"valid 拉高后必须
  // 保持到 ready"会把合法实现判成失败——本用例守的就是 checker 没有这么做。
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  const ChanA first = legal_get(0x1000, 3, /*src=*/0);
  m_->drive_a(first, true);
  run(1);                                   // 被拒
  ASSERT_TRUE(s_->accepted().empty());

  // 下一周期换成完全不同的请求
  m_->drive_a(legal_put_full(0x1008, 2, 0xAABBCCDD, /*src=*/7), true);
  run(1);

  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_TRUE(s_->accepted().empty()) << "ready 恒低，不该有请求被接受";
}

TEST_F(TimingTest, ChangingPayloadWhileRejectedIsLegal) {
  // 同上，但保持 valid 高、只改 payload——也是合法的。
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  for (uint32_t i = 0; i < 5; ++i) {
    m_->drive_a(legal_get(0x1000 + i * 8, 3, /*src=*/i), true);
    run(1);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, AReadyMayDependOnAValid) {
  // §4.1 (p.19)："It is acceptable for a receiver to drive ready in response
  // to valid"。反方向（valid 依赖 ready）才是被禁止的。
  s_->set_a_ready_only_when_valid(true);
  s_->set_auto_respond(1);

  run(3);                                   // 无请求：ready 应保持低
  EXPECT_FALSE(s_->A.ready);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  EXPECT_TRUE(s_->A.ready);
  ASSERT_EQ(s_->accepted().size(), 1u);
  m_->drive_a(ChanA{}, false);
  run(5);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, NoResponseWhileTheRequestIsStillRejected) {
  // §4.2："valid high and ready low on the request channel is illegal if
  // valid high and ready high are on the response channel"
  //
  // 该情形无独立规则常量，由 D_SOURCE_ECHO 覆盖：请求还没被接受，在途表里
  // 就没有条目，响应因此找不到对应请求。这条用例验证那个覆盖真的成立。
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  m_->drive_a(a, true);                     // 一直被拒
  s_->drive_d(ack_for(a), true);            // 却给出响应
  run(2);

  EXPECT_TRUE(has_rule(rule::kDSourceEcho)) << report();
}

TEST_F(TimingTest, SlaveRePresentsARejectedDBeat) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  // 被拒不等于可以丢弃。
  //
  // offset=1 是**必需的**，不是随手写的：ReadyGen 的 EveryK 先判 (cycle+offset)%k
  // 再自增，offset=0 时第 0 周期就是高。而 auto_respond(0) 会让响应在第 0 周期就
  // 出现——于是 beat 一露面就被接受，被拒/重新 present 的路径一次都不会走到，
  // 测试照绿却什么也没测。offset=1 把第一次 ready 推到第 3 周期。
  ReadyPattern k4;
  k4.kind   = ReadyPattern::EveryK;
  k4.k      = 4;
  k4.offset = 1;
  m_->set_d_ready_pattern(k4);
  s_->set_auto_respond(0);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);

  // 显式统计"被拒但仍在 present"的周期数。只断言最终收到是不够的：
  // 那在 beat 从未被拒的情况下同样成立。
  int rejected_cycles = 0;
  for (int i = 0; i < 12; ++i) {
    run(1);
    if (s_->D.valid && !m_->D.ready) ++rejected_cycles;
  }
  EXPECT_GT(rejected_cycles, 0)
      << "D beat 从未被拒，本用例没有测到重新 present 的路径\n" << report();

  ASSERT_EQ(m_->captured().size(), 1u) << report();
  EXPECT_EQ(m_->captured()[0].source, 0u);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, SourceIsReusableOnTheCycleAfterTheResponse) {
  // §6.4："including the cycle on which the response is received" ——
  // 响应被接受的那一周期 ID 仍在途，下一周期才可复用。这条测的是"下一周期"合法。
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/3), true);
  run(1);                                   // 请求与响应同周期完成
  m_->drive_a(ChanA{}, false);
  run(1);
  m_->drive_a(legal_get(0x1008, 3, /*src=*/3), true);   // 复用，合法
  run(1);
  m_->drive_a(ChanA{}, false);
  run(3);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, BackToBackZeroLatencyTrafficStaysClean) {
  // 连续多拍零延迟往返，每拍都换 source。压的是 A-before-D 采样顺序：
  // 顺序写反时同周期的请求/响应会互相看不见。
  s_->set_auto_respond(0);
  for (uint32_t i = 0; i < 12; ++i) {
    m_->drive_a(legal_get(0x1000 + (i % 4) * 8, 3, /*src=*/i % 16), true);
    run(1);
  }
  m_->drive_a(ChanA{}, false);
  run(2);
  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_EQ(m_->captured().size(), 12u) << report();
}
```

- [ ] **Step 2: 跑测试确认通过**

Run: `cmake -S . -B build && cd build && ctest --output-on-failure -R 'TimingTest' 2>&1 | tail -6`
Expected: 8 个测试全部 **PASS**。

`ZeroLatencySlaveRespondsInTheSameCycle` 手工调 `tick()` 而不用 `run()`，是为了能在两次 tick 之间断言信号——这正是单相 tick 模型下唯一能观测"同周期"的方式。

- [ ] **Step 3: 确认无回归 + 门禁**

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -3`
Expected: `100% tests passed`。

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

# Phase 2：依赖 DUT 的用例（终态为红）

> **⚠️ 不得实现 `src/master.cc` 与 `src/slave.cc`。** 下面的测试**预期失败**，那是本计划的正确终态。看到失败时报告清单并停止，不要为了转绿去实现 DUT，也不要削弱断言。

## Task 7: `test_backpressure.cc` 与依赖 DUT 的时序用例

**Files:**
- Create: `test/test_backpressure.cc`
- Modify: `test/test_timing.cc`（追加一条依赖真 master 的用例）

按 spec §8.4 的背压职责矩阵：

| 测什么 | 谁被测 | 谁施压 | 终态 |
|---|---|---|---|
| A 侧**有机**背压下 master 的重试路径 | 真 master + 真 slave | `latency_n × depth` 组合 | 红 |
| A 侧**任意/随机** pattern 下 master 的鲁棒性 | 真 master | `TlStubSlave` | 红 |
| D 侧背压下 slave 重新 present | 真 slave | `TlStubMaster` | 红 |
| master 不得无限期拉低 `d_ready` | 真 master | monitor 的 `D_STALL` 看门狗 | 红 |

前两行用 `TlTb`（真 DUT 两侧）与混合搭法。混合搭法需要一个能把**真 master** 接到 **stub slave** 的 fixture，本任务顺带建立。

- [ ] **Step 1: 在 `tb/stub_tb.h` / `.cc` 中加入混合 fixture**

在 `tb/stub_tb.h` 的 `StubTb` 之后追加（顶部 include 加上 `#include "tl/master.h"` 与 `#include "tl/slave.h"`）：

```cpp
// 真 master + stub slave。用于给真 master 施加任意 A 侧背压 pattern。
// 依赖 DUT，故本 fixture 上的测试**预期失败**，直到开发者填好 TlMaster。
class RealMasterStubSlaveTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, uint32_t d_buf_depth = 1,
             WatchdogLimits w = {});
  void run(uint64_t cycles);
  bool run_until_idle(uint64_t budget);
  uint64_t cycle() const { return cycle_; }
  size_t nviol() const { return mon_->violations().size(); }
  bool has_rule(const char* r) const;
  std::string report() const;
  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlMaster>    m_;
  std::unique_ptr<TlStubSlave> s_;
  std::unique_ptr<TlMonitor>   mon_;
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
};

// stub master + 真 slave。用于给真 slave 施加 D 侧背压 ——
// 这是唯一能触发 slave "被拒后必须重新 present"（§5 rule 2）义务的手段。
class StubMasterRealSlaveTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, uint64_t base = 0x1000,
             uint64_t bytes = 0x1000, uint32_t latency_n = 1,
             uint32_t depth = 1, WatchdogLimits w = {});
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }
  size_t nviol() const { return mon_->violations().size(); }
  bool has_rule(const char* r) const;
  std::string report() const;
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const;
  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlStubMaster> m_;
  std::unique_ptr<TlSlave>      s_;
  std::unique_ptr<TlMonitor>    mon_;
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
};
```

在 `tb/stub_tb.cc` 末尾（`namespace tl` 内）追加：

```cpp
// ---- RealMasterStubSlaveTb ----

void RealMasterStubSlaveTb::build(const LinkParams& p, uint32_t d_buf_depth,
                                  WatchdogLimits w) {
  p_ = p;
  m_ = std::make_unique<TlMaster>(p, d_buf_depth);
  s_ = std::make_unique<TlStubSlave>(p);
  bind(m_->A, s_->A);
  bind(s_->D, m_->D);
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;
}

void RealMasterStubSlaveTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool RealMasterStubSlaveTb::run_until_idle(uint64_t budget) {
  for (uint64_t i = 0; i < budget; ++i) {
    run(1);
    if (m_->idle()) return true;
  }
  ADD_FAILURE() << "master still busy after " << cycle_ << " cycles\n"
                << report();
  return false;
}

bool RealMasterStubSlaveTb::has_rule(const char* r) const {
  for (const Violation& v : mon_->violations()) {
    if (v.rule == r) return true;
  }
  return false;
}

std::string RealMasterStubSlaveTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s + mon_->waveform();
}

void RealMasterStubSlaveTb::TearDown() {
  if (expect_violations_ || !mon_) return;
  EXPECT_TRUE(mon_->violations().empty()) << report();
}

// ---- StubMasterRealSlaveTb ----

void StubMasterRealSlaveTb::build(const LinkParams& p, uint64_t base,
                                  uint64_t bytes, uint32_t latency_n,
                                  uint32_t depth, WatchdogLimits w) {
  p_ = p;
  m_ = std::make_unique<TlStubMaster>(p);
  s_ = std::make_unique<TlSlave>(p, base, bytes, latency_n, depth);
  bind(m_->A, s_->A);
  bind(s_->D, m_->D);
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;
}

void StubMasterRealSlaveTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool StubMasterRealSlaveTb::has_rule(const char* r) const {
  for (const Violation& v : mon_->violations()) {
    if (v.rule == r) return true;
  }
  return false;
}

std::string StubMasterRealSlaveTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s + mon_->waveform();
}

ChanA StubMasterRealSlaveTb::legal_get(uint64_t addr, uint8_t size,
                                       uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Get;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

void StubMasterRealSlaveTb::TearDown() {
  if (expect_violations_ || !mon_) return;
  EXPECT_TRUE(mon_->violations().empty()) << report();
}
```

- [ ] **Step 2: 构建，确认 stub 相关测试仍绿**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | grep -icE "warning|error"; echo "(0=clean)"`
Expected: 0。新 fixture 只是声明+定义，尚无测试使用它。

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -3`
Expected: `100% tests passed`。

- [ ] **Step 3: 写 `test/test_backpressure.cc`**

```cpp
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ready_pattern.h"
#include "stub_tb.h"
#include "tb.h"

using namespace tl;

// ================= A 侧有机背压：真 master + 真 slave =================
// 背压来自 slave 的 latency_n / depth，不是人为旋钮 —— spec §3 的决定：
// 激励不属于 DUT，DUT 的行为完全由构造参数决定。

class OrganicBackpressureTest
    : public TlTb,
      public ::testing::WithParamInterface<std::pair<uint32_t, uint32_t>> {};

TEST_P(OrganicBackpressureTest, AllTransactionsCompleteUnderOrganicBackpressure) {
  const uint32_t latency_n = GetParam().first;
  const uint32_t depth     = GetParam().second;
  SCOPED_TRACE("latency_n=" + std::to_string(latency_n) +
               " depth=" + std::to_string(depth));
  build(LinkParams{}, latency_n, depth);

  constexpr uint32_t kN = 32;
  for (uint32_t i = 0; i < kN; ++i) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    t.data    = 0xB000000000000000ull + i;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));
  ASSERT_EQ(master_->done().size(), kN);

  for (uint32_t i = 0; i < kN; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));
  ASSERT_EQ(master_->done().size(), 2u * kN);

  for (uint32_t i = 0; i < kN; ++i) {
    EXPECT_EQ(master_->done()[kN + i].data, 0xB000000000000000ull + i)
        << "第 " << i << " 个读回的数据不对";
  }
}

INSTANTIATE_TEST_SUITE_P(
    LatencyAndDepth, OrganicBackpressureTest,
    ::testing::Values(std::make_pair(0u, 1u), std::make_pair(0u, 4u),
                      std::make_pair(1u, 1u), std::make_pair(1u, 4u),
                      std::make_pair(2u, 1u), std::make_pair(5u, 1u),
                      std::make_pair(5u, 4u)));

// ================= A 侧任意 pattern：真 master + stub slave =================

class MasterUnderAStallTest
    : public RealMasterStubSlaveTb,
      public ::testing::WithParamInterface<uint32_t> {};

TEST_P(MasterUnderAStallTest, MasterRetriesUntilAcceptedEveryKCycles) {
  const uint32_t k = GetParam();
  SCOPED_TRACE("every_k=" + std::to_string(k));
  build();
  ReadyPattern p;
  p.kind   = ReadyPattern::EveryK;
  p.k      = k;
  // offset=1 是**必需的**：EveryK 判的是 (cycle + offset) % k == 0，offset=0 时
  // 第 0 周期就是高，于是 master 的第一个 beat 一露面就被接受，这条用例名字里的
  // "retries" 路径一次都不会走到——k=2/3/8 全都会静默变成空测。
  p.offset = (k > 1) ? 1 : 0;
  s_->set_a_ready_pattern(p);
  s_->set_auto_respond(1);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  m_->push(t);

  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(m_->done().size(), 1u) << report();
  EXPECT_EQ(m_->done()[0].opcode, OpD::AccessAckData);

  // 证明"被拒过"而不只是"最终完成了"：offset=1 让第 0 周期 a_ready 为低，
  // 所以请求不可能在第 0 周期握手成功。少了这条，本用例在 offset 被改回 0 时
  // 会重新变成空测而无人知晓。
  if (k > 1) {
    EXPECT_GT(m_->done()[0].a_cycle, 0u)
        << "请求在第 0 周期就被接受了，说明 a_ready 并未拉低过\n" << report();
  }
}

INSTANTIATE_TEST_SUITE_P(EveryK, MasterUnderAStallTest,
                         ::testing::Values(1u, 2u, 3u, 8u));

// 非参数化的用例必须用**独立**的 fixture：在继承了 WithParamInterface 的类上写
// TEST_F，GetParam() 的参数从未被设置，是个隐患。
class MasterDStallTest : public RealMasterStubSlaveTb {};

class MasterUnderRandomAStallTest
    : public RealMasterStubSlaveTb,
      public ::testing::WithParamInterface<std::pair<uint32_t, uint32_t>> {};

TEST_P(MasterUnderRandomAStallTest, AllTransactionsCompleteUnderRandomStall) {
  const uint32_t seed    = GetParam().first;
  const uint32_t percent = GetParam().second;
  SCOPED_TRACE("seed=" + std::to_string(seed) +
               " percent=" + std::to_string(percent));
  // a_stall_limit 必须放宽：percent=10 时出现连续 64 拍 a_ready 低是可能的
  // （每段停滞约 0.1%），那会让 A_STALL 看门狗误报。它对固定 seed 是确定性的，
  // 不会 flaky，但仍是一个潜在的假阳性。
  build(LinkParams{}, /*d_buf_depth=*/1,
        WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/50000,
                       /*a_stall_limit=*/50000});
  ReadyPattern p;
  p.kind    = ReadyPattern::Random;
  p.seed    = seed;
  p.percent = percent;
  s_->set_a_ready_pattern(p);
  s_->set_auto_respond(2);

  constexpr uint32_t kN = 16;
  for (uint32_t i = 0; i < kN; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    m_->push(t);
  }
  // percent=10 时最坏情况很慢，预算给足；超预算说明真死锁而非慢。
  ASSERT_TRUE(run_until_idle(50000)) << report();
  EXPECT_EQ(m_->done().size(), kN) << report();
}

INSTANTIATE_TEST_SUITE_P(
    SeedAndPercent, MasterUnderRandomAStallTest,
    ::testing::Values(std::make_pair(1u, 10u), std::make_pair(1u, 50u),
                      std::make_pair(1u, 90u), std::make_pair(7u, 10u),
                      std::make_pair(42u, 50u), std::make_pair(1337u, 90u)));

TEST_F(MasterDStallTest, NeverReadyIsDetectedAsForwardProgressViolation) {
  // 这条既测 master 不会卡死在内部状态，也测 A_STALL 看门狗真的会响。
  // 调小阈值以缩短耗时。
  build(LinkParams{}, /*d_buf_depth=*/1,
        WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/50,
                       /*a_stall_limit=*/8});
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  m_->push(t);

  EXPECT_FALSE(run_until_idle(200)) << "a_ready 恒低，不可能完成";
  EXPECT_TRUE(has_rule(rule::kAStall)) << report();
}

// ================= D 侧背压：stub master + 真 slave =================

class SlaveUnderDStallTest
    : public StubMasterRealSlaveTb,
      public ::testing::WithParamInterface<uint32_t> {};

TEST_P(SlaveUnderDStallTest, SlaveRePresentsUntilTheMasterAccepts) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  // 这是唯一能验证真 slave 这条义务的搭法。
  const uint32_t k = GetParam();
  SCOPED_TRACE("d_ready every_k=" + std::to_string(k));
  build(LinkParams{}, /*base=*/0x1000, /*bytes=*/0x1000, /*latency_n=*/1,
        /*depth=*/1);
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = k;
  m_->set_d_ready_pattern(p);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);

  // 显式统计"被拒但仍在 present"的周期数。只断言最终收到是不够的——beat 从未
  // 被拒时同样成立，那样 §5 rule 2 的重新 present 路径根本没被走到。
  // k=1 是 always-ready 对照实例，本就不会被拒，故不作要求。
  int rejected_cycles = 0;
  for (uint32_t i = 0; i < 4 * k + 20; ++i) {
    run(1);
    if (s_->D.valid && !m_->D.ready) ++rejected_cycles;
  }
  if (k > 1) {
    EXPECT_GT(rejected_cycles, 0)
        << "D beat 从未被拒，本用例没有测到重新 present 的路径\n" << report();
  }

  ASSERT_EQ(m_->captured().size(), 1u) << report();
  EXPECT_EQ(m_->captured()[0].source, 0u);
  EXPECT_EQ(m_->captured()[0].opcode, OpD::AccessAckData);
  EXPECT_EQ(nviol(), 0u) << report();
}

INSTANTIATE_TEST_SUITE_P(EveryK, SlaveUnderDStallTest,
                         ::testing::Values(1u, 2u, 4u, 8u));

// ================= master 必须最终接受 D =================

TEST_F(MasterDStallTest, MasterEventuallyAcceptsAPresentedDBeat) {
  // §5 rule 3：master 在 TL-UL 中的 D 接收侧没有更高优先级通道（E 仅 TL-C
  // 存在），故无豁免可用，必须无条件最终接受。
  build(LinkParams{}, /*d_buf_depth=*/1,
        WatchdogLimits{/*d_stall_limit=*/32, /*outstanding_limit=*/1000,
                       /*a_stall_limit=*/64});
  s_->set_auto_respond(0);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  m_->push(t);
  ASSERT_TRUE(run_until_idle(500)) << report();

  // 必须先断言事务真的完成了。只写 EXPECT_FALSE(has_rule(kDStall)) 是空断言：
  // 一个什么都不发的 master 同样满足"没有 D_STALL 违规"——本用例正是因此
  // 在骨架下就"通过"了，而它本该是红的。
  ASSERT_EQ(m_->done().size(), 1u)
      << "事务未完成，下面关于 D_STALL 的断言因此说明不了任何问题\n" << report();

  EXPECT_FALSE(has_rule(rule::kDStall))
      << "master 拉低 d_ready 超过了容忍上限\n" << report();
}
```

- [ ] **Step 4: 追加依赖真 master 的时序用例**

追加到 `test/test_timing.cc` 末尾（顶部 include 加 `#include "tb.h"`）：

```cpp
// ================= 依赖真 master：终态为红 =================

class RealMasterTimingTest : public TlTb {};

TEST_F(RealMasterTimingTest, MasterAbsorbsAConcurrentResponse) {
  // §4.2 (p.22)："either proactively deal with the possibility of a concurrent
  // response, or place a buffer on the receiving input port to absorb it"
  //
  // latency_n=0 时 slave 与请求同周期给出响应，而 master 处于寄存侧、要到下一个
  // tick() 才看得到。若 master 没有 D 输入缓冲，这个响应就丢了。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u) << "零延迟响应被丢弃了（缺 D 输入缓冲）";

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.data, 0x04030201EFBEADDEull);
  // 线上同周期，但 master 观察到的最小往返仍是 1 拍——这 1 拍来自寄存输入。
  EXPECT_EQ(r.d_cycle, r.a_cycle);
  EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
}
```

- [ ] **Step 5: 构建**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | grep -icE "warning|error"; echo "(0=clean)"`
Expected: 0。编译错误是真问题（接口不一致），必须修或报告；**运行时**失败才是预期的。

- [ ] **Step 6: 跑测试，确认失败（本任务终态）**

Run: `cd build && ctest --output-on-failure -R 'OrganicBackpressureTest|MasterUnderAStallTest|MasterDStallTest|MasterUnderRandomAStallTest|SlaveUnderDStallTest|RealMasterTimingTest' 2>&1 | tail -30`

Expected: 全部 FAIL。典型形态是 `run_until_idle` 立即返回（骨架的 `idle()` 恒为 `true`）后 `done().size()` 为 0，或 `captured()` 为空。

**逐条确认失败形态**：应当是"没有响应到达"，**不是**崩溃、`assert` abort 或编译问题。若出现 abort，那是真 bug，请报告而不要绕过。

`NeverReadyIsDetectedAsForwardProgressViolation` 是唯一可能**通过**的一条——它断言的是 `run_until_idle` 返回 `false` 且 `A_STALL` 响了，而空骨架 master 不发请求，所以 `A_STALL`（门槛是在途表为空 + `a_valid` 高）也不会响。因此它同样应当失败。如实报告它的实际结果。

- [ ] **Step 7: 确认前面的测试仍全绿**

Run: `cd build && ctest -E 'OpsTest|LatencyTest|SizeSweepTest|OrganicBackpressureTest|MasterUnderAStallTest|MasterDStallTest|MasterUnderRandomAStallTest|SlaveUnderDStallTest|RealMasterTimingTest' 2>&1 | tail -3`
Expected: `100% tests passed`。Task 1-6 产出的 stub、`StubTb`、checker 自检、时序角落全部不依赖 DUT，必须仍绿。

- [ ] **Step 8: 汇总交付状态 + 门禁**

Run: `cd build && ctest 2>&1 | tail -6`

把"不依赖 DUT 的绿"与"依赖 DUT 的红"两类各自的数量报告出来，**不要试图修红的那批**。

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0。

---

## 交付后的状态

| 项 | 状态 |
|---|---|
| `ReadyGen` 可复现背压源 | 完成并验证 |
| `TlStubMaster` / `TlStubSlave` | 完成并验证 |
| `StubTb` / `RealMasterStubSlaveTb` / `StubMasterRealSlaveTb` | 完成并验证 |
| checker 经 stub 路径的负向自检 | 完成，**绿** |
| 时序角落（零延迟、撤回 valid、ready 依赖 valid、重新 present） | 完成，**绿** |
| 背压（有机 / EveryK / 随机 / 恒低） | 完成，**红** |
| `TlMaster` / `TlSlave` 实现 | **留给开发者** |

至此 spec 中列出的全部测试都已落地。开发者按 `include/tl/master.h` 与 `include/tl/slave.h` 的义务清单填实现，红灯会逐条转绿。

**下一轮可以做的（超出当前 spec 范围）**：响应乱序返回（§6.5 允许任意乱序，本轮 slave 按 FIFO）、主动的 `corrupt` / `denied` 错误注入、TL-UH（`ArithmeticData` / `LogicalData` / `Intent`）、TL-C（B/C/E 通道与一致性）、多 master / interconnect 仲裁。乱序上线时记得 `TlScoreboard::check()` 的"响应到达即应用写副作用"需要改成按 `a_cycle` 排序应用——那条注释已经写在代码里。

---

## 附录 A：as-built 状态与审查追加项

Task 1-7 描述的是增量构建过程。每个任务交付后都做了代码审查（含变异测试），审查结果
又追加了下列修改。**以本附录的文件内容为最终状态。**

### 审查改了什么，以及为什么

| 追加项 | 起因 |
|---|---|
| **`TlStubSlave::tick()` 的 D 侧改为"先 present、再判握手"** | 原写法拿上一拍的 `D.valid` 比本拍的 `*D.ready`，于是 `d_ready` 拉高那一拍 beat 被 pop 且 `d_valid` 同时落下。monitor 在 slave.tick() 之后以 `d_valid && *d_ready` 判握手，因此**一次握手都观测不到**，在途条目永不退休，跑久了误报 `NO_PROGRESS`/`D_STALL`。无 D 背压时完全隐形。 |
| **`violations_contain()` 提为自由函数，用 `strcmp` 判据** | 原先三个 fixture 各写一份 `has_rule`，其中两份只做指针比较。`rule::kX` 是 `inline constexpr const char*`，其值是读取方 TU 自己那份字面量的地址（实测二进制里有 4 份拷贝）。于是 `EXPECT_TRUE(has_rule(x))` **恒红**、`EXPECT_FALSE(has_rule(x))` **恒空绿**。一个函数一份实现才不会再漂。 |
| **`ReadyPattern::offset`** | `EveryK` 判的是 `(cycle + offset) % k == 0`，`offset=0` 时**第 0 周期就是高**。于是所有"想让 beat 一露面就被拒"的用例都静默变成空测——`SlaveRePresentsARejectedDBeat` 与 `MasterUnderAStallTest`（k=2/3/8 全部）都中了这一枪。 |
| **`SlaveRePresentsARejectedDBeat` / `SlaveUnderDStallTest` 加"被拒周期数 > 0"守卫** | 只断言"最终收到了"在 beat 从未被拒时同样成立，重新 present 的路径没被走到。 |
| **`MasterUnderAStallTest` 加 `a_cycle > 0` 守卫** | 同上：证明"被拒过"，而不只是"最终完成了"。 |
| **`MasterEventuallyAcceptsAPresentedDBeat` 加 `done().size() == 1` 前置断言** | 原先唯一的断言是"没有 D_STALL 违规"，一个什么都不发的 master 也满足——它因此在骨架下就"通过"了，而本该是红的。 |
| **`ZeroLatencyRequestAndResponseRetireInTheSameCycle` 改用在途表判据** | 原先只断言 `nviol()==0`，把 `StubTb::run()` 的 tick 顺序对调后 §4.2 的同周期性质被破坏，但轨迹仍"合法只是慢一拍"，测试照绿（变异实测存活）。 |
| **`MasterUnderRandomAStallTest` 放宽 `a_stall_limit`** | `percent=10` 下出现连续 64 拍 `a_ready` 低是可能的（约 0.1%/段），会让 A_STALL 误报。对固定 seed 是确定性的，不 flaky，但仍是潜在假阳性。 |
| **`RealMasterStubSlaveTb::TearDown` 补 master idle / a_valid 断言** | 与 `TlTb::TearDown` 对齐；只查"无违规"会让中途卡死的测试悄悄通过。 |
| **`TlStubSlave` 模式切换时清空 `queue_`；`a_fire` 改用 `A.fire()`** | 前者防旧模式遗留 beat 忽然冒出；后者带"端口未 bind"的具名断言，手写版只是无信息段错误。 |

一个反复出现的模式值得记下来：**本计划发现的 bug 里，"名字承诺了却没真正断言"占了一半以上**（4 处）。它们都表现为绿灯，只有变异测试能发现。

### `tb/ready_pattern.h`

```cpp
#pragma once

#include <cstdint>

namespace tl {

// 背压激励配置。**testbench-only**：spec §3 明确把激励排除在 DUT 之外，
// 两个 DUT 类的行为完全由构造参数决定，没有任何测试专用旋钮。
//
// 字段同型相邻，位置聚合初始化写错顺序不会有编译期诊断。**新增字段一律追加到
// 末尾**，插到中间会静默改变所有已有 `ReadyPattern{...}` 的含义。
struct ReadyPattern {
  enum Kind {
    Always,  // 恒高
    Never,   // 恒低。用于验证看门狗本身有效（负向用例）
    EveryK,  // 每 k 个周期高一次：cycle % k == 0
    Random   // 固定 seed 的 LCG，可复现
  };

  Kind     kind    = Always;
  uint32_t k       = 1;   // EveryK
  uint32_t seed    = 1;   // Random
  uint32_t percent = 50;  // Random，取值 [0, 100]

  // EveryK 的相位：ready 高发生在 (cycle + offset) % k == 0 的周期。
  //
  // 默认 0 意味着**第 0 周期就是高**。这一点很容易踩：想用 EveryK 制造"第一拍
  // 就被拒"的场景时，offset=0 做不到——beat 一出现就被接受，被拒/重新 present
  // 的路径根本不会被走到，测试会绿得毫无意义。那种场景要 offset=1。
  //
  // 本字段是后加的，故排在末尾——插到中间会静默改变所有已有位置初始化的含义。
  uint32_t offset = 0;
};

// 每周期调用一次 next()。序列完全由 ReadyPattern 决定，同 seed 必然同序列——
// 随机背压下的失败必须能原样重放，否则这类测试没有调试价值。
class ReadyGen {
 public:
  explicit ReadyGen(ReadyPattern p = {});

  bool next();
  void reset(ReadyPattern p);

  uint64_t cycle() const { return cycle_; }

 private:
  ReadyPattern p_;
  uint64_t     cycle_ = 0;
  uint32_t     lcg_   = 0;
};

}  // namespace tl
```

### `tb/ready_pattern.cc`

```cpp
#include "ready_pattern.h"

#include <cassert>

namespace tl {

ReadyGen::ReadyGen(ReadyPattern p) { reset(p); }

void ReadyGen::reset(ReadyPattern p) {
  assert(p.k > 0 && "EveryK requires k > 0");
  assert(p.percent <= 100 && "percent must be in [0, 100]");
  p_      = p;
  cycle_  = 0;
  // seed 为 0 时 LCG 仍能正常推进（加法常数非零），但显式偏移一下更省心。
  lcg_    = p.seed * 2654435761u + 1u;
}

bool ReadyGen::next() {
  bool r = false;
  switch (p_.kind) {
    case ReadyPattern::Always:
      r = true;
      break;
    case ReadyPattern::Never:
      r = false;
      break;
    case ReadyPattern::EveryK:
      r = ((cycle_ + p_.offset) % p_.k) == 0;
      break;
    case ReadyPattern::Random:
      // Numerical Recipes 的 LCG 参数。取高位而非低位：LCG 低位的周期很短。
      lcg_ = lcg_ * 1664525u + 1013904223u;
      r    = ((lcg_ >> 16) % 100u) < p_.percent;
      break;
  }
  ++cycle_;
  return r;
}

}  // namespace tl
```

### `tb/stub_slave.cc`

```cpp
#include "stub_slave.h"

namespace tl {

TlStubSlave::TlStubSlave(const LinkParams& p) : p_(p), a_gen_(ReadyPattern{}) {}

void TlStubSlave::set_a_ready_pattern(ReadyPattern p) { a_gen_.reset(p); }

void TlStubSlave::set_a_ready_only_when_valid(bool on) {
  ready_only_when_valid_ = on;
}

void TlStubSlave::set_auto_respond(uint32_t latency_n) {
  auto_respond_ = true;
  manual_       = false;
  latency_n_    = latency_n;
  queue_.clear();   // 切换模式时清空：否则旧模式遗留的 beat 会在之后忽然冒出来
}

void TlStubSlave::drive_d(const ChanD& sig, bool valid) {
  manual_       = true;
  auto_respond_ = false;
  manual_sig_   = sig;
  manual_valid_ = valid;
  queue_.clear();
}

void TlStubSlave::tick() {
  // ---- A 侧：算 ready，检测握手 ----
  // 组合侧：可以读本周期的 *A.valid（§4.1 允许 ready 依赖 valid）。
  bool ready = a_gen_.next();
  if (ready_only_when_valid_ && !*A.valid) ready = false;
  A.ready = ready;

  // 用 A.fire() 而非手写 *A.valid && A.ready：前者带"端口未 bind"的具名断言，
  // 手写版在未 bind 时只会是一次无信息的段错误。
  const bool a_fire = A.fire();
  if (a_fire) {
    accepted_.push_back(*A.sig);
    if (auto_respond_) {
      ChanD r;
      // Table 15：配对是唯一的
      r.opcode = (A.sig->opcode == OpA::Get) ? OpD::AccessAckData
                                             : OpD::AccessAck;
      r.size   = A.sig->size;     // §7.2.4/5 回声
      r.source = A.sig->source;   // §6.4 回声
      r.param  = 0;               // Table 19/20 恒 0
      queue_.push_back(Pending{r, cycle_ + latency_n_});
    }
  }

  // ---- D 侧 ----
  if (manual_) {
    D.sig   = manual_sig_;
    D.valid = manual_valid_;
  } else {
    // 顺序是 load-bearing：**先 present，再判握手**。
    //
    // 反过来写（先拿上一拍的 D.valid 去和本拍的 *D.ready 比、再重算 D.valid）会
    // 让 d_ready 拉高的那一拍同时 pop 掉 beat 并落下 d_valid。而 monitor 在
    // slave.tick() 之后采样、以 `d_valid && *d_ready` 判握手，于是它看到的永远是
    // "停滞时 valid=1/ready=0，接受时 valid=0/ready=1"——一次握手都观测不到，
    // 在途条目永不退休，跑久了还会误报 NO_PROGRESS / D_STALL。
    // 只有 d_ready 一开始就为高时才碰巧正确，所以这个 bug 在无背压时是隐形的。
    //
    // §5 rule 2：被拒的 beat 必须继续 present 且内容不变，故 present 分支不看
    // ready，只看队首是否到期。
    if (!queue_.empty() && queue_.front().ready_cycle <= cycle_) {
      D.sig   = queue_.front().rsp;
      D.valid = true;
    } else {
      D.valid = false;
    }

    // 此刻 D.valid 是本拍新写的值，*D.ready 是本拍 master 写的值——两者相与
    // 正是**本拍**的握手，与 monitor 采样到的完全一致。
    // 注意 pop 之后 D.valid 仍保持为真：d_valid 必须贯穿被接受的那一拍，
    // 下一拍才落下。
    if (D.valid && *D.ready) queue_.pop_front();
  }

  ++cycle_;
}

}  // namespace tl
```

### `tb/stub_tb.h`

```cpp
#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include <vector>

#include "monitor.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "tl/master.h"
#include "tl/port.h"
#include "tl/slave.h"
#include "tl/types.h"

namespace tl {

// 违规清单里是否含某条规则。
//
// **必须做文本比较**，指针相等只能当快路径。看起来「规则是具名常量，fail() 存的
// 就是同一个指针」很自然，但这个前提不成立：`rule::kX` 是
// `inline constexpr const char*`，其初值是**读取它的那个翻译单元自己那份**字符串
// 字面量的地址；字面量不保证跨 TU 合并，constexpr 读取又会被就地常量折叠。实测
// 那条规则文本在最终二进制里有 4 份拷贝，`monitor.cc` 存的指针与测试传入的不等。
//
// 后果比「漏报」严重得多：`EXPECT_TRUE(...)` 恒红，`EXPECT_FALSE(...)` **恒空绿**。
//
// 之所以做成自由函数而不是每个 fixture 各写一份成员：它原本就是被抄了三份，
// 其中两份漏了 strcmp 兜底——一个函数一份实现，才不会再漂。
bool violations_contain(const std::vector<Violation>& v, const char* rule);

// 两个 stub 对接 + monitor。DUT 完全不参与，故本 fixture 上的测试**全部跑绿**。
//
// 存在意义：checker 的 20 条不变式需要被负向验证（"注入违规，断言 checker 报出
// 对应规则"），而这要求能构造任意信号组合，包括真 DUT 永远不会产生的非法值。
// 未经负向验证的 checker 等于没有——若某条规则写反了，正向测试全绿也发现不了。
class StubTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, WatchdogLimits w = {});

  // 推进 n 个周期，顺序与真 DUT 一致：master -> slave -> monitor.sample()
  void run(uint64_t cycles);

  uint64_t cycle() const { return cycle_; }

  size_t nviol() const { return mon_->violations().size(); }
  const Violation& last() const { return mon_->violations().back(); }

  // 是否报出过该规则。负向用例用它断言"恰好这条规则被触发"。
  bool has_rule(const char* r) const;

  // 违规清单 + 波形转储，供失败信息使用。
  std::string report() const;

  // 构造一个合法的 beat。
  //
  // 想构造**非法** beat 时，先用这些 helper 建一个合法的，再手工覆写目标字段。
  // 不要直接给 helper 传非法参数：它们内部调用 active_mask，而后者断言 size 与
  // 对齐，会在 helper 里就 abort，根本走不到 monitor。
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const;
  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
                       uint32_t src = 0) const;
  ChanA legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                          uint32_t src = 0) const;

  // 按 Table 15 构造该请求的唯一合法响应。
  ChanD ack_for(const ChanA& a) const;

  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlStubMaster> m_;
  std::unique_ptr<TlStubSlave>  s_;
  std::unique_ptr<TlMonitor>    mon_;

  bool     expect_violations_ = false;  // 负向用例置 true 以关闭 TearDown 断言
  uint64_t cycle_ = 0;
};

// 真 master + stub slave。用于给真 master 施加任意 A 侧背压 pattern。
// 依赖 DUT，故本 fixture 上的测试**预期失败**，直到开发者填好 TlMaster。
class RealMasterStubSlaveTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, uint32_t d_buf_depth = 1,
             WatchdogLimits w = {});
  void run(uint64_t cycles);
  bool run_until_idle(uint64_t budget);
  uint64_t cycle() const { return cycle_; }
  size_t nviol() const { return mon_->violations().size(); }
  bool has_rule(const char* r) const;
  std::string report() const;
  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlMaster>    m_;
  std::unique_ptr<TlStubSlave> s_;
  std::unique_ptr<TlMonitor>   mon_;
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
};

// stub master + 真 slave。用于给真 slave 施加 D 侧背压 ——
// 这是唯一能触发 slave "被拒后必须重新 present"（§5 rule 2）义务的手段。
class StubMasterRealSlaveTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, uint64_t base = 0x1000,
             uint64_t bytes = 0x1000, uint32_t latency_n = 1,
             uint32_t depth = 1, WatchdogLimits w = {});
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }
  size_t nviol() const { return mon_->violations().size(); }
  bool has_rule(const char* r) const;
  std::string report() const;
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const;
  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlStubMaster> m_;
  std::unique_ptr<TlSlave>      s_;
  std::unique_ptr<TlMonitor>    mon_;
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
};

}  // namespace tl
```

### `tb/stub_tb.cc`

```cpp
#include "stub_tb.h"

#include <cstring>

namespace tl {

void StubTb::build(const LinkParams& p, WatchdogLimits w) {
  p_  = p;
  m_  = std::make_unique<TlStubMaster>(p);
  s_  = std::make_unique<TlStubSlave>(p);
  bind(m_->A, s_->A);   // A: master -> slave
  bind(s_->D, m_->D);   // D: slave  -> master
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;
}

void StubTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    // 与 TlTb::run 完全相同的顺序：master 是寄存侧、slave 是组合侧，
    // monitor 在两者之后采样。
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool violations_contain(const std::vector<Violation>& v, const char* rule) {
  for (const Violation& x : v) {
    // 指针相等只是快路径；判据是文本比较。理由见 stub_tb.h 中的说明。
    if (x.rule == rule || std::strcmp(x.rule, rule) == 0) return true;
  }
  return false;
}

bool StubTb::has_rule(const char* r) const {
  return violations_contain(mon_->violations(), r);
}

std::string StubTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s + mon_->waveform();
}

ChanA StubTb::legal_get(uint64_t addr, uint8_t size, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Get;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_put_full(uint64_t addr, uint8_t size, data_t data,
                             uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::PutFullData;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                                uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::PutPartialData;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = mask;
  return a;
}

ChanD StubTb::ack_for(const ChanA& a) const {
  ChanD d;
  d.opcode = (a.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
  d.size   = a.size;
  d.source = a.source;
  return d;
}

void StubTb::TearDown() {
  if (expect_violations_ || !mon_) return;
  EXPECT_TRUE(mon_->violations().empty()) << report();
}

// ---- RealMasterStubSlaveTb ----

void RealMasterStubSlaveTb::build(const LinkParams& p, uint32_t d_buf_depth,
                                  WatchdogLimits w) {
  p_ = p;
  m_ = std::make_unique<TlMaster>(p, d_buf_depth);
  s_ = std::make_unique<TlStubSlave>(p);
  bind(m_->A, s_->A);
  bind(s_->D, m_->D);
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;
}

void RealMasterStubSlaveTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool RealMasterStubSlaveTb::run_until_idle(uint64_t budget) {
  for (uint64_t i = 0; i < budget; ++i) {
    run(1);
    if (m_->idle()) return true;
  }
  ADD_FAILURE() << "master still busy after " << cycle_ << " cycles\n"
                << report();
  return false;
}

bool RealMasterStubSlaveTb::has_rule(const char* r) const {
  return violations_contain(mon_->violations(), r);
}

std::string RealMasterStubSlaveTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s + mon_->waveform();
}

void RealMasterStubSlaveTb::TearDown() {
  if (expect_violations_ || !mon_) return;
  EXPECT_TRUE(mon_->violations().empty()) << report();
  // 与 TlTb::TearDown 对齐：只查"无违规"会让一个中途卡死的测试悄悄通过。
  EXPECT_TRUE(m_->idle()) << "测试结束时 master 仍有未完成事务\n" << report();
  EXPECT_FALSE(m_->A.valid) << "测试结束时 a_valid 仍悬着";
}

// ---- StubMasterRealSlaveTb ----

void StubMasterRealSlaveTb::build(const LinkParams& p, uint64_t base,
                                  uint64_t bytes, uint32_t latency_n,
                                  uint32_t depth, WatchdogLimits w) {
  p_ = p;
  m_ = std::make_unique<TlStubMaster>(p);
  s_ = std::make_unique<TlSlave>(p, base, bytes, latency_n, depth);
  bind(m_->A, s_->A);
  bind(s_->D, m_->D);
  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(m_->A, s_->D);
  cycle_ = 0;
}

void StubMasterRealSlaveTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    m_->tick();
    s_->tick();
    mon_->sample(cycle_);
    ++cycle_;
  }
}

bool StubMasterRealSlaveTb::has_rule(const char* r) const {
  return violations_contain(mon_->violations(), r);
}

std::string StubMasterRealSlaveTb::report() const {
  std::string s = "VIOLATIONS (" + std::to_string(nviol()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s + mon_->waveform();
}

ChanA StubMasterRealSlaveTb::legal_get(uint64_t addr, uint8_t size,
                                       uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Get;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);
  return a;
}

void StubMasterRealSlaveTb::TearDown() {
  if (expect_violations_ || !mon_) return;
  EXPECT_TRUE(mon_->violations().empty()) << report();
}

}  // namespace tl
```

### `test/test_stubs.cc`

```cpp
#include <gtest/gtest.h>

#include <memory>

#include "ready_pattern.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "stub_tb.h"
#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

// stub slave 单独测：手工扮演 master 侧的端口，逐周期驱动。
class StubSlaveTest : public ::testing::Test {
 protected:
  LinkParams p_;
  OutPort<ChanA> a_out_;                 // 扮演 master 的 A 输出
  InPort<ChanD>  d_in_;                  // 扮演 master 的 D 输入
  std::unique_ptr<TlStubSlave> s_;

  void SetUp() override {
    s_ = std::make_unique<TlStubSlave>(p_);
    bind(a_out_, s_->A);
    bind(s_->D, d_in_);
    d_in_.ready = true;                  // 默认永远收得下
  }

  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  ChanA legal_put(uint64_t addr, uint8_t size, data_t data,
                  uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::PutFullData;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.data    = data;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  // 推进一周期。stub slave 是组合侧，所以调用前 A 侧信号必须已就位。
  void tick() { s_->tick(); }
};

TEST_F(StubSlaveTest, AReadyFollowsThePattern) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 3;
  s_->set_a_ready_pattern(p);

  a_out_.valid = false;
  for (int i = 0; i < 9; ++i) {
    tick();
    EXPECT_EQ(s_->A.ready, (i % 3) == 0) << "cycle " << i;
  }
}

TEST_F(StubSlaveTest, NeverReadyMeansAReadyStaysLow) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(p);
  a_out_.sig   = legal_get(0x1000, 3);
  a_out_.valid = true;
  for (int i = 0; i < 20; ++i) {
    tick();
    EXPECT_FALSE(s_->A.ready);
  }
  EXPECT_TRUE(s_->accepted().empty());
}

TEST_F(StubSlaveTest, AcceptedRequestsAreRecorded) {
  a_out_.sig   = legal_get(0x1000, 3, /*src=*/5);
  a_out_.valid = true;
  tick();
  ASSERT_EQ(s_->accepted().size(), 1u);
  EXPECT_EQ(s_->accepted()[0].source, 5u);
  EXPECT_EQ(s_->accepted()[0].address, 0x1000ull);
}

TEST_F(StubSlaveTest, RejectedRequestsAreNotRecorded) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(p);
  a_out_.sig   = legal_get(0x1000, 3);
  a_out_.valid = true;
  tick();
  EXPECT_TRUE(s_->accepted().empty());
}

TEST_F(StubSlaveTest, AutoRespondZeroLatencyAnswersInTheSameCycle) {
  // §4.2："a TL-UL-conforming slave interface may have connected d_valid and
  // d_ready to a_valid and a_ready respectively"
  s_->set_auto_respond(0);
  a_out_.sig   = legal_get(0x1000, 3, /*src=*/2);
  a_out_.valid = true;
  tick();
  EXPECT_TRUE(s_->A.ready);
  ASSERT_TRUE(s_->D.valid) << "N=0 时响应必须与请求同周期出现";
  EXPECT_EQ(s_->D.sig.opcode, OpD::AccessAckData);
  EXPECT_EQ(s_->D.sig.source, 2u);
  EXPECT_EQ(s_->D.sig.size, 3);
}

TEST_F(StubSlaveTest, AutoRespondHonoursLatency) {
  for (uint32_t n : {0u, 1u, 2u, 5u}) {
    SetUp();  // 重建
    s_->set_auto_respond(n);
    a_out_.sig   = legal_get(0x1000, 3, /*src=*/0);
    a_out_.valid = true;
    tick();                       // 周期 0：请求被接受
    a_out_.valid = false;
    SCOPED_TRACE("latency_n=" + std::to_string(n));
    for (uint32_t i = 0; i < n; ++i) {
      EXPECT_FALSE(s_->D.valid) << "响应早于 latency_n 出现（第 " << i << " 拍）";
      tick();
    }
    EXPECT_TRUE(s_->D.valid);
  }
}

TEST_F(StubSlaveTest, AutoRespondPairsOpcodesPerTable15) {
  s_->set_auto_respond(0);
  a_out_.sig   = legal_put(0x1000, 3, 0x1122334455667788ull, 1);
  a_out_.valid = true;
  tick();
  ASSERT_TRUE(s_->D.valid);
  EXPECT_EQ(s_->D.sig.opcode, OpD::AccessAck);  // Put* -> AccessAck
}

TEST_F(StubSlaveTest, AutoRespondEchoesSourceAndSize) {
  s_->set_auto_respond(1);
  a_out_.sig   = legal_get(0x1004, 2, /*src=*/9);
  a_out_.valid = true;
  tick();
  a_out_.valid = false;
  tick();
  ASSERT_TRUE(s_->D.valid);
  EXPECT_EQ(s_->D.sig.source, 9u);  // §6.4 回声
  EXPECT_EQ(s_->D.sig.size, 2);     // §7.2.4/5 回声
  EXPECT_EQ(s_->D.sig.param, 0);    // Table 19/20 恒 0
}

TEST_F(StubSlaveTest, AutoRespondHoldsDBeatUntilAccepted) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  s_->set_auto_respond(0);
  d_in_.ready  = false;                // master 拒收
  a_out_.sig   = legal_get(0x1000, 3);
  a_out_.valid = true;
  tick();
  a_out_.valid = false;
  ASSERT_TRUE(s_->D.valid);
  const ChanD held = s_->D.sig;
  for (int i = 0; i < 10; ++i) {
    tick();
    EXPECT_TRUE(s_->D.valid) << "被拒后必须继续 present";
    EXPECT_EQ(s_->D.sig.source, held.source);
    EXPECT_EQ(s_->D.sig.opcode, held.opcode);
  }
  // 接受的那一拍，d_valid 必须**仍然为高**——握手要求两者同拍同高，而 monitor
  // 正是在 slave.tick() 之后以 `d_valid && *d_ready` 判定握手的。
  // 若这里断言 EXPECT_FALSE，就把"pop 早一拍"的 bug 固化成了规格：那种实现下
  // monitor 永远观测不到 D 握手。
  d_in_.ready = true;
  tick();
  EXPECT_TRUE(s_->D.valid) << "被接受的那一拍 d_valid 必须仍为高";

  // 下一拍才落下（队列已空）。
  tick();
  EXPECT_FALSE(s_->D.valid) << "被接受之后的下一拍应当撤下";
}

TEST_F(StubSlaveTest, DHandshakeIsObservableToAMonitorUnderBackpressure) {
  // 这条守的是上面那个"pop 早一拍"的 bug：它在无背压时完全隐形，只有让 d_ready
  // 延后拉高才暴露。断言的是握手能被**外部观测者**看到——即某一拍上
  // d_valid 与 d_ready 同时为高，这正是 TlMonitor 的判据。
  s_->set_auto_respond(0);
  d_in_.ready  = false;
  a_out_.sig   = legal_get(0x1000, 3);
  a_out_.valid = true;
  tick();
  a_out_.valid = false;

  int handshakes = 0;
  for (int i = 0; i < 6; ++i) {
    if (i == 3) d_in_.ready = true;      // 第 3 拍才收
    tick();
    if (s_->D.valid && d_in_.ready) ++handshakes;
  }
  EXPECT_EQ(handshakes, 1) << "背压下 D 握手必须恰好被观测到一次";
}

TEST_F(StubSlaveTest, ManualDriveDInjectsArbitraryValues) {
  // checker D 侧负向自检的基础：必须能注入**非法**响应。
  ChanD bad;
  bad.opcode = static_cast<OpD>(4);  // Grant，属 TL-C，TL-UL 非法
  bad.param  = 3;                    // 非零，非法
  bad.source = 7;
  bad.size   = 1;
  s_->drive_d(bad, true);
  tick();
  ASSERT_TRUE(s_->D.valid);
  EXPECT_EQ(static_cast<uint8_t>(s_->D.sig.opcode), 4);
  EXPECT_EQ(s_->D.sig.param, 3);
  EXPECT_EQ(s_->D.sig.source, 7u);
}

TEST_F(StubSlaveTest, ManualDriveDCanBeRetracted) {
  // §4.1：被拒后下一周期撤回 valid 是合法的
  s_->drive_d(ChanD{}, true);
  tick();
  EXPECT_TRUE(s_->D.valid);
  s_->drive_d(ChanD{}, false);
  tick();
  EXPECT_FALSE(s_->D.valid);
}

TEST_F(StubSlaveTest, AReadyCanBeMadeToDependOnAValid) {
  // §4.1："It is acceptable for a receiver to drive ready in response to valid"
  s_->set_a_ready_only_when_valid(true);
  a_out_.valid = false;
  tick();
  EXPECT_FALSE(s_->A.ready) << "无请求时不应拉高 ready";
  a_out_.sig   = legal_get(0x1000, 3);
  a_out_.valid = true;
  tick();
  EXPECT_TRUE(s_->A.ready);
}

// ---- stub master 单独测：手工扮演 slave 侧的端口 ----

class StubMasterTest : public ::testing::Test {
 protected:
  LinkParams p_;
  InPort<ChanA>  a_in_;                  // 扮演 slave 的 A 输入
  OutPort<ChanD> d_out_;                 // 扮演 slave 的 D 输出
  std::unique_ptr<TlStubMaster> m_;

  void SetUp() override {
    m_ = std::make_unique<TlStubMaster>(p_);
    bind(m_->A, a_in_);
    bind(d_out_, m_->D);
    a_in_.ready = true;
  }

  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::Get;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = active_mask(p_, addr, size);
    return s;
  }

  void tick() { m_->tick(); }
};

TEST_F(StubMasterTest, DriveATakesEffectOnTheNextTick) {
  EXPECT_FALSE(m_->A.valid);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/4), true);
  EXPECT_FALSE(m_->A.valid) << "drive_a 不应立即改变端口";
  tick();
  EXPECT_TRUE(m_->A.valid);
  EXPECT_EQ(m_->A.sig.source, 4u);
  EXPECT_EQ(m_->A.sig.address, 0x1000ull);
}

TEST_F(StubMasterTest, DrivenBeatPersistsUntilChanged) {
  // 不再调用 drive_a 时 beat 保持——用于测 slave 在背压下的行为
  m_->drive_a(legal_get(0x1000, 3), true);
  for (int i = 0; i < 5; ++i) {
    tick();
    EXPECT_TRUE(m_->A.valid);
    EXPECT_EQ(m_->A.sig.address, 0x1000ull);
  }
}

TEST_F(StubMasterTest, ValidCanBeRetracted) {
  // §4.1：TileLink 的 valid **不是** irrevocable，被拒后下一周期可撤回
  m_->drive_a(legal_get(0x1000, 3), true);
  tick();
  EXPECT_TRUE(m_->A.valid);
  m_->drive_a(ChanA{}, false);
  tick();
  EXPECT_FALSE(m_->A.valid);
}

TEST_F(StubMasterTest, AFiredLastCycleReflectsTheHandshake) {
  m_->drive_a(legal_get(0x1000, 3), true);
  a_in_.ready = true;
  tick();                                 // 本拍才开始驱动 valid
  EXPECT_FALSE(m_->a_fired_last_cycle()) << "上一拍还没驱动 valid";
  tick();
  EXPECT_TRUE(m_->a_fired_last_cycle());
}

TEST_F(StubMasterTest, AFiredIsFalseWhenRejected) {
  m_->drive_a(legal_get(0x1000, 3), true);
  a_in_.ready = false;
  tick();
  tick();
  EXPECT_FALSE(m_->a_fired_last_cycle());
}

TEST_F(StubMasterTest, DReadyFollowsThePattern) {
  ReadyPattern p;
  p.kind = ReadyPattern::EveryK;
  p.k    = 4;
  m_->set_d_ready_pattern(p);
  for (int i = 0; i < 12; ++i) {
    tick();
    EXPECT_EQ(m_->D.ready, (i % 4) == 0) << "cycle " << i;
  }
}

TEST_F(StubMasterTest, CapturedRecordsAcceptedResponses) {
  ChanD r;
  r.opcode = OpD::AccessAckData;
  r.source = 6;
  r.size   = 3;
  r.data   = 0xfeedfacecafebeefull;
  d_out_.sig   = r;
  d_out_.valid = true;
  tick();                       // 本拍 m_ 把 D.ready 拉高
  ASSERT_TRUE(m_->D.ready);
  tick();                       // 下一拍开头检测到上周期的握手
  ASSERT_EQ(m_->captured().size(), 1u);
  EXPECT_EQ(m_->captured()[0].source, 6u);
  EXPECT_EQ(m_->captured()[0].data, 0xfeedfacecafebeefull);
}

TEST_F(StubMasterTest, RejectedResponsesAreNotCaptured) {
  ReadyPattern p;
  p.kind = ReadyPattern::Never;
  m_->set_d_ready_pattern(p);
  d_out_.sig.opcode = OpD::AccessAck;
  d_out_.valid      = true;
  for (int i = 0; i < 10; ++i) tick();
  EXPECT_TRUE(m_->captured().empty());
}

TEST_F(StubMasterTest, DReadyNeverDependsOnAValid) {
  // §4.2 (p.21) 点名 "holds d_ready LOW while a_valid is HIGH" 是死锁源。
  // stub 的 d_ready 只由 pattern 决定，与 A 侧无关——这条守的是别把它写歪。
  m_->drive_a(legal_get(0x1000, 3), true);
  tick();
  ASSERT_TRUE(m_->A.valid);
  EXPECT_TRUE(m_->D.ready) << "d_ready 不得因 a_valid 为高而拉低";
}

// ---- StubTb：两个 stub 对接 + monitor ----

class StubTbSelfTest : public StubTb {};

TEST_F(StubTbSelfTest, BuildWiresBothDirections) {
  build();
  ASSERT_NE(s_->A.sig, nullptr);
  ASSERT_NE(m_->A.ready, nullptr);
  ASSERT_NE(m_->D.sig, nullptr);
  ASSERT_NE(s_->D.ready, nullptr);
}

TEST_F(StubTbSelfTest, LegalTrafficProducesNoViolations) {
  build();
  s_->set_auto_respond(1);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);
  run(10);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(StubTbSelfTest, ZeroLatencyRequestAndResponseRetireInTheSameCycle) {
  // 名字里的"同周期"必须被真正断言。
  //
    // 只写 EXPECT_EQ(nviol(), 0u) 是不够的：把 run() 里 m_->tick() 与 s_->tick()
  // 的顺序对调后，零延迟响应会推迟到下一拍——§4.2 的性质被破坏了，但轨迹依然
  // "合法只是慢一点"，violations 仍为 0，测试照绿（变异实测存活）。
  //
  // 改用在途表作判据：正确顺序下 slave 在同一拍就接受请求并给出响应，monitor
  // 于本拍先 check_a 登记、再 check_d 退休，故 run(1) 之后表必为空。顺序对调时
  // slave 先 tick，看到的 a_valid 还是低，请求不会被接受，条目就留在表里。
  build();
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);

  EXPECT_TRUE(mon_->outstanding().empty())
      << "零延迟请求未在同一拍被应答——tick 顺序可能被改动了\n" << report();

  m_->drive_a(ChanA{}, false);
  run(5);
  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_EQ(m_->captured().size(), 1u) << report();
}

TEST_F(StubTbSelfTest, HasRuleFindsAReportedViolation) {
  build();
  expect_violations_ = true;
  ChanA bad = legal_get(0x1000, 2);
  bad.address = 0x1002;             // size=2 需 4 字节对齐
  m_->drive_a(bad, true);
  run(2);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
  EXPECT_FALSE(has_rule(rule::kDPairing));
}

TEST_F(StubTbSelfTest, CycleCounterAdvances) {
  build();
  EXPECT_EQ(cycle(), 0u);
  run(7);
  EXPECT_EQ(cycle(), 7u);
}

TEST_F(StubTbSelfTest, ReportIncludesWaveform) {
  build();
  run(3);
  EXPECT_NE(report().find("cycle"), std::string::npos);
  EXPECT_NE(report().find("a_data"), std::string::npos);
}
```

### `test/test_timing.cc`

```cpp
#include <gtest/gtest.h>

#include "ready_pattern.h"
#include "stub_tb.h"
#include "tb.h"

using namespace tl;

class TimingTest : public StubTb {
 protected:
  void SetUp() override { build(); }
};

TEST_F(TimingTest, ZeroLatencySlaveRespondsInTheSameCycle) {
  // §4.2 (p.21)："a TL-UL-conforming slave interface may have connected
  // d_valid and d_ready to a_valid and a_ready respectively"
  //
  // 断言四个信号在**同一周期**同时为高。这是 spec 明确允许、而单相 tick 模型
  // 最容易建模不出来的情形——tick 顺序若写反，这条必然失败。
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);

  m_->tick();                 // master 驱动 A.valid、D.ready
  s_->tick();                 // slave 组合地算出 A.ready 与 D.valid
  EXPECT_TRUE(m_->A.valid);
  EXPECT_TRUE(s_->A.ready);
  EXPECT_TRUE(s_->D.valid) << "N=0 时响应必须与请求同周期";
  EXPECT_TRUE(m_->D.ready);
  mon_->sample(0);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, RetractingValidAfterRejectionIsLegal) {
  // §4.1 (p.19)："the sender may change the contents of the control and data
  // signals when a message was not accepted"
  // §5.1 (p.28)："the sender may retract that beat by lowering valid or
  // modifying the control or data signals on the next cycle"
  //
  // TileLink 的 valid **不是** irrevocable。照 AXI 习惯断言"valid 拉高后必须
  // 保持到 ready"会把合法实现判成失败——本用例守的就是 checker 没有这么做。
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  const ChanA first = legal_get(0x1000, 3, /*src=*/0);
  m_->drive_a(first, true);
  run(1);                                   // 被拒
  ASSERT_TRUE(s_->accepted().empty());

  // 下一周期换成完全不同的请求
  m_->drive_a(legal_put_full(0x1008, 2, 0xAABBCCDD, /*src=*/7), true);
  run(1);

  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_TRUE(s_->accepted().empty()) << "ready 恒低，不该有请求被接受";
}

TEST_F(TimingTest, ChangingPayloadWhileRejectedIsLegal) {
  // 同上，但保持 valid 高、只改 payload——也是合法的。
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);
  for (uint32_t i = 0; i < 5; ++i) {
    m_->drive_a(legal_get(0x1000 + i * 8, 3, /*src=*/i), true);
    run(1);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, AReadyMayDependOnAValid) {
  // §4.1 (p.19)："It is acceptable for a receiver to drive ready in response
  // to valid"。反方向（valid 依赖 ready）才是被禁止的。
  s_->set_a_ready_only_when_valid(true);
  s_->set_auto_respond(1);

  run(3);                                   // 无请求：ready 应保持低
  EXPECT_FALSE(s_->A.ready);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  EXPECT_TRUE(s_->A.ready);
  ASSERT_EQ(s_->accepted().size(), 1u);
  m_->drive_a(ChanA{}, false);
  run(5);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, NoResponseWhileTheRequestIsStillRejected) {
  // §4.2："valid high and ready low on the request channel is illegal if
  // valid high and ready high are on the response channel"
  //
  // 该情形无独立规则常量，由 D_SOURCE_ECHO 覆盖：请求还没被接受，在途表里
  // 就没有条目，响应因此找不到对应请求。这条用例验证那个覆盖真的成立。
  expect_violations_ = true;
  ReadyPattern never;
  never.kind = ReadyPattern::Never;
  s_->set_a_ready_pattern(never);

  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  m_->drive_a(a, true);                     // 一直被拒
  s_->drive_d(ack_for(a), true);            // 却给出响应
  run(2);

  EXPECT_TRUE(has_rule(rule::kDSourceEcho)) << report();
}

TEST_F(TimingTest, SlaveRePresentsARejectedDBeat) {
  // §5 rule 2："Agents must eventually present all beats of a received message"
  // 被拒不等于可以丢弃。
  //
  // offset=1 是**必需的**，不是随手写的：ReadyGen 的 EveryK 先判 (cycle+offset)%k
  // 再自增，offset=0 时第 0 周期就是高。而 auto_respond(0) 会让响应在第 0 周期就
  // 出现——于是 beat 一露面就被接受，被拒/重新 present 的路径一次都不会走到，
  // 测试照绿却什么也没测。offset=1 把第一次 ready 推到第 3 周期。
  ReadyPattern k4;
  k4.kind   = ReadyPattern::EveryK;
  k4.k      = 4;
  k4.offset = 1;
  m_->set_d_ready_pattern(k4);
  s_->set_auto_respond(0);

  m_->drive_a(legal_get(0x1000, 3, /*src=*/0), true);
  run(1);
  m_->drive_a(ChanA{}, false);

  // 显式统计"被拒但仍在 present"的周期数。只断言最终收到是不够的：
  // 那在 beat 从未被拒的情况下同样成立。
  int rejected_cycles = 0;
  for (int i = 0; i < 12; ++i) {
    run(1);
    if (s_->D.valid && !m_->D.ready) ++rejected_cycles;
  }
  EXPECT_GT(rejected_cycles, 0)
      << "D beat 从未被拒，本用例没有测到重新 present 的路径\n" << report();

  ASSERT_EQ(m_->captured().size(), 1u) << report();
  EXPECT_EQ(m_->captured()[0].source, 0u);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, SourceIsReusableOnTheCycleAfterTheResponse) {
  // §6.4："including the cycle on which the response is received" ——
  // 响应被接受的那一周期 ID 仍在途，下一周期才可复用。这条测的是"下一周期"合法。
  s_->set_auto_respond(0);
  m_->drive_a(legal_get(0x1000, 3, /*src=*/3), true);
  run(1);                                   // 请求与响应同周期完成
  m_->drive_a(ChanA{}, false);
  run(1);
  m_->drive_a(legal_get(0x1008, 3, /*src=*/3), true);   // 复用，合法
  run(1);
  m_->drive_a(ChanA{}, false);
  run(3);
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(TimingTest, BackToBackZeroLatencyTrafficStaysClean) {
  // 连续多拍零延迟往返，每拍都换 source。压的是 A-before-D 采样顺序：
  // 顺序写反时同周期的请求/响应会互相看不见。
  s_->set_auto_respond(0);
  for (uint32_t i = 0; i < 12; ++i) {
    m_->drive_a(legal_get(0x1000 + (i % 4) * 8, 3, /*src=*/i % 16), true);
    run(1);
  }
  m_->drive_a(ChanA{}, false);
  run(2);
  EXPECT_EQ(nviol(), 0u) << report();
  EXPECT_EQ(m_->captured().size(), 12u) << report();
}

// ================= 依赖真 master：终态为红 =================

class RealMasterTimingTest : public TlTb {};

TEST_F(RealMasterTimingTest, MasterAbsorbsAConcurrentResponse) {
  // §4.2 (p.22)："either proactively deal with the possibility of a concurrent
  // response, or place a buffer on the receiving input port to absorb it"
  //
  // latency_n=0 时 slave 与请求同周期给出响应，而 master 处于寄存侧、要到下一个
  // tick() 才看得到。若 master 没有 D 输入缓冲，这个响应就丢了。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u) << "零延迟响应被丢弃了（缺 D 输入缓冲）";

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.data, 0x04030201EFBEADDEull);
  // 线上同周期，但 master 观察到的最小往返仍是 1 拍——这 1 拍来自寄存输入。
  EXPECT_EQ(r.d_cycle, r.a_cycle);
  EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
}
```

---

## 附录 E：交付后的修正（波形转储、run_until_idle、NDEBUG、端口接口）

计划 1/2 交付之后，在实际调试中又发现并修正了下列问题。**以仓库中的文件为准。**

### 1. 波形改为「失败时统一补一份」

原先 `deadlock_report()` / `violations_report()` / `mismatches_report()`（以及三个
stub fixture 的 `report()`）各自内嵌波形，导致两个相反的毛病同时存在：

- 用例体里的**裸断言**（如 `EXPECT_EQ(std::memcmp(...), 0)`）没有 `<<`，**一份都没有**
- 串了两次 `report()` 的用例会打出**两份** 33 行的表，真正有用的几行被埋掉

改法：所有 report 不再内嵌波形，改由各 fixture 的 `TearDown()` 统一判断——

```cpp
if (mon_ && ::testing::Test::HasFailure()) {
  std::cout << "\n--- 最近 " << TlMonitor::kWaveDepth << " 个周期 ---\n"
            << mon_->waveform();
}
```

这样测试代码一行不用改，每个失败用例恰好一份。另加 `TlTb::waveform()` 转发，
供想把轨迹钉在**某条特定断言**旁边时使用。

### 2. `run_until_idle` 的自相矛盾

计划原文写「返回 `bool` 而非内部断言，以便负向用例故意期待 `false`」，实现却在
超预算时记了 `ADD_FAILURE()`。于是 `MasterDStallTest.NeverReadyIsDetectedAsForward
ProgressViolation` 这条负向用例**永远不可能通过**——它自己的两条断言都过，失败全部
来自 `run_until_idle` 内部那条断言。

改法：加显式开关，两处（`TlTb` 与 `RealMasterStubSlaveTb`）都改。

```cpp
bool run_until_idle(uint64_t budget, bool expect_timeout = false);
```

默认仍 `false`：绝大多数调用点是 `ASSERT_TRUE(run_until_idle(...))`，超时就是真死锁，
内部断言负责带出死锁报告。两者不能兼得，所以做成显式参数而非猜测。

### 3. `NDEBUG` 必须始终关闭

发现构建被外部改成 `RelWithDebInfo`（多半是 VS Code 的 CMake Tools 扩展），
带来 `-DNDEBUG`。后果远不止「少了些检查」：

- 本项目把 `assert()` 当作把**静默假绿**变成**响亮崩溃**的主要手段：`active_mask`
  的四条前提、端口未 bind、monitor 周期单调性、slave/scoreboard 范围检查，全部失效
- **assert 内部的表达式不再参与编译，藏在里面的编译错误会静默消失**。实际发生过：
  `src/slave.cc` 的一条范围 assert 引用了不存在的 `req_bytes`，`RelWithDebInfo` 下
  毫无提示；而正是这条缺席的范围检查，让一次越界写变成了段错误而非清晰诊断
- 4 个死亡测试（`#ifndef NDEBUG` 保护）整体消失，测试数从 210 静默掉到 206

`CMakeLists.txt` 现在无论构建类型如何都剥掉 `-DNDEBUG`，需要真 Release 时显式
配置 `-DTL_ALLOW_NDEBUG=ON`。

### 4. 端口握手接口被重新设计（开发者改动）

`include/tl/port.h` 由**组合判定**改为**接收侧落锁、发送侧轮询并清除**：

| 旧 | 新 |
|---|---|
| `OutPort::fire()` / `InPort::fire()` 各自算 `valid && ready` | `InPort::fire()` 算出结果后把对侧的 `OutPort::fired` 置位 |
| — | `OutPort::has_fired()` 轮询，`clear_fire()` 退休（同时清 `fired` 与 `valid`） |
| — | `bind()` 多接一根 `in.fired = &out.fired` |

关键语义差别是 `fired` **锁存**，不是 `valid && ready` 的组合函数——它保持到
`clear_fire()`，即便 valid/ready 早已落下。这是为单相 tick 服务的：slave 处于组合侧
当拍即可 `fire()`，master 处于寄存侧下一拍才查 `has_fired()`。

`test/test_port.cc` 已按新语义重写（7 个用例），新增 `FiredIsLatchedUntilCleared`、
`ClearFireRetiresTheBeat`、`ConsecutiveHandshakesEachNeedAClear` 三条钉住锁存行为。
`OutPort::fire()` 不复存在，`PortDeathTest` 相应只保留 `InPort` 一侧。

**注意**：`tb/stub_master.cc` 仍用 `A.valid && *A.ready` 自行判定，未迁到新接口。
目前无人读它的 `fired`，故不影响行为，但它已不再示范新的握手契约。

