# TL-UL Testbench 实施计划（第 1 部分：基础件 + 命令组用例）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 搭起 TL-UL 的接口定义与 testbench 基础设施，并写出三个命令组的集成测试；DUT 实现体留空由开发者填写。

**Architecture:** 单相 `tick()`，固定求值顺序 master → slave → monitor。testbench 分四层：信号/端口定义（`include/tl/`）、DUT 契约（`src/`，留空）、验证组件（`tb/`）、用例（`test/`）。

**Tech Stack:** C++17、CMake ≥ 3.20、GoogleTest。

**Spec:** `docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md`。本计划中所有 `§x.y` 与 `Table n` 均指 `tilelink_spec_1.8.1.pdf`。

---

## 阅读前必读：两类任务的终态不同

| 任务 | 终态 | 说明 |
|---|---|---|
| **Task 0** | — | 迁移旧骨架，无测试 |
| **Task 1-7、9** | **绿** | testbench 自身组件，各带单测，必须全部通过 |
| **Task 8** | — | DUT 契约声明与空骨架，只需编译通过 |
| **Task 10-11** | **红** | 依赖 DUT 的集成测试，必须保持失败并**停在那里** |

> **⚠️ 对执行者的强制要求：不得实现 `src/master.cc` 与 `src/slave.cc` 的任何逻辑。**
>
> 这两个文件按 Task 8 给出的骨架原样保留（构造函数赋值 + 空函数体 + `TODO(impl)` 注释）。Task 10-11 的测试**预期失败**，这是本计划的正确终态，不是缺陷。
>
> 本项目采用 TDD：测试即规格，实现由开发者完成。若执行者顺手把 DUT 实现掉，规格就失去了被独立验证的价值。看到 Task 10-11 失败时**不要修**，报告失败清单即可。

## 版本控制

本项目**不是 git 仓库**，用户明确要求暂不做版本控制。因此每个任务以**构建+测试验证**收尾，而非 `git commit`。不要运行 `git init`。

---

## 文件结构

| 文件 | 职责 | 任务 |
|---|---|---|
| `docs/tilelink-messages.md` | 旧 `tilelink.h` 的消息分类表（已校正） | 0 |
| ~~`tilelink.h`~~ / ~~`main.cc`~~ | 删除，被下列文件取代 | 0 |
| `CMakeLists.txt` | 构建、GoogleTest 接入、测试发现 | 1 |
| `include/tl/types.h` | opcode、`LinkParams`、`ChanA`/`ChanD`、`Txn`/`Rsp`、`active_mask()` | 2 |
| `include/tl/port.h` | `InPort`/`OutPort`/`bind` | 3 |
| `include/tl/master.h` | `TlMaster` 声明（契约） | 8 |
| `include/tl/slave.h` | `TlSlave` 声明（契约） | 8 |
| `src/master.cc` | **留空骨架** | 8 |
| `src/slave.cc` | **留空骨架** | 8 |
| `tb/monitor.h` / `.cc` | 常驻协议 checker | 4,5,6 |
| `tb/scoreboard.h` / `.cc` | 参考内存模型 | 7 |
| `tb/tb.h` / `.cc` | GoogleTest fixture、时钟循环、死锁报告 | 9 |
| `test/test_smoke.cc` | 构建自检 | 1 |
| `test/test_types.cc` | `active_mask` / `max_size` 单测 | 2 |
| `test/test_port.cc` | `bind` 单测 | 3 |
| `test/test_monitor.cc` | monitor 不变式单测 | 4,5,6 |
| `test/test_scoreboard.cc` | scoreboard 单测 | 7 |
| `test/test_ops.cc` | 命令组集成用例（终态红） | 10,11 |

`tb/` 中的验证组件全部可脱离 DUT 独立单测——它们只依赖 `include/tl/` 的数据结构和端口，不依赖 `TlMaster`/`TlSlave` 的行为。这是 Task 1-7 能跑绿的原因。

---

## Task 0: 迁移旧骨架，清理仓库根目录

**Files:**
- Create: `docs/tilelink-messages.md`
- Delete: `tilelink.h`
- Delete: `main.cc`

仓库根目录现有 `tilelink.h`（早期骨架）与 `main.cc`。`tilelink.h` 顶部两大段消息分类表信息有价值，需保留为文档；代码部分则被 Task 2/3/8 全部取代。

`main.cc` 只有 `bind_port` 两行调用，被 `TlTb::build()` 取代，无保留价值。两者都不会被 Task 1 的 `CMakeLists.txt` 纳入构建（`file(GLOB src/*.cc)` 与 `test/*.cc` 都匹配不到根目录文件），所以留着不会导致构建失败——但会让后来者误以为它们还在生效。

- [ ] **Step 1: 把消息分类表迁成文档**

Create `docs/tilelink-messages.md`：

```markdown
# TileLink 消息分类（按通道）

> 摘自早期 `tilelink.h` 的注释，已按 spec 1.8.1 校正。
> 本项目第一阶段只实现 TL-UL，即 A 通道的 Get / PutFullData / PutPartialData
> 与 D 通道的 AccessAck / AccessAckData。

## 通道汇总

| 通道 | 方向 | 消息数 | 存在于 |
|---|---|---|---|
| A | M → S | 8 | TL-UL、TL-UH、TL-C |
| B | S → M | 2（可复用 TL-UH） | TL-C |
| C | M → S | 4（可复用 TL-UH） | TL-C |
| D | S → M | 6 | TL-UL、TL-UH、TL-C |
| E | M → S | 1 | TL-C |

§2.2：通道优先级为 A < B < C < D < E，递增。该顺序保证消息流无环，是 TileLink
无死锁的必要条件。

## A 通道：请求（Master → Slave）

| 级别 | 消息 | opcode | 说明 |
|---|---|---|---|
| TL-UL | PutFullData | 0 | 完整写入 |
| TL-UL | PutPartialData | 1 | 部分写入（带 mask） |
| TL-UH | ArithmeticData | 2 | 原子算术操作（AMO） |
| TL-UH | LogicalData | 3 | 原子逻辑操作 |
| TL-UL | Get | 4 | 读取数据 |
| TL-UH | Intent | 5 | 提示操作（预取意图） |
| TL-C | AcquireBlock | 6 | 请求读写权限 |
| TL-C | AcquirePerm | 7 | 请求只读权限 |

## B 通道：探针（Slave → Master，仅 TL-C）

| 消息 | 说明 |
|---|---|
| ProbeBlock | 强制移除读写权限 |
| ProbePerm | 强制移除只读权限 |

另可复用 TL-UH 的 PutFullData / PutPartialData / Get，用于基于更新的协议。

## C 通道：缓存响应与写回（Master → Slave，仅 TL-C）

| 消息 | 说明 |
|---|---|
| ProbeAck | 探针确认（无数据） |
| ProbeAckData | 探针确认（附带写回数据） |
| Release | 自愿释放权限（块干净） |
| ReleaseData | 自愿释放权限（附带脏数据） |

> **勘误：** 早期 `tilelink.h` 的 `msg_type_e` 把 `ProbeAck` 列在 B 通道注释下。
> 按 spec 它属于 **C 通道**——B 通道是 Slave → Master 的探针，C 通道才是
> Master → Slave 的探针响应。

## D 通道：响应与确认（Slave → Master）

| 级别 | 消息 | opcode | 说明 |
|---|---|---|---|
| TL-UL | AccessAck | 0 | 写确认（无数据） |
| TL-UL | AccessAckData | 1 | 读响应（带数据） |
| TL-UH | HintAck | 2 | 提示确认 |
| TL-C | Grant | 4 | 授予权限（无数据） |
| TL-C | GrantData | 5 | 授予权限（带数据） |
| TL-C | ReleaseAck | 6 | 释放确认 |

## E 通道：最终握手（Master → Slave，仅 TL-C）

| 消息 | 说明 |
|---|---|
| GrantAck | 确认权限转移完成 |

## 强制响应配对（Table 15，"the listed responses are the only ones possible"）

| 请求 | 唯一合法响应 |
|---|---|
| Get (4) | AccessAckData (1) |
| PutFullData (0) | AccessAck (0) |
| PutPartialData (1) | AccessAck (0) |

## 命名空间说明

§6.2：各通道的 opcode 命名空间**相互独立**。故 A 通道 opcode 1 是
PutPartialData，而 D 通道 opcode 1 是 AccessAckData。
```

- [ ] **Step 2: 确认旧文件内容已被覆盖，再删除**

Run: `grep -c "msg_type_e\|chann_A\|inp_port" tilelink.h && grep -c "bind_port" main.cc`
Expected: 两条均返回正数，确认这就是待删的早期骨架（而非别人后来写的新代码）。

Run: `rm tilelink.h main.cc && ls`
Expected: 根目录只剩 `CMakeLists.txt`（Task 1 之后）、`docs/`、`tilelink_spec_1.8.1.pdf`，以及后续任务创建的 `include/`、`src/`、`tb/`、`test/`、`build/`。

- [ ] **Step 3: 验证收尾**

Run: `ls docs/tilelink-messages.md && ls tilelink.h 2>&1; ls main.cc 2>&1`
Expected: 文档存在；两个 `ls` 均报 `No such file or directory`。

---

## Task 1: 构建系统与 GoogleTest 接入

**Files:**
- Create: `CMakeLists.txt`
- Create: `test/test_smoke.cc`

- [ ] **Step 1: 先确认 GoogleTest 的获取方式**

Run: `cmake --version && (ls /usr/include/gtest/gtest.h 2>/dev/null && echo "SYSTEM_GTEST_PRESENT" || echo "NO_SYSTEM_GTEST")`

记下输出。**CMake 必须 ≥ 3.20**（原因见下一步代码块顶部注释）；若低于 3.20，停下并报告，不要自行下调 `cmake_minimum_required`。

`CMakeLists.txt` 对 GoogleTest 两条路径都覆盖：优先 `find_package`，找不到再走 `FetchContent`（需要网络）。若两者都不可用，停下并报告——不要自行改用其他测试框架。

- [ ] **Step 2: 写 `CMakeLists.txt`**

```cmake
cmake_minimum_required(VERSION 3.20)
project(tilelink_tlul CXX)

# 下限是 3.20 而非 3.14：GTest::gtest / GTest::gtest_main 这两个 imported target
# 由 FindGTest 在 3.20 才引入（3.14-3.19 只提供已废弃的 GTest::GTest / GTest::Main），
# 且 gtest_discover_tests 的 DISCOVERY_MODE PRE_TEST 需要 3.18。若声称支持 3.14，
# 在老版本上 find_package(GTest) 会成功、从而绕过下面的 FetchContent 回退，
# 然后在 generate 阶段报 "target GTest::gtest not found" —— 是个静默陷阱。

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 导出 compile_commands.json，供 clangd / IDE 解析 include 路径。
# 不导出的话编辑器会把 #include "tl/types.h" 报成找不到文件——纯假报，但很扰人。
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 本项目只面向 GCC / Clang。
# -Wconversion 在这里格外值钱：mask_t 是 uint8_t、size 是 log2 值、地址是 64 位，
# 隐式窄化很容易悄悄吃掉高位 lane。现在开着是零成本，等 tb/ 与 test/ 铺开再开
# 就变成一次清理工程了。
set(TL_WARNINGS -Wall -Wextra -Wpedantic -Wconversion)

# 默认 Debug：本项目的全部价值在于定位 cycle-accurate 的协议违规，
# 没有 -g 的话失败断言无法直接进 gdb。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# 端口层持有互指的裸指针（InPort/OutPort），ASan/UBSan 值得随手可开。
option(TL_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
if(TL_SANITIZE)
  list(APPEND TL_WARNINGS -fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# GoogleTest：优先系统包，回退到 FetchContent（需要网络）
find_package(GTest QUIET)
if(NOT GTest_FOUND)
  include(FetchContent)
  # 只要 gtest：不建 gmock、不生成安装规则
  set(BUILD_GMOCK   OFF CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip)
  FetchContent_MakeAvailable(googletest)
  set(TL_GTEST      gtest)
  set(TL_GTEST_MAIN gtest_main)
else()
  set(TL_GTEST      GTest::gtest)
  set(TL_GTEST_MAIN GTest::gtest_main)
endif()

enable_testing()

# 警告只加在自己的 target 上。不用 add_compile_options：目录级选项会追加到
# googletest 自身的 -Wno-* 之后，把上游刻意关掉的警告重新打开。
function(tl_private_warnings target)
  get_target_property(type ${target} TYPE)
  if(NOT type STREQUAL "INTERFACE_LIBRARY")
    target_compile_options(${target} PRIVATE ${TL_WARNINGS})
  endif()
endfunction()

# DUT：开发者实现体。Task 8 之前 src/ 为空，故用 GLOB 容忍缺失。
file(GLOB TL_DUT_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc)
if(TL_DUT_SRCS)
  add_library(tl ${TL_DUT_SRCS})
  target_include_directories(tl PUBLIC include)
else()
  add_library(tl INTERFACE)
  target_include_directories(tl INTERFACE include)
endif()
tl_private_warnings(tl)

# testbench 验证组件
file(GLOB TL_TB_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tb/*.cc)
if(TL_TB_SRCS)
  add_library(tltb ${TL_TB_SRCS})
  target_include_directories(tltb PUBLIC include tb)
  target_link_libraries(tltb PUBLIC tl ${TL_GTEST})
else()
  add_library(tltb INTERFACE)
  target_include_directories(tltb INTERFACE include tb)
  target_link_libraries(tltb INTERFACE tl ${TL_GTEST})
endif()
tl_private_warnings(tltb)

file(GLOB TL_TEST_SRCS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test/*.cc)
add_executable(tl_tests ${TL_TEST_SRCS})
target_link_libraries(tl_tests PRIVATE tltb ${TL_GTEST_MAIN})
tl_private_warnings(tl_tests)

include(GoogleTest)
# POST_BUILD 模式下发现超时会把刚链接好的二进制删掉，变成一次没有可调试产物的
# build 失败；PRE_TEST 把发现推迟到 ctest 阶段。默认 5s 对静态初始化较重的
# 参数化测试也偏紧。
gtest_discover_tests(tl_tests
  DISCOVERY_MODE    PRE_TEST
  DISCOVERY_TIMEOUT 60)

# ctest 只读已生成的测试清单：新增 test/*.cc 后若不先 build，会在旧清单上报绿
# 并返回 0。check 目标把"构建"和"跑测试"绑在一起，避免这个假绿。
add_custom_target(check
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
  DEPENDS tl_tests
  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
```

几处设计说明：

- **`file(GLOB CONFIGURE_DEPENDS)` 而非显式列举**：让后续 9 个任务不必反复改 `CMakeLists.txt`——每次改动都是一次可能出错的手工步骤。`CONFIGURE_DEPENDS` 会让 `cmake --build` 自动检测新增文件并重新配置（Unix Makefiles 生成器下已验证）。
- **但 `ctest` 本身不会**。它只读已生成的测试清单，所以新增 `test/*.cc` 后若直接跑 `ctest` 而不先 build，会在旧清单上报绿**并返回 0**。`check` 目标把两步绑在一起，后续任务优先用 `cmake --build build --target check`。
- **`DISCOVERY_MODE PRE_TEST`**：默认的 `POST_BUILD` 模式下，测试发现在链接后立即运行二进制，超时（默认仅 5s）会**删掉刚生成的可执行文件**，变成一次没有可调试产物的 build 失败，且每次重建都复现。改成 `PRE_TEST` 后，发现推迟到 `ctest` 阶段。
- **默认 `Debug`**：本项目全部价值在于定位协议违规，没有 `-g` 的话失败断言进不了 gdb。
- **警告用 `target_compile_options` 而非 `add_compile_options`**：后者是目录级的，会追加到 googletest 自身的 `-Wno-unused-parameter` 等之后，把上游刻意关掉的警告重新打开。`tl_private_warnings()` 里的 `INTERFACE_LIBRARY` 判断是必需的——对 INTERFACE 库调用 `target_compile_options(... PRIVATE ...)` 会直接报错。
- **`CMAKE_EXPORT_COMPILE_COMMANDS`**：配置后在根目录建一个软链，让 clangd 找得到：`ln -sf build/compile_commands.json compile_commands.json`。不做这步，编辑器会把 `#include "tl/types.h"` 报成找不到文件——纯假报，但会淹没真实诊断。

- [ ] **Step 3: 写冒烟测试**

Create `test/test_smoke.cc`:

```cpp
#include <gtest/gtest.h>

TEST(Smoke, GoogleTestWorks) {
  EXPECT_EQ(1 + 1, 2);
}
```

- [ ] **Step 4: 配置并构建**

Run: `cmake -S . -B build && cmake --build build -j`
Expected: 配置与编译均成功，生成 `build/tl_tests`。

若 `FetchContent` 因无网络失败，停下并报告，不要绕过。

- [ ] **Step 5: 跑测试验证通过**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed, 0 tests failed out of 1`

- [ ] **Step 6: 验证收尾**

Run: `ls build/tl_tests && cd build && ctest -N`
Expected: 二进制存在，`ctest -N` 列出 `Smoke.GoogleTestWorks`。

---

## Task 2: `types.h` —— 信号定义与 `active_mask`

**Files:**
- Create: `include/tl/types.h`
- Test: `test/test_types.cc`

- [ ] **Step 1: 写失败的测试**

Create `test/test_types.cc`:

```cpp
#include <gtest/gtest.h>

#include <string>
#include <type_traits>

#include "tl/types.h"

using namespace tl;

// 这四条守卫的是"成员默认初始化器被人删掉"这一失败模式。
// 不能靠运行时读字段来守：默认构造一旦退化成 default-initialization，读到的是
// 不确定值，而不确定值恰好为 0 的概率很高，断言会偶然通过。
static_assert(!std::is_trivially_default_constructible_v<ChanA>,
              "ChanA 失去了成员默认初始化器");
static_assert(!std::is_trivially_default_constructible_v<ChanD>,
              "ChanD 失去了成员默认初始化器");
static_assert(!std::is_trivially_default_constructible_v<Txn>,
              "Txn 失去了成员默认初始化器");
static_assert(!std::is_trivially_default_constructible_v<Rsp>,
              "Rsp 失去了成员默认初始化器");

TEST(LinkParams, MaxSizeIsLog2OfBusBytes) {
  LinkParams p8;  p8.w = 8;
  LinkParams p4;  p4.w = 4;
  LinkParams p2;  p2.w = 2;
  LinkParams p1;  p1.w = 1;
  EXPECT_EQ(p8.max_size(), 3);
  EXPECT_EQ(p4.max_size(), 2);
  EXPECT_EQ(p2.max_size(), 1);
  EXPECT_EQ(p1.max_size(), 0);
  EXPECT_EQ(LinkParams{}.max_size(), 3);  // 默认 w=8
}

TEST(ActiveMask, FullBusWidthIsAllLanes) {
  LinkParams p;  // w = 8
  EXPECT_EQ(active_mask(p, 0x1000, 3), 0xFFu);
}

TEST(ActiveMask, SingleByteTracksAddressOffset) {
  LinkParams p;
  for (uint32_t off = 0; off < 8; ++off) {
    EXPECT_EQ(active_mask(p, 0x1000 + off, 0), 1u << off)
        << "offset=" << off;
  }
}

TEST(ActiveMask, TwoByteAtEachAlignedOffset) {
  LinkParams p;
  EXPECT_EQ(active_mask(p, 0x1000, 1), 0x03u);
  EXPECT_EQ(active_mask(p, 0x1002, 1), 0x0Cu);
  EXPECT_EQ(active_mask(p, 0x1004, 1), 0x30u);
  EXPECT_EQ(active_mask(p, 0x1006, 1), 0xC0u);
}

TEST(ActiveMask, FourByteAtEachAlignedOffset) {
  LinkParams p;
  EXPECT_EQ(active_mask(p, 0x1000, 2), 0x0Fu);
  EXPECT_EQ(active_mask(p, 0x1004, 2), 0xF0u);
}

TEST(ActiveMask, NarrowBusWidth) {
  LinkParams p;  p.w = 4;
  EXPECT_EQ(active_mask(p, 0x1000, 2), 0x0Fu);
  EXPECT_EQ(active_mask(p, 0x1002, 1), 0x0Cu);
  EXPECT_EQ(active_mask(p, 0x1001, 0), 0x02u);
}

TEST(ActiveMask, ExhaustiveOverAllLegalConfigs) {
  // 上面几个点测只是抽样。这里把 w × size × 对齐偏移的全部合法组合跑一遍，
  // 断言三条结构性质，而不是逐个硬编码期望值。
  for (uint32_t w : {1u, 2u, 4u, 8u}) {
    LinkParams p;
    p.w = w;
    for (uint8_t size = 0; size <= p.max_size(); ++size) {
      const uint64_t bytes = 1ull << size;
      for (uint64_t off = 0; off < w; off += bytes) {
        SCOPED_TRACE("w=" + std::to_string(w) +
                     " size=" + std::to_string(size) +
                     " off=" + std::to_string(off));
        const uint32_t am = active_mask(p, 0x1000 + off, size);

        // 置位数恰好等于操作字节数
        EXPECT_EQ(__builtin_popcount(am), static_cast<int>(bytes));
        // 不得点亮总线宽度之外的 lane
        EXPECT_EQ(am & ~((1u << w) - 1u), 0u) << "lane set outside the bus";
        // 自 off 起连续
        EXPECT_EQ(am, ((1u << bytes) - 1u) << off);
      }
    }
  }
}

TEST(Opcodes, NumericValuesMatchSpec) {
  // Table 12/13：A、D 通道 opcode 命名空间独立
  EXPECT_EQ(static_cast<uint8_t>(OpA::PutFullData),    0);
  EXPECT_EQ(static_cast<uint8_t>(OpA::PutPartialData), 1);
  EXPECT_EQ(static_cast<uint8_t>(OpA::Get),            4);
  EXPECT_EQ(static_cast<uint8_t>(OpD::AccessAck),      0);
  EXPECT_EQ(static_cast<uint8_t>(OpD::AccessAckData),  1);
}

TEST(ChanDefaults, AllFieldsHaveTheSpecifiedDefaults) {
  ChanA a;
  EXPECT_EQ(a.opcode, OpA::Get);
  EXPECT_EQ(a.param, 0);       // Table 16-18: reserved, must be 0
  EXPECT_EQ(a.size, 0);
  EXPECT_EQ(a.source, 0u);
  EXPECT_EQ(a.address, 0u);
  EXPECT_EQ(a.mask, 0u);
  EXPECT_EQ(a.data, 0u);
  EXPECT_FALSE(a.corrupt);     // Table 16: Get 时恒 0

  ChanD d;
  EXPECT_EQ(d.opcode, OpD::AccessAck);
  EXPECT_EQ(d.param, 0);       // Table 19/20
  EXPECT_EQ(d.size, 0);
  EXPECT_EQ(d.source, 0u);
  EXPECT_EQ(d.sink, 0u);
  EXPECT_FALSE(d.denied);
  EXPECT_EQ(d.data, 0u);
  EXPECT_FALSE(d.corrupt);     // Table 19: AccessAck 时恒 0
}

TEST(RspDefaults, AllFieldsZeroed) {
  // Rsp 的三个 cycle 字段同型相邻，位置聚合初始化写反不会有编译期诊断。
  // 这条测试同时也让"往结构中间插字段"这类改动至少可见。
  Rsp r;
  EXPECT_EQ(r.source, 0u);
  EXPECT_EQ(r.opcode, OpD::AccessAck);
  EXPECT_EQ(r.size, 0);
  EXPECT_EQ(r.data, 0u);
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  EXPECT_EQ(r.a_cycle, 0u);
  EXPECT_EQ(r.d_cycle, 0u);
  EXPECT_EQ(r.retire_cycle, 0u);
  EXPECT_EQ(r.txn_index, 0u);
}

#ifndef NDEBUG
// active_mask 的前提条件由 assert 强制。这些死亡测试钉住的是一个具体的
// 假绿路径：越界 size 若被静默算成 mask == 0，scoreboard 会"一个字节都没比"
// 却报通过。最容易触发的写法是把 size 当字节数填（size = 8 而非 3）。
// Release 构建下 assert 被消掉，故整组用 NDEBUG 屏蔽。

TEST(ActiveMaskDeathTest, SizeExceedingBusWidthAborts) {
  LinkParams p;  // w = 8 -> max_size = 3
  EXPECT_DEATH(active_mask(p, 0x1000, 4), "a_size exceeds bus width");
  // size 被当成字节数填写：这是最常见的手误
  EXPECT_DEATH(active_mask(p, 0x1000, 8), "a_size exceeds bus width");
}

TEST(ActiveMaskDeathTest, MisalignedAddressAborts) {
  LinkParams p;
  EXPECT_DEATH(active_mask(p, 0x1001, 1), "must be aligned");
  EXPECT_DEATH(active_mask(p, 0x1002, 2), "must be aligned");
}

TEST(ActiveMaskDeathTest, NonPowerOfTwoBusWidthAborts) {
  LinkParams bad;
  bad.w = 3;
  EXPECT_DEATH(active_mask(bad, 0x1000, 0), "power of two");
  LinkParams zero;
  zero.w = 0;
  EXPECT_DEATH(active_mask(zero, 0x1000, 0), "power of two");
}
#endif  // NDEBUG
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | tail -20`
Expected: 编译失败，错误形如 `fatal error: tl/types.h: No such file or directory`。

- [ ] **Step 3: 写实现**

Create `include/tl/types.h`:

```cpp
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace tl {

// Table 12 / 13：A、D 通道 opcode 命名空间独立。
// TL-UL 仅使用下列取值；A 的 2,3,5 属 TL-UH，6,7 属 TL-C。
enum class OpA : uint8_t { PutFullData = 0, PutPartialData = 1, Get = 4 };
enum class OpD : uint8_t { AccessAck = 0, AccessAckData = 1 };

// TL-UL 严格单 beat（§7："every message fits within a single beat; there are
// no bursts"），故 data 恰好一拍。先按 w <= 8 定（YAGNI）。
//
// 上限是 w = 8 而非 32：mask_t 是 uint8_t，w = 16 时 active_mask 的结果就会从
// 0xFFFF 被截断成 0xFF。要支持更宽的总线（如整条 cache line），必须同时把
// data 换成 std::array<uint8_t, W>、mask 换成 std::bitset<W>，只改中间量宽度不够。
using mask_t = uint8_t;
using data_t = uint64_t;  // little-endian naturally aligned（§4.5）

struct LinkParams {
  uint32_t w = 8;  // 数据总线字节宽，须为 2 的幂
  uint32_t o = 4;  // source 位宽 -> 16 个 ID

  // a_size 上限（§7.2.1-3："in TL-UL, a_size cannot be larger than the width
  // of the physical data bus"）。
  uint8_t max_size() const {
    uint8_t s = 0;
    for (uint32_t v = w; v > 1; v >>= 1) ++s;
    return s;
  }
};

struct ChanA {
  OpA      opcode  = OpA::Get;
  uint8_t  param   = 0;      // TL-UL 恒 0（Table 16-18 "Reserved; must be 0"）
  uint8_t  size    = 0;      // log2(bytes)
  uint32_t source  = 0;
  uint64_t address = 0;      // 必须按 size 对齐
  mask_t   mask    = 0;
  data_t   data    = 0;      // Get 时 don't-care（Table 16）
  bool     corrupt = false;  // Get 时恒 0（Table 16）
};

struct ChanD {
  OpD      opcode  = OpD::AccessAck;
  uint8_t  param   = 0;      // TL-UL 恒 0。注意这是 2-bit 域（a_param 为 3-bit）
  uint8_t  size    = 0;
  uint32_t source  = 0;
  uint32_t sink    = 0;      // TL-UL don't-care（Table 19/20）
  bool     denied  = false;
  data_t   data    = 0;      // AccessAck 时 don't-care
  bool     corrupt = false;  // AccessAck 时恒 0，即使 denied（Table 19）
};

// active byte lanes（§4.5）。
//
// 前提条件由 assert 强制，不是注释约定：
//   * p.w 为 2 的幂且非 0
//   * size <= p.max_size()   —— 否则 1u << bytes 移位越界，是 UB
//   * address 按 size 对齐    —— §4.5 的硬性要求
//
// 用 assert 而非静默钳位，是因为钳位会把越界 size 算成 mask == 0，而 scoreboard
// 正是用 mask 决定比对哪些 byte lane：mask == 0 意味着"一个字节都没比"却报通过。
// 最容易触发的写法是把 size 当字节数填（size = 8 而非 3）。testbench 里最坏的
// 失败模式是静默假绿，所以这里选择响亮地崩掉。
inline mask_t active_mask(const LinkParams& p, uint64_t address, uint8_t size) {
  assert(p.w != 0 && (p.w & (p.w - 1)) == 0 && "bus width must be a power of two");
  // 这一条是上面那段注释所依赖的前提，必须显式断言。少了它，w = 16 时
  // active_mask(0x1008, size=3) 会算出 0xFF00 再被截成 mask_t 的 0x00 —— 于是
  // 一个 a_mask=0x00、什么都不写的 PutFullData 能零违规通过 A_MASK_EXACT。
  // 那正是本函数选择 assert 而非静默钳位所要消灭的静默假绿，只是发生在 config
  // 维度而非 wire 维度。
  assert(p.w <= 8 * sizeof(mask_t) &&
         "bus width exceeds mask_t; widen mask_t/data_t before raising w");
  assert(size <= p.max_size() &&
         "a_size exceeds bus width; validate a_size before calling active_mask");
  assert((address & ((1ull << size) - 1)) == 0 &&
         "address must be aligned to a_size (spec 4.5)");
  const uint32_t bytes = 1u << size;  // <= p.w <= 8，故 1u << bytes 安全
  const uint32_t off   = static_cast<uint32_t>(address & (p.w - 1));
  return static_cast<mask_t>(((1u << bytes) - 1u) << off);
}

struct Txn {
  OpA      opcode  = OpA::Get;
  uint64_t address = 0;
  uint8_t  size    = 0;      // log2(bytes)，须 <= LinkParams::max_size()
  mask_t   mask    = 0;      // 仅 PutPartialData 有意义；Get / PutFullData 时
                             // 被忽略——master 自行按 size + address 计算（§4.5）
  data_t   data    = 0;      // Get 时忽略
  bool     corrupt = false;
};

// 注意：a_cycle / d_cycle / retire_cycle 三个字段类型相同且相邻，编译器无法区分。
// 请逐字段按名赋值，不要用位置聚合初始化——把 d_cycle 和 retire_cycle 写反不会
// 产生任何编译期诊断，而三者语义完全不同（见各行注释）。
struct Rsp {
  uint32_t    source       = 0;
  OpD         opcode       = OpD::AccessAck;
  uint8_t     size         = 0;
  data_t      data         = 0;
  bool        denied       = false;
  bool        corrupt      = false;
  uint64_t    a_cycle      = 0;  // A 握手成立的周期
  uint64_t    d_cycle      = 0;  // D 握手成立的周期（线上事件，= a_cycle + N）
  uint64_t    retire_cycle = 0;  // master 放入 done() 的周期（恒 = d_cycle + 1）
  std::size_t txn_index    = 0;  // 对应 push 的第几个事务
};

}  // namespace tl
```

- [ ] **Step 4: 跑测试确认通过**

Run: `cmake --build build -j && cd build && ctest --output-on-failure -R 'LinkParams|ActiveMask|Opcodes|ChanDefaults|RspDefaults'`
Expected: 全部 PASS（13 个测试 —— `ActiveMask` 这个过滤词也会匹配到 3 个 `ActiveMaskDeathTest`）。

三个死亡测试是本任务的重点，不是附赠品：它们钉住的是 `active_mask` 的 assert 真的会触发。若把 assert 删掉，`size = 8`（把 log2 值当字节数填的手误）会让 mask 静默变成 0，scoreboard 于是"一个字节都没比"却报通过。**这条假绿路径必须有测试守着。**

- [ ] **Step 5: 验证收尾**

Run: `cmake --build build --target check`
Expected: `100% tests passed`。

用 `check` 目标而非裸 `ctest`：后者读的是上次生成的测试清单，新增测试文件后不先 build 会在旧清单上报绿并返回 0。

---

## Task 3: `port.h` —— 端口与绑定

**Files:**
- Create: `include/tl/port.h`
- Test: `test/test_port.cc`

原骨架 `tilelink.h` 的 `inp_port`/`out_port` 有三个缺陷，本任务一并修掉：成员默认 `private` 导致 `bind_port` 无法访问 `out.sig`；`out_port` 写成 `bool vliad` 而 `bind_port` 引用 `out.valid`；接收方能改写发送方 payload。

- [ ] **Step 1: 写失败的测试**

Create `test/test_port.cc`:

```cpp
#include <gtest/gtest.h>

#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

TEST(Port, DefaultsAreQuiescent) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  EXPECT_FALSE(out.valid);   // §3.2.2：reset 期间 valid 必须为 LOW
  EXPECT_FALSE(in.ready);
  EXPECT_EQ(out.ready, nullptr);
  EXPECT_EQ(in.sig, nullptr);
  EXPECT_EQ(in.valid, nullptr);
}

TEST(Port, BindWiresSignalValidAndReady) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  bind(out, in);

  ASSERT_NE(in.sig, nullptr);
  ASSERT_NE(in.valid, nullptr);
  ASSERT_NE(out.ready, nullptr);

  out.sig.address = 0xDEADBEEFull;
  out.sig.opcode  = OpA::PutFullData;
  out.valid       = true;

  EXPECT_EQ(in.sig->address, 0xDEADBEEFull);
  EXPECT_EQ(in.sig->opcode, OpA::PutFullData);
  EXPECT_TRUE(*in.valid);
}

TEST(Port, FireRequiresBothValidAndReady) {
  OutPort<ChanD> out;
  InPort<ChanD>  in;
  bind(out, in);

  out.valid = false;  in.ready = false;
  EXPECT_FALSE(out.fire());
  EXPECT_FALSE(in.fire());

  out.valid = true;   in.ready = false;   // 被拒
  EXPECT_FALSE(out.fire());
  EXPECT_FALSE(in.fire());

  out.valid = false;  in.ready = true;    // 无消息
  EXPECT_FALSE(out.fire());
  EXPECT_FALSE(in.fire());

  out.valid = true;   in.ready = true;    // §4：唯有同时为高才算交换
  EXPECT_TRUE(out.fire());
  EXPECT_TRUE(in.fire());
}

#ifndef NDEBUG
// 未 bind 的端口调用 fire() 会解引用空指针。assert 把它从一次无信息的段错误
// 变成具名诊断。InPort 更容易踩：valid 是第一个操作数，没有 && 短路可依赖。
TEST(PortDeathTest, FireOnUnboundPortAborts) {
  {
    OutPort<ChanA> out;
    out.valid = true;  // 必须先拉高，否则 && 短路会跳过对 ready 的解引用
    EXPECT_DEATH(out.fire(), "unbound port");
  }
  {
    InPort<ChanA> in;
    EXPECT_DEATH(in.fire(), "unbound port");
  }
}
#endif  // NDEBUG

TEST(Port, ReadyIsVisibleToSenderThroughPointer) {
  OutPort<ChanA> out;
  InPort<ChanA>  in;
  bind(out, in);

  in.ready = true;
  EXPECT_TRUE(*out.ready);
  in.ready = false;
  EXPECT_FALSE(*out.ready);
}
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | tail -20`
Expected: 编译失败，`fatal error: tl/port.h: No such file or directory`。

- [ ] **Step 3: 写实现**

Create `include/tl/port.h`:

```cpp
#pragma once

#include <cassert>

namespace tl {

// 发送侧。sig 与 valid 由 owner 驱动；ready 由 peer 驱动，对本侧只读。
template <class SIG>
struct OutPort {
  SIG         sig{};
  bool        valid = false;
  const bool* ready = nullptr;

  // §4："Only when both ready and valid are raised concurrently is the
  // content of the beat considered exchanged."
  //
  // assert 把"忘了 bind()"从一次无信息的段错误变成一条具名诊断。
  // 注意这里不能靠 && 短路侥幸躲过：valid 为真时就会解引用 ready。
  bool fire() const {
    assert(ready != nullptr && "OutPort::fire() on an unbound port; call bind() first");
    return valid && *ready;
  }
};

// 接收侧。ready 由 owner 驱动；sig 与 valid 由 peer 驱动，对本侧只读
// （const 指针使接收方无法改写发送方 payload）。
template <class SIG>
struct InPort {
  const SIG*  sig   = nullptr;
  const bool* valid = nullptr;
  bool        ready = false;

  // valid 是第一个操作数，未 bind 时必然被解引用——比 OutPort 更容易踩。
  bool fire() const {
    assert(valid != nullptr && "InPort::fire() on an unbound port; call bind() first");
    return *valid && ready;
  }
};

template <class SIG>
void bind(OutPort<SIG>& out, InPort<SIG>& in) {
  in.sig    = &out.sig;
  in.valid  = &out.valid;
  out.ready = &in.ready;
}

}  // namespace tl
```

- [ ] **Step 4: 跑测试确认通过**

Run: `cmake --build build -j && cd build && ctest --output-on-failure -R 'Port'`
Expected: 5 个测试全部 PASS（4 个 `Port.*` 加 1 个 `PortDeathTest.*`）。

- [ ] **Step 5: 验证收尾**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed`。

> **关于累计测试数**：本计划各步只断言 `100% tests passed`，不断言累计数字。任务清单在执行过程中会因审查反馈而增删用例（Task 2、3 都因此加了死亡测试），硬编码累计数只会制造无意义的"预期不符"。**单个任务内新增的用例数**仍然写明，那个是稳定的。

---

## Task 4: `TlMonitor` —— A 通道不变式

**Files:**
- Create: `tb/monitor.h`
- Create: `tb/monitor.cc`
- Test: `test/test_monitor.cc`

monitor 只读挂在同一组线上，在两个 `tick()` 之后采样。本任务只做 A 侧；D 侧见 Task 5，看门狗见 Task 6。

违规规则用具名常量导出，测试按指针比较（`EXPECT_STREQ`），避免把规则文本硬编码进用例、也避免依赖 gmock 的 `HasSubstr`。

- [ ] **Step 1: 写失败的测试**

Create `test/test_monitor.cc`:

```cpp
#include <gtest/gtest.h>

#include <memory>

#include "monitor.h"
#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

class MonitorTest : public ::testing::Test {
 protected:
  LinkParams p_;                              // w=8, o=4
  OutPort<ChanA> a_out_;  InPort<ChanA> a_in_;
  OutPort<ChanD> d_out_;  InPort<ChanD> d_in_;
  std::unique_ptr<TlMonitor> mon_;
  uint64_t cyc_ = 0;

  void SetUp() override {
    bind(a_out_, a_in_);
    bind(d_out_, d_in_);
    mon_ = std::make_unique<TlMonitor>(p_);
    mon_->attach(a_out_, d_out_);
  }

  // 让 A 在本周期完成一次握手，采样后回落
  void fire_a(const ChanA& s) {
    a_out_.sig   = s;
    a_out_.valid = true;
    a_in_.ready  = true;
    mon_->sample(cyc_++);
    a_out_.valid = false;
    a_in_.ready  = false;
  }

  // A 被拒绝一周期（valid 高、ready 低）
  void reject_a(const ChanA& s) {
    a_out_.sig   = s;
    a_out_.valid = true;
    a_in_.ready  = false;
    mon_->sample(cyc_++);
    a_out_.valid = false;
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

  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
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

  ChanA legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                          uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::PutPartialData;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = mask;
    return s;
  }

  size_t nviol() const { return mon_->violations().size(); }
  const Violation& last() const { return mon_->violations().back(); }
};

TEST_F(MonitorTest, NoViolationWhenNothingFires) {
  a_out_.valid = false;
  d_out_.valid = false;
  a_in_.ready  = true;
  d_in_.ready  = true;
  mon_->sample(cyc_++);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, RejectedBeatIsNotChecked) {
  // §4.1：valid 高 ready 低时不构成交换，不应产生任何检查
  // 注意不能写 legal_get(0x1001, 2)：该 helper 内部调用 active_mask，而后者
  // 断言地址已按 size 对齐，于是测试会在 helper 里就崩掉，根本走不到 monitor。
  // 先构造合法 beat 再手工改字段——与 DetectsMisalignedAddress 同一手法。
  ChanA bad = legal_get(0x1000, 2);
  bad.address = 0x1001;              // 地址不对齐，但因被拒故不检查
  reject_a(bad);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalGetAllSizesAndOffsetsDistinctSources) {
  uint32_t src = 0;
  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes) {
      ASSERT_LT(src, 1u << p_.o) << "source pool exhausted in test";
      fire_a(legal_get(0x1000 + off, size, src++));
    }
  }
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutFullDataProducesNoViolation) {
  fire_a(legal_put_full(0x1000, 3, 0x0102030405060708ull, 0));
  fire_a(legal_put_full(0x1004, 2, 0xAABBCCDD00000000ull, 1));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutPartialAcceptsAnySubsetIncludingSparseAndEmpty) {
  // §7.2.3："the HIGH bits do not have to be contiguous"
  const uint32_t am = active_mask(p_, 0x1000, 3);  // 0xFF
  ASSERT_EQ(am, 0xFFu);
  fire_a(legal_put_partial(0x1000, 3, 0xA5, 0));   // 稀疏
  fire_a(legal_put_partial(0x1000, 3, 0x00, 1));   // 空 mask，合法
  fire_a(legal_put_partial(0x1000, 3, 0xFF, 2));   // 全置
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutPartialWithinNarrowActiveRegion) {
  // size=1 @ 0x1002 -> active lanes 0x0C，mask 只能取其子集
  fire_a(legal_put_partial(0x1002, 1, 0x04, 0));
  fire_a(legal_put_partial(0x1002, 1, 0x0C, 1));
  fire_a(legal_put_partial(0x1002, 1, 0x08, 2));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsMisalignedAddress) {
  ChanA s = legal_get(0x1000, 2);
  s.address = 0x1002;  // size=2 需 4 字节对齐
  s.mask    = 0x0F;
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAAddrAlign);
}

TEST_F(MonitorTest, DetectsSizeExceedingBusWidth) {
  ChanA s = legal_get(0x1000, 3);
  s.size = 4;  // w=8 -> max_size=3
  fire_a(s);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kASize);
}

TEST_F(MonitorTest, DetectsNonZeroAParam) {
  ChanA s = legal_get(0x1000, 3);
  s.param = 1;
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAParam);
}

TEST_F(MonitorTest, DetectsIllegalOpcodeFromHigherConformanceLevel) {
  ChanA s = legal_get(0x1000, 3);
  s.opcode = static_cast<OpA>(6);  // AcquireBlock，属 TL-C
  fire_a(s);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kAOpcode);
}

TEST_F(MonitorTest, DetectsCorruptOnGet) {
  ChanA s = legal_get(0x1000, 3);
  s.corrupt = true;  // Table 16：Get 的 a_corrupt 保留且必须为 0
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kACorruptGet);
}

TEST_F(MonitorTest, DetectsWrongMaskForGet) {
  ChanA s = legal_get(0x1000, 2);  // active = 0x0F
  s.mask  = 0x07;                  // 少一个 lane
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskExact);
}

TEST_F(MonitorTest, DetectsWrongMaskForPutFullData) {
  ChanA s = legal_put_full(0x1000, 2, 0x11223344, 0);  // active = 0x0F
  s.mask  = 0x1F;                                      // 多一个 lane
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskExact);
}

TEST_F(MonitorTest, DetectsPutPartialMaskOutsideActiveRegion) {
  // size=1 @ 0x1000 -> active = 0x03；0x04 越界
  fire_a(legal_put_partial(0x1000, 1, 0x07, 0));
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskSubset);
}

TEST_F(MonitorTest, DetectsSourceOutOfRange) {
  ChanA s = legal_get(0x1000, 3, /*src=*/16);  // o=4 -> 合法范围 [0,16)
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kASource);
}

TEST_F(MonitorTest, DetectsSourceReuseWhileOutstanding) {
  fire_a(legal_get(0x1000, 3, /*src=*/5));
  EXPECT_EQ(nviol(), 0u);
  fire_a(legal_get(0x1008, 3, /*src=*/5));  // 未收到响应即复用
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kASourceUnique);
}

TEST_F(MonitorTest, OutstandingTableTracksAcceptedRequest) {
  EXPECT_TRUE(mon_->outstanding().empty());
  fire_a(legal_get(0x1020, 2, /*src=*/7));
  ASSERT_EQ(mon_->outstanding().count(7), 1u);
  const auto& o = mon_->outstanding().at(7);
  EXPECT_EQ(o.opcode, OpA::Get);
  EXPECT_EQ(o.size, 2);
  EXPECT_EQ(o.address, 0x1020ull);
  EXPECT_EQ(o.a_cycle, 0u);
}
```

合法路径用例（`LegalGetAllSizesAndOffsetsDistinctSources` 等）必须使用**递增的 source**。若复用同一个 source 而中间没有响应把它从在途表移除，会触发 `A_SOURCE_UNIQUE` 违规，把本该验证"合法输入零违规"的用例变成误报。

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | tail -20`
Expected: 编译失败，`fatal error: monitor.h: No such file or directory`。

- [ ] **Step 3: 写 `tb/monitor.h`**

```cpp
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

struct Violation {
  uint64_t    cycle;
  const char* rule;    // 具名常量，见 namespace rule
  std::string detail;  // 实际值
};

// 规则文本以稳定的短 id 开头，便于测试用 EXPECT_STREQ 精确比对。
namespace rule {
inline constexpr const char* kAOpcode =
    "A_OPCODE Table 12/13: TL-UL a_opcode must be 0 (PutFullData), "
    "1 (PutPartialData) or 4 (Get)";
inline constexpr const char* kAParam =
    "A_PARAM Table 16-18: a_param is reserved and must be 0";
inline constexpr const char* kASize =
    "A_SIZE §7.2.1-3: in TL-UL, a_size cannot be larger than the width of "
    "the physical data bus";
inline constexpr const char* kASource =
    "A_SOURCE §6.4: a_source exceeds the link source id width";
inline constexpr const char* kASourceUnique =
    "A_SOURCE_UNIQUE §6.4: each outstanding request identifier must be unique; "
    "the id is still outstanding on the cycle its response is received";
inline constexpr const char* kAAddrAlign =
    "A_ADDR_ALIGN Table 6 / §4.5: a_address must be aligned to a_size";
inline constexpr const char* kAMaskExact =
    "A_MASK_EXACT §4.5 / §7.2.1-2: for all messages other than PutPartialData, "
    "mask must be HIGH on every active byte lane and LOW elsewhere";
inline constexpr const char* kAMaskSubset =
    "A_MASK_SUBSET §7.2.3: PutPartialData mask bits must be contained within "
    "an aligned region of a_size";
inline constexpr const char* kACorruptGet =
    "A_CORRUPT_GET Table 16 / §7.2.1: a_corrupt is reserved and must be 0 "
    "for Get";
}  // namespace rule

class TlMonitor {
 public:
  struct Outstanding {
    OpA      opcode;
    uint8_t  size;
    uint64_t address;
    mask_t   mask;
    uint64_t a_cycle;
  };

  explicit TlMonitor(const LinkParams& p);

  // 必须在 bind() 之后调用：monitor 通过 OutPort::ready 指针读取对侧 ready。
  void attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d);

  // 在 master.tick() 与 slave.tick() 之后调用。
  void sample(uint64_t cycle);

  const std::vector<Violation>& violations() const { return v_; }
  const std::unordered_map<uint32_t, Outstanding>& outstanding() const {
    return out_;
  }

 protected:
  void fail(uint64_t cycle, const char* rule, std::string detail);

 private:
  void check_a(uint64_t cycle, const ChanA& s);

  LinkParams p_;
  const OutPort<ChanA>* a_ = nullptr;
  const OutPort<ChanD>* d_ = nullptr;
  std::vector<Violation> v_;
  std::unordered_map<uint32_t, Outstanding> out_;
};

}  // namespace tl
```

- [ ] **Step 4: 写 `tb/monitor.cc`**

```cpp
#include "monitor.h"

#include <cstdio>

namespace tl {
namespace {

std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}

std::string dec(uint64_t v) { return std::to_string(v); }

}  // namespace

TlMonitor::TlMonitor(const LinkParams& p) : p_(p) {}

void TlMonitor::attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d) {
  a_ = &a;
  d_ = &d;
}

void TlMonitor::fail(uint64_t cycle, const char* r, std::string detail) {
  v_.push_back(Violation{cycle, r, std::move(detail)});
}

void TlMonitor::check_a(uint64_t cycle, const ChanA& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  if (op != 0 && op != 1 && op != 4) {
    fail(cycle, rule::kAOpcode, "a_opcode=" + dec(op));
  }

  if (s.param != 0) {
    fail(cycle, rule::kAParam, "a_param=" + dec(s.param));
  }

  const bool size_ok = s.size <= p_.max_size();
  if (!size_ok) {
    fail(cycle, rule::kASize,
         "a_size=" + dec(s.size) + " max=" + dec(p_.max_size()));
  }

  if (s.source >= (1u << p_.o)) {
    fail(cycle, rule::kASource,
         "a_source=" + dec(s.source) + " width=" + dec(p_.o));
  }

  // 对齐与 mask 检查依赖 size 合法（否则 active_mask 的移位无意义）
  if (size_ok) {
    const uint64_t bytes = 1ull << s.size;
    if ((s.address & (bytes - 1)) != 0) {
      fail(cycle, rule::kAAddrAlign,
           "a_address=" + hex(s.address) + " a_size=" + dec(s.size));
    } else {
      // active_mask 的三条前提（w 是 2 的幂、size <= max_size、address 对齐）
      // 由它内部的 assert 强制。此处走到这一行时前两条已由上面的 size_ok 与
      // 对齐检查保证 —— 这个顺序是 load-bearing 的，不要重排。
      const mask_t am = active_mask(p_, s.address, s.size);
      const mask_t m  = s.mask;
      if (s.opcode == OpA::PutPartialData) {
        if ((m & ~am) != 0) {
          fail(cycle, rule::kAMaskSubset,
               "a_mask=" + hex(m) + " active=" + hex(am));
        }
      } else if (m != am) {
        fail(cycle, rule::kAMaskExact,
             "a_mask=" + hex(m) + " expected=" + hex(am));
      }
    }
  }

  if (s.opcode == OpA::Get && s.corrupt) {
    fail(cycle, rule::kACorruptGet, "a_corrupt=1");
  }

  auto it = out_.find(s.source);
  if (it != out_.end()) {
    fail(cycle, rule::kASourceUnique,
         "a_source=" + dec(s.source) + " outstanding since cycle " +
             dec(it->second.a_cycle));
  } else {
    out_[s.source] =
        Outstanding{s.opcode, s.size, s.address, s.mask, cycle};
  }
}

void TlMonitor::sample(uint64_t cycle) {
  // 顺序是 load-bearing：A 必须先于 D 检查。
  //  - 零延迟 slave（§4.2）在同一周期 fire A 与 D，先 A 才能把请求登记进在途表
  //  - §6.4 的"响应被接受那一周期仍在途"由此顺序自动成立：同周期复用 source
  //    时，check_a 看到旧条目仍在表中，报 A_SOURCE_UNIQUE
  if (a_->valid && *a_->ready) check_a(cycle, a_->sig);
  // D 侧检查见 Task 5
}

}  // namespace tl
```

- [ ] **Step 5: 跑测试确认通过**

Run: `cmake -S . -B build && cmake --build build -j && cd build && ctest --output-on-failure -R 'MonitorTest'`
Expected: 全部 PASS。

- [ ] **Step 6: 验证收尾**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed`，无回归。


## Task 5: `TlMonitor` —— D 通道不变式

**Files:**
- Modify: `tb/monitor.h`（新增 D 侧规则常量、`check_d` 声明）
- Modify: `tb/monitor.cc`（实现 `check_d`，在 `sample` 中接入）
- Modify: `test/test_monitor.cc`（fixture 新增 D 侧辅助方法 + 新增用例）

- [ ] **Step 1: 给 fixture 加 D 侧辅助方法**

在 `test/test_monitor.cc` 的 `MonitorTest` 类中，紧跟 `reject_a` 之后插入：

```cpp
  // 让 D 在本周期完成一次握手，采样后回落
  void fire_d(const ChanD& s) {
    d_out_.sig   = s;
    d_out_.valid = true;
    d_in_.ready  = true;
    mon_->sample(cyc_++);
    d_out_.valid = false;
    d_in_.ready  = false;
  }

  // 零延迟 slave：同一周期 A 与 D 双双握手（§4.2 明示合法）
  void fire_a_and_d(const ChanA& a, const ChanD& d) {
    a_out_.sig = a;  a_out_.valid = true;  a_in_.ready = true;
    d_out_.sig = d;  d_out_.valid = true;  d_in_.ready = true;
    mon_->sample(cyc_++);
    a_out_.valid = false;  a_in_.ready = false;
    d_out_.valid = false;  d_in_.ready = false;
  }

  // 按 Table 15 构造该请求的唯一合法响应
  ChanD ack_for(const ChanA& a) const {
    ChanD d;
    d.opcode = (a.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
    d.size   = a.size;
    d.source = a.source;
    return d;
  }
```

- [ ] **Step 2: 写失败的测试**

追加到 `test/test_monitor.cc` 末尾：

```cpp
TEST_F(MonitorTest, LegalGetResponseProducesNoViolation) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/2);
  fire_a(a);
  ChanD d = ack_for(a);
  d.data = 0x0102030405060708ull;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutResponseProducesNoViolation) {
  const ChanA a = legal_put_full(0x1000, 2, 0xAABBCCDD, /*src=*/3);
  fire_a(a);
  fire_d(ack_for(a));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, ZeroLatencySameCycleRequestAndResponseIsLegal) {
  // §4.2："a TL-UL-conforming slave interface may have connected d_valid and
  // d_ready to a_valid and a_ready respectively"
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  ChanD d = ack_for(a);
  d.data = 0xCAFEBABEDEADBEEFull;
  fire_a_and_d(a, d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, ResponseClearsOutstanding) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/9);
  fire_a(a);
  EXPECT_EQ(mon_->outstanding().count(9), 1u);
  fire_d(ack_for(a));
  EXPECT_EQ(mon_->outstanding().count(9), 0u);
}

TEST_F(MonitorTest, SourceIsReusableOnTheCycleAfterTheResponse) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  fire_a(a);            // cycle 0
  fire_d(ack_for(a));   // cycle 1
  fire_a(legal_get(0x1008, 3, /*src=*/3));  // cycle 2 —— 合法
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsSourceReuseOnTheResponseCycle) {
  // §6.4："including the cycle on which the response is received"
  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  fire_a(a);  // cycle 0
  // cycle 1：响应到达的同一周期就复用 src=3 发新请求 -> 非法
  fire_a_and_d(legal_get(0x1008, 3, /*src=*/3), ack_for(a));
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kASourceUnique);
}

TEST_F(MonitorTest, DetectsResponseWithoutMatchingRequest) {
  // §5.1："it is illegal to receive a response without receiving the request"
  ChanD d;
  d.opcode = OpD::AccessAckData;
  d.size   = 3;
  d.source = 6;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSourceEcho);
}

TEST_F(MonitorTest, DetectsGetAnsweredWithAccessAck) {
  // Table 15："The listed responses are the only ones possible."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;  // 应为 AccessAckData
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDPairing);
}

TEST_F(MonitorTest, DetectsPutAnsweredWithAccessAckData) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAckData;  // 应为 AccessAck
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDPairing);
}

TEST_F(MonitorTest, DetectsDSizeMismatch) {
  // §7.2.4/5："d_size and a_size must always correspond"
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.size = 2;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSize);
}

TEST_F(MonitorTest, DetectsNonZeroDParam) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.param = 1;  // Table 19/20：reserved, must be 0（注意该域仅 2 bit）
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDParam);
}

TEST_F(MonitorTest, DetectsIllegalDOpcodeFromHigherConformanceLevel) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(4);  // Grant，属 TL-C
  fire_d(d);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kDOpcode);
}

TEST_F(MonitorTest, DetectsCorruptOnAccessAck) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;  // Table 19：reserved, must be 0
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDCorruptAccessAck);
}

TEST_F(MonitorTest, DetectsCorruptOnAccessAckEvenWhenDenied) {
  // Table 19 的 d_corrupt 恒 0 是无条件的，denied 不构成例外
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDCorruptAccessAck);
}

TEST_F(MonitorTest, AllowsDeniedAccessAckWithoutCorrupt) {
  // 被拒的写响应形态是 {denied=1, corrupt=0}，不得套用通用的 denied=>corrupt
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsDeniedAccessAckDataWithoutCorrupt) {
  // §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDDeniedNeedsCorrupt);
}

TEST_F(MonitorTest, AllowsDeniedAccessAckDataWithCorrupt) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}
```

- [ ] **Step 3: 跑测试确认失败**

Run: `cmake --build build -j 2>&1 | tail -20`
Expected: 编译失败，`error: 'kDSourceEcho' is not a member of 'tl::rule'`（或同类未声明错误）。

- [ ] **Step 4: 在 `tb/monitor.h` 中新增 D 侧规则常量**

在 `namespace rule` 内、`kACorruptGet` 之后插入：

```cpp
inline constexpr const char* kDOpcode =
    "D_OPCODE Table 12: TL-UL d_opcode must be 0 (AccessAck) or "
    "1 (AccessAckData)";
inline constexpr const char* kDParam =
    "D_PARAM Table 19/20: d_param is reserved and must be 0";
inline constexpr const char* kDSourceEcho =
    "D_SOURCE_ECHO §6.4 / §5.1: d_source must echo the a_source of an "
    "outstanding request; it is illegal to receive a response without "
    "receiving the request";
inline constexpr const char* kDPairing =
    "D_PAIRING Table 15: Get must be answered with AccessAckData and "
    "PutFullData/PutPartialData with AccessAck; these are the only responses "
    "possible";
inline constexpr const char* kDSize =
    "D_SIZE §7.2.4/5: in a request/response message pair, d_size and a_size "
    "must always correspond";
inline constexpr const char* kDCorruptAccessAck =
    "D_CORRUPT_ACCESSACK Table 19: d_corrupt is reserved and must be 0 for "
    "AccessAck, unconditionally (denied is not an exception)";
inline constexpr const char* kDDeniedNeedsCorrupt =
    "D_DENIED_NEEDS_CORRUPT §7.2.5 / §4.4: if d_denied is HIGH on a response "
    "carrying data then d_corrupt must also be HIGH";
inline constexpr const char* kDBeforeRequest =
    "D_BEFORE_REQUEST §4.2: the response may be valid on the same cycle as the "
    "request, but not before";
```

- [ ] **Step 5: 在 `tb/monitor.h` 的 private 段声明 `check_d`**

把

```cpp
  void check_a(uint64_t cycle, const ChanA& s);
```

改为

```cpp
  void check_a(uint64_t cycle, const ChanA& s);
  void check_d(uint64_t cycle, const ChanD& s);
```

- [ ] **Step 6: 在 `tb/monitor.cc` 中实现 `check_d`**

在 `TlMonitor::sample` 之前插入：

```cpp
void TlMonitor::check_d(uint64_t cycle, const ChanD& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  if (op != 0 && op != 1) {
    fail(cycle, rule::kDOpcode, "d_opcode=" + dec(op));
  }

  if (s.param != 0) {
    fail(cycle, rule::kDParam, "d_param=" + dec(s.param));
  }

  // Table 19 的 d_corrupt 恒 0 是无条件的：denied 的 AccessAck 仍须 corrupt=0。
  // 故此处不可写成通用的 denied => corrupt。
  if (s.opcode == OpD::AccessAck && s.corrupt) {
    fail(cycle, rule::kDCorruptAccessAck,
         "d_corrupt=1 d_denied=" + dec(s.denied ? 1 : 0));
  }

  if (s.opcode == OpD::AccessAckData && s.denied && !s.corrupt) {
    fail(cycle, rule::kDDeniedNeedsCorrupt, "d_denied=1 d_corrupt=0");
  }

  auto it = out_.find(s.source);
  if (it == out_.end()) {
    fail(cycle, rule::kDSourceEcho, "d_source=" + dec(s.source));
    return;  // 无对应请求，后续按请求比对的检查无从进行
  }
  const Outstanding req = it->second;

  // 纯防御性备份，在正常驱动下**不可达**：a_cycle 只由 check_a 写入当前 cycle，
  // 而 sample() 的 cycle 单调不减，故命中在途表的条目必有 a_cycle <= cycle。
  // §4.2 "not before" 的实际执行者是上面的 D_SOURCE_ECHO —— 请求还没被接受时
  // 在途表里根本没有条目。留着这条是因为它的规则文本记录了 §4.2 的边界语义；
  // 不要因为"没有测试覆盖"就以为这条规则没在生效，真正生效的是 D_SOURCE_ECHO。
  if (cycle < req.a_cycle) {
    fail(cycle, rule::kDBeforeRequest,
         "d_cycle=" + dec(cycle) + " a_cycle=" + dec(req.a_cycle));
  }

  const OpD want =
      (req.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
  if (s.opcode != want) {
    fail(cycle, rule::kDPairing,
         "d_opcode=" + dec(op) + " expected=" +
             dec(static_cast<uint8_t>(want)) + " for a_opcode=" +
             dec(static_cast<uint8_t>(req.opcode)));
  }

  if (s.size != req.size) {
    fail(cycle, rule::kDSize,
         "d_size=" + dec(s.size) + " a_size=" + dec(req.size));
  }

  // 即使响应本身不合规（配对错、size 不符），也照样退休该在途条目：这个事务在
  // 线上确实已经被应答了。不退休会让同一个 source 在后续复用时再报一次
  // A_SOURCE_UNIQUE，把一个错误级联成两个。Task 6 的前进性看门狗读同一张表，
  // 因此"畸形响应也算应答"这条策略是它的前提。
  out_.erase(it);
}
```

- [ ] **Step 7: 在 `sample` 中接入 D 侧检查**

把 `TlMonitor::sample` 中的

```cpp
  if (a_->valid && *a_->ready) check_a(cycle, a_->sig);
  // D 侧检查见 Task 5
```

改为

```cpp
  if (a_->valid && *a_->ready) check_a(cycle, a_->sig);
  if (d_->valid && *d_->ready) check_d(cycle, d_->sig);
```

顺序不可颠倒，理由见 `sample` 上方注释。另外，§4.2 中"请求被拒绝的同一周期其响应不得 fire"这条规则**由已有检查覆盖，无需单独实现**：该情形必然表现为二者之一——该 source 从未被接受（触发 `D_SOURCE_ECHO`），或该 source 正被非法复用（触发 `A_SOURCE_UNIQUE`）。在 `sample` 的注释中记下这一推理，以免后来者误以为漏了一条。

- [ ] **Step 8: 跑测试确认通过**

Run: `cmake --build build -j && cd build && ctest --output-on-failure -R 'MonitorTest'`
Expected: 全部 PASS。

- [ ] **Step 9: 验证收尾**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed`，无回归。

---

## Task 6: `TlMonitor` —— 前进性看门狗

**Files:**
- Modify: `tb/monitor.h`（`WatchdogLimits`、构造函数签名、两条规则常量、状态字段）
- Modify: `tb/monitor.cc`（构造函数、`sample` 中的看门狗、`Outstanding` 聚合初始化）
- Modify: `test/test_monitor.cc`（fixture 新增 `rebuild`/`stall_d` + 新增用例）

两条规则来自 §5：

- **master 不得无限期拉低 `d_ready`。** rule 3 的豁免只适用于"有更高优先级消息在途"，而 TL-UL 中 master 的 D 接收侧没有更高优先级通道（E 通道仅 TL-C 存在），故必须无条件最终接受。
- **请求必须最终被应答**（forward progress）。§4.3 禁止 TileLink **内部**产生超时，但 testbench 必须有，否则一个 `a_ready` 永不拉高的 bug 会让 CI 挂死而非报错。

阈值做成构造参数而非常量：重背压测试会合法地拉长在途时间（`percent=10` 随机背压 + `latency_n=5` + `depth=1`），写死必然误报。

- [ ] **Step 1: 给 fixture 加辅助方法**

在 `test/test_monitor.cc` 的 `MonitorTest` 中，紧跟 `SetUp` 之后插入：

```cpp
  // 用自定义阈值重建 monitor。注意：在途表随之清空，调用后需重新 fire_a。
  void rebuild(WatchdogLimits w) {
    mon_ = std::make_unique<TlMonitor>(p_, w);
    mon_->attach(a_out_, d_out_);
  }

  // 保持 d_valid 高、d_ready 低共 n 个周期（master 拒收）
  void stall_d(const ChanD& s, uint64_t n) {
    d_out_.sig   = s;
    d_out_.valid = true;
    d_in_.ready  = false;
    for (uint64_t i = 0; i < n; ++i) mon_->sample(cyc_++);
  }

  // 空转 n 个周期，两侧 valid 均低
  void idle(uint64_t n) {
    a_out_.valid = false;
    d_out_.valid = false;
    a_in_.ready  = true;
    d_in_.ready  = true;
    for (uint64_t i = 0; i < n; ++i) mon_->sample(cyc_++);
  }
```

- [ ] **Step 2: 写失败的测试**

追加到 `test/test_monitor.cc` 末尾：

```cpp
TEST_F(MonitorTest, NoStallViolationWhenMasterAcceptsWithinLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 4);   // 恰好 4 个停滞周期：容忍上限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsMasterStallingDReadyBeyondLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 5);   // 第 5 个停滞周期越限
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDStall);
}

TEST_F(MonitorTest, StallViolationIsReportedOnlyOncePerEpisode) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/2, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 20);
  EXPECT_EQ(nviol(), 1u) << "看门狗必须每次停滞只报一次，否则日志会被淹没";
}

TEST_F(MonitorTest, StallCounterResetsAfterBeatIsAccepted) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a1 = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a1);
  stall_d(ack_for(a1), 3);   // 未越限
  fire_d(ack_for(a1));       // 接受，计数器复位
  const ChanA a2 = legal_get(0x1008, 3, /*src=*/1);
  fire_a(a2);
  stall_d(ack_for(a2), 3);   // 新一轮停滞，同样未越限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsUnansweredRequestBeyondLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/10});
  fire_a(legal_get(0x1000, 3, /*src=*/0));   // cycle 0
  idle(10);                                   // cycle 1..10
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kNoProgress);
}

TEST_F(MonitorTest, NoProgressViolationBeforeLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/10});
  fire_a(legal_get(0x1000, 3, /*src=*/0));   // cycle 0
  idle(9);                                    // cycle 1..9，elapsed=9 < 10
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, NoProgressViolationIsReportedOnlyOncePerRequest) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  fire_a(legal_get(0x1000, 3, /*src=*/0));
  idle(50);
  EXPECT_EQ(nviol(), 1u);
}

TEST_F(MonitorTest, AnsweredOnTheLimitCycleIsNotReported) {
  // 这条专门钉住 sample() 里 "NO_PROGRESS 扫描必须在 check_d 之后" 的顺序。
  // 关键是让响应恰好落在超限的那一周期：若扫描跑在 check_d 之前，该条目此刻
  // 还在表里且 elapsed 已达上限，就会误报一次 NO_PROGRESS。
  // 缺了这条测试，把扫描挪到 check_d 之前不会有任何用例失败（已实测）。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);          // cycle 0
  idle(4);            // cycle 1..4，elapsed 到 4，未超限
  fire_d(ack_for(a)); // cycle 5，elapsed 恰为 5 == limit，但同周期已被应答
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, AnsweredRequestNeverTripsProgressWatchdog) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  fire_d(ack_for(a));
  idle(50);
  EXPECT_EQ(nviol(), 0u);
}
```

- [ ] **Step 3: 跑测试确认失败**

Run: `cmake --build build -j 2>&1 | tail -20`
Expected: 编译失败，`error: 'WatchdogLimits' was not declared in this scope`。

- [ ] **Step 4: 改 `tb/monitor.h`**

在 `struct Violation` 之后插入：

```cpp
// 看门狗阈值。做成参数而非常量：重背压测试会合法地拉长在途时间，写死必然误报。
struct WatchdogLimits {
  // 容忍 master 拉低 d_ready 的连续周期数。越过后的下一个停滞周期即报违规。
  // 该值只受 master 自身 D 缓冲行为影响，与背压无关，64 已远超任何合法实现所需。
  uint64_t d_stall_limit = 64;
  // 单事务在途周期上限。需覆盖最差背压组合（percent=10 随机 + latency_n=5 +
  // depth=1），1000 留了充足余量。
  uint64_t outstanding_limit = 1000;
};
```

在 `namespace rule` 内追加：

```cpp
inline constexpr const char* kDStall =
    "D_STALL §5 rule 3: a master must eventually accept a presented D beat; "
    "the rule-3 exemption requires a higher-priority message in flight, and "
    "the master's D receive side has none in TL-UL";
inline constexpr const char* kNoProgress =
    "NO_PROGRESS §5 forward progress: agents must eventually answer a received "
    "request message";
```

给 `Outstanding` 加一个字段，避免看门狗每周期重复报同一条：

```cpp
  struct Outstanding {
    OpA      opcode;
    uint8_t  size;
    uint64_t address;
    mask_t   mask;
    uint64_t a_cycle;
    bool     progress_reported = false;
  };
```

构造函数改为接受阈值：

```cpp
  explicit TlMonitor(const LinkParams& p, WatchdogLimits w = {});
```

private 段追加状态字段：

```cpp
  WatchdogLimits w_;
  bool     d_stalling_       = false;
  bool     d_stall_reported_ = false;
  uint64_t d_stall_start_    = 0;
```

- [ ] **Step 5: 改 `tb/monitor.cc`**

构造函数：

```cpp
TlMonitor::TlMonitor(const LinkParams& p, WatchdogLimits w) : p_(p), w_(w) {}
```

`check_a` 中的聚合初始化补上新字段：

```cpp
    out_[s.source] = Outstanding{s.opcode, s.size, s.address, s.mask, cycle,
                                 /*progress_reported=*/false};
```

`sample` 改为：

```cpp
void TlMonitor::sample(uint64_t cycle) {
  // 顺序是 load-bearing：A 必须先于 D 检查。
  //  - 零延迟 slave（§4.2）在同一周期 fire A 与 D，先 A 才能把请求登记进在途表
  //  - §6.4 的"响应被接受那一周期仍在途"由此顺序自动成立：同周期复用 source
  //    时，check_a 看到旧条目仍在表中，报 A_SOURCE_UNIQUE
  //
  // §4.2 的"请求被拒绝的同一周期其响应不得 fire"没有单独的规则常量，不是漏写：
  // 该情形必然表现为二者之一 —— 该 source 从未被接受过（check_d 找不到在途条目，
  // 报 D_SOURCE_ECHO），或该 source 正被非法复用（check_a 报 A_SOURCE_UNIQUE）。
  // 已被现有检查完全覆盖，不要再加一条。
  if (a_->valid && *a_->ready) check_a(cycle, a_->sig);
  if (d_->valid && *d_->ready) check_d(cycle, d_->sig);

  // §5 rule 3：master 必须最终接受已 present 的 D beat。
  // 停滞第 (d_stall_limit + 1) 个周期时报违规，每次停滞只报一次。
  if (d_->valid && !*d_->ready) {
    if (!d_stalling_) {
      d_stalling_       = true;
      d_stall_reported_ = false;
      d_stall_start_    = cycle;
    } else if (!d_stall_reported_ &&
               cycle - d_stall_start_ >= w_.d_stall_limit) {
      fail(cycle, rule::kDStall,
           "d_ready low for " + dec(cycle - d_stall_start_ + 1) +
               " consecutive cycles while d_valid high (limit=" +
               dec(w_.d_stall_limit) + ")");
      d_stall_reported_ = true;
    }
  } else {
    d_stalling_ = false;
  }

  // §5 forward progress。必须放在 check_d 之后：本周期被应答的请求已从表中移除，
  // 不应被误报。AnsweredOnTheLimitCycleIsNotReported 这条测试专门钉住该顺序。
  //
  // out_ 是 unordered_map，迭代顺序不确定。同一周期有多个请求同时超限时，若边迭代
  // 边上报，violations() 的先后就不可复现，依赖 violations()[0] 的测试会变 flaky。
  // 故先收集、按 source 排序，再上报。
  std::vector<uint32_t> tripped;
  for (const auto& kv : out_) {
    if (!kv.second.progress_reported &&
        cycle - kv.second.a_cycle >= w_.outstanding_limit) {
      tripped.push_back(kv.first);
    }
  }
  std::sort(tripped.begin(), tripped.end());
  for (uint32_t src : tripped) {
    Outstanding& o = out_.at(src);
    fail(cycle, rule::kNoProgress,
         "a_source=" + dec(src) + " unanswered for " +
             dec(cycle - o.a_cycle) + " cycles (limit=" +
             dec(w_.outstanding_limit) + ")");
    o.progress_reported = true;
  }
}```

- [ ] **Step 6: 跑测试确认通过**

Run: `cmake --build build -j && cd build && ctest --output-on-failure -R 'MonitorTest'`
Expected: 全部 PASS。

- [ ] **Step 7: 验证收尾**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed`，无回归。

---

## Task 7: `TlScoreboard` —— 参考内存模型

**Files:**
- Create: `tb/scoreboard.h`
- Create: `tb/scoreboard.cc`
- Test: `test/test_scoreboard.cc`

一处偏离 spec §8.2 的改动：spec 中示意 `check()` 内部调用 `ADD_FAILURE()`，本任务**不这么做**。scoreboard 只把失配记录进 `mismatches()`，由 `TlTb` fixture（Task 9）负责断言。理由是若 `check()` 自己 `ADD_FAILURE`，scoreboard 的负向单测（验证它确实能发现失配）就会把自身标成失败，无法测试。

职责边界：scoreboard 只管**数据**，协议合法性归 monitor。两者不重复检查。

- [ ] **Step 1: 写失败的测试**

Create `test/test_scoreboard.cc`:

```cpp
#include <gtest/gtest.h>

#include <cstring>
#include <memory>

#include "scoreboard.h"
#include "tl/types.h"

using namespace tl;

class ScoreboardTest : public ::testing::Test {
 protected:
  static constexpr uint64_t kBase  = 0x1000;
  static constexpr uint64_t kBytes = 0x100;

  LinkParams p_;  // w=8
  std::unique_ptr<TlScoreboard> sb_;
  size_t next_idx_ = 0;

  void SetUp() override {
    sb_ = std::make_unique<TlScoreboard>(p_, kBase, kBytes);
  }

  void poke8(uint64_t addr, const uint8_t (&b)[8]) { sb_->poke(addr, b, 8); }

  // 登记事务并返回其 index
  size_t submit(const Txn& t) {
    const size_t idx = next_idx_++;
    sb_->expect(idx, t);
    return idx;
  }

  Rsp ack(size_t idx, const Txn& t, data_t data = 0, bool denied = false) {
    Rsp r;
    r.txn_index = idx;
    r.source    = 0;
    r.opcode    = (t.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
    r.size      = t.size;
    r.data      = data;
    r.denied    = denied;
    r.corrupt   = denied && (t.opcode == OpA::Get);
    return r;
  }

  size_t nmis() const { return sb_->mismatches().size(); }
};

TEST_F(ScoreboardTest, PokeThenPeekRoundTrips) {
  const uint8_t in[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke8(0x1000, in);
  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(in, out, 8), 0);
}

TEST_F(ScoreboardTest, GetMatchingMemoryPasses) {
  // §4.5：little-endian naturally aligned —— byte lane 0 是最低地址，也是 LSB
  const uint8_t in[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0x04030201EFBEADDEull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, GetMismatchIsRecorded) {
  const uint8_t in[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0x04030201EFBEAD00ull));  // lane 0 错
  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("mismatch"), std::string::npos);
}

TEST_F(ScoreboardTest, GetIgnoresInactiveLanes) {
  // size=2 @ 0x1000 -> active lanes 0..3；lane 4..7 是 don't-care，
  // slave 填任何值都不得判为失配（§4.5）
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 2;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0xFFFFFFFF44332211ull));  // 高 4 lane 为垃圾值
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, GetAtNonZeroLaneOffset) {
  // size=2 @ 0x1004 -> active lanes 4..7
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1004;
  t.size    = 2;
  const size_t i = submit(t);
  sb_->check(ack(i, t, 0x88776655FFFFFFFFull));  // 低 4 lane 为垃圾值
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, PutFullDataWritesAllActiveLanes) {
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 3;
  t.data    = 0x0807060504030201ull;
  const size_t i = submit(t);
  sb_->check(ack(i, t));
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, PutFullDataLeavesBytesOutsideActiveRegionUntouched) {
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 1;                      // 只写 lane 0..1
  t.data    = 0xFFFFFFFFFFFFBBAAull;  // 高位是垃圾，不应写入
  const size_t i = submit(t);
  sb_->check(ack(i, t));

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0xAA, 0xBB, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, PutPartialWritesOnlyMaskedLanes) {
  // §7.2.3："Some subset of the contents ... will be written"
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0xA5;  // lanes 0,2,5,7
  t.data    = 0xF0E0D0C0B0A09080ull;
  const size_t i = submit(t);
  sb_->check(ack(i, t));

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0x80, 0x22, 0xA0, 0x44, 0x55, 0xD0, 0x77, 0xF0};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, PutPartialWithZeroMaskWritesNothing) {
  const uint8_t in[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, in);
  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0x00;  // 合法：全零 mask 什么都不写
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  const size_t i = submit(t);
  sb_->check(ack(i, t));
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, in, 8), 0);
}

TEST_F(ScoreboardTest, PutThenGetSeesNewValue) {
  // §6.5：响应发出后，新操作必须看到新值
  Txn put;
  put.opcode  = OpA::PutFullData;
  put.address = 0x1010;
  put.size    = 2;
  put.data    = 0x00000000DDCCBBAAull;
  const size_t pi = submit(put);
  sb_->check(ack(pi, put));

  Txn get;
  get.opcode  = OpA::Get;
  get.address = 0x1010;
  get.size    = 2;
  const size_t gi = submit(get);
  sb_->check(ack(gi, get, 0x00000000DDCCBBAAull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, DeniedOutOfRangeResponseIsAccepted) {
  // 越界地址被 deny 是 slave 的正常行为，不该记失配。
  //
  // 注意这条**不能**用来验证 §4.4 的"denied 不得改变内容"：地址在范围外，
  // 所以一个忽略 denied 的实现会写到参考内存数组之外（越界写，不是可观测的
  // 内容改变），下面的 memcmp 永远不会因为它声称的原因失败。
  // 真正覆盖 §4.4 的是下一条 DeniedInRangeLeavesMemoryUnchanged。
  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/true));
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t zeros[8] = {};
  EXPECT_EQ(std::memcmp(out, zeros, 8), 0);
}

TEST_F(ScoreboardTest, DeniedInRangeLeavesMemoryUnchanged) {
  // §4.4："When an operation is denied, it must have no effect on the
  // permissions of the data block, nor change its contents"
  //
  // 用**范围内**地址才能真正测到这条：若实现忽略 denied 而照常落笔，
  // 0x1000 处的字节会被改写，memcmp 会失败。同时该响应本身不合规
  // （范围内不该被 deny），故也应记一条失配——两件事一起断言。
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;  // 在范围内
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/true));

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, init, 8), 0) << "denied 响应改动了参考内存";

  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("denied"), std::string::npos);
}

TEST_F(ScoreboardTest, DeniedForInRangeAddressIsRecorded) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;  // 在范围内，不该被 deny
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/true));
  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("denied"), std::string::npos);
  // 地址必须以十六进制出现。曾经这里写的是 "0x" + std::to_string(addr)，
  // 于是 0x1000 被打成 "0x4096"，调试时会主动误导人。
  EXPECT_NE(sb_->mismatches()[0].find("0x1000"), std::string::npos)
      << sb_->mismatches()[0];
}

TEST_F(ScoreboardTest, OutOfRangeAddressWithoutDeniedIsRecorded) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = kBase + kBytes;  // 越界，却未被 deny
  t.size    = 3;
  const size_t i = submit(t);
  sb_->check(ack(i, t, /*data=*/0, /*denied=*/false));
  ASSERT_EQ(nmis(), 1u);
}

TEST_F(ScoreboardTest, UnknownTxnIndexIsRecorded) {
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  sb_->check(ack(/*idx=*/999, t));
  ASSERT_EQ(nmis(), 1u);
  EXPECT_NE(sb_->mismatches()[0].find("999"), std::string::npos);
}
```

- [ ] **Step 2: 跑测试确认失败**

Run: `cmake -S . -B build && cmake --build build -j 2>&1 | tail -20`
Expected: 编译失败，`fatal error: scoreboard.h: No such file or directory`。

- [ ] **Step 3: 写 `tb/scoreboard.h`**

```cpp
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "tl/types.h"

namespace tl {

// 参考内存模型。只负责数据正确性；协议合法性归 TlMonitor。
//
// 不在内部调用 ADD_FAILURE()：失配只记录进 mismatches()，由 TlTb fixture 断言。
// 否则本类的负向单测会把自身标成失败，无法验证它真的能发现失配。
class TlScoreboard {
 public:
  // base 与 bytes 必须按 p.w 对齐（构造时断言）。
  TlScoreboard(const LinkParams& p, uint64_t base, uint64_t bytes);

  // 绕过协议直接读写参考内存，用于与 slave 同步预置初值。
  void poke(uint64_t addr, const uint8_t* src, size_t n);
  void peek(uint64_t addr, uint8_t* dst, size_t n) const;

  // master.push() 时登记；check() 时按 txn_index 取回。
  void expect(size_t txn_index, const Txn& t);

  // 每条完成的响应喂一次。Put 的副作用在此刻应用。
  void check(const Rsp& r);

  const std::vector<std::string>& mismatches() const { return mism_; }

 private:
  bool in_range(uint64_t addr, uint64_t nbytes) const;
  std::string format_diff(const Txn& t, data_t exp, data_t act,
                          mask_t am) const;

  LinkParams p_;
  uint64_t   base_;
  uint64_t   bytes_;
  std::vector<uint8_t> mem_;
  std::unordered_map<size_t, Txn> pend_;
  std::vector<std::string> mism_;
};

}  // namespace tl
```

- [ ] **Step 4: 写 `tb/scoreboard.cc`**

```cpp
#include "scoreboard.h"

#include <cassert>
#include <cstdio>

namespace tl {
namespace {

// 地址一律按十六进制打印。注意不要写成 "0x" + std::to_string(addr)：
// std::to_string 是十进制的，那样 0x1000 会打成 "0x4096"，调试时主动误导人。
std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}

}  // namespace

TlScoreboard::TlScoreboard(const LinkParams& p, uint64_t base, uint64_t bytes)
    : p_(p), base_(base), bytes_(bytes), mem_(bytes, 0) {
  // 对齐前提：保证任何合法访问的 lane0 = addr & ~(w-1) 都落在 [base, base+bytes)
  assert(base % p.w == 0 && "scoreboard base must be bus-width aligned");
  assert(bytes % p.w == 0 && "scoreboard size must be a multiple of bus width");
}

bool TlScoreboard::in_range(uint64_t addr, uint64_t nbytes) const {
  return addr >= base_ && addr + nbytes <= base_ + bytes_;
}

void TlScoreboard::poke(uint64_t addr, const uint8_t* src, size_t n) {
  assert(in_range(addr, n) && "poke out of range");
  for (size_t i = 0; i < n; ++i) mem_[addr + i - base_] = src[i];
}

void TlScoreboard::peek(uint64_t addr, uint8_t* dst, size_t n) const {
  assert(in_range(addr, n) && "peek out of range");
  for (size_t i = 0; i < n; ++i) dst[i] = mem_[addr + i - base_];
}

void TlScoreboard::expect(size_t txn_index, const Txn& t) {
  pend_[txn_index] = t;
}

std::string TlScoreboard::format_diff(const Txn& t, data_t exp, data_t act,
                                      mask_t am) const {
  char hdr[192];
  std::snprintf(hdr, sizeof hdr,
                "Get data mismatch: addr=0x%llx size=%u (%lluB) "
                "active_mask=0x%02x\n",
                static_cast<unsigned long long>(t.address),
                static_cast<unsigned>(t.size),
                static_cast<unsigned long long>(1ull << t.size),
                static_cast<unsigned>(am));
  std::string s = hdr;
  for (int pass = 0; pass < 2; ++pass) {
    s += (pass == 0) ? "  expect:" : "\n  actual:";
    const data_t v = (pass == 0) ? exp : act;
    for (uint32_t i = 0; i < p_.w; ++i) {
      char b[8];
      if (am & (1u << i)) {
        std::snprintf(b, sizeof b, " %02llX",
                      static_cast<unsigned long long>((v >> (8 * i)) & 0xFF));
      } else {
        std::snprintf(b, sizeof b, " --");
      }
      s += b;
    }
  }
  s += "\n  (byte lanes low->high; -- = inactive lane, don't-care, ignored)";
  return s;
}

// 写副作用在 check()（即响应到达）时应用，这依赖**响应按请求顺序返回**。本轮
// slave 保证 FIFO 返回，故成立（§6.5 允许任意乱序，但 spec 文档 §2 已把乱序划出
// 范围）。乱序上线后需改为按 a_cycle 排序应用。
void TlScoreboard::check(const Rsp& r) {
  auto it = pend_.find(r.txn_index);
  if (it == pend_.end()) {
    mism_.push_back("unknown txn_index " + std::to_string(r.txn_index) +
                    " (never registered via expect())");
    return;
  }
  const Txn t = it->second;
  pend_.erase(it);

  const uint64_t nbytes = 1ull << t.size;
  const uint64_t lane0  = t.address & ~static_cast<uint64_t>(p_.w - 1);
  const bool     ranged = in_range(t.address, nbytes);

  if (r.denied) {
    if (ranged) {
      mism_.push_back("txn " + std::to_string(r.txn_index) +
                      " was denied but addr=" + hex(t.address) +
                      " is within the slave range");
    }
    return;  // §4.4：被拒操作不得改变内存内容
  }

  if (!ranged) {
    mism_.push_back("txn " + std::to_string(r.txn_index) + " addr=" +
                    hex(t.address) +
                    " is outside the slave range but d_denied was 0");
    return;
  }

  // active_mask 有 assert 过的前提条件（size <= max_size、address 对齐）。放在
  // 上面两个提前返回之后再算，这样越界或被拒的事务不必先满足这些前提——它们的
  // 合法性本就属于 monitor 与 TlTb::push() 的职责。
  const mask_t am = active_mask(p_, t.address, t.size);

  if (t.opcode == OpA::Get) {
    data_t exp = 0, lane_bits = 0;
    for (uint32_t i = 0; i < p_.w; ++i) {
      if (am & (1u << i)) {
        exp |= static_cast<data_t>(mem_[lane0 + i - base_]) << (8 * i);
        lane_bits |= static_cast<data_t>(0xFF) << (8 * i);
      }
    }
    // 仅比较 active lane：inactive lane 是 don't-care（§4.5）
    if ((r.data & lane_bits) != (exp & lane_bits)) {
      mism_.push_back(format_diff(t, exp, r.data, am));
    }
    return;
  }

  // PutFullData 写满 active lane；PutPartialData 只写 mask 与 active 的交集
  const uint32_t wm = (t.opcode == OpA::PutFullData)
                          ? am
                          : (static_cast<uint32_t>(t.mask) & am);
  for (uint32_t i = 0; i < p_.w; ++i) {
    if (wm & (1u << i)) {
      mem_[lane0 + i - base_] =
          static_cast<uint8_t>((t.data >> (8 * i)) & 0xFF);
    }
  }
}

}  // namespace tl
```

写副作用在 `check()`（即响应到达）时应用，这依赖**响应按请求顺序返回**。本轮 slave 保证 FIFO 返回，故成立（§6.5 允许任意乱序，但 spec 文档 §2 已把乱序划出范围）。乱序上线后需改为按 `a_cycle` 排序应用——把这句注释也写进 `check()` 上方。

- [ ] **Step 5: 跑测试确认通过**

Run: `cmake -S . -B build && cmake --build build -j && cd build && ctest --output-on-failure -R 'ScoreboardTest'`
Expected: 全部 PASS。

- [ ] **Step 6: 验证收尾（Phase 1 完成）**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed`。至此 testbench 全部组件已独立验证通过，可以开始接 DUT。

---

# Phase 2：DUT 契约、fixture 与集成测试

> 从这里开始，**不要实现任何 DUT 逻辑**。Task 8 的两个 `.cc` 文件按给出的骨架原样写入即可。
>
> 本阶段三种终态并存：Task 8 只需编译通过；Task 9（fixture）有自己的单测、必须跑绿；Task 10-11 是依赖 DUT 的集成测试、必须保持红。

## Task 8: `TlMaster` / `TlSlave` 声明与空骨架

**Files:**
- Create: `include/tl/master.h`
- Create: `include/tl/slave.h`
- Create: `src/master.cc`
- Create: `src/slave.cc`

头文件里的注释就是交给开发者的规格，写全不要省。

- [ ] **Step 1: 写 `include/tl/master.h`**

```cpp
#pragma once

#include <cstdint>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// TL-UL master（模拟 CPU）。
//
// ============================ tick 契约 ============================
// 顶层每周期严格按 master.tick() -> slave.tick() -> monitor.sample() 的顺序调用。
// master 处于"寄存侧"：
//   * 算 A.valid / A.sig 时只许读自身状态，不得读 *A.ready 或 *D.valid
//     （§4.1："there must be no combinational path from ready to valid"）
//   * 算 D.ready 时只许读自身状态（D 缓冲余量）
//   * tick() 开头检测 D 握手：此时 D.ready 与 *D.valid 都还是上周期的值，
//     两者同真即上周期握手成立，应把 *D.sig 收进输入缓冲
//   * 判断上周期 A 是否被接受：读 tick() 开头的 *A.ready（此时仍为上周期值）
//
// ============================ 实现义务 ============================
// 1. source 自行分配。从 [0, 2^o) 池取空闲 ID。响应被接受的那一周期还不能放回，
//    下一周期才可复用 —— §6.4："An identifier is said to be outstanding if a
//    request using the identifier has not yet been answered, including the
//    cycle on which the response is received by the original sender."
//
// 2. Get / PutFullData 的 mask 自行计算为 active_mask(p, address, size)。
//    §4.5 中它被 size + address 完全决定，没有自由度。Txn::mask 只在
//    PutPartialData 时读取。
//
// 3. 必须有至少一级 D 输入缓冲（skid buffer）。slave 可能在与请求同一周期完成
//    D 握手（§4.2 明示零延迟 slave 合规），而 master 要到下一个 tick() 才看得到。
//    §4.2（p.22）："either proactively deal with the possibility of a concurrent
//    response, or place a buffer on the receiving input port to absorb it."
//
// 4. D.ready 只能由缓冲余量决定，绝不能因 A.valid 为高而拉低。
//    §4.2（p.21）点名这是死锁源。
//
// 5. 不得无限期拉低 D.ready。§5 rule 3 的豁免要求"有更高优先级消息在途"，而
//    TL-UL 中 master 的 D 接收侧没有更高优先级通道（E 仅 TL-C 存在），
//    故必须无条件最终接受。
//
// 6. Rsp 的三个周期字段含义不同，不可混用：
//      a_cycle      = A 握手成立的周期
//      d_cycle      = D 握手成立的周期（线上事件，= a_cycle + slave 延迟 N）
//      retire_cycle = 本条被放入 done() 的周期（= d_cycle + 1，恒差 1 拍，
//                     来自 D 寄存输入，与 N 无关）
class TlMaster {
 public:
  // d_buf_depth：D 输入缓冲深度，至少 1。
  explicit TlMaster(const LinkParams& p, uint32_t d_buf_depth = 1);

  OutPort<ChanA> A;
  InPort<ChanD>  D;

  // 排入待发队列。txn_index 按 push 顺序从 0 递增。
  void push(const Txn& t);

  // 待发队列空 && 无在途 && D 缓冲空。
  bool idle() const;

  // 已完成响应，按完成顺序追加。
  const std::vector<Rsp>& done() const;

  void tick();

 private:
  LinkParams p_;
  uint32_t   d_buf_depth_;
  uint64_t   cycle_ = 0;
  std::vector<Rsp> done_;

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 待发队列：std::deque<std::pair<size_t /*txn_index*/, Txn>>
  //   * 在途表：source -> {txn_index, opcode, size, a_cycle}
  //   * source 空闲池：含"响应周期不可复用、下周期归还"的延迟归还机制
  //   * D 输入缓冲：深度 d_buf_depth_ 的队列
  //   * 下一个 txn_index 计数器
};

}  // namespace tl
```

- [ ] **Step 2: 写 `include/tl/slave.h`**

```cpp
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// TL-UL slave（模拟 cache）。
//
// ============================ tick 契约 ============================
// slave 处于"组合侧"，在 master.tick() 之后调用：
//   * 算 A.ready 时可组合依赖本周期的 *A.valid / *A.sig
//     （§4.1："It is acceptable for a receiver to drive ready in response to
//     valid"），也可依赖 *D.ready
//     （§4.1："A high priority ready may not combinationally depend on a low
//     priority ready" —— D 优先级高于 A，故此方向合法）
//   * 算 D.valid / D.sig 时可组合依赖本周期的 *A.valid，从而支持 latency_n == 0
//   * 检测 A 握手：本周期 *A.valid && 本周期算出的 A.ready（组合检测）
//
// ============================ 实现义务 ============================
// 1. latency_n：请求在周期 T 被接受，响应在周期 T+N 出现在 D 上。N=0 即同周期。
//
// 2. depth：可同时容纳的在途请求数，响应按 FIFO 顺序返回（本轮不做乱序）。
//    默认 1 时忙则拉低 A.ready —— §5.2 "Very slow arbiter (conforming)"：
//    因 D 优先级高于 A，slave 在有未答复 D 消息时无限期拒绝 A 请求是合规的。
//
// 3. 范围外地址返回 denied：
//      Get  -> AccessAckData{denied=1, corrupt=1}
//              §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
//      Put* -> AccessAck{denied=1, corrupt=0}
//              Table 19 的 d_corrupt "Reserved, must be 0" 是无条件的
//    被拒操作不得改变内存内容（§4.4）。仍必须返回强制配对的 opcode 与 size，
//    不得以 AccessAck 替代 AccessAckData（§4.4 + Table 15）。
//
// 4. 响应必须回声 d_source = a_source 且 d_size = a_size（§6.4 / §7.2.4-5）。
//    d_param 恒 0，d_sink 为 don't-care。
//
// 5. 被拒的 D beat 必须最终重新 present
//    （§5 rule 2："Agents must eventually present all beats of a received
//    message"）。注意 §4.1 允许被拒后撤回或改 payload，但前进性要求该消息
//    最终仍要送达。
//
// 6. 响应必须在操作效果完成后才发出（§6.5："slaves only send a response
//    message once the effect of the operation is completed"）。
class TlSlave {
 public:
  // [base, base + bytes) 之外的地址一律 denied。base 与 bytes 须按 p.w 对齐。
  TlSlave(const LinkParams& p, uint64_t base, uint64_t bytes,
          uint32_t latency_n, uint32_t depth = 1);

  InPort<ChanA>  A;
  OutPort<ChanD> D;

  // 绕过协议直接读写内存，用于预置初值与结果核对。
  void poke(uint64_t addr, const uint8_t* src, size_t n);
  void peek(uint64_t addr, uint8_t* dst, size_t n) const;

  void tick();

 private:
  LinkParams p_;
  uint64_t   base_;
  uint64_t   bytes_;
  uint32_t   latency_n_;
  uint32_t   depth_;
  uint64_t   cycle_ = 0;
  std::vector<uint8_t> mem_;

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 在途队列（FIFO）：{ChanD 预构造响应, ready_cycle}
  //   * 当前正在 present 的 D beat（被拒后需保持/重新 present）
};

}  // namespace tl
```

- [ ] **Step 3: 写 `src/master.cc` 空骨架**

```cpp
#include "tl/master.h"

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// 依赖它的集成测试（test/test_ops.cc）因此全部失败，这是 TDD 的预期状态。
// ===================================================================

TlMaster::TlMaster(const LinkParams& p, uint32_t d_buf_depth)
    : p_(p), d_buf_depth_(d_buf_depth) {}

void TlMaster::push(const Txn& t) {
  (void)t;  // TODO(impl): 分配 txn_index，排入待发队列
}

// 骨架返回 true，使 run_until_idle 立即返回而非耗尽预算：
// 测试随即在 done().size() 上失败，报"没有响应"，比等到超时报"死锁"更贴近真相。
bool TlMaster::idle() const {
  return true;  // TODO(impl): 待发队列空 && 无在途 && D 缓冲空
}

const std::vector<Rsp>& TlMaster::done() const { return done_; }

void TlMaster::tick() {
  ++cycle_;
  // TODO(impl):
  //   1. 先处理 D：if (D.ready && *D.valid) 收 *D.sig 进缓冲（两者均为上周期值）
  //   2. 从缓冲取响应，填 Rsp 的 a_cycle / d_cycle / retire_cycle，追加到 done_，
  //      并把 source 排入"下周期归还"队列
  //   3. 归还上周期到期的 source
  //   4. 若有待发事务且有空闲 source，驱动 A.sig / A.valid（不得读 *A.ready）
  //   5. 依缓冲余量驱动 D.ready（不得因 A.valid 为高而拉低）
}

}  // namespace tl
```

- [ ] **Step 4: 写 `src/slave.cc` 空骨架**

```cpp
#include "tl/slave.h"

#include <cassert>

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// ===================================================================

TlSlave::TlSlave(const LinkParams& p, uint64_t base, uint64_t bytes,
                 uint32_t latency_n, uint32_t depth)
    : p_(p),
      base_(base),
      bytes_(bytes),
      latency_n_(latency_n),
      depth_(depth),
      mem_(bytes, 0) {
  assert(base % p.w == 0 && "slave base must be bus-width aligned");
  assert(bytes % p.w == 0 && "slave size must be a multiple of bus width");
}

void TlSlave::poke(uint64_t addr, const uint8_t* src, size_t n) {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "poke out of range");
  for (size_t i = 0; i < n; ++i) mem_[addr + i - base_] = src[i];
}

void TlSlave::peek(uint64_t addr, uint8_t* dst, size_t n) const {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "peek out of range");
  for (size_t i = 0; i < n; ++i) dst[i] = mem_[addr + i - base_];
}

void TlSlave::tick() {
  ++cycle_;
  // TODO(impl):
  //   1. 依在途队列余量与 *D.ready 驱动 A.ready（可组合依赖 *A.valid）
  //   2. 若本周期 A 握手成立，按 opcode 施加内存副作用、构造响应并排入在途队列，
  //      到期周期 = cycle + latency_n_（越界地址则构造 denied 响应且不改内存）
  //   3. 若队首响应已到期，驱动 D.sig / D.valid；被拒则下周期继续 present
}

}  // namespace tl
```

- [ ] **Step 5: 构建并确认无回归**

Run: `cmake -S . -B build && cmake --build build -j && cd build && ctest --output-on-failure`
Expected: 编译通过（`-Wall -Wextra -Wpedantic` 无告警），Task 1-7 的测试仍 `100% tests passed`。此时还没有依赖 DUT 的测试，故全绿。

- [ ] **Step 6: 确认骨架未被实现**

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数**均大于 0**（本骨架实际为 `src/master.cc:3`、`src/slave.cc:1`）。这个门禁只关心"非零"：若任一为 0，说明有人把 DUT 实现掉了，需要还原。

> **一个 Clang 专属的瞬态告警**：骨架里 `d_buf_depth_`、`latency_n_`、`depth_` 只被赋值、从未被读取，`clang++` 的 `-Wall` 会报 `-Wunused-private-field`（GCC 不报）。开发者填完实现体后这些字段自然被用到，告警随之消失，所以**不要**为它加抑制——加了会把后续真正有用的同类告警一起屏蔽掉。若确实需要在 Clang 下构建，临时给 `TL_WARNINGS` 追加 `-Wno-unused-private-field` 并在实现完成后移除。

---

## Task 9: `TlTb` fixture 与失败报告

**Files:**
- Modify: `tb/monitor.h` / `tb/monitor.cc`（环形波形缓冲 + `waveform()`）
- Modify: `tb/scoreboard.h`（新增 `pending()`）
- Create: `tb/tb.h`
- Create: `tb/tb.cc`
- Test: `test/test_tb.cc`

cycle-accurate 的 bug 靠 `EXPECT_EQ` 默认输出难以定位，所以本任务把 spec §10 的四类报告一并做出来。

- [ ] **Step 1: 给 monitor 加环形波形缓冲**

在 `tb/monitor.h` 的 `class TlMonitor` public 段，`violations()` 之后插入：

```cpp
  // 最近 kWaveDepth 个周期的全部信号，供失败时转储（spec §10）。
  static constexpr size_t kWaveDepth = 32;
  std::string waveform() const;
```

private 段追加：

```cpp
  struct Beat {
    uint64_t cycle;
    bool     a_valid, a_ready, d_valid, d_ready;
    ChanA    a;
    ChanD    d;
  };
  std::vector<Beat> wave_;   // 环形：size() <= kWaveDepth
  size_t            wave_head_ = 0;
```

- [ ] **Step 2: 实现 `waveform()` 并在 `sample()` 中记录**

在 `tb/monitor.cc` 的 `sample()` **开头**（在 A/D 检查之前）插入记录：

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

在文件末尾（`namespace tl` 内）加实现：

```cpp
std::string TlMonitor::waveform() const {
  static const char* kOpA[8] = {"PutFull", "PutPart", "?2",  "?3",
                                "Get",     "?5",      "?6",  "?7"};
  static const char* kOpD[8] = {"Ack", "AckDat", "?2", "?3",
                                "?4",  "?5",     "?6", "?7"};
  std::string s =
      "cycle  a_val a_rdy a_op     a_addr    a_size a_mask | "
      "d_val d_rdy d_op    d_src d_size d_den d_cor d_data\n";
  for (size_t k = 0; k < wave_.size(); ++k) {
    const Beat& b = wave_[(wave_head_ + k) % wave_.size()];
    char line[256];
    if (b.a_valid) {
      std::snprintf(line, sizeof line,
                    "%6llu   %d     %d   %-8s 0x%08llx  %u     0x%02x  | ",
                    static_cast<unsigned long long>(b.cycle), b.a_valid ? 1 : 0,
                    b.a_ready ? 1 : 0,
                    kOpA[static_cast<uint8_t>(b.a.opcode) & 7],
                    static_cast<unsigned long long>(b.a.address),
                    static_cast<unsigned>(b.a.size),
                    static_cast<unsigned>(b.a.mask) & 0xFFu);
    } else {
      std::snprintf(line, sizeof line,
                    "%6llu   0     %d   %-8s %-10s  %-5s %-6s | ",
                    static_cast<unsigned long long>(b.cycle),
                    b.a_ready ? 1 : 0, "-", "-", "-", "-");
    }
    s += line;
    if (b.d_valid) {
      std::snprintf(line, sizeof line,
                    "  %d     %d   %-7s %-5u %-6u %-5d %-5d 0x%016llx\n",
                    b.d_valid ? 1 : 0, b.d_ready ? 1 : 0,
                    kOpD[static_cast<uint8_t>(b.d.opcode) & 7], b.d.source,
                    static_cast<unsigned>(b.d.size), b.d.denied ? 1 : 0,
                    b.d.corrupt ? 1 : 0,
                    static_cast<unsigned long long>(b.d.data));
    } else {
      std::snprintf(line, sizeof line,
                    "  0     %d   %-7s %-5s %-6s %-5s %-5s %s\n",
                    b.d_ready ? 1 : 0, "-", "-", "-", "-", "-", "-");
    }
    s += line;
  }
  return s;
}
```

`sample()` 的 `#include` 需补 `<cstddef>`；`monitor.h` 需补 `<cstddef>` 与 `<string>`（`<string>` 已有）。

- [ ] **Step 3: 给 scoreboard 加 `pending()`**

在 `tb/scoreboard.h` 的 `mismatches()` 之后插入：

```cpp
  // 已 expect 但尚未 check 的事务数。fixture 用它给出"登记了 N 条、只完成 M 条"
  // 这种最直白的失败信息。
  size_t pending() const { return pend_.size(); }
```

- [ ] **Step 4: 写 `tb/tb.h`**

```cpp
#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "monitor.h"
#include "scoreboard.h"
#include "tl/master.h"
#include "tl/port.h"
#include "tl/slave.h"

namespace tl {

class TlTb : public ::testing::Test {
 protected:
  static constexpr uint64_t kBase  = 0x1000;
  static constexpr uint64_t kBytes = 0x1000;

  void build(const LinkParams& p, uint32_t latency_n, uint32_t depth,
             uint64_t base = kBase, uint64_t bytes = kBytes,
             uint32_t d_buf_depth = 1, WatchdogLimits w = {});

  // 推进 n 个周期：master.tick() -> slave.tick() -> monitor.sample()，
  // 然后把新完成的响应喂给 scoreboard。
  void run(uint64_t cycles);

  // 推进直到 master 空闲。超预算返回 false 并 ADD_FAILURE，把死锁/活锁变成一次
  // 明确失败而非让进程挂死（§4.3 禁止 TileLink 内部超时，但 testbench 必须有）。
  // 返回 bool 而非内部断言，以便负向用例故意期待 false。
  bool run_until_idle(uint64_t budget);

  uint64_t cycle() const { return cycle_; }

  // 检查 Txn 参数是否合法（size 不超过总线宽、address 按 size 对齐、
  // PutPartialData 的 mask 在 active 区间内）。不合法时返回 false 并把原因
  // 写入 *why。单独暴露这个谓词是为了能被直接测到——见 tb.cc 中的说明。
  bool validate_txn(const Txn& t, std::string* why) const;

  // push 拒绝该事务时的返回值。被拒事务不会消耗 txn_index，故用一个不可能的值
  // 表示"没有分配"，而不是返回一个会与后续事务混淆的真实 index。
  static constexpr size_t kRejectedTxn = static_cast<size_t>(-1);

  // 登记到 scoreboard 并推给 master。返回 txn_index（与 master 的分配一致）。
  // 若 validate_txn 不通过，记一条 ADD_FAILURE、返回 kRejectedTxn，
  // 并且**不**下发给 DUT 与 scoreboard、**不**消耗 txn_index。
  size_t push(const Txn& t);

  // 同步预置 slave 与 scoreboard 的内存。
  void poke(uint64_t addr, const uint8_t* src, size_t n);

  std::string deadlock_report() const;
  std::string violations_report() const;
  std::string mismatches_report() const;

  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlMaster>     master_;
  std::unique_ptr<TlSlave>      slave_;
  std::unique_ptr<TlMonitor>    mon_;
  std::unique_ptr<TlScoreboard> sb_;

  bool     expect_violations_ = false;  // 负向用例置 true 以关闭 TearDown 断言
  uint64_t cycle_    = 0;
  size_t   next_idx_ = 0;
  size_t   checked_  = 0;
};

}  // namespace tl
```

- [ ] **Step 5: 写 `tb/tb.cc`**

```cpp
#include "tb.h"

namespace tl {

void TlTb::build(const LinkParams& p, uint32_t latency_n, uint32_t depth,
                 uint64_t base, uint64_t bytes, uint32_t d_buf_depth,
                 WatchdogLimits w) {
  p_ = p;
  master_ = std::make_unique<TlMaster>(p, d_buf_depth);
  slave_  = std::make_unique<TlSlave>(p, base, bytes, latency_n, depth);

  bind(master_->A, slave_->A);   // A: master -> slave
  bind(slave_->D, master_->D);   // D: slave  -> master

  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(master_->A, slave_->D);
  sb_ = std::make_unique<TlScoreboard>(p, base, bytes);

  cycle_ = next_idx_ = checked_ = 0;
}

void TlTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    // 顺序固定为 master -> slave：master 处于寄存侧、slave 处于组合侧，
    // 这样 slave 的 a_ready / d_valid 可以合法地组合依赖本周期的 a_valid
    // （§4.1、§4.2），零延迟 slave 也能被正确建模。
    master_->tick();
    slave_->tick();
    mon_->sample(cycle_);
    ++cycle_;

    const std::vector<Rsp>& d = master_->done();
    while (checked_ < d.size()) sb_->check(d[checked_++]);
  }
}

bool TlTb::run_until_idle(uint64_t budget) {
  for (uint64_t i = 0; i < budget; ++i) {
    run(1);
    if (master_->idle()) return true;
  }
  ADD_FAILURE() << deadlock_report();
  return false;
}

namespace {
// 若 v 是 2 的幂返回 log2(v)，否则返回 -1。仅用于在报错时猜测作者的真实意图。
int log2_if_pow2(uint32_t v) {
  if (v == 0 || (v & (v - 1)) != 0) return -1;
  int s = 0;
  while (v > 1) { v >>= 1; ++s; }
  return s;
}
}  // namespace

// 谓词与上报分开：ADD_FAILURE 无法被 EXPECT_NONFATAL_FAILURE 捕获（后者不允许
// 语句引用 this 的非静态成员，而 push 正是 fixture 成员），所以把判断逻辑单独
// 暴露出来，测试可以直接调用它。
bool TlTb::validate_txn(const Txn& t, std::string* why) const {
  if (t.size > p_.max_size()) {
    std::string hint;
    const int guess = log2_if_pow2(t.size);
    if (guess >= 0 && guess <= static_cast<int>(p_.max_size())) {
      hint = "; size 是 log2(bytes) 而非 bytes，你要的大概是 " +
             std::to_string(guess);
    }
    *why = "size=" + std::to_string(t.size) +
           " 超过 max_size=" + std::to_string(p_.max_size()) + hint;
    return false;
  }

  const uint64_t nbytes = 1ull << t.size;
  if ((t.address & (nbytes - 1)) != 0) {
    *why = "address 未按 size=" + std::to_string(t.size) + "（" +
           std::to_string(nbytes) + " 字节）对齐（§4.5）";
    return false;
  }

  if (t.opcode == OpA::PutPartialData) {
    const mask_t am = active_mask(p_, t.address, t.size);
    if ((t.mask & ~am) != 0) {
      *why = "PutPartialData 的 mask 超出 active 区间（§7.2.3）";
      return false;
    }
  }
  return true;
}

size_t TlTb::push(const Txn& t) {
  // 在事务进入 DUT 之前挡掉非法参数。放行的话，非法 size 会一路走到 active_mask
  // 的 assert 并 abort 整个测试进程——虽然不至于假绿，但会丢掉其余用例的结果，
  // 而 assert 的信息也不会指出真正的手误在哪。
  //
  // 校验必须在自增 next_idx_ **之前**：若先自增再拒绝，fixture 的计数就比 master
  // 实际分配的多一个，此后每次 push 返回的 index 都与 master 的分配错位，而
  // tb.h 承诺的正是"与 master 的分配一致"。被拒事务也不登记到 scoreboard，
  // 否则 TearDown 的 pending 断言会再报一次，把一个错误放大成两条噪音。
  std::string why;
  if (!validate_txn(t, &why)) {
    ADD_FAILURE() << "txn " << next_idx_ << " (rejected, not issued): " << why;
    return kRejectedTxn;
  }

  const size_t idx = next_idx_++;
  sb_->expect(idx, t);
  master_->push(t);
  return idx;
}

void TlTb::poke(uint64_t addr, const uint8_t* src, size_t n) {
  slave_->poke(addr, src, n);
  sb_->poke(addr, src, n);
}

std::string TlTb::deadlock_report() const {
  std::string s = "DEADLOCK/LIVELOCK: master still busy after " +
                  std::to_string(cycle_) + " cycles\n";
  s += "  registered=" + std::to_string(next_idx_) +
       " completed=" + std::to_string(master_->done().size()) +
       " scoreboard_pending=" + std::to_string(sb_->pending()) + "\n";
  for (const auto& kv : mon_->outstanding()) {
    s += "  outstanding: a_source=" + std::to_string(kv.first) +
         " a_size=" + std::to_string(kv.second.size) +
         " issued@cycle " + std::to_string(kv.second.a_cycle) + "\n";
  }
  s += "  A: valid=" + std::to_string(master_->A.valid ? 1 : 0) +
       " ready=" + std::to_string(slave_->A.ready ? 1 : 0) + "\n";
  s += "  D: valid=" + std::to_string(slave_->D.valid ? 1 : 0) +
       " ready=" + std::to_string(master_->D.ready ? 1 : 0) + "\n";
  s += mon_->waveform();
  return s;
}

std::string TlTb::violations_report() const {
  std::string s = "PROTOCOL VIOLATIONS (" +
                  std::to_string(mon_->violations().size()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  s += mon_->waveform();
  return s;
}

std::string TlTb::mismatches_report() const {
  std::string s = "DATA MISMATCHES (" +
                  std::to_string(sb_->mismatches().size()) + "):\n";
  for (const std::string& m : sb_->mismatches()) s += "  " + m + "\n";
  // 数据失配同样需要周期轨迹——它恰恰是最需要的那一类：要判断读到的值为何不对，
  // 得看到之前哪几拍写了什么。另两个报告都附了波形，这里漏掉是不一致。
  s += mon_->waveform();
  return s;
}

void TlTb::TearDown() {
  if (expect_violations_ || !master_) return;

  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
  EXPECT_TRUE(sb_->mismatches().empty()) << mismatches_report();
  EXPECT_EQ(sb_->pending(), 0u)
      << "registered " << next_idx_ << " transactions but "
      << sb_->pending() << " never completed\n"
      << mon_->waveform();
  EXPECT_TRUE(master_->idle()) << "test ended with master not idle\n"
                              << deadlock_report();
  EXPECT_FALSE(master_->A.valid) << "test ended with a_valid still high";
  EXPECT_FALSE(slave_->D.valid) << "test ended with d_valid still high";
}

}  // namespace tl
```

`TearDown` 放这些断言而不是让每个用例手写，理由是 checker 的价值恰在于捕捉未预料到的违规——要求显式调用迟早会漏，而漏掉的那个用例往往正是唯一触发 bug 的那个。

- [ ] **Step 6: 写 fixture 自身的测试**

Create `test/test_tb.cc`:

```cpp
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "tb.h"

using namespace tl;

// 这些用例只验证 fixture 自身的连线与报告，不依赖 DUT 行为，故应通过。
class TbSelfTest : public TlTb {};

TEST_F(TbSelfTest, BuildWiresPortsBothDirections) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  // A: master.A(out) -> slave.A(in)
  ASSERT_NE(slave_->A.sig, nullptr);
  ASSERT_NE(slave_->A.valid, nullptr);
  ASSERT_NE(master_->A.ready, nullptr);
  master_->A.sig.address = 0xABCD;
  EXPECT_EQ(slave_->A.sig->address, 0xABCDull);

  // D: slave.D(out) -> master.D(in)
  ASSERT_NE(master_->D.sig, nullptr);
  ASSERT_NE(master_->D.valid, nullptr);
  ASSERT_NE(slave_->D.ready, nullptr);
  slave_->D.sig.source = 7;
  EXPECT_EQ(master_->D.sig->source, 7u);
}

TEST_F(TbSelfTest, RunAdvancesCycleCounter) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  EXPECT_EQ(cycle(), 0u);
  run(5);
  EXPECT_EQ(cycle(), 5u);
}

TEST_F(TbSelfTest, PokeSyncsSlaveAndScoreboard) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  const uint8_t in[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  poke(0x1000, in, 8);

  uint8_t from_slave[8] = {};
  uint8_t from_sb[8]    = {};
  slave_->peek(0x1000, from_slave, 8);
  sb_->peek(0x1000, from_sb, 8);
  EXPECT_EQ(std::memcmp(in, from_slave, 8), 0);
  EXPECT_EQ(std::memcmp(in, from_sb, 8), 0);
}

TEST_F(TbSelfTest, WaveformIsRecordedAndBounded) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  run(100);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find("cycle"), std::string::npos);
  // 环形缓冲只保留最近 kWaveDepth 个周期：行数 = 表头 1 行 + 32 行
  size_t lines = 0;
  for (char c : w) if (c == '\n') ++lines;
  EXPECT_EQ(lines, TlMonitor::kWaveDepth + 1);
}

TEST_F(TbSelfTest, WaveformColumnsAlignAcrossValidAndInvalidRows) {
  // 这份转储的唯一用途是被人眼扫读，所以 valid 行与 invalid 行的分隔符必须对齐。
  // 两个分支用的是两套 snprintf 格式串，字段宽度极易写歪，而原有的
  // WaveformIsRecordedAndBounded 只数行数，对错位毫无感知。
  //
  // 骨架 DUT 不驱动任何信号，故这里手工拨一拍，制造出两种行型。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);

  run(1);  // 一行两侧皆 invalid

  master_->A.sig.opcode  = OpA::PutPartialData;
  master_->A.sig.address = 0x1234abcd;
  master_->A.sig.size    = 3;
  master_->A.sig.mask    = 0xA5;
  master_->A.sig.data    = 0xdeadbeefcafef00dull;
  master_->A.valid  = true;
  slave_->A.ready   = true;
  slave_->D.sig.opcode = OpD::AccessAckData;
  slave_->D.sig.source = 9;
  slave_->D.sig.size   = 3;
  slave_->D.sig.denied = true;
  slave_->D.sig.corrupt = true;
  slave_->D.sig.data   = 0x0123456789abcdefull;
  slave_->D.valid   = true;
  master_->D.ready  = true;
  run(1);  // 一行两侧皆 valid

  master_->A.valid = false;
  slave_->D.valid  = false;
  run(1);

  const std::string w = mon_->waveform();
  std::vector<std::string> lines;
  for (size_t s = 0, e; s < w.size(); s = e + 1) {
    e = w.find('\n', s);
    if (e == std::string::npos) break;
    lines.push_back(w.substr(s, e - s));
  }
  ASSERT_GE(lines.size(), 4u) << w;

  const size_t bar = lines[0].find('|');
  ASSERT_NE(bar, std::string::npos) << "表头没有分隔符:\n" << w;
  for (size_t i = 1; i < lines.size(); ++i) {
    EXPECT_EQ(lines[i].find('|'), bar)
        << "第 " << i << " 行分隔符与表头不对齐:\n" << w;
  }

  // a_data 必须真的出现在表头与 valid 行里：诊断 Put 数据失配时，master 实际
  // 驱动了什么值是最关键的信息，且无法从别处反推。
  EXPECT_NE(lines[0].find("a_data"), std::string::npos) << lines[0];
  EXPECT_NE(w.find("0xdeadbeefcafef00d"), std::string::npos) << w;

  // TearDown 会断言无违规/无残留，但这里手工拨过信号，需要放行
  expect_violations_ = true;
}

// ---- push 的参数守卫 ----
// 这几条守的是一条具体的假绿路径：非法 size 若被放行，会走到 active_mask 的
// assert 直接 abort 整个测试进程；而在 assert 存在之前，它会让 mask 静默变成 0，
// 于是 scoreboard "一个字节都没比" 却报通过。

TEST_F(TbSelfTest, ValidateTxnRejectsSizeGivenInBytes) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 8;  // 手误：想表达 8 字节，但 size 是 log2(bytes)，应为 3
  std::string why;
  EXPECT_FALSE(validate_txn(t, &why));
  EXPECT_NE(why.find("log2"), std::string::npos) << why;
  EXPECT_NE(why.find("大概是 3"), std::string::npos) << why;
}

TEST_F(TbSelfTest, ValidateTxnRejectsMisalignedAddress) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1002;  // size=2 需 4 字节对齐
  t.size    = 2;
  std::string why;
  EXPECT_FALSE(validate_txn(t, &why));
  EXPECT_NE(why.find("对齐"), std::string::npos) << why;
}

TEST_F(TbSelfTest, ValidateTxnRejectsPutPartialMaskOutsideActiveRegion) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 1;     // active = 0x03
  t.mask    = 0x07;  // 0x04 越界
  std::string why;
  EXPECT_FALSE(validate_txn(t, &why));
  EXPECT_NE(why.find("active"), std::string::npos) << why;
}

TEST_F(TbSelfTest, ValidateTxnAcceptsLegalTransactions) {
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/1);
  std::string why;

  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes) {
      Txn g;
      g.opcode  = OpA::Get;
      g.address = kBase + off;
      g.size    = size;
      EXPECT_TRUE(validate_txn(g, &why)) << "Get size=" << unsigned(size)
                                         << " off=" << off << ": " << why;
    }
  }

  // PutPartialData 的 mask 只要是 active 区间的子集就合法，含全零与不连续
  for (mask_t m : {mask_t{0x00}, mask_t{0xA5}, mask_t{0xFF}}) {
    Txn pp;
    pp.opcode  = OpA::PutPartialData;
    pp.address = kBase;
    pp.size    = 3;
    pp.mask    = m;
    EXPECT_TRUE(validate_txn(pp, &why)) << "mask=" << unsigned(m) << ": " << why;
  }
}
```

`test/test_tb.cc` 需补 `#include <cstring>`。

- [ ] **Step 7: 跑测试确认通过**

Run: `cmake -S . -B build && cmake --build build -j && cd build && ctest --output-on-failure -R 'TbSelfTest'`
Expected: 8 个测试全部 PASS。空骨架 DUT 不驱动任何信号，故 `TearDown` 的断言也都成立。

- [ ] **Step 8: 验证收尾**

Run: `cd build && ctest --output-on-failure`
Expected: `100% tests passed`。这是最后一次全绿——Task 10 起将引入预期失败的集成测试。

---

## Task 10: `test_ops.cc` —— 三个命令组、denied、延迟

**Files:**
- Create: `test/test_ops.cc`

> **本任务终态为红。** 这些用例依赖 `TlMaster` / `TlSlave` 的行为，而两者是空骨架，故必然失败。**不要为了让它们变绿去实现 DUT。**

- [ ] **Step 1: 写测试**

Create `test/test_ops.cc`:

```cpp
#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "tb.h"

using namespace tl;

namespace {

// 按 §4.5 的 little-endian naturally aligned 把 8 个字节拼成一个 beat：
// byte lane 0 是最低地址，也是 data_t 的 LSB。
data_t le64(const uint8_t (&b)[8]) {
  data_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<data_t>(b[i]) << (8 * i);
  return v;
}

// 只保留 active lane 的位，其余置零（inactive lane 是 don't-care）。
data_t mask_lanes(data_t v, uint32_t am) {
  data_t out = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (am & (1u << i)) out |= v & (static_cast<data_t>(0xFF) << (8 * i));
  }
  return out;
}

}  // namespace

class OpsTest : public TlTb {};

TEST_F(OpsTest, GetReturnsAccessAckData) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);  // Table 15：Get 只能得 AccessAckData
  EXPECT_EQ(r.size, 3);                     // §7.2.5：d_size 须与 a_size 对应
  EXPECT_EQ(r.data, 0x04030201EFBEADDEull);
  EXPECT_EQ(r.data, le64(init));
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  EXPECT_EQ(r.txn_index, 0u);
}

TEST_F(OpsTest, GetNarrowerThanBusIgnoresInactiveLanes) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1004;
  t.size    = 2;            // active lanes 4..7
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const uint32_t am = active_mask(p_, 0x1004, 2);
  EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
            mask_lanes(le64(init), am));
}

TEST_F(OpsTest, PutFullDataReturnsAccessAck) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 3;
  t.data    = 0x0807060504030201ull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAck);  // Table 15：Put* 只能得 AccessAck
  EXPECT_EQ(r.size, 3);
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);              // Table 19：AccessAck 的 d_corrupt 恒 0

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutFullDataNarrowerThanBusLeavesOtherBytesUntouched) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 1;                      // 只写 lane 0..1
  t.data    = 0xFFFFFFFFFFFFBBAAull;  // 高位是垃圾，不得写入
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0xAA, 0xBB, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutPartialDataWritesOnlyMaskedLanes) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0xA5;  // lanes 0,2,5,7 —— §7.2.3 允许不连续
  t.data    = 0xF0E0D0C0B0A09080ull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);
  EXPECT_EQ(master_->done()[0].opcode, OpD::AccessAck);

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0x80, 0x22, 0xA0, 0x44, 0x55, 0xD0, 0x77, 0xF0};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutPartialDataWithZeroMaskWritesNothingButStillAcks) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0x00;  // 合法：§4.5 只要求 mask 是 active 区间的子集
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);
  EXPECT_EQ(master_->done()[0].opcode, OpD::AccessAck);

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  EXPECT_EQ(std::memcmp(got, init, 8), 0);
}

TEST_F(OpsTest, PutThenGetSameAddressSeesNewValue) {
  // §6.5："slaves only send a response message once the effect of the
  // operation is completed" —— 写响应发出后，后续读必须看到新值。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn put;
  put.opcode  = OpA::PutFullData;
  put.address = 0x1010;
  put.size    = 2;
  put.data    = 0x00000000DDCCBBAAull;
  push(put);

  Txn get;
  get.opcode  = OpA::Get;
  get.address = 0x1010;
  get.size    = 2;
  push(get);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);

  const uint32_t am = active_mask(p_, 0x1010, 2);
  EXPECT_EQ(mask_lanes(master_->done()[1].data, am),
            mask_lanes(0x00000000DDCCBBAAull, am));
}

TEST_F(OpsTest, BackToBackMixedTransactions) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  std::vector<Txn> txns;
  for (uint64_t i = 0; i < 8; ++i) {
    Txn w;
    w.opcode  = OpA::PutFullData;
    w.address = 0x1000 + i * 8;
    w.size    = 3;
    w.data    = 0x1000000000000000ull + i;
    txns.push_back(w);
  }
  for (uint64_t i = 0; i < 8; ++i) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = 0x1000 + i * 8;
    rd.size    = 3;
    txns.push_back(rd);
  }
  for (const Txn& t : txns) push(t);

  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(master_->done().size(), txns.size());

  for (uint64_t i = 0; i < 8; ++i) {
    EXPECT_EQ(master_->done()[i].opcode, OpD::AccessAck) << "write " << i;
    EXPECT_EQ(master_->done()[8 + i].opcode, OpD::AccessAckData) << "read " << i;
    EXPECT_EQ(master_->done()[8 + i].data, 0x1000000000000000ull + i)
        << "read " << i;
  }
}

TEST_F(OpsTest, DeniedGetOutOfRange) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  // §4.4 + Table 15：即使被拒，也必须返回强制配对的 opcode 与 size
  EXPECT_EQ(r.opcode, OpD::AccessAckData);
  EXPECT_EQ(r.size, 3);
  EXPECT_TRUE(r.denied);
  EXPECT_TRUE(r.corrupt);  // §7.2.5：denied 的数据响应必须 corrupt=1
}

TEST_F(OpsTest, DeniedPutOutOfRangeLeavesCorruptLow) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAck);
  EXPECT_TRUE(r.denied);
  // Table 19 的 d_corrupt "Reserved, must be 0" 是无条件的：denied 不构成例外
  EXPECT_FALSE(r.corrupt);
}

TEST_F(OpsTest, DeniedPutDoesNotModifyMemory) {
  // §4.4："When an operation is denied, it must have no effect ... nor change
  // its contents"
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  EXPECT_EQ(std::memcmp(got, init, 8), 0);
}

// ---- 延迟：latency_n 参数化 ----

class LatencyTest : public TlTb,
                    public ::testing::WithParamInterface<uint32_t> {};

TEST_P(LatencyTest, ResponseTimingMatchesConfiguredLatency) {
  const uint32_t n = GetParam();
  SCOPED_TRACE("latency_n=" + std::to_string(n));
  build(LinkParams{}, /*latency_n=*/n, /*depth=*/1);

  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  // 两个时间点含义不同，必须分开断言：
  //   d_cycle 是线上事件，等于 a_cycle + N（N=0 时即同周期，§4.2 明示合法）
  //   retire_cycle 是 master 放入 done() 的时刻，恒比 d_cycle 晚 1 拍——
  //   这 1 拍来自 D 寄存输入（§4.2 p.22 认可的做法），与 N 无关
  EXPECT_EQ(r.d_cycle, r.a_cycle + n);
  EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
}

INSTANTIATE_TEST_SUITE_P(Latencies, LatencyTest,
                         ::testing::Values(0u, 1u, 2u, 5u));
```

- [ ] **Step 2: 构建**

Run: `cmake -S . -B build && cmake --build build -j`
Expected: 编译链接成功，无告警。若有编译错误，那是接口不一致的真问题，必须修；测试**运行时**失败才是预期的。

- [ ] **Step 3: 跑测试，确认失败（这是本任务的终态）**

Run: `cd build && ctest --output-on-failure -R 'OpsTest|LatencyTest' 2>&1 | tail -40`

Expected: 全部 FAIL。典型失败信息：

```
Value of: master_->done().size()
  Actual: 0
Expected: 1
```

以及 `TearDown` 的 `registered 1 transactions but 1 never completed` 加波形转储。

**这就是正确的终态。不要实现 `src/master.cc` 或 `src/slave.cc` 去让它们变绿。**

- [ ] **Step 4: 确认 Task 1-9 无回归**

Run: `cd build && ctest --output-on-failure -E 'OpsTest|LatencyTest|SizeSweepTest'`
Expected: `100% tests passed`（92 个）。用 `-E` 排除三个新测试套件，而不是用 `-R` 白名单：`ActiveMask` 这个词会匹配到 Task 11 的 `MasterGeneratesActiveMaskForGetAndPutFullData`，白名单写法会把它算进来并报出一个看似回归的假失败。

- [ ] **Step 5: 确认骨架仍未被实现**

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0（骨架实际为 `src/master.cc:3`、`src/slave.cc:1`）。若任一为 0，说明有人把 DUT 实现掉了。

---

## Task 11: `test_ops.cc` —— 参数化与穷举用例

**Files:**
- Modify: `test/test_ops.cc`（追加）

> **本任务终态同样为红。**

- [ ] **Step 1: 追加测试**

追加到 `test/test_ops.cc` 末尾：

```cpp
// ---- size × 地址偏移 全组合 ----

class SizeSweepTest : public TlTb,
                      public ::testing::WithParamInterface<uint8_t> {};

TEST_P(SizeSweepTest, PutFullThenGetRoundTripsAtEveryAlignedOffset) {
  const uint8_t size = GetParam();
  SCOPED_TRACE("a_size=" + std::to_string(size));
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/4);

  const uint64_t bytes = 1ull << size;
  ASSERT_LE(bytes, p_.w) << "a_size 超出总线宽度，参数化实例配置有误";

  // 每个 (size, offset) 组合独占一个 8 字节 word，避免相互干扰。
  // word*w 是 w 的倍数、off 是 bytes 的倍数，故 addr 天然按 bytes 对齐。
  std::vector<uint64_t> addrs;
  std::vector<data_t>   datas;
  uint64_t word = 0;
  for (uint64_t off = 0; off < p_.w; off += bytes, ++word) {
    const uint64_t addr = 0x1000 + word * p_.w + off;
    ASSERT_EQ(addr & (bytes - 1), 0u) << "addr=0x" << std::hex << addr;

    data_t d = 0;
    for (uint32_t i = 0; i < p_.w; ++i) {
      d |= static_cast<data_t>(0x10 * (word + 1) + i) << (8 * i);
    }
    addrs.push_back(addr);
    datas.push_back(d);
  }

  for (size_t k = 0; k < addrs.size(); ++k) {
    Txn w;
    w.opcode  = OpA::PutFullData;
    w.address = addrs[k];
    w.size    = size;
    w.data    = datas[k];
    push(w);
  }
  ASSERT_TRUE(run_until_idle(2000));

  for (uint64_t addr : addrs) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = addr;
    rd.size    = size;
    push(rd);
  }
  ASSERT_TRUE(run_until_idle(2000));

  ASSERT_EQ(master_->done().size(), addrs.size() * 2);
  for (size_t k = 0; k < addrs.size(); ++k) {
    const Rsp& put_rsp = master_->done()[k];
    const Rsp& get_rsp = master_->done()[addrs.size() + k];
    SCOPED_TRACE("addr=0x" + std::to_string(addrs[k]));
    EXPECT_EQ(put_rsp.opcode, OpD::AccessAck);
    EXPECT_EQ(get_rsp.opcode, OpD::AccessAckData);
    EXPECT_EQ(get_rsp.size, size);

    const uint32_t am = active_mask(p_, addrs[k], size);
    EXPECT_EQ(mask_lanes(get_rsp.data, am), mask_lanes(datas[k], am));
  }
}

INSTANTIATE_TEST_SUITE_P(Sizes, SizeSweepTest,
                         ::testing::Values<uint8_t>(0, 1, 2, 3));

// ---- master 必须自行算出正确的 mask ----

TEST_F(OpsTest, MasterGeneratesActiveMaskForGetAndPutFullData) {
  // §4.5 中 Get / PutFullData 的 mask 被 size + address 完全决定，没有自由度，
  // 故由 master 计算而非测试提供。正确性由 monitor 的 A_MASK_EXACT 规则把关：
  // 只要 master 算错，这里就会出现违规。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/4);

  uint64_t word = 0;
  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes, ++word) {
      Txn g;
      g.opcode  = OpA::Get;
      g.address = 0x1000 + word * p_.w + off;
      g.size    = size;
      push(g);

      Txn w;
      w.opcode  = OpA::PutFullData;
      w.address = 0x1000 + word * p_.w + off;
      w.size    = size;
      w.data    = 0x0123456789ABCDEFull;
      push(w);
    }
  }

  ASSERT_TRUE(run_until_idle(4000));
  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
}

// ---- PutPartialData 的 mask 全穷举 ----

TEST_F(OpsTest, PutPartialMaskExhaustive) {
  // w=8 时 mask 共 256 种取值，全部合法（§7.2.3：只需是 active 区间的子集，
  // 且 HIGH 位不必连续；size=3 时 active 区间就是整条总线）。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/4);

  constexpr uint32_t kN = 256;
  ASSERT_LE(kN * 8, kBytes) << "地址空间不足以给每个 mask 分配独立 word";

  const uint8_t  init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  const data_t   wdata   = 0xF0E0D0C0B0A09080ull;
  const data_t   initv   = le64(init);

  for (uint32_t m = 0; m < kN; ++m) poke(0x1000 + m * 8, init, 8);

  for (uint32_t m = 0; m < kN; ++m) {
    Txn t;
    t.opcode  = OpA::PutPartialData;
    t.address = 0x1000 + m * 8;
    t.size    = 3;
    t.mask    = static_cast<mask_t>(m);
    t.data    = wdata;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));

  for (uint32_t m = 0; m < kN; ++m) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = 0x1000 + m * 8;
    rd.size    = 3;
    push(rd);
  }
  ASSERT_TRUE(run_until_idle(20000));

  ASSERT_EQ(master_->done().size(), kN * 2u);
  for (uint32_t m = 0; m < kN; ++m) {
    SCOPED_TRACE("mask=0x" + std::to_string(m));
    EXPECT_EQ(master_->done()[m].opcode, OpD::AccessAck);

    // 只有 mask 置位的 lane 被改写，其余保持初值
    data_t want = 0;
    for (uint32_t i = 0; i < 8; ++i) {
      const data_t src = (m & (1u << i)) ? wdata : initv;
      want |= src & (static_cast<data_t>(0xFF) << (8 * i));
    }
    EXPECT_EQ(master_->done()[kN + m].data, want);
  }
}

// ---- source 分配与复用 ----

TEST_F(OpsTest, MultipleOutstandingUsesDistinctSources) {
  // 这是对本项目 master 的**设计要求**（非 spec 要求）：slave 允许多在途时，
  // master 应当流水化而非退化成单在途，否则 source 池管理逻辑永远测不到。
  build(LinkParams{}, /*latency_n=*/4, /*depth=*/4);

  for (uint64_t i = 0; i < 8; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(master_->done().size(), 8u);

  std::set<uint32_t> used;
  for (const Rsp& r : master_->done()) used.insert(r.source);
  EXPECT_GE(used.size(), 2u)
      << "master 未流水化：8 个事务在 depth=4 的 slave 上只用了 "
      << used.size() << " 个 source";

  for (uint32_t s : used) EXPECT_LT(s, 1u << p_.o) << "source 超出位宽";
}

TEST_F(OpsTest, SourceReuseAfterCompletion) {
  // 事务数超过 source 池容量，迫使 master 复用 ID。复用时机的合法性
  // （§6.4：响应被接受的那一周期仍在途）由 monitor 的 A_SOURCE_UNIQUE 把关。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/2);

  const uint32_t pool = 1u << p_.o;   // 16
  const uint32_t n    = pool + 8;     // 24

  for (uint32_t i = 0; i < n; ++i) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = 0x1000 + (i % 32) * 8;
    t.size    = 3;
    t.data    = 0xA000000000000000ull + i;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(5000));
  ASSERT_EQ(master_->done().size(), n);

  std::set<uint32_t> used;
  for (const Rsp& r : master_->done()) used.insert(r.source);
  EXPECT_LE(used.size(), pool) << "使用的 source 数不可能超过池容量";
  EXPECT_LT(used.size(), n)
      << "事务数(" << n << ") 超过池容量(" << pool
      << ")，必然发生复用，故 distinct source 数必须小于事务数";

  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
}
```

`test/test_ops.cc` 的 `#include` 需补 `<set>`。

- [ ] **Step 2: 构建**

Run: `cmake -S . -B build && cmake --build build -j`
Expected: 编译链接成功，无告警。

- [ ] **Step 3: 跑测试，确认失败（本任务终态）**

Run: `cd build && ctest --output-on-failure -R 'OpsTest|LatencyTest|SizeSweepTest' 2>&1 | tail -40`
Expected: 全部 FAIL，失败点在 `master_->done().size()` 与 `TearDown` 的 pending 断言上。

**这就是正确的终态。**

- [ ] **Step 4: 确认 testbench 组件无回归**

Run: `cd build && ctest --output-on-failure -E 'OpsTest|LatencyTest|SizeSweepTest'`
Expected: `100% tests passed`（92 个）。

- [ ] **Step 5: 汇总交付状态**

Run: `cd build && ctest 2>&1 | tail -15`

预期：testbench 组件（Task 1-9）全绿，集成测试（Task 10-11）全红。把两类各自的通过/失败数报告出来，**不要试图修红的那批**。

- [ ] **Step 6: 确认骨架仍未被实现**

Run: `grep -c "TODO(impl)" src/master.cc src/slave.cc`
Expected: 两个计数均 > 0（骨架实际为 `src/master.cc:3`、`src/slave.cc:1`）。若任一为 0，说明有人把 DUT 实现掉了。

---

## 交付后的下一步

计划 1 完成时的状态：

| 项 | 状态 |
|---|---|
| 构建系统、`types.h`、`port.h` | 完成并验证 |
| `TlMonitor`（20 条不变式 + 2 个看门狗 + 波形转储） | 完成并验证 |
| `TlScoreboard`（含 inactive lane 屏蔽） | 完成并验证 |
| `TlTb` fixture（时钟循环、死锁报告、兜底断言） | 完成并验证 |
| `TlMaster` / `TlSlave` 契约声明 | 完成 |
| `TlMaster` / `TlSlave` 实现 | **留给开发者** |
| `test_ops.cc` | 完成，预期全红 |

开发者按 `include/tl/master.h` 与 `include/tl/slave.h` 的注释填实现，跑 `ctest` 逐条转绿。

**计划 2** 覆盖 spec 中本计划未做的部分：`ReadyPattern`、`TlStubMaster`、`TlStubSlave`、`test_backpressure.cc`、`test_timing.cc`、`test_checker.cc`（checker 负向自检）。计划 2 依赖计划 1 的 `tb/` 组件，但**不依赖 DUT 被实现**——stub 驱动的测试可以立刻跑绿，这也是 checker 负向自检能在 DUT 完成前就验证 checker 的原因。

---

## 附录 C：monitor 的 as-built 状态与审查追加项

Task 4/5/6 描述的是 `TlMonitor` 的**增量构建过程**。组件完成后做了一次整体代码质量
审查（33 个变异测试，杀掉 26 个），审查结果又追加了下列修改。**以本附录的文件内容为
最终状态**；Task 4-6 的分步说明仍然有效，只是不包含这些追加项。

### 审查追加了什么，以及为什么

| 追加项 | 起因 |
|---|---|
| **`A_STALL` 规则 + `a_stall_limit`** | A 通道原本**没有**前进性看门狗：`a_valid` 高、`a_ready` 低跑 500 周期零违规，因为 `NO_PROGRESS` 只看已经 fire 过的请求。且计划 2 里已写好的 `NeverReadyIsDetected` 按原状**不可能通过**。检查以 `out_.empty()` 为门槛——§5.2 允许 slave 在有未应答请求时无限期拒绝 A。 |
| **`check_a` 无条件覆盖在途条目** | 原先重复 source 只报 `A_SOURCE_UNIQUE` 而保留旧条目，于是线上真正在飞的请求不在表里：它的**合法**响应会被报成 `D_SIZE`/`D_SOURCE_ECHO`，把 master 的错误算到 slave 头上；它自己也逃过 `NO_PROGRESS`。 |
| **构造函数校验 `LinkParams`** | `1u << p_.o` 在 `o >= 32` 时是 UB；实测 `o=32` 会让每个合法 source 都被误判越界。 |
| **`active_mask` 增加 `w <= 8` 断言**（在 `types.h`） | 原断言列表漏了它自己注释所依赖的这条。`LinkParams{16}` 下 `active_mask` 返回 0，于是 `a_mask=0x00`、什么都不写的 `PutFullData` 零违规通过 —— 与 Task 2 修掉的是同一类静默假绿，只是发生在 config 维度。 |
| **`sample()` 的 attach/bind/单调性断言** | 未 bind 时原先是无信息段错误（绕过了 `port.h` 刻意加的诊断）；周期倒退会让 `NO_PROGRESS` 打印 `unanswered for 18446744073709551615 cycles`。 |
| **波形加 `a_data` 列并对齐两种行型** | 诊断 Put 数据失配时 master 实际驱动的值最关键且无法反推；两套 `snprintf` 格式串的分隔符原本错开一列，而这份转储的唯一用途就是被人眼扫读。 |
| **`AllowsCorruptOnPuts`** | 变异存活：无测试断言 `a_corrupt=1` 对 Put 是**合法**的（Table 17/18），把条件误写成无条件 `if (s.corrupt)` 不会被发现。这是 D 侧 denied/corrupt 不对称性的 A 侧孪生。 |
| **`DetectsDSizeLargerThanASize`** | 变异存活：`d_size != a_size` 只测了偏小一侧，误写成 `<` 不会被发现。 |
| **`AnsweredOnTheLimitCycleIsNotReported`** | 变异存活："`NO_PROGRESS` 扫描必须在 `check_d` 之后"这条 load-bearing 顺序原本无测试守护。 |
| **`SourceReuseDoesNotCascadeIntoFalseBlameOnTheSlave`** | 钉住上面"覆盖在途条目"的修正。 |
| **`WaveformColumnsAlignAcrossValidAndInvalidRows`**（在 `test_tb.cc`） | 原有的 `WaveformIsRecordedAndBounded` 只数行数，对列错位毫无感知。 |

审查还确认了六项设计决定是站得住的：A-before-D 顺序、故意不检查 `valid` 保持性、
corrupt/denied 的不对称、`kDBeforeRequest` 的不可达性、畸形响应仍退休条目、
以及 `check_a` 里 `active_mask` 的调用位置守卫。

### `tb/monitor.h`

```cpp
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

struct Violation {
  uint64_t    cycle;
  const char* rule;    // 具名常量，见 namespace rule
  std::string detail;  // 实际值
};

// 看门狗阈值。做成参数而非常量：重背压测试会合法地拉长在途时间，写死必然误报。
//
// 三个字段同型相邻，位置聚合初始化写错顺序不会有任何编译期诊断。**新增字段一律
// 追加到末尾**——插到中间会静默改变所有已有 `WatchdogLimits{a, b}` 的含义。
// a_stall_limit 就是后加的，因此排在最后而非按 A/D 字母序。
struct WatchdogLimits {
  // 容忍 master 拉低 d_ready 的连续周期数。越过后的下一个停滞周期即报违规。
  // 该值只受 master 自身 D 缓冲行为影响，与背压无关，64 已远超任何合法实现所需。
  uint64_t d_stall_limit = 64;
  // 单事务在途周期上限。需覆盖最差背压组合（percent=10 随机 + latency_n=5 +
  // depth=1），1000 留了充足余量。
  uint64_t outstanding_limit = 1000;
  // 容忍 slave 在**无豁免**（在途表为空）时拉低 a_ready 的连续周期数。
  // 有在途请求时 slave 可无限期拒绝 A（§5.2），那种情况不计入。
  uint64_t a_stall_limit = 64;
};

// 规则文本以稳定的短 id 开头，便于测试用 EXPECT_STREQ 精确比对。
namespace rule {
inline constexpr const char* kAOpcode =
    "A_OPCODE Table 12/13: TL-UL a_opcode must be 0 (PutFullData), "
    "1 (PutPartialData) or 4 (Get)";
inline constexpr const char* kAParam =
    "A_PARAM Table 16-18: a_param is reserved and must be 0";
inline constexpr const char* kASize =
    "A_SIZE §7.2.1-3: in TL-UL, a_size cannot be larger than the width of "
    "the physical data bus";
inline constexpr const char* kASource =
    "A_SOURCE §6.4: a_source exceeds the link source id width";
inline constexpr const char* kASourceUnique =
    "A_SOURCE_UNIQUE §6.4: each outstanding request identifier must be unique; "
    "the id is still outstanding on the cycle its response is received";
inline constexpr const char* kAAddrAlign =
    "A_ADDR_ALIGN Table 6 / §4.5: a_address must be aligned to a_size";
inline constexpr const char* kAMaskExact =
    "A_MASK_EXACT §4.5 / §7.2.1-2: for all messages other than PutPartialData, "
    "mask must be HIGH on every active byte lane and LOW elsewhere";
inline constexpr const char* kAMaskSubset =
    "A_MASK_SUBSET §7.2.3: PutPartialData mask bits must be contained within "
    "an aligned region of a_size";
inline constexpr const char* kACorruptGet =
    "A_CORRUPT_GET Table 16 / §7.2.1: a_corrupt is reserved and must be 0 "
    "for Get";
inline constexpr const char* kDOpcode =
    "D_OPCODE Table 12: TL-UL d_opcode must be 0 (AccessAck) or "
    "1 (AccessAckData)";
inline constexpr const char* kDParam =
    "D_PARAM Table 19/20: d_param is reserved and must be 0";
inline constexpr const char* kDSourceEcho =
    "D_SOURCE_ECHO §6.4 / §5.1: d_source must echo the a_source of an "
    "outstanding request; it is illegal to receive a response without "
    "receiving the request";
inline constexpr const char* kDPairing =
    "D_PAIRING Table 15: Get must be answered with AccessAckData and "
    "PutFullData/PutPartialData with AccessAck; these are the only responses "
    "possible";
inline constexpr const char* kDSize =
    "D_SIZE §7.2.4/5: in a request/response message pair, d_size and a_size "
    "must always correspond";
inline constexpr const char* kDCorruptAccessAck =
    "D_CORRUPT_ACCESSACK Table 19: d_corrupt is reserved and must be 0 for "
    "AccessAck, unconditionally (denied is not an exception)";
inline constexpr const char* kDDeniedNeedsCorrupt =
    "D_DENIED_NEEDS_CORRUPT §7.2.5 / §4.4: if d_denied is HIGH on a response "
    "carrying data then d_corrupt must also be HIGH";
inline constexpr const char* kDBeforeRequest =
    "D_BEFORE_REQUEST §4.2: the response may be valid on the same cycle as the "
    "request, but not before";
inline constexpr const char* kDStall =
    "D_STALL §5 rule 3: a master must eventually accept a presented D beat; "
    "the rule-3 exemption requires a higher-priority message in flight, and "
    "the master's D receive side has none in TL-UL";
inline constexpr const char* kNoProgress =
    "NO_PROGRESS §5 forward progress: agents must eventually answer a received "
    "request message";
inline constexpr const char* kAStall =
    "A_STALL §5 rule 3i: a slave must eventually accept a presented A beat; "
    "the rule-3 exemption requires a higher-priority message in flight or "
    "unanswered, i.e. a non-empty outstanding table";
}  // namespace rule

class TlMonitor {
 public:
  struct Outstanding {
    OpA      opcode;
    uint8_t  size;
    uint64_t address;
    mask_t   mask;
    uint64_t a_cycle;
    bool     progress_reported = false;
  };

  explicit TlMonitor(const LinkParams& p, WatchdogLimits w = {});

  // attach 只记下端口地址；对侧 ready 是在 sample() 时才读的，所以 attach 与
  // bind 的先后无所谓。但两者都必须在第一次 sample() 之前完成。
  void attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d);

  // 在 master.tick() 与 slave.tick() 之后调用。
  void sample(uint64_t cycle);

  const std::vector<Violation>& violations() const { return v_; }

  // 最近 kWaveDepth 个周期的全部信号，供失败时转储（spec §10）。
  static constexpr size_t kWaveDepth = 32;
  std::string waveform() const;

  const std::unordered_map<uint32_t, Outstanding>& outstanding() const {
    return out_;
  }

 protected:
  void fail(uint64_t cycle, const char* rule, std::string detail);

 private:
  void check_a(uint64_t cycle, const ChanA& s);
  void check_d(uint64_t cycle, const ChanD& s);

  LinkParams p_;
  const OutPort<ChanA>* a_ = nullptr;
  const OutPort<ChanD>* d_ = nullptr;
  std::vector<Violation> v_;
  std::unordered_map<uint32_t, Outstanding> out_;

  WatchdogLimits w_;
  bool     d_stalling_       = false;
  bool     d_stall_reported_ = false;
  uint64_t d_stall_start_    = 0;
  bool     a_stalling_       = false;
  bool     a_stall_reported_ = false;
  uint64_t a_stall_start_    = 0;
  bool     have_last_cycle_  = false;
  uint64_t last_cycle_       = 0;

  struct Beat {
    uint64_t cycle;
    bool     a_valid, a_ready, d_valid, d_ready;
    ChanA    a;
    ChanD    d;
  };
  std::vector<Beat> wave_;   // 环形：size() <= kWaveDepth
  size_t            wave_head_ = 0;
};

}  // namespace tl
```

### `tb/monitor.cc`

```cpp
#include "monitor.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <vector>

namespace tl {
namespace {

std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}

std::string dec(uint64_t v) { return std::to_string(v); }

}  // namespace

TlMonitor::TlMonitor(const LinkParams& p, WatchdogLimits w) : p_(p), w_(w) {
  // 一次性校验链路参数，让非法配置在构造时就崩，而不是等到仿真中途。
  // 尤其 o >= 32 时 check_a 里的 1u << p_.o 是 UB：实测 o=32 会让每一个合法
  // source 都被误判成越界。
  assert(p.w != 0 && (p.w & (p.w - 1)) == 0 && "bus width must be a power of two");
  assert(p.w <= 8 * sizeof(mask_t) && "bus width exceeds mask_t");
  assert(p.o > 0 && p.o < 32 && "source id width must be in (0, 32)");
}

void TlMonitor::attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d) {
  a_ = &a;
  d_ = &d;
}

void TlMonitor::fail(uint64_t cycle, const char* r, std::string detail) {
  v_.push_back(Violation{cycle, r, std::move(detail)});
}

void TlMonitor::check_a(uint64_t cycle, const ChanA& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  if (op != 0 && op != 1 && op != 4) {
    fail(cycle, rule::kAOpcode, "a_opcode=" + dec(op));
  }

  if (s.param != 0) {
    fail(cycle, rule::kAParam, "a_param=" + dec(s.param));
  }

  const bool size_ok = s.size <= p_.max_size();
  if (!size_ok) {
    fail(cycle, rule::kASize,
         "a_size=" + dec(s.size) + " max=" + dec(p_.max_size()));
  }

  if (s.source >= (1u << p_.o)) {
    fail(cycle, rule::kASource,
         "a_source=" + dec(s.source) + " width=" + dec(p_.o));
  }

  // 对齐与 mask 检查依赖 size 合法（否则 active_mask 的移位无意义）
  if (size_ok) {
    const uint64_t bytes = 1ull << s.size;
    if ((s.address & (bytes - 1)) != 0) {
      fail(cycle, rule::kAAddrAlign,
           "a_address=" + hex(s.address) + " a_size=" + dec(s.size));
    } else {
      // active_mask 的三条前提（w 是 2 的幂、size <= max_size、address 对齐）
      // 由它内部的 assert 强制。此处走到这一行时前两条已由上面的 size_ok 与
      // 对齐检查保证 —— 这个顺序是 load-bearing 的，不要重排。
      const mask_t am = active_mask(p_, s.address, s.size);
      const mask_t m  = s.mask;
      if (s.opcode == OpA::PutPartialData) {
        if ((m & ~am) != 0) {
          fail(cycle, rule::kAMaskSubset,
               "a_mask=" + hex(m) + " active=" + hex(am));
        }
      } else if (m != am) {
        fail(cycle, rule::kAMaskExact,
             "a_mask=" + hex(m) + " expected=" + hex(am));
      }
    }
  }

  if (s.opcode == OpA::Get && s.corrupt) {
    fail(cycle, rule::kACorruptGet, "a_corrupt=1");
  }

  auto it = out_.find(s.source);
  if (it != out_.end()) {
    fail(cycle, rule::kASourceUnique,
         "a_source=" + dec(s.source) + " outstanding since cycle " +
             dec(it->second.a_cycle));
  }
  // 无论是否重复，都用新请求覆盖该条目。若保留旧条目，线上真正在飞的那个请求
  // 就不在表里了：它的合法响应会被 check_d 报成 D_SOURCE_ECHO（误告 slave），
  // 而它自己也逃过 NO_PROGRESS 看门狗。这与 check_d 里"畸形响应也退休条目"是
  // 同一条原则——报出真正的错误，但不要让残留状态级联出假错误。
  out_[s.source] = Outstanding{s.opcode, s.size, s.address, s.mask, cycle,
                               /*progress_reported=*/false};
}

void TlMonitor::check_d(uint64_t cycle, const ChanD& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  if (op != 0 && op != 1) {
    fail(cycle, rule::kDOpcode, "d_opcode=" + dec(op));
  }

  if (s.param != 0) {
    fail(cycle, rule::kDParam, "d_param=" + dec(s.param));
  }

  // Table 19 的 d_corrupt 恒 0 是无条件的：denied 的 AccessAck 仍须 corrupt=0。
  // 故此处不可写成通用的 denied => corrupt。
  if (s.opcode == OpD::AccessAck && s.corrupt) {
    fail(cycle, rule::kDCorruptAccessAck,
         "d_corrupt=1 d_denied=" + dec(s.denied ? 1 : 0));
  }

  if (s.opcode == OpD::AccessAckData && s.denied && !s.corrupt) {
    fail(cycle, rule::kDDeniedNeedsCorrupt, "d_denied=1 d_corrupt=0");
  }

  auto it = out_.find(s.source);
  if (it == out_.end()) {
    fail(cycle, rule::kDSourceEcho, "d_source=" + dec(s.source));
    return;  // 无对应请求，后续按请求比对的检查无从进行
  }
  const Outstanding req = it->second;

  // 纯防御性备份，在正常驱动下**不可达**：a_cycle 只由 check_a 写入当前 cycle，
  // 而 sample() 的 cycle 单调不减，故命中在途表的条目必有 a_cycle <= cycle。
  // §4.2 "not before" 的实际执行者是上面的 D_SOURCE_ECHO —— 请求还没被接受时
  // 在途表里根本没有条目。留着这条是因为它的规则文本记录了 §4.2 的边界语义；
  // 不要因为"没有测试覆盖"就以为这条规则没在生效，真正生效的是 D_SOURCE_ECHO。
  if (cycle < req.a_cycle) {
    fail(cycle, rule::kDBeforeRequest,
         "d_cycle=" + dec(cycle) + " a_cycle=" + dec(req.a_cycle));
  }

  const OpD want =
      (req.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
  if (s.opcode != want) {
    fail(cycle, rule::kDPairing,
         "d_opcode=" + dec(op) + " expected=" +
             dec(static_cast<uint8_t>(want)) + " for a_opcode=" +
             dec(static_cast<uint8_t>(req.opcode)));
  }

  if (s.size != req.size) {
    fail(cycle, rule::kDSize,
         "d_size=" + dec(s.size) + " a_size=" + dec(req.size));
  }

  // 即使响应本身不合规（配对错、size 不符），也照样退休该在途条目：这个事务在
  // 线上确实已经被应答了。不退休会让同一个 source 在后续复用时再报一次
  // A_SOURCE_UNIQUE，把一个错误级联成两个。Task 6 的前进性看门狗读同一张表，
  // 因此"畸形响应也算应答"这条策略是它的前提。
  out_.erase(it);
}

void TlMonitor::sample(uint64_t cycle) {
  assert(a_ != nullptr && d_ != nullptr && "TlMonitor::sample() before attach()");
  assert(a_->ready != nullptr && d_->ready != nullptr &&
         "TlMonitor::sample() on unbound ports; call bind() first");
  // 单调性是多处逻辑的隐含前提：kDBeforeRequest 之所以"不可达"、以及下面所有
  // cycle - start 的无符号减法之所以安全，都依赖它。倒退一个周期会让 NO_PROGRESS
  // 报出 "unanswered for 18446744073709551615 cycles" 这种无意义信息。
  assert((!have_last_cycle_ || cycle >= last_cycle_) &&
         "TlMonitor::sample() called with a decreasing cycle");
  have_last_cycle_ = true;
  last_cycle_      = cycle;

  const Beat b{cycle,   a_->valid, *a_->ready, d_->valid, *d_->ready,
               a_->sig, d_->sig};
  if (wave_.size() < kWaveDepth) {
    wave_.push_back(b);
  } else {
    wave_[wave_head_] = b;
    wave_head_ = (wave_head_ + 1) % kWaveDepth;
  }

  // 顺序是 load-bearing：A 必须先于 D 检查。
  //  - 零延迟 slave（§4.2）在同一周期 fire A 与 D，先 A 才能把请求登记进在途表
  //  - §6.4 的"响应被接受那一周期仍在途"由此顺序自动成立：同周期复用 source
  //    时，check_a 看到旧条目仍在表中，报 A_SOURCE_UNIQUE
  //
  // §4.2 的"请求被拒绝的同一周期其响应不得 fire"没有单独的规则常量，不是漏写：
  // 该情形必然表现为二者之一 —— 该 source 从未被接受过（check_d 找不到在途条目，
  // 报 D_SOURCE_ECHO），或该 source 正被非法复用（check_a 报 A_SOURCE_UNIQUE）。
  // 已被现有检查完全覆盖，不要再加一条。
  if (a_->valid && *a_->ready) check_a(cycle, a_->sig);
  if (d_->valid && *d_->ready) check_d(cycle, d_->sig);

  // §5 rule 3i：slave 也必须最终接受已 present 的 A beat —— 但它有豁免。
  // D 优先级高于 A，所以只要 slave 手上还有未应答的请求（在途表非空），它无限期
  // 拒绝新的 A 请求是合规的（§5.2 "Very slow arbiter (conforming)"）。故此检查
  // 以 out_.empty() 为门槛：表空意味着无豁免可用。
  //
  // 缺了这一条，A 侧死锁是完全静默的：a_valid 高、a_ready 低跑五百个周期不会
  // 产生任何违规，因为 NO_PROGRESS 只看已经 fire 过的请求。
  if (a_->valid && !*a_->ready && out_.empty()) {
    if (!a_stalling_) {
      a_stalling_       = true;
      a_stall_reported_ = false;
      a_stall_start_    = cycle;
    } else if (!a_stall_reported_ &&
               cycle - a_stall_start_ >= w_.a_stall_limit) {
      fail(cycle, rule::kAStall,
           "a_ready low for " + dec(cycle - a_stall_start_ + 1) +
               " consecutive cycles while a_valid high and nothing outstanding"
               " (limit=" + dec(w_.a_stall_limit) + ")");
      a_stall_reported_ = true;
    }
  } else {
    a_stalling_ = false;
  }

  // §5 rule 3：master 必须最终接受已 present 的 D beat。master 在 TL-UL 中没有
  // 更高优先级通道（E 仅 TL-C 存在），故无豁免可用，无条件必须最终接受。
  // 停滞第 (d_stall_limit + 1) 个周期时报违规，每次停滞只报一次。
  if (d_->valid && !*d_->ready) {
    if (!d_stalling_) {
      d_stalling_       = true;
      d_stall_reported_ = false;
      d_stall_start_    = cycle;
    } else if (!d_stall_reported_ &&
               cycle - d_stall_start_ >= w_.d_stall_limit) {
      fail(cycle, rule::kDStall,
           "d_ready low for " + dec(cycle - d_stall_start_ + 1) +
               " consecutive cycles while d_valid high (limit=" +
               dec(w_.d_stall_limit) + ")");
      d_stall_reported_ = true;
    }
  } else {
    d_stalling_ = false;
  }

  // §5 forward progress。必须放在 check_d 之后：本周期被应答的请求已从表中移除，
  // 不应被误报。AnsweredOnTheLimitCycleIsNotReported 这条测试专门钉住该顺序。
  //
  // out_ 是 unordered_map，迭代顺序不确定。同一周期有多个请求同时超限时，若边迭代
  // 边上报，violations() 的先后就不可复现，依赖 violations()[0] 的测试会变 flaky。
  // 故先收集、按 source 排序，再上报。
  std::vector<uint32_t> tripped;
  for (const auto& kv : out_) {
    if (!kv.second.progress_reported &&
        cycle - kv.second.a_cycle >= w_.outstanding_limit) {
      tripped.push_back(kv.first);
    }
  }
  std::sort(tripped.begin(), tripped.end());
  for (uint32_t src : tripped) {
    Outstanding& o = out_.at(src);
    fail(cycle, rule::kNoProgress,
         "a_source=" + dec(src) + " unanswered for " +
             dec(cycle - o.a_cycle) + " cycles (limit=" +
             dec(w_.outstanding_limit) + ")");
    o.progress_reported = true;
  }
}

std::string TlMonitor::waveform() const {
  static const char* kOpA[8] = {"PutFull", "PutPart", "?2",  "?3",
                                "Get",     "?5",      "?6",  "?7"};
  static const char* kOpD[8] = {"Ack", "AckDat", "?2", "?3",
                                "?4",  "?5",     "?6", "?7"};
  // 两个分支的字段宽度必须逐列一致，否则 valid/invalid 两种行的分隔符对不齐，
  // 而这份转储的唯一用途就是被人眼扫读。a_data 是必须有的一列：诊断
  // PutFullData / PutPartialData 的数据失配时，master 实际驱动了什么值是最关键的
  // 信息，而它无法从别处反推出来。
  std::string s =
      "cycle  a_val a_rdy a_op     a_addr     a_size a_mask a_data             | "
      "d_val d_rdy d_op    d_src d_size d_den d_cor d_data\n";
  for (size_t k = 0; k < wave_.size(); ++k) {
    const Beat& b = wave_[(wave_head_ + k) % wave_.size()];
    char line[256];
    if (b.a_valid) {
      std::snprintf(line, sizeof line,
                    "%6llu   %d     %d   %-8s 0x%08llx %-6u 0x%02x   0x%016llx | ",
                    static_cast<unsigned long long>(b.cycle), b.a_valid ? 1 : 0,
                    b.a_ready ? 1 : 0,
                    kOpA[static_cast<uint8_t>(b.a.opcode) & 7],
                    static_cast<unsigned long long>(b.a.address),
                    static_cast<unsigned>(b.a.size),
                    static_cast<unsigned>(b.a.mask),
                    static_cast<unsigned long long>(b.a.data));
    } else {
      std::snprintf(line, sizeof line,
                    "%6llu   0     %d   %-8s %-10s %-6s %-6s %-18s | ",
                    static_cast<unsigned long long>(b.cycle),
                    b.a_ready ? 1 : 0, "-", "-", "-", "-", "-");
    }
    s += line;
    if (b.d_valid) {
      std::snprintf(line, sizeof line,
                    "  %d     %d   %-7s %-5u %-6u %-5d %-5d 0x%016llx\n",
                    b.d_valid ? 1 : 0, b.d_ready ? 1 : 0,
                    kOpD[static_cast<uint8_t>(b.d.opcode) & 7], b.d.source,
                    static_cast<unsigned>(b.d.size), b.d.denied ? 1 : 0,
                    b.d.corrupt ? 1 : 0,
                    static_cast<unsigned long long>(b.d.data));
    } else {
      std::snprintf(line, sizeof line,
                    "  0     %d   %-7s %-5s %-6s %-5s %-5s %s\n",
                    b.d_ready ? 1 : 0, "-", "-", "-", "-", "-", "-");
    }
    s += line;
  }
  return s;
}

}  // namespace tl
```

### `test/test_monitor.cc`

```cpp
#include <gtest/gtest.h>

#include <memory>

#include "monitor.h"
#include "tl/port.h"
#include "tl/types.h"

using namespace tl;

class MonitorTest : public ::testing::Test {
 protected:
  LinkParams p_;                              // w=8, o=4
  OutPort<ChanA> a_out_;  InPort<ChanA> a_in_;
  OutPort<ChanD> d_out_;  InPort<ChanD> d_in_;
  std::unique_ptr<TlMonitor> mon_;
  uint64_t cyc_ = 0;

  void SetUp() override {
    bind(a_out_, a_in_);
    bind(d_out_, d_in_);
    mon_ = std::make_unique<TlMonitor>(p_);
    mon_->attach(a_out_, d_out_);
  }

  // 用自定义阈值重建 monitor。注意：在途表随之清空，调用后需重新 fire_a。
  void rebuild(WatchdogLimits w) {
    mon_ = std::make_unique<TlMonitor>(p_, w);
    mon_->attach(a_out_, d_out_);
  }

  // 保持 d_valid 高、d_ready 低共 n 个周期（master 拒收）
  void stall_d(const ChanD& s, uint64_t n) {
    d_out_.sig   = s;
    d_out_.valid = true;
    d_in_.ready  = false;
    for (uint64_t i = 0; i < n; ++i) mon_->sample(cyc_++);
  }

  // 空转 n 个周期，两侧 valid 均低
  void idle(uint64_t n) {
    a_out_.valid = false;
    d_out_.valid = false;
    a_in_.ready  = true;
    d_in_.ready  = true;
    for (uint64_t i = 0; i < n; ++i) mon_->sample(cyc_++);
  }

  // 让 A 在本周期完成一次握手，采样后回落
  void fire_a(const ChanA& s) {
    a_out_.sig   = s;
    a_out_.valid = true;
    a_in_.ready  = true;
    mon_->sample(cyc_++);
    a_out_.valid = false;
    a_in_.ready  = false;
  }

  // A 被拒绝一周期（valid 高、ready 低）
  void reject_a(const ChanA& s) {
    a_out_.sig   = s;
    a_out_.valid = true;
    a_in_.ready  = false;
    mon_->sample(cyc_++);
    a_out_.valid = false;
  }

  // 让 D 在本周期完成一次握手，采样后回落
  void fire_d(const ChanD& s) {
    d_out_.sig   = s;
    d_out_.valid = true;
    d_in_.ready  = true;
    mon_->sample(cyc_++);
    d_out_.valid = false;
    d_in_.ready  = false;
  }

  // 零延迟 slave：同一周期 A 与 D 双双握手（§4.2 明示合法）
  void fire_a_and_d(const ChanA& a, const ChanD& d) {
    a_out_.sig = a;  a_out_.valid = true;  a_in_.ready = true;
    d_out_.sig = d;  d_out_.valid = true;  d_in_.ready = true;
    mon_->sample(cyc_++);
    a_out_.valid = false;  a_in_.ready = false;
    d_out_.valid = false;  d_in_.ready = false;
  }

  // 按 Table 15 构造该请求的唯一合法响应
  ChanD ack_for(const ChanA& a) const {
    ChanD d;
    d.opcode = (a.opcode == OpA::Get) ? OpD::AccessAckData : OpD::AccessAck;
    d.size   = a.size;
    d.source = a.source;
    return d;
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

  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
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

  ChanA legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                          uint32_t src = 0) const {
    ChanA s;
    s.opcode  = OpA::PutPartialData;
    s.address = addr;
    s.size    = size;
    s.source  = src;
    s.mask    = mask;
    return s;
  }

  size_t nviol() const { return mon_->violations().size(); }
  const Violation& last() const { return mon_->violations().back(); }
};

TEST_F(MonitorTest, NoViolationWhenNothingFires) {
  a_out_.valid = false;
  d_out_.valid = false;
  a_in_.ready  = true;
  d_in_.ready  = true;
  mon_->sample(cyc_++);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, RejectedBeatIsNotChecked) {
  // §4.1：valid 高 ready 低时不构成交换，不应产生任何检查
  // 注意不能写 legal_get(0x1001, 2)：该 helper 内部调用 active_mask，而后者
  // 断言地址已按 size 对齐，于是测试会在 helper 里就崩掉，根本走不到 monitor。
  // 先构造合法 beat 再手工改字段——与 DetectsMisalignedAddress 同一手法。
  ChanA bad = legal_get(0x1000, 2);
  bad.address = 0x1001;              // 地址不对齐，但因被拒故不检查
  reject_a(bad);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalGetAllSizesAndOffsetsDistinctSources) {
  uint32_t src = 0;
  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes) {
      ASSERT_LT(src, 1u << p_.o) << "source pool exhausted in test";
      fire_a(legal_get(0x1000 + off, size, src++));
    }
  }
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutFullDataProducesNoViolation) {
  fire_a(legal_put_full(0x1000, 3, 0x0102030405060708ull, 0));
  fire_a(legal_put_full(0x1004, 2, 0xAABBCCDD00000000ull, 1));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutPartialAcceptsAnySubsetIncludingSparseAndEmpty) {
  // §7.2.3："the HIGH bits do not have to be contiguous"
  const uint32_t am = active_mask(p_, 0x1000, 3);  // 0xFF
  ASSERT_EQ(am, 0xFFu);
  fire_a(legal_put_partial(0x1000, 3, 0xA5, 0));   // 稀疏
  fire_a(legal_put_partial(0x1000, 3, 0x00, 1));   // 空 mask，合法
  fire_a(legal_put_partial(0x1000, 3, 0xFF, 2));   // 全置
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutPartialWithinNarrowActiveRegion) {
  // size=1 @ 0x1002 -> active lanes 0x0C，mask 只能取其子集
  fire_a(legal_put_partial(0x1002, 1, 0x04, 0));
  fire_a(legal_put_partial(0x1002, 1, 0x0C, 1));
  fire_a(legal_put_partial(0x1002, 1, 0x08, 2));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsMisalignedAddress) {
  ChanA s = legal_get(0x1000, 2);
  s.address = 0x1002;  // size=2 需 4 字节对齐
  s.mask    = 0x0F;
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAAddrAlign);
}

TEST_F(MonitorTest, DetectsSizeExceedingBusWidth) {
  ChanA s = legal_get(0x1000, 3);
  s.size = 4;  // w=8 -> max_size=3
  fire_a(s);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kASize);
}

TEST_F(MonitorTest, DetectsNonZeroAParam) {
  ChanA s = legal_get(0x1000, 3);
  s.param = 1;
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAParam);
}

TEST_F(MonitorTest, DetectsIllegalOpcodeFromHigherConformanceLevel) {
  ChanA s = legal_get(0x1000, 3);
  s.opcode = static_cast<OpA>(6);  // AcquireBlock，属 TL-C
  fire_a(s);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kAOpcode);
}

TEST_F(MonitorTest, DetectsCorruptOnGet) {
  ChanA s = legal_get(0x1000, 3);
  s.corrupt = true;  // Table 16：Get 的 a_corrupt 保留且必须为 0
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kACorruptGet);
}

TEST_F(MonitorTest, AllowsCorruptOnPuts) {
  // a_corrupt 的规则和 D 侧的 denied/corrupt 一样是**不对称**的：Table 17/18 让
  // a_corrupt 对 PutFullData / PutPartialData 有意义（"Whether this beat of data
  // is corrupt"），只有 Table 16 把它对 Get 保留为 0。
  // 缺了这条正向用例，把 kACorruptGet 的条件误写成无条件的 `if (s.corrupt)`
  // 不会被任何测试发现（变异测试实测存活）。
  ChanA wf = legal_put_full(0x1000, 3, 0x1122334455667788ull, 0);
  wf.corrupt = true;
  fire_a(wf);

  ChanA wp = legal_put_partial(0x1000, 3, 0xA5, 1);
  wp.corrupt = true;
  fire_a(wp);

  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsWrongMaskForGet) {
  ChanA s = legal_get(0x1000, 2);  // active = 0x0F
  s.mask  = 0x07;                  // 少一个 lane
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskExact);
}

TEST_F(MonitorTest, DetectsWrongMaskForPutFullData) {
  ChanA s = legal_put_full(0x1000, 2, 0x11223344, 0);  // active = 0x0F
  s.mask  = 0x1F;                                      // 多一个 lane
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskExact);
}

TEST_F(MonitorTest, DetectsPutPartialMaskOutsideActiveRegion) {
  // size=1 @ 0x1000 -> active = 0x03；0x04 越界
  fire_a(legal_put_partial(0x1000, 1, 0x07, 0));
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAMaskSubset);
}

TEST_F(MonitorTest, DetectsSourceOutOfRange) {
  ChanA s = legal_get(0x1000, 3, /*src=*/16);  // o=4 -> 合法范围 [0,16)
  fire_a(s);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kASource);
}

TEST_F(MonitorTest, DetectsSourceReuseWhileOutstanding) {
  fire_a(legal_get(0x1000, 3, /*src=*/5));
  EXPECT_EQ(nviol(), 0u);
  fire_a(legal_get(0x1008, 3, /*src=*/5));  // 未收到响应即复用
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kASourceUnique);
}

TEST_F(MonitorTest, SourceReuseDoesNotCascadeIntoFalseBlameOnTheSlave) {
  // 非法复用 source 之后，在途表必须换成**新**请求。若保留旧条目，线上真正在飞的
  // 那个请求就不在表里了，它的合法响应会被 check_d 按旧请求比对而报出 D_SIZE，
  // 等于把 master 的错误算到 slave 头上。
  //
  // 期望：恰好 1 条违规，且是 A_SOURCE_UNIQUE（master 的错），没有第二条。
  fire_a(legal_get(0x1000, 3, /*src=*/3));   // cycle 0：req1，size=3
  fire_a(legal_get(0x1004, 2, /*src=*/3));   // cycle 1：非法复用，req2，size=2

  ChanD d;                                   // cycle 2：对 req2 的**正确**响应
  d.opcode = OpD::AccessAckData;
  d.size   = 2;
  d.source = 3;
  fire_d(d);

  ASSERT_EQ(nviol(), 1u) << "第 2 条违规说明残留状态级联出了假错误："
                         << (nviol() > 1 ? last().rule : "");
  EXPECT_STREQ(last().rule, rule::kASourceUnique);
  EXPECT_TRUE(mon_->outstanding().empty()) << "响应应当退休了新请求";
}

TEST_F(MonitorTest, OutstandingTableTracksAcceptedRequest) {
  EXPECT_TRUE(mon_->outstanding().empty());
  fire_a(legal_get(0x1020, 2, /*src=*/7));
  ASSERT_EQ(mon_->outstanding().count(7), 1u);
  const auto& o = mon_->outstanding().at(7);
  EXPECT_EQ(o.opcode, OpA::Get);
  EXPECT_EQ(o.size, 2);
  EXPECT_EQ(o.address, 0x1020ull);
  EXPECT_EQ(o.a_cycle, 0u);
}

TEST_F(MonitorTest, LegalGetResponseProducesNoViolation) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/2);
  fire_a(a);
  ChanD d = ack_for(a);
  d.data = 0x0102030405060708ull;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, LegalPutResponseProducesNoViolation) {
  const ChanA a = legal_put_full(0x1000, 2, 0xAABBCCDD, /*src=*/3);
  fire_a(a);
  fire_d(ack_for(a));
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, ZeroLatencySameCycleRequestAndResponseIsLegal) {
  // §4.2："a TL-UL-conforming slave interface may have connected d_valid and
  // d_ready to a_valid and a_ready respectively"
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  ChanD d = ack_for(a);
  d.data = 0xCAFEBABEDEADBEEFull;
  fire_a_and_d(a, d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, ResponseClearsOutstanding) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/9);
  fire_a(a);
  EXPECT_EQ(mon_->outstanding().count(9), 1u);
  fire_d(ack_for(a));
  EXPECT_EQ(mon_->outstanding().count(9), 0u);
}

TEST_F(MonitorTest, SourceIsReusableOnTheCycleAfterTheResponse) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  fire_a(a);            // cycle 0
  fire_d(ack_for(a));   // cycle 1
  fire_a(legal_get(0x1008, 3, /*src=*/3));  // cycle 2 —— 合法
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsSourceReuseOnTheResponseCycle) {
  // §6.4："including the cycle on which the response is received"
  const ChanA a = legal_get(0x1000, 3, /*src=*/3);
  fire_a(a);  // cycle 0
  // cycle 1：响应到达的同一周期就复用 src=3 发新请求 -> 非法
  fire_a_and_d(legal_get(0x1008, 3, /*src=*/3), ack_for(a));
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kASourceUnique);
}

TEST_F(MonitorTest, DetectsResponseWithoutMatchingRequest) {
  // §5.1："it is illegal to receive a response without receiving the request"
  ChanD d;
  d.opcode = OpD::AccessAckData;
  d.size   = 3;
  d.source = 6;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSourceEcho);
}

TEST_F(MonitorTest, DetectsGetAnsweredWithAccessAck) {
  // Table 15："The listed responses are the only ones possible."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;  // 应为 AccessAckData
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDPairing);
}

TEST_F(MonitorTest, DetectsPutAnsweredWithAccessAckData) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAckData;  // 应为 AccessAck
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDPairing);
}

TEST_F(MonitorTest, DetectsDSizeMismatch) {
  // §7.2.4/5："d_size and a_size must always correspond"
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.size = 2;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSize);
}

TEST_F(MonitorTest, DetectsDSizeLargerThanASize) {
  // 与 DetectsDSizeMismatch 配对，把 d_size != a_size 的**两个方向**都钉住。
  // 只测偏小的一侧时，把条件误写成 `s.size < req.size` 不会被发现（变异实测存活）。
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.size = 3;  // 比 a_size 大
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDSize);
}

TEST_F(MonitorTest, DetectsNonZeroDParam) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.param = 1;  // Table 19/20：reserved, must be 0（注意该域仅 2 bit）
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDParam);
}

TEST_F(MonitorTest, DetectsIllegalDOpcodeFromHigherConformanceLevel) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(4);  // Grant，属 TL-C
  fire_d(d);
  ASSERT_GE(nviol(), 1u);
  EXPECT_STREQ(mon_->violations()[0].rule, rule::kDOpcode);
}

TEST_F(MonitorTest, DetectsCorruptOnAccessAck) {
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;  // Table 19：reserved, must be 0
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDCorruptAccessAck);
}

TEST_F(MonitorTest, DetectsCorruptOnAccessAckEvenWhenDenied) {
  // Table 19 的 d_corrupt 恒 0 是无条件的，denied 不构成例外
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDCorruptAccessAck);
}

TEST_F(MonitorTest, AllowsDeniedAccessAckWithoutCorrupt) {
  // 被拒的写响应形态是 {denied=1, corrupt=0}，不得套用通用的 denied=>corrupt
  const ChanA a = legal_put_full(0x1000, 3, 0x11, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsDeniedAccessAckDataWithoutCorrupt) {
  // §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDDeniedNeedsCorrupt);
}

TEST_F(MonitorTest, AllowsDeniedAccessAckDataWithCorrupt) {
  const ChanA a = legal_get(0x1000, 3, /*src=*/1);
  fire_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  fire_d(d);
  EXPECT_EQ(nviol(), 0u);
}

// ---- A 侧停滞（slave 不接受请求）----

TEST_F(MonitorTest, DetectsSlaveStallingAReadyWithNothingOutstanding) {
  // §5 rule 3i。在途表为空时 slave 没有豁免可用，必须最终接受。
  // 缺了这条检查，A 侧死锁完全静默：NO_PROGRESS 只看已经 fire 过的请求。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/4});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  a_out_.sig   = a;
  a_out_.valid = true;
  a_in_.ready  = false;
  for (int i = 0; i < 5; ++i) mon_->sample(cyc_++);  // 第 5 个停滞周期越限
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAStall);
}

TEST_F(MonitorTest, NoAStallViolationWithinLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/4});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  a_out_.sig   = a;
  a_out_.valid = true;
  a_in_.ready  = false;
  for (int i = 0; i < 4; ++i) mon_->sample(cyc_++);  // 恰好容忍上限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, SlaveMayRejectAIndefinitelyWhileSomethingIsOutstanding) {
  // §5.2 "Very slow arbiter (conforming)"：D 优先级高于 A，slave 手上有未应答的
  // 请求时，无限期拒绝新 A 请求是**合规**的。这条守的是别把上面那条写成无条件检查。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/1000,
                         /*a_stall_limit=*/4});
  fire_a(legal_get(0x1000, 3, /*src=*/0));  // 制造一个在途请求

  const ChanA next = legal_get(0x1008, 3, /*src=*/1);
  a_out_.sig   = next;
  a_out_.valid = true;
  a_in_.ready  = false;
  for (int i = 0; i < 50; ++i) mon_->sample(cyc_++);
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, NoStallViolationWhenMasterAcceptsWithinLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 4);   // 恰好 4 个停滞周期：容忍上限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsMasterStallingDReadyBeyondLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 5);   // 第 5 个停滞周期越限
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDStall);
}

TEST_F(MonitorTest, StallViolationIsReportedOnlyOncePerEpisode) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/2, /*outstanding_limit=*/1000});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  stall_d(ack_for(a), 20);
  EXPECT_EQ(nviol(), 1u) << "看门狗必须每次停滞只报一次，否则日志会被淹没";
}

TEST_F(MonitorTest, StallCounterResetsAfterBeatIsAccepted) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/4, /*outstanding_limit=*/1000});
  const ChanA a1 = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a1);
  stall_d(ack_for(a1), 3);   // 未越限
  fire_d(ack_for(a1));       // 接受，计数器复位
  const ChanA a2 = legal_get(0x1008, 3, /*src=*/1);
  fire_a(a2);
  stall_d(ack_for(a2), 3);   // 新一轮停滞，同样未越限
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, DetectsUnansweredRequestBeyondLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/10});
  fire_a(legal_get(0x1000, 3, /*src=*/0));   // cycle 0
  idle(10);                                   // cycle 1..10
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kNoProgress);
}

TEST_F(MonitorTest, NoProgressViolationBeforeLimit) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/10});
  fire_a(legal_get(0x1000, 3, /*src=*/0));   // cycle 0
  idle(9);                                    // cycle 1..9，elapsed=9 < 10
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, NoProgressViolationIsReportedOnlyOncePerRequest) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  fire_a(legal_get(0x1000, 3, /*src=*/0));
  idle(50);
  EXPECT_EQ(nviol(), 1u);
}

TEST_F(MonitorTest, AnsweredOnTheLimitCycleIsNotReported) {
  // 这条专门钉住 sample() 里 "NO_PROGRESS 扫描必须在 check_d 之后" 的顺序。
  // 关键是让响应恰好落在超限的那一周期：若扫描跑在 check_d 之前，该条目此刻
  // 还在表里且 elapsed 已达上限，就会误报一次 NO_PROGRESS。
  // 缺了这条测试，把扫描挪到 check_d 之前不会有任何用例失败（已实测）。
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);          // cycle 0
  idle(4);            // cycle 1..4，elapsed 到 4，未超限
  fire_d(ack_for(a)); // cycle 5，elapsed 恰为 5 == limit，但同周期已被应答
  EXPECT_EQ(nviol(), 0u);
}

TEST_F(MonitorTest, AnsweredRequestNeverTripsProgressWatchdog) {
  rebuild(WatchdogLimits{/*d_stall_limit=*/64, /*outstanding_limit=*/5});
  const ChanA a = legal_get(0x1000, 3, /*src=*/0);
  fire_a(a);
  fire_d(ack_for(a));
  idle(50);
  EXPECT_EQ(nviol(), 0u);
}
```

---

## 附录 D：`test/test_ops.cc` 的 as-built 状态

Task 10 创建该文件、Task 11 追加内容。交付后按代码审查反馈做了两处收紧，**以下为最终状态**：

- `SourceReuseAfterCompletion`：删掉了 `EXPECT_LT(used.size(), n)` —— 在
  `used.size() <= pool < n` 的前提下它恒真，是条永不失败的空断言；地址里的 `% 32`
  也是死代码（`i < 24` 永不回绕）。改为逐 word 核对数据，确认 source 复用没有把
  响应配错事务。
- `MasterGeneratesActiveMaskForGetAndPutFullData`：原先唯一的断言是"无违规"，而一个
  什么都不发的 DUT 也满足它。补上"事务必须全部完成"的前置断言，"无违规"才有意义。

```cpp
#include <gtest/gtest.h>

#include <cstring>
#include <set>
#include <vector>

#include "tb.h"

using namespace tl;

namespace {

// 按 §4.5 的 little-endian naturally aligned 把 8 个字节拼成一个 beat：
// byte lane 0 是最低地址，也是 data_t 的 LSB。
data_t le64(const uint8_t (&b)[8]) {
  data_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<data_t>(b[i]) << (8 * i);
  return v;
}

// 只保留 active lane 的位，其余置零（inactive lane 是 don't-care）。
data_t mask_lanes(data_t v, uint32_t am) {
  data_t out = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (am & (1u << i)) out |= v & (static_cast<data_t>(0xFF) << (8 * i));
  }
  return out;
}

}  // namespace

class OpsTest : public TlTb {};

TEST_F(OpsTest, GetReturnsAccessAckData) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);  // Table 15：Get 只能得 AccessAckData
  EXPECT_EQ(r.size, 3);                     // §7.2.5：d_size 须与 a_size 对应
  EXPECT_EQ(r.data, 0x04030201EFBEADDEull);
  EXPECT_EQ(r.data, le64(init));
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  EXPECT_EQ(r.txn_index, 0u);
}

TEST_F(OpsTest, GetNarrowerThanBusIgnoresInactiveLanes) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1004;
  t.size    = 2;            // active lanes 4..7
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const uint32_t am = active_mask(p_, 0x1004, 2);
  EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
            mask_lanes(le64(init), am));
}

TEST_F(OpsTest, PutFullDataReturnsAccessAck) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 3;
  t.data    = 0x0807060504030201ull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAck);  // Table 15：Put* 只能得 AccessAck
  EXPECT_EQ(r.size, 3);
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);              // Table 19：AccessAck 的 d_corrupt 恒 0

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutFullDataNarrowerThanBusLeavesOtherBytesUntouched) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = 0x1000;
  t.size    = 1;                      // 只写 lane 0..1
  t.data    = 0xFFFFFFFFFFFFBBAAull;  // 高位是垃圾，不得写入
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0xAA, 0xBB, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutPartialDataWritesOnlyMaskedLanes) {
  build(LinkParams{}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0xA5;  // lanes 0,2,5,7 —— §7.2.3 允许不连续
  t.data    = 0xF0E0D0C0B0A09080ull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);
  EXPECT_EQ(master_->done()[0].opcode, OpD::AccessAck);

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  const uint8_t want[8] = {0x80, 0x22, 0xA0, 0x44, 0x55, 0xD0, 0x77, 0xF0};
  EXPECT_EQ(std::memcmp(got, want, 8), 0);
}

TEST_F(OpsTest, PutPartialDataWithZeroMaskWritesNothingButStillAcks) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutPartialData;
  t.address = 0x1000;
  t.size    = 3;
  t.mask    = 0x00;  // 合法：§4.5 只要求 mask 是 active 区间的子集
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);
  EXPECT_EQ(master_->done()[0].opcode, OpD::AccessAck);

  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  EXPECT_EQ(std::memcmp(got, init, 8), 0);
}

TEST_F(OpsTest, PutThenGetSameAddressSeesNewValue) {
  // §6.5："slaves only send a response message once the effect of the
  // operation is completed" —— 写响应发出后，后续读必须看到新值。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn put;
  put.opcode  = OpA::PutFullData;
  put.address = 0x1010;
  put.size    = 2;
  put.data    = 0x00000000DDCCBBAAull;
  push(put);

  Txn get;
  get.opcode  = OpA::Get;
  get.address = 0x1010;
  get.size    = 2;
  push(get);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);

  const uint32_t am = active_mask(p_, 0x1010, 2);
  EXPECT_EQ(mask_lanes(master_->done()[1].data, am),
            mask_lanes(0x00000000DDCCBBAAull, am));
}

TEST_F(OpsTest, BackToBackMixedTransactions) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  std::vector<Txn> txns;
  for (uint64_t i = 0; i < 8; ++i) {
    Txn w;
    w.opcode  = OpA::PutFullData;
    w.address = 0x1000 + i * 8;
    w.size    = 3;
    w.data    = 0x1000000000000000ull + i;
    txns.push_back(w);
  }
  for (uint64_t i = 0; i < 8; ++i) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = 0x1000 + i * 8;
    rd.size    = 3;
    txns.push_back(rd);
  }
  for (const Txn& t : txns) push(t);

  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(master_->done().size(), txns.size());

  for (uint64_t i = 0; i < 8; ++i) {
    EXPECT_EQ(master_->done()[i].opcode, OpD::AccessAck) << "write " << i;
    EXPECT_EQ(master_->done()[8 + i].opcode, OpD::AccessAckData) << "read " << i;
    EXPECT_EQ(master_->done()[8 + i].data, 0x1000000000000000ull + i)
        << "read " << i;
  }
}

TEST_F(OpsTest, DeniedGetOutOfRange) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  // §4.4 + Table 15：即使被拒，也必须返回强制配对的 opcode 与 size
  EXPECT_EQ(r.opcode, OpD::AccessAckData);
  EXPECT_EQ(r.size, 3);
  EXPECT_TRUE(r.denied);
  EXPECT_TRUE(r.corrupt);  // §7.2.5：denied 的数据响应必须 corrupt=1
}

TEST_F(OpsTest, DeniedPutOutOfRangeLeavesCorruptLow) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;  // 越界
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAck);
  EXPECT_TRUE(r.denied);
  // Table 19 的 d_corrupt "Reserved, must be 0" 是无条件的：denied 不构成例外
  EXPECT_FALSE(r.corrupt);
}

TEST_F(OpsTest, DeniedPutDoesNotModifyMemory) {
  // §4.4："When an operation is denied, it must have no effect ... nor change
  // its contents"
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::PutFullData;
  t.address = kBase + kBytes;
  t.size    = 3;
  t.data    = 0xFFFFFFFFFFFFFFFFull;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  uint8_t got[8] = {};
  slave_->peek(0x1000, got, 8);
  EXPECT_EQ(std::memcmp(got, init, 8), 0);
}

// ---- 延迟：latency_n 参数化 ----

class LatencyTest : public TlTb,
                    public ::testing::WithParamInterface<uint32_t> {};

TEST_P(LatencyTest, ResponseTimingMatchesConfiguredLatency) {
  const uint32_t n = GetParam();
  SCOPED_TRACE("latency_n=" + std::to_string(n));
  build(LinkParams{}, /*latency_n=*/n, /*depth=*/1);

  const uint8_t init[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
  poke(0x1000, init, 8);

  Txn t;
  t.opcode  = OpA::Get;
  t.address = 0x1000;
  t.size    = 3;
  push(t);

  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  // 两个时间点含义不同，必须分开断言：
  //   d_cycle 是线上事件，等于 a_cycle + N（N=0 时即同周期，§4.2 明示合法）
  //   retire_cycle 是 master 放入 done() 的时刻，恒比 d_cycle 晚 1 拍——
  //   这 1 拍来自 D 寄存输入（§4.2 p.22 认可的做法），与 N 无关
  EXPECT_EQ(r.d_cycle, r.a_cycle + n);
  EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);
}

INSTANTIATE_TEST_SUITE_P(Latencies, LatencyTest,
                         ::testing::Values(0u, 1u, 2u, 5u));

// ---- size × 地址偏移 全组合 ----

class SizeSweepTest : public TlTb,
                      public ::testing::WithParamInterface<uint8_t> {};

TEST_P(SizeSweepTest, PutFullThenGetRoundTripsAtEveryAlignedOffset) {
  const uint8_t size = GetParam();
  SCOPED_TRACE("a_size=" + std::to_string(size));
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/4);

  const uint64_t bytes = 1ull << size;
  ASSERT_LE(bytes, p_.w) << "a_size 超出总线宽度，参数化实例配置有误";

  // 每个 (size, offset) 组合独占一个 8 字节 word，避免相互干扰。
  // word*w 是 w 的倍数、off 是 bytes 的倍数，故 addr 天然按 bytes 对齐。
  std::vector<uint64_t> addrs;
  std::vector<data_t>   datas;
  uint64_t word = 0;
  for (uint64_t off = 0; off < p_.w; off += bytes, ++word) {
    const uint64_t addr = 0x1000 + word * p_.w + off;
    ASSERT_EQ(addr & (bytes - 1), 0u) << "addr=0x" << std::hex << addr;

    data_t d = 0;
    for (uint32_t i = 0; i < p_.w; ++i) {
      d |= static_cast<data_t>(0x10 * (word + 1) + i) << (8 * i);
    }
    addrs.push_back(addr);
    datas.push_back(d);
  }

  for (size_t k = 0; k < addrs.size(); ++k) {
    Txn w;
    w.opcode  = OpA::PutFullData;
    w.address = addrs[k];
    w.size    = size;
    w.data    = datas[k];
    push(w);
  }
  ASSERT_TRUE(run_until_idle(2000));

  for (uint64_t addr : addrs) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = addr;
    rd.size    = size;
    push(rd);
  }
  ASSERT_TRUE(run_until_idle(2000));

  ASSERT_EQ(master_->done().size(), addrs.size() * 2);
  for (size_t k = 0; k < addrs.size(); ++k) {
    const Rsp& put_rsp = master_->done()[k];
    const Rsp& get_rsp = master_->done()[addrs.size() + k];
    SCOPED_TRACE("addr=0x" + std::to_string(addrs[k]));
    EXPECT_EQ(put_rsp.opcode, OpD::AccessAck);
    EXPECT_EQ(get_rsp.opcode, OpD::AccessAckData);
    EXPECT_EQ(get_rsp.size, size);

    const uint32_t am = active_mask(p_, addrs[k], size);
    EXPECT_EQ(mask_lanes(get_rsp.data, am), mask_lanes(datas[k], am));
  }
}

INSTANTIATE_TEST_SUITE_P(Sizes, SizeSweepTest,
                         ::testing::Values<uint8_t>(0, 1, 2, 3));

// ---- master 必须自行算出正确的 mask ----

TEST_F(OpsTest, MasterGeneratesActiveMaskForGetAndPutFullData) {
  // §4.5 中 Get / PutFullData 的 mask 被 size + address 完全决定，没有自由度，
  // 故由 master 计算而非测试提供。正确性由 monitor 的 A_MASK_EXACT 规则把关：
  // 只要 master 算错，这里就会出现违规。
  build(LinkParams{}, /*latency_n=*/0, /*depth=*/4);

  uint64_t word = 0;
  for (uint8_t size = 0; size <= p_.max_size(); ++size) {
    const uint64_t bytes = 1ull << size;
    for (uint64_t off = 0; off < p_.w; off += bytes, ++word) {
      Txn g;
      g.opcode  = OpA::Get;
      g.address = 0x1000 + word * p_.w + off;
      g.size    = size;
      push(g);

      Txn w;
      w.opcode  = OpA::PutFullData;
      w.address = 0x1000 + word * p_.w + off;
      w.size    = size;
      w.data    = 0x0123456789ABCDEFull;
      push(w);
    }
  }

  ASSERT_TRUE(run_until_idle(4000));
  // "无违规"单独一条是空断言：一个什么都不发的 DUT 也满足它。必须先断言事务
  // 真的全部完成，"无违规"才有意义。
  EXPECT_EQ(master_->done().size(), 2u * word)
      << "事务未全部完成，下面的'无违规'断言因此不能说明任何问题";
  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
}

// ---- PutPartialData 的 mask 全穷举 ----

TEST_F(OpsTest, PutPartialMaskExhaustive) {
  // w=8 时 mask 共 256 种取值，全部合法（§7.2.3：只需是 active 区间的子集，
  // 且 HIGH 位不必连续；size=3 时 active 区间就是整条总线）。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/4);

  constexpr uint32_t kN = 256;
  ASSERT_LE(kN * 8, kBytes) << "地址空间不足以给每个 mask 分配独立 word";

  const uint8_t  init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  const data_t   wdata   = 0xF0E0D0C0B0A09080ull;
  const data_t   initv   = le64(init);

  for (uint32_t m = 0; m < kN; ++m) poke(0x1000 + m * 8, init, 8);

  for (uint32_t m = 0; m < kN; ++m) {
    Txn t;
    t.opcode  = OpA::PutPartialData;
    t.address = 0x1000 + m * 8;
    t.size    = 3;
    t.mask    = static_cast<mask_t>(m);
    t.data    = wdata;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(20000));

  for (uint32_t m = 0; m < kN; ++m) {
    Txn rd;
    rd.opcode  = OpA::Get;
    rd.address = 0x1000 + m * 8;
    rd.size    = 3;
    push(rd);
  }
  ASSERT_TRUE(run_until_idle(20000));

  ASSERT_EQ(master_->done().size(), kN * 2u);
  for (uint32_t m = 0; m < kN; ++m) {
    SCOPED_TRACE("mask=0x" + std::to_string(m));
    EXPECT_EQ(master_->done()[m].opcode, OpD::AccessAck);

    // 只有 mask 置位的 lane 被改写，其余保持初值
    data_t want = 0;
    for (uint32_t i = 0; i < 8; ++i) {
      const data_t src = (m & (1u << i)) ? wdata : initv;
      want |= src & (static_cast<data_t>(0xFF) << (8 * i));
    }
    EXPECT_EQ(master_->done()[kN + m].data, want);
  }
}

// ---- source 分配与复用 ----

TEST_F(OpsTest, MultipleOutstandingUsesDistinctSources) {
  // 这是对本项目 master 的**设计要求**（非 spec 要求）：slave 允许多在途时，
  // master 应当流水化而非退化成单在途，否则 source 池管理逻辑永远测不到。
  build(LinkParams{}, /*latency_n=*/4, /*depth=*/4);

  for (uint64_t i = 0; i < 8; ++i) {
    Txn t;
    t.opcode  = OpA::Get;
    t.address = 0x1000 + i * 8;
    t.size    = 3;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(2000));
  ASSERT_EQ(master_->done().size(), 8u);

  std::set<uint32_t> used;
  for (const Rsp& r : master_->done()) used.insert(r.source);
  EXPECT_GE(used.size(), 2u)
      << "master 未流水化：8 个事务在 depth=4 的 slave 上只用了 "
      << used.size() << " 个 source";

  for (uint32_t s : used) EXPECT_LT(s, 1u << p_.o) << "source 超出位宽";
}

TEST_F(OpsTest, SourceReuseAfterCompletion) {
  // 事务数超过 source 池容量，迫使 master 复用 ID。复用时机的合法性
  // （§6.4：响应被接受的那一周期仍在途）由 monitor 的 A_SOURCE_UNIQUE 把关。
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/2);

  const uint32_t pool = 1u << p_.o;   // 16
  const uint32_t n    = pool + 8;     // 24

  for (uint32_t i = 0; i < n; ++i) {
    Txn t;
    t.opcode  = OpA::PutFullData;
    t.address = 0x1000 + i * 8;       // 24 个互不重叠的 word，全部在范围内
    t.size    = 3;
    t.data    = 0xA000000000000000ull + i;
    push(t);
  }
  ASSERT_TRUE(run_until_idle(5000));
  ASSERT_EQ(master_->done().size(), n);

  // 有意义的断言只有这一条：24 个事务只能来自 16 个 ID，所以必然有 ID 被复用。
  // （不写 EXPECT_LT(used.size(), n)——在 used.size() <= pool < n 的前提下它恒真，
  //  是条永远不会失败的空断言。）
  std::set<uint32_t> used;
  for (const Rsp& r : master_->done()) used.insert(r.source);
  EXPECT_LE(used.size(), pool)
      << "distinct source 数超过了池容量，说明 master 用了越界的 source id";

  // 逐条核对数据，确认复用没有把响应配错事务
  for (uint32_t i = 0; i < n; ++i) {
    uint8_t got[8] = {};
    slave_->peek(0x1000 + i * 8, got, 8);
    data_t v = 0;
    for (int b = 0; b < 8; ++b) v |= static_cast<data_t>(got[b]) << (8 * b);
    EXPECT_EQ(v, 0xA000000000000000ull + i) << "第 " << i << " 个事务的数据不对";
  }

  EXPECT_TRUE(mon_->violations().empty()) << violations_report();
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

