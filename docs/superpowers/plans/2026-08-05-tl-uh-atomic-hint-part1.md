# TL-UH 第 1 轮实施计划 · Part 1：基础设施与 monitor

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended)
> or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax
> for tracking.

**Goal:** 把 TileLink 模型从 TL-UL 扩展到 TL-UH 的 Atomic + Hint 部分，本 Part 完成类型、DUT 契约、
`OpInfo` 表驱动的 monitor 与 stub 的 UH 激励能力。

**Architecture:** `LinkParams::level` 门控 conformance level，单一 DUT。monitor 的 opcode 合法性 / 响应配对 /
param 范围 / corrupt 保留位四组检查全部改为查 `tb/op_info.h` 的两张静态表（Table 12/13/15 的唯一真相源）。
参考 ALU 与 `OpInfo` 表都住在 `tb/`，**DUT 不得共用**——共用等于让被测者自己出考卷。

**Tech Stack:** C++17、CMake ≥ 3.20、GoogleTest（`gtest_discover_tests`，每条 TEST 独立进程）。

**规格出处：** `docs/superpowers/specs/2026-08-05-tl-uh-atomic-hint-design.md`。本计划中的 `§x.y` / `Table n`
一律指 `tilelink_spec_1.8.1.pdf`。

---

## 分工边界（硬约定，改代码前先确认自己在哪一侧）

| 目录 | 归属 |
|---|---|
| `include/tl/`、`src/` | **用户实现（DUT）**。本计划只改 `include/tl/` 的**声明与契约注释**，绝不碰 `src/*.cc` |
| `tb/`、`test/` | 本计划实现 |

## 起始基线（每个 Task 结束都要对齐）

```bash
cd /workspace/zq/architecture/tilelink
cmake -S . -B build && cmake --build build -j && (cd build && ctest 2>&1 | tail -3)
# 期望：100% tests passed, 0 tests failed out of 213
```

Part 1 的**每一个 Task 结束时测试总数只增不减、失败数恒为 0**。Part 1 不引入任何依赖 DUT 的用例。

## 通用规则

- 新增 `.cc` 后必须重跑 `cmake -S . -B build`（`file(GLOB CONFIGURE_DEPENDS)` 通常自动，没生效就手动），
  且用 `cmake --build build --target check` 而非裸 `ctest`——后者会在旧测试清单上假绿并返回 0。
- **每个 Task 的最后一步都要跑 sanitizer 构建。** 本项目已出现过三处只有 ASan/UBSan 才看得见的 bug。
- 比对规则一律用 `violations_contain()` / `has_rule()` 做**文本**比较，不靠指针相等
  （`rule::kX` 是 `inline constexpr const char*`，字面量不保证跨 TU 合并，实测同一文本在二进制里有 4 份拷贝）。

---

### Task 1：提取 `tb/rules.h`

`AOpInfo::corrupt_rule` 要引用 `rule::kACorruptGet`，而 `namespace rule` 现住在 `monitor.h`，monitor 又必须
包含 `op_info.h` —— 循环包含。先把规则常量独立出来。**纯搬移，零行为变化。**

**Files:**
- Create: `tb/rules.h`
- Modify: `tb/monitor.h`（删除 `namespace rule` 整段，改为 `#include "rules.h"`）

- [ ] **Step 1: 创建 `tb/rules.h`**

把 `tb/monitor.h` 第 37 行的注释（`// 规则文本以稳定的短 id 开头...`）到第 99 行（`}  // namespace rule`）
**整段剪切**进新文件，外面套上头文件骨架。20 个常量的文本此步**一字不改**：

```cpp
#pragma once

namespace tl {

// 规则文本以稳定的短 id 开头，便于测试用 EXPECT_STREQ 精确比对。
//
// 本文件从 monitor.h 独立出来，是为了打破 monitor.h -> op_info.h -> rule:: 的
// 循环包含：op_info.h 的 corrupt_rule 列需要引用这些常量，而 monitor.h 需要
// 包含 op_info.h。依赖方向现在是 monitor.h -> op_info.h -> rules.h。
//
// monitor.h 仍然包含本文件，所以既有测试里的 `rule::kX` 无需任何改动。
namespace rule {

// ...（此处放 monitor.h 原第 39-98 行的 20 个常量，文本一字不改）...

}  // namespace rule
}  // namespace tl
```

- [ ] **Step 2: 修改 `tb/monitor.h`**

删掉被剪走的整段，在 `#include "tl/types.h"` 之后加一行：

```cpp
#include "rules.h"
```

- [ ] **Step 3: 构建并验证 213 全绿**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`100% tests passed, 0 tests failed out of 213`

一条都不能少：这是纯搬移，任何数字变化都意味着剪切时丢了常量。

- [ ] **Step 4: 确认 20 个常量都在，且没有一份留在 monitor.h**

```bash
cd /workspace/zq/architecture/tilelink
grep -c 'inline constexpr const char\* k' tb/rules.h    # 期望 20
grep -c 'inline constexpr const char\* k' tb/monitor.h  # 期望 0
```

- [ ] **Step 5: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink
cmake -S . -B build-asan -DTL_SANITIZE=ON > /dev/null && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：213/213 通过。

- [ ] **Step 6: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/rules.h tb/monitor.h
git commit -m "refactor(tb): 把 namespace rule 从 monitor.h 提到 tb/rules.h

为 tb/op_info.h 让路：该表的 corrupt_rule 列要引用 rule:: 常量，而 monitor
又必须包含 op_info，直接写会循环包含。依赖方向改为
monitor.h -> op_info.h -> rules.h。

纯搬移，20 个常量文本一字未改，monitor.h 仍包含 rules.h，故既有 45 处
rule::kX 断言零改动。213/213 保持全绿。"
```

---

### Task 2：`types.h` 扩展 —— Level、新 opcode、param 枚举

**Files:**
- Modify: `include/tl/types.h`
- Test: `test/test_types.cc`

- [ ] **Step 1: 先写失败的测试**

追加到 `test/test_types.cc` 末尾（在 `}  // namespace tl` 之前）：

```cpp
// ---- TL-UH：Level 与新 opcode ----

TEST(TypesTest, LevelNoneIsLargestEnumerator) {
  // level_allows() 依赖这个序：None 必须大于任何真实 conformance level，
  // 否则「该编码不存在」会被当成「某个级别下合法」。
  EXPECT_LT(static_cast<uint8_t>(Level::UL), static_cast<uint8_t>(Level::UH));
  EXPECT_LT(static_cast<uint8_t>(Level::UH), static_cast<uint8_t>(Level::C));
  EXPECT_LT(static_cast<uint8_t>(Level::C),  static_cast<uint8_t>(Level::None));
}

TEST(TypesTest, LinkParamsDefaultsToUl) {
  // 默认 UL 是现有 213 条用例语义不变的前提。
  EXPECT_EQ(LinkParams{}.level, Level::UL);
}

TEST(TypesTest, UhOpcodeValuesMatchTable13) {
  EXPECT_EQ(static_cast<uint8_t>(OpA::ArithmeticData), 2);
  EXPECT_EQ(static_cast<uint8_t>(OpA::LogicalData),    3);
  EXPECT_EQ(static_cast<uint8_t>(OpA::Intent),         5);
  EXPECT_EQ(static_cast<uint8_t>(OpD::HintAck),        2);
}

TEST(TypesTest, AtomicParamValuesMatchTable23And25) {
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MIN),  0);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MAX),  1);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MINU), 2);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::MAXU), 3);
  EXPECT_EQ(static_cast<uint8_t>(AriOp::ADD),  4);

  EXPECT_EQ(static_cast<uint8_t>(LogOp::XOR),  0);
  EXPECT_EQ(static_cast<uint8_t>(LogOp::OR),   1);
  EXPECT_EQ(static_cast<uint8_t>(LogOp::AND),  2);
  EXPECT_EQ(static_cast<uint8_t>(LogOp::SWAP), 3);
}

TEST(TypesTest, IntentParamValuesMatchTable27) {
  EXPECT_EQ(static_cast<uint8_t>(HintOp::PrefetchRead),  0);
  EXPECT_EQ(static_cast<uint8_t>(HintOp::PrefetchWrite), 1);
}

TEST(TypesTest, TxnParamDefaultsToZero) {
  // Get / Put* 的 a_param 恒 0（Table 16-18），默认值必须直接可用。
  EXPECT_EQ(Txn{}.param, 0);
}
```

- [ ] **Step 2: 跑测试确认编译失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build -j 2>&1 | grep -E 'error' | head -5
```
期望：`error: 'Level' has not been declared`（或等价的未声明错误）。**编译失败就是此步的正确结果。**

- [ ] **Step 3: 实现**

`include/tl/types.h`：把现有的 `enum class OpA` / `OpD` 两行替换为下面整段，并在其**之前**插入 `Level`：

```cpp
// conformance level。两个用途：
//   1. LinkParams::level 声明本链路的级别
//   2. OpInfo 表标注「该 opcode 由哪一级引入」
//
// Level::None 必须是最大的枚举子。合法性判据是
//   op_level != None && op_level <= link_level
// 若 None 排在中间，一个「该编码不存在」的 opcode 会在更高级别下被误判为合法。
// tb/op_info.h 里有 static_assert 钉住这个序，test_types.cc 有运行时镜像。
enum class Level : uint8_t { UL = 0, UH = 1, C = 2, None = 3 };

// Table 12 / 13：A、D 通道 opcode 命名空间独立。
// 6、7 属 TL-C，本项目尚未实现，故不给枚举子——monitor 靠 OpInfo 表判它们非法。
enum class OpA : uint8_t {
  PutFullData    = 0,
  PutPartialData = 1,
  ArithmeticData = 2,  // TL-UH。注意 Table 13 印作 "ArithmeticLogic"，
                       // 而 Table 12 / Table 21 / §8.2.1 一律作 ArithmeticData
  LogicalData    = 3,  // TL-UH
  Get            = 4,
  Intent         = 5,  // TL-UH
};
enum class OpD : uint8_t {
  AccessAck     = 0,
  AccessAckData = 1,
  HintAck       = 2,   // TL-UH
};

// a_param 的三个**互不相干**的命名空间（Table 23 / 25 / 27）。
//
// 做成三个 enum 而非一个，是因为 param = 2 在 ArithmeticData 下是 MINU、在
// LogicalData 下是 AND、在 Intent 下越界。混用不产生任何编译期诊断，而
// 「MINU 当成 AND 执行」在数值上很容易巧合通过一部分用例。
enum class AriOp  : uint8_t { MIN = 0, MAX = 1, MINU = 2, MAXU = 3, ADD = 4 };
enum class LogOp  : uint8_t { XOR = 0, OR  = 1, AND  = 2, SWAP = 3 };
enum class HintOp : uint8_t { PrefetchRead = 0, PrefetchWrite = 1 };
```

`LinkParams` 追加 `level`（**必须加在末尾**，见 CLAUDE.md 的字段序约定）：

```cpp
struct LinkParams {
  uint32_t w = 8;  // 数据总线字节宽，须为 2 的幂
  uint32_t o = 4;  // source 位宽 -> 16 个 ID
  Level level = Level::UL;  // 追加到末尾；默认 UL 使现有用例语义不变

  // ...max_size() 不变...
};
```

`Txn` 追加 `param`（同样在末尾，即 `retire_cycle` 之后）：

```cpp
  uint64_t    retire_cycle = 0;  // ...原注释不变...

  // a_param。Get / PutFullData / PutPartialData 恒 0（Table 16-18）；
  // ArithmeticData / LogicalData 存 ALU 操作码（Table 23/25）；
  // Intent 存意图编码（Table 27）。
  //
  // 位置：**追加到末尾**，而非按 ChanA 的字段序插在 opcode 之后。后者可读性更好，
  // 但违反本仓库「新增字段一律追加到末尾」的约定。虽然目前没有任何一处对 Txn 做
  // 位置聚合初始化，安全性不该建立在「现在恰好没人这么写」上。
  uint8_t param = 0;
```

- [ ] **Step 4: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 219`（213 + 6 条新增）。

- [ ] **Step 5: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：219/219 通过。

- [ ] **Step 6: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add include/tl/types.h test/test_types.cc
git commit -m "feat(types): 加 Level、TL-UH opcode 与三组 a_param 枚举

- Level{UL,UH,C,None}：None 必须排在最后，是 level_allows() 的前提
- OpA 加 ArithmeticData=2 / LogicalData=3 / Intent=5，OpD 加 HintAck=2
- AriOp / LogOp / HintOp 三个独立命名空间：param=2 在三者下分别是
  MINU / AND / 越界，合成一个 enum 会让混用无编译期诊断
- LinkParams::level 与 Txn::param 均追加到末尾（字段序约定）

level 默认 UL，故现有 213 条语义不变。新增 6 条类型断言，219/219。"
```

---

### Task 3：把 DUT 契约写进 `include/tl/master.h` 与 `slave.h`

这是用户实现 DUT 的依据。**纯注释 + 一个 `static constexpr` 常量，零行为变化。**
不碰 `src/*.cc`。

**Files:**
- Modify: `include/tl/master.h`（追加义务 7-9）
- Modify: `include/tl/slave.h`（加 `kMinAtomicSize`，追加义务 7-11）

- [ ] **Step 1: `include/tl/master.h` —— 在「实现义务」注释块的第 6 条之后追加**

```cpp
// 7. Atomic（ArithmeticData / LogicalData）：
//    * a_param 由 Txn::param 透传
//    * a_mask 自行计算为 active_mask(p, address, size) —— **精确相等，不是子集**。
//      Table 22/24 要求 a_size / a_address / a_mask "correspond with one another"
//      且 HIGH 位 "naturally aligned and contiguous"；a_size 又被定义为操作数宽度，
//      故在 size 与 address 给定时唯一满足的 mask 就是 active_mask。
//    * a_data 为操作数
//
// 8. Intent：
//    * a_mask 同样为 active_mask(p, address, size)
//    * a_corrupt **必须为 0**（Table 26 "Reserved; must be 0"）
//    * a_data 是 don't-care（Table 26 "Ignored; can be any value"），但建议驱动 0
//      使波形可复现
//
// 9. level == Level::UL 时 push() 一个 UH opcode（2 / 3 / 5）必须 assert 崩掉。
//    依据与 active_mask 对越界 size 的处理一致：静默发出去会被 monitor 报成
//    A_OPCODE 违规，看起来像 monitor 或 slave 的锅，而真正的错误在调用方。
```

- [ ] **Step 2: `include/tl/slave.h` —— 加常量并追加义务**

在 `class TlSlave { public:` 的构造函数**之前**插入：

```cpp
  // 低于此宽度的 atomic 一律 denied。
  //
  // 暴露成公开常量而非让测试写死 2：写死会让「调整这个门槛」变成一次跨文件的
  // 散弹式修改。注意这是**本 slave 实现**的能力边界，不是协议约束——spec 对
  // atomic 的 a_size 没有下限，故 monitor **绝不能**把 size < 2 的 atomic
  // 判成违规（详见 spec 文档 §6.3）。
  static constexpr uint8_t kMinAtomicSize = 2;
```

在「实现义务」注释块的第 6 条之后追加：

```cpp
// 7. ArithmeticData / LogicalData（in-range 且 size >= kMinAtomicSize）：
//      响应 AccessAckData{data = **旧值**, denied = 0, corrupt = 0}
//      内存写回运算结果，**只影响 active byte lane**
//      d_size = a_size、d_source = a_source、d_param = 0
//    运算宽度是 2^a_size 字节：1 字节 ADD 要模 256 回绕，MIN 要按 int8 比较。
//    拿 64 位比较代替窄宽比较是本轮最容易踩的 bug。
//
// 8. Atomic 的 denied 情形（size < kMinAtomicSize、或范围外地址）：
//      AccessAckData{denied = 1, corrupt = 1}（§7.2.5 + §4.4）
//      内存**逐字节不变**（§4.4："nor change its contents"）
//      **仍必须回声 d_size，不得降级成 AccessAck**（Table 15 的强制配对无 denied 例外）
//
// 9. Intent：
//      in-range  -> HintAck{denied = 0, corrupt = 0}，**什么都不做**
//                   （§8：hint "may always be safely ignored ... though the
//                   recipient must still send an acknowledgement message"）
//      范围外    -> HintAck{denied = 1, corrupt = 0}
//      两种情况下 d_corrupt 都必须为 0，**即使 denied = 1**（Table 28 无条件）
//      d_size = a_size（Table 28："2^n bytes were hinted about"）
//      内存**逐字节不变**（§8："they never modify the value of data"）
//
// 10. 同地址多在途操作必须串行化（§6.5："there are only three visible states"）。
//     实现上的含义：效果必须在 accept 时生效，**不能推迟到响应发出时**。否则两条
//     同地址 ADD 1 会都返回旧值 0、内存终值 1 而非 2。
//
// 11. **绝不能因「level == UL 却收到 UH opcode」而 assert。**
//     这个防御性断言会打死 StubMasterRealSlaveTb：该 fixture 的唯一用途就是让
//     stub master 往真 slave 上注入任意信号，包括 UL 链路上的 ArithmeticData ——
//     那种情况应当由 monitor 报 A_OPCODE，而不是让 slave 崩掉。assert 只加在
//     TlMaster::push()（主动发起侧），不加在接收侧。
//     这与「stub_master 手写 valid && ready 导致真 slave 被误判违反 §5 rule 2」
//     是同一类事故：接收侧的过度防御会把测试基础设施本身变成故障源。
```

- [ ] **Step 3: 构建并验证 219 全绿**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 219`。纯注释 + 一个常量，数字不该变。

- [ ] **Step 4: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add include/tl/master.h include/tl/slave.h
git commit -m "docs(dut): 把 TL-UH 的 master/slave 实现义务写进头文件契约

master 义务 7-9：Atomic 的 param 透传与精确 mask、Intent 的 corrupt=0、
UL 链路上 push UH opcode 必须 assert。

slave 义务 7-11 与 kMinAtomicSize=2：atomic 返回旧值/写回新值、denied 时
内存不变且不得降级 opcode、Intent 回 HintAck 且不改内存、同地址串行化
要求效果在 accept 时生效，以及**接收侧绝不能对 level 不匹配 assert**
（否则打死 StubMasterRealSlaveTb）。

纯注释 + 一个 static constexpr，219/219 不变。"
```

---

### Task 4：`tb/op_info.h` —— Table 12/13/15 的唯一真相源

**Files:**
- Create: `tb/op_info.h`
- Create: `test/test_op_info.cc`

- [ ] **Step 1: 先写失败的测试 —— `test/test_op_info.cc`**

```cpp
#include <gtest/gtest.h>

#include <cstring>

#include "op_info.h"
#include "tl/types.h"

namespace tl {

// ---- Level 的序 ----

TEST(OpInfoTest, LevelNoneIsLargestEnumerator) {
  // static_assert 的运行时镜像。level_allows() 的正确性依赖这个序。
  EXPECT_GT(static_cast<uint8_t>(Level::None), static_cast<uint8_t>(Level::C));
}

TEST(OpInfoTest, LevelAllowsGatesByConformanceLevel) {
  EXPECT_TRUE (level_allows(Level::UL, Level::UL));
  EXPECT_TRUE (level_allows(Level::UL, Level::UH));
  EXPECT_FALSE(level_allows(Level::UH, Level::UL));   // UH opcode 在 UL 链路上非法
  EXPECT_TRUE (level_allows(Level::UH, Level::UH));
  EXPECT_FALSE(level_allows(Level::C,  Level::UH));   // TL-C 在 UH 下仍非法
  EXPECT_FALSE(level_allows(Level::None, Level::UL)); // 未分配编码永远非法
  EXPECT_FALSE(level_allows(Level::None, Level::C));
}

// ---- 表内容 vs Table 12 / 13 / 15 ----

TEST(OpInfoTest, AInfoMatchesTable13ForUlAndUh) {
  struct Row { uint8_t op; const char* name; Level lv; bool data;
               uint8_t pmax; OpD rsp; };
  const Row want[] = {
    {0, "PutFull", Level::UL, true,  0, OpD::AccessAck},
    {1, "PutPart", Level::UL, true,  0, OpD::AccessAck},
    {2, "AriData", Level::UH, true,  4, OpD::AccessAckData},
    {3, "LogData", Level::UH, true,  3, OpD::AccessAckData},
    {4, "Get",     Level::UL, false, 0, OpD::AccessAckData},
    {5, "Intent",  Level::UH, false, 1, OpD::HintAck},
  };
  for (const Row& r : want) {
    SCOPED_TRACE("a_opcode=" + std::to_string(r.op));
    const AOpInfo& i = kAInfo[r.op];
    EXPECT_STREQ(i.name, r.name);
    EXPECT_EQ(i.level, r.lv);
    EXPECT_EQ(i.carries_data, r.data);
    EXPECT_EQ(i.param_max, r.pmax);
    EXPECT_EQ(i.response, r.rsp);
  }
}

TEST(OpInfoTest, DInfoMatchesTable13ForUlAndUh) {
  struct Row { uint8_t op; const char* name; Level lv; bool data; };
  const Row want[] = {
    {0, "Ack",     Level::UL, false},
    {1, "AckDat",  Level::UL, true },
    {2, "HintAck", Level::UH, false},
  };
  for (const Row& r : want) {
    SCOPED_TRACE("d_opcode=" + std::to_string(r.op));
    const DOpInfo& i = kDInfo[r.op];
    EXPECT_STREQ(i.name, r.name);
    EXPECT_EQ(i.level, r.lv);
    EXPECT_EQ(i.carries_data, r.data);
    EXPECT_EQ(i.param_max, 0);  // d_param 在 UL/UH 下恒 0（Table 19/20/28）
  }
}

TEST(OpInfoTest, TlcRowsAreMarkedC) {
  // 只断言 level。这些行的 response 等字段是占位——AcquireBlock 的响应是
  // Grant / GrantData，而 OpD 还没有这两个枚举子可填。断言占位值会把它固化成规格。
  EXPECT_EQ(kAInfo[6].level, Level::C);
  EXPECT_EQ(kAInfo[7].level, Level::C);
  EXPECT_EQ(kDInfo[4].level, Level::C);
  EXPECT_EQ(kDInfo[5].level, Level::C);
  EXPECT_EQ(kDInfo[6].level, Level::C);
}

TEST(OpInfoTest, UnassignedDOpcodesAreNone) {
  // Table 13：D 通道只有 0,1,2,4,5,6，3 与 7 未分配。
  EXPECT_EQ(kDInfo[3].level, Level::None);
  EXPECT_EQ(kDInfo[7].level, Level::None);
}

TEST(OpInfoTest, PairingIsTotalWithinUh) {
  // 每个 level <= UH 的 A opcode 都必须有一个 level <= UH 的强制响应。
  // 少了这条，一个 response 填错成 TL-C 消息的表项会让 kDPairing 永远报违规。
  for (uint8_t op = 0; op < 8; ++op) {
    if (!level_allows(kAInfo[op].level, Level::UH)) continue;
    SCOPED_TRACE("a_opcode=" + std::to_string(op));
    const uint8_t r = static_cast<uint8_t>(kAInfo[op].response);
    ASSERT_LT(r, 8u);
    EXPECT_TRUE(level_allows(kDInfo[r].level, Level::UH));
  }
}

// ---- 波形列宽前提 ----

TEST(OpInfoTest, NamesFitWaveformColumns) {
  // waveform() 用 %-8s / %-7s 打这两列。名字超宽会让 valid 与 invalid 两种行
  // 错位，而那份转储的唯一用途就是被人眼扫读。
  for (uint8_t op = 0; op < 8; ++op) {
    SCOPED_TRACE("opcode=" + std::to_string(op));
    EXPECT_LE(std::strlen(kAInfo[op].name), 8u);
    EXPECT_LE(std::strlen(kDInfo[op].name), 7u);
  }
}

// ---- corrupt_rule 列 ----

TEST(OpInfoTest, CorruptRuleSetExactlyForNoDataUhAndUlMessages) {
  // 带数据的消息 corrupt 合法，故 corrupt_rule 必须是 nullptr；不带数据的
  // UL/UH 消息必须各自指向自己 Table 出处的规则。
  EXPECT_EQ(kAInfo[0].corrupt_rule, nullptr);              // PutFullData
  EXPECT_EQ(kAInfo[1].corrupt_rule, nullptr);              // PutPartialData
  EXPECT_EQ(kAInfo[2].corrupt_rule, nullptr);              // ArithmeticData
  EXPECT_EQ(kAInfo[3].corrupt_rule, nullptr);              // LogicalData
  EXPECT_STREQ(kAInfo[4].corrupt_rule, rule::kACorruptGet);
  EXPECT_STREQ(kAInfo[5].corrupt_rule, rule::kACorruptIntent);

  EXPECT_STREQ(kDInfo[0].corrupt_rule, rule::kDCorruptAccessAck);
  EXPECT_EQ(kDInfo[1].corrupt_rule, nullptr);              // AccessAckData
  EXPECT_STREQ(kDInfo[2].corrupt_rule, rule::kDCorruptHintAck);
}

}  // namespace tl
```

- [ ] **Step 2: 跑测试确认编译失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build > /dev/null && cmake --build build -j 2>&1 | grep -E 'error|fatal' | head -5
```
期望：`fatal error: op_info.h: No such file or directory`。

- [ ] **Step 3: 先给 `tb/rules.h` 补两条本 Task 需要的新常量**

`kACorruptIntent` 与 `kDCorruptHintAck` 被表引用，故必须先加（第三条 `kAParamRange` 在 Part 2 Task 10 加）。
追加到 `tb/rules.h` 的 `namespace rule` 内、`kAStall` 之后：

```cpp
// ---- TL-UH 新增 ----
inline constexpr const char* kACorruptIntent =
    "A_CORRUPT_INTENT Table 26: a_corrupt is reserved and must be 0 for Intent";
inline constexpr const char* kDCorruptHintAck =
    "D_CORRUPT_HINTACK Table 28: d_corrupt is reserved and must be 0 for "
    "HintAck, unconditionally (denied is not an exception)";
```

- [ ] **Step 4: 创建 `tb/op_info.h`**

```cpp
#pragma once

#include <cstdint>

#include "rules.h"
#include "tl/types.h"

namespace tl {

// Table 12 / 13 / 15 与各消息字段表的**唯一真相源**。
//
// monitor 的四组检查（opcode 合法性、响应配对、param 范围、corrupt 保留位）与
// waveform 的名字全部从这里派生。之前这些事实散在 check_a / check_d / waveform
// 三处各自硬编码，waveform 里残留的 "?2" "?3" "?5" 就是它漂掉的证据。
//
// **DUT 不得读本文件。** slave 必须自己硬编码 Table 15 的配对——共用一份表意味着
// 表填错时被测者与参考模型一起错，测试全绿。tb/ 与 src/ 之间的这份重复是刻意的，
// 它就是验证独立性本身。

static_assert(static_cast<uint8_t>(Level::None) > static_cast<uint8_t>(Level::C),
              "Level::None must sort above every real conformance level; "
              "level_allows() relies on it");

// 该 opcode 是否在本链路级别下合法。
inline constexpr bool level_allows(Level op_level, Level link_level) {
  return op_level != Level::None &&
         static_cast<uint8_t>(op_level) <= static_cast<uint8_t>(link_level);
}

struct AOpInfo {
  const char* name;          // 波形用，长度须 <= 8（waveform 的 %-8s）
  Level       level;         // 引入该 opcode 的最低级别；None = 该编码不存在
  bool        carries_data;  // 决定 a_corrupt 是否允许为 1（§4.4）
  uint8_t     param_max;     // a_param 合法上限（含）；0 表示必须为 0
  const char* corrupt_rule;  // !carries_data 时违规该报哪条规则；否则 nullptr
  OpD         response;      // Table 15 强制响应
};

struct DOpInfo {
  const char* name;          // 长度须 <= 7（waveform 的 %-7s）
  Level       level;
  bool        carries_data;
  uint8_t     param_max;
  const char* corrupt_rule;
};

// 索引即 opcode。数组恒为 8 项（opcode 是 3-bit 域），故 kAInfo[op] 对任何
// op <= 7 都安全；**op > 7 必须由调用方先挡掉**，不能靠 & 7 —— 那会把
// opcode 9 别名成 1（PutPartialData）从而漏报违规。
inline constexpr AOpInfo kAInfo[8] = {
  /*0*/ {"PutFull", Level::UL, true,  0, nullptr,               OpD::AccessAck},
  /*1*/ {"PutPart", Level::UL, true,  0, nullptr,               OpD::AccessAck},
  /*2*/ {"AriData", Level::UH, true,  4, nullptr,               OpD::AccessAckData},
  /*3*/ {"LogData", Level::UH, true,  3, nullptr,               OpD::AccessAckData},
  /*4*/ {"Get",     Level::UL, false, 0, rule::kACorruptGet,    OpD::AccessAckData},
  /*5*/ {"Intent",  Level::UH, false, 1, rule::kACorruptIntent, OpD::HintAck},
  // TL-C 两行：level 已足以让本轮判 opcode 6/7 非法，其余字段是占位。
  // response 尤其**不可当真**——AcquireBlock 的响应是 Grant / GrantData，而
  // OpD 里还没有这两个枚举子可填。test_op_info.cc 因此只对这两行断言 level。
  /*6*/ {"AcqBlock", Level::C, false, 0, nullptr,               OpD::AccessAck},
  /*7*/ {"AcqPerm",  Level::C, false, 0, nullptr,               OpD::AccessAck},
};

inline constexpr DOpInfo kDInfo[8] = {
  /*0*/ {"Ack",     Level::UL,   false, 0, rule::kDCorruptAccessAck},
  /*1*/ {"AckDat",  Level::UL,   true,  0, nullptr},
  /*2*/ {"HintAck", Level::UH,   false, 0, rule::kDCorruptHintAck},
  /*3*/ {"-",       Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 3
  /*4*/ {"Grant",   Level::C,    false, 0, nullptr},
  /*5*/ {"GrntDat", Level::C,    true,  0, nullptr},
  /*6*/ {"RelAck",  Level::C,    false, 0, nullptr},
  /*7*/ {"-",       Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 7
};

}  // namespace tl
```

- [ ] **Step 5: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build > /dev/null && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 228`（219 + 9 条新增）。

- [ ] **Step 6: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build-asan -DTL_SANITIZE=ON > /dev/null && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：228/228 通过。

- [ ] **Step 7: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/op_info.h tb/rules.h test/test_op_info.cc
git commit -m "feat(tb): 加 op_info 表，把 Table 12/13/15 收成唯一真相源

AOpInfo / DOpInfo 两张 8 项静态表 + level_allows()。四组检查（opcode 合法性、
响应配对、param 范围、corrupt 保留位）与 waveform 的名字都将从这里派生，
取代散在 check_a / check_d / waveform 三处的硬编码。

两处刻意设计：
- corrupt_rule 列让三条 corrupt 规则各带自己的 Table 出处，从而无需把
  kACorruptGet 改名，既有断言零改动
- 索引即 opcode，但 op > 7 必须由调用方先挡掉：靠 & 7 会把 opcode 9
  别名成 PutPartialData 而漏报违规

顺带补了 kACorruptIntent / kDCorruptHintAck 两条被表引用的规则常量。
新增 9 条表自检（含波形列宽前提与配对完备性），228/228。"
```

---

### Task 5：monitor 改表驱动（行为等价重构）

本 Task **不新增任何规则**，只把硬编码换成查表。保护网是现有 228 条测试——尤其
`test_monitor.cc` 的 25 条 `EXPECT_STREQ` 与 `test_checker.cc` 的 20 条 `has_rule`。

**Files:**
- Modify: `tb/monitor.h`（`#include "op_info.h"`）
- Modify: `tb/monitor.cc`（`check_a` / `check_d`）
- Test: `test/test_monitor.cc`（新增 2 条守 `op > 7` 的回归）

- [ ] **Step 1: 先写失败的测试 —— 守住 `& 7` 别名这个回归**

追加到 `test/test_monitor.cc`（放在其他 A 侧注入用例附近，`namespace tl` 内）：

```cpp
// opcode 是 3-bit 域，取值 > 7 物理上不可表示，但 stub 能构造出来。
// 表驱动实现若用 kAInfo[op & 7] 索引，opcode 9 会被别名成 1（PutPartialData）
// 从而**漏报**违规 —— 而重构前的 `op != 0 && op != 1 && op != 4` 是会报的。
// 这两条钉住「查表前必须先挡 op > 7」。
TEST_F(MonitorTest, AOpcodeAboveSevenIsReported) {
  ChanA a = legal_get(0x1000, 3);
  a.opcode = static_cast<OpA>(9);   // 9 & 7 == 1 == PutPartialData
  fire_a(a);
  EXPECT_STREQ(last().rule, rule::kAOpcode);
}

TEST_F(MonitorTest, DOpcodeAboveSevenIsReported) {
  ChanA a = legal_get(0x1000, 3);
  fire_a(a);
  ASSERT_EQ(nviol(), 0u);           // 请求本身合法
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(9);   // 9 & 7 == 1 == AccessAckData（本该合法）
  fire_d(d);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kDOpcode);
}
```

`MonitorTest`（`test/test_monitor.cc:11`）已提供 `fire_a` / `fire_d` / `ack_for` /
`legal_get` / `nviol()` / `last()`，无需新增 fixture。该 fixture **没有** `has_rule()` /
`report()`，故断言一律走 `last().rule` + `EXPECT_STREQ`。

- [ ] **Step 2: 跑测试确认失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build -j > /dev/null 2>&1 && ./build/tl_tests --gtest_filter='*OpcodeAboveSeven*' 2>&1 | tail -5
```
期望：2 条**通过**（重构前的实现本来就正确）。这是刻意的：它们是**回归守卫**，
先确认它们在重构前为绿，重构后必须仍为绿。若此步为红，说明这两条写错了，先修它们。

- [ ] **Step 3: 重构 `check_a`**

`tb/monitor.h` 加 `#include "op_info.h"`（在 `#include "rules.h"` 之后）。

`tb/monitor.cc` 的 `check_a` 开头，把 opcode / param / corrupt 三处硬编码替换为：

```cpp
void TlMonitor::check_a(uint64_t cycle, const ChanA& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);

  // op > 7 必须在查表**之前**挡掉：kAInfo 只有 8 项，而 op & 7 会把 9 别名成 1
  // （PutPartialData）从而漏报。a_opcode 是 3-bit 域，取值 > 7 物理上不可表示，
  // 但 stub 能构造出来，且 MonitorTest.AOpcodeAboveSevenIsReported 钉着这条。
  if (op > 7) {
    fail(cycle, rule::kAOpcode, "a_opcode=" + dec(op) + " (exceeds 3-bit field)");
    return;   // 无表项可查，后续检查全无从进行
  }

  const AOpInfo& info = kAInfo[op];

  if (!level_allows(info.level, p_.level)) {
    fail(cycle, rule::kAOpcode,
         "a_opcode=" + dec(op) + " (" + info.name + ") requires level " +
             dec(static_cast<uint8_t>(info.level)) + " but link level is " +
             dec(static_cast<uint8_t>(p_.level)));
  }

  // param_max == 0 的消息（Get / Put*）报 A_PARAM，与重构前完全一致；
  // Atomic / Intent 的越界 param 报 A_PARAM_RANGE（Part 2 Task 10 加该常量后生效）。
  if (s.param > info.param_max) {
    fail(cycle, rule::kAParam,
         "a_param=" + dec(s.param) + " max=" + dec(info.param_max) +
             " for a_opcode=" + dec(op));
  }
```

`kACorruptGet` 那一处（原第 84-86 行）替换为：

```cpp
  // 不带数据 payload 的消息，其 corrupt 是保留位。各消息的 Table 出处不同，
  // 故规则常量从表里取（Get -> Table 16，Intent -> Table 26）。
  if (!info.carries_data && s.corrupt && info.corrupt_rule != nullptr) {
    fail(cycle, info.corrupt_rule, "a_corrupt=1");
  }
```

`kASize` / `kASource` / 对齐 / mask 三段**一字不改**。

- [ ] **Step 4: 重构 `check_d`**

```cpp
void TlMonitor::check_d(uint64_t cycle, const ChanD& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);

  if (op > 7) {
    fail(cycle, rule::kDOpcode, "d_opcode=" + dec(op) + " (exceeds 3-bit field)");
    return;
  }
  const DOpInfo& info = kDInfo[op];

  if (!level_allows(info.level, p_.level)) {
    fail(cycle, rule::kDOpcode,
         "d_opcode=" + dec(op) + " (" + info.name + ") requires level " +
             dec(static_cast<uint8_t>(info.level)) + " but link level is " +
             dec(static_cast<uint8_t>(p_.level)));
  }

  if (s.param > info.param_max) {
    fail(cycle, rule::kDParam, "d_param=" + dec(s.param));
  }

  // 不带数据的响应，corrupt 是无条件保留位 —— denied 不是豁免。
  // AccessAck 引 Table 19、HintAck 引 Table 28，故规则常量从表取。
  if (!info.carries_data && s.corrupt && info.corrupt_rule != nullptr) {
    fail(cycle, info.corrupt_rule,
         "d_corrupt=1 d_denied=" + dec(s.denied ? 1 : 0));
  }

  // §4.4："When a response message that carries data is denied, it must mark
  // all beats of the message as corrupt." 用 carries_data 而非枚举比较，
  // 语义与 spec 原文一一对应。
  if (info.carries_data && s.denied && !s.corrupt) {
    fail(cycle, rule::kDDeniedNeedsCorrupt, "d_denied=1 d_corrupt=0");
  }
```

在途查找、`kDBeforeRequest`、`out_.erase(it)` 三段**一字不改**。配对检查替换为：

```cpp
  // Table 15 的强制配对从 A 表取。
  //
  // 注意 req.opcode 可能本身就非法（check_a 报了违规但仍把它登记进在途表，
  // 见下方 out_ 覆盖策略的注释）。此时 want 取到的是占位值，与重构前
  // `(req.opcode == OpA::Get) ? AccessAckData : AccessAck` 的行为一致，
  // 不引入新的误报。
  const uint8_t rop = static_cast<uint8_t>(req.opcode);
  const OpD want = (rop <= 7) ? kAInfo[rop].response : OpD::AccessAck;
  if (s.opcode != want) {
    fail(cycle, rule::kDPairing,
         "d_opcode=" + dec(op) + " expected=" +
             dec(static_cast<uint8_t>(want)) + " for a_opcode=" + dec(rop));
  }
```

- [ ] **Step 5: 跑全量测试确认零回归**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 230`（228 + 2 条回归守卫）。

**这一步是整个 Part 1 的关键闸门。** 45 处 `rule::kX` 断言 + 25 处 `EXPECT_STREQ` 全部必须仍绿；
任何一条红都意味着重构改变了行为，**回退重做，不要改测试**。

- [ ] **Step 6: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：230/230 通过。

- [ ] **Step 7: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/monitor.h tb/monitor.cc test/test_monitor.cc
git commit -m "refactor(monitor): opcode/param/corrupt/配对四组检查改为查 op_info 表

行为等价重构，保护网是现有 228 条测试（含 45 处 rule::kX 与 25 处
EXPECT_STREQ），全部保持绿。

顺带修掉一个重构本会引入的漏报：查表前必须先挡 op > 7。kAInfo 只有 8 项，
若按 op & 7 索引，opcode 9 会被别名成 PutPartialData 从而被判合法 —— 而
重构前的 op != 0 && op != 1 && op != 4 是会报的。新增两条回归守卫钉住它。

d_corrupt 与 d_denied 两条改用 info.carries_data 判定，与 §4.4 的
'a response message that carries data' 原文一一对应。"
```

---

### Task 6：波形加 `a_param` 列，删两张硬编码名字表

**Files:**
- Modify: `tb/monitor.cc`（`waveform()`）
- Test: `test/test_monitor.cc`（新增 2 条）

- [ ] **Step 1: 先写失败的测试**

`test/test_monitor.cc` 顶部加 `#include "op_info.h"`（第二条用例要读 `kAInfo`），
然后追加：

```cpp
// 现有注释「a_param 刻意省略：恒 0」的前提在 UH 下失效：一条 atomic 的波形不带
// param，就分辨不出它是 ADD 还是 SWAP，而失败时最需要的恰是这个信息。
TEST_F(MonitorTest, WaveformShowsAParamColumn) {
  ChanA a = legal_get(0x1000, 3);
  fire_a(a);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find("a_prm"), std::string::npos) << w;
}

// 名字表曾经有两份（monitor.cc 的 kOpA/kOpD 与 op_info 的 name），残留的
// "?2" "?3" "?5" 就是它漂掉的证据。这条钉住只剩一份。
TEST_F(MonitorTest, WaveformUsesOpInfoNames) {
  ChanA a = legal_get(0x1000, 3);
  fire_a(a);
  const std::string w = mon_->waveform();
  EXPECT_NE(w.find(kAInfo[static_cast<uint8_t>(OpA::Get)].name),
            std::string::npos) << w;
  EXPECT_EQ(w.find("?2"), std::string::npos) << w;
  EXPECT_EQ(w.find("?3"), std::string::npos) << w;
  EXPECT_EQ(w.find("?5"), std::string::npos) << w;
}
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build -j > /dev/null 2>&1 && ./build/tl_tests --gtest_filter='*Waveform*' 2>&1 | tail -8
```
期望：`WaveformShowsAParamColumn` 与 `WaveformUsesOpInfoNames` 均 FAIL。

- [ ] **Step 3: 实现**

`tb/monitor.cc` 的 `waveform()`：**删除** `kOpA[8]` 与 `kOpD[8]` 两个 static 数组，
更新表头与两个 `snprintf` 格式串。表头改为：

```cpp
  std::string s =
      "cycle  a_val a_rdy a_op     a_prm a_src a_addr     a_size a_mask "
      "a_data             | "
      "d_val d_rdy d_op    d_src d_size d_den d_cor d_data\n";
```

A 侧两个分支（`a_param` 插在 `a_op` 与 `a_src` 之间，宽度 `%-5u` / `%-5s`）：

```cpp
    if (b.a_valid) {
      std::snprintf(line, sizeof line,
                    "%6llu   %d     %d   %-8s %-5u %-5u 0x%08llx %-6u 0x%02x   "
                    "0x%016llx | ",
                    static_cast<unsigned long long>(b.cycle), b.a_valid ? 1 : 0,
                    b.a_ready ? 1 : 0,
                    kAInfo[static_cast<uint8_t>(b.a.opcode) & 7].name,
                    static_cast<unsigned>(b.a.param),
                    static_cast<unsigned>(b.a.source),
                    static_cast<unsigned long long>(b.a.address),
                    static_cast<unsigned>(b.a.size),
                    static_cast<unsigned>(b.a.mask),
                    static_cast<unsigned long long>(b.a.data));
    } else {
      std::snprintf(line, sizeof line,
                    "%6llu   0     %d   %-8s %-5s %-5s %-10s %-6s %-6s %-18s | ",
                    static_cast<unsigned long long>(b.cycle),
                    b.a_ready ? 1 : 0, "-", "-", "-", "-", "-", "-", "-");
    }
```

D 侧只把名字来源换掉：

```cpp
                    kDInfo[static_cast<uint8_t>(b.d.opcode) & 7].name,
```

> `& 7` 在**波形**里是正确的：它只是防止越界索引，一个非法 opcode 的显示名字不重要，
> 该 opcode 的违规已由 `check_a` / `check_d` 报出。**合法性判定处绝不能用 `& 7`**，
> 两者的区别就是 Task 5 新增那两条回归守卫在守的东西。这一点必须写进代码注释。

同时更新 `waveform()` 上方那段说明省略哪些列的注释：`a_param` 已不再省略，
把理由改为「UH 下 a_param 携带 ALU 操作码，是失败时最关键的信息之一」；`d_sink`
仍省略（UL/UH don't-care）。

- [ ] **Step 4: 跑测试确认通过，并人眼验一次对齐**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 232`。

```bash
cd /workspace/zq/architecture/tilelink && ./build/tl_tests --gtest_filter='*Waveform*' 2>&1 | grep -A4 'cycle  a_val'
```
**人眼检查：** valid 行与 invalid 行的 `|` 分隔符必须在同一列。对不齐就调格式串宽度——
这份转储的唯一用途就是被人眼扫读。

- [ ] **Step 5: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：232/232 通过。

- [ ] **Step 6: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/monitor.cc test/test_monitor.cc
git commit -m "feat(monitor): 波形加 a_param 列，名字改用 op_info 表

'a_param 刻意省略：恒 0' 的前提在 UH 下失效 —— 一条 atomic 不带 param
就分辨不出 ADD 还是 SWAP，而失败时最需要的恰是这个。

同时删掉 kOpA/kOpD 两张硬编码名字表（里面残留的 ?2/?3/?5 就是重复源
漂掉的证据），改读 kAInfo[].name / kDInfo[].name。波形里的 & 7 是正确的
（仅防越界索引），与合法性判定处必须先挡 op > 7 不同，已加注释区分。

新增 2 条测试钉住 a_prm 列存在与不再出现 ?N。232/232。"
```

---

### Task 7：`StubTb` 与 `TlStubSlave` 的 UH 激励能力

Part 2 的全部负向自检都建立在这些 helper 上。

**Files:**
- Modify: `tb/stub_tb.h`（声明 3 个 helper）
- Modify: `tb/stub_tb.cc`（实现 3 个 helper + `ack_for` 改查表）
- Modify: `tb/stub_slave.cc`（`auto_respond` 的响应 opcode 改查表）
- Test: `test/test_stubs.cc`（新增 5 条）

- [ ] **Step 1: 先写失败的测试**

追加到 `test/test_stubs.cc`（`namespace tl` 内）：

```cpp
// ---- TL-UH：StubTb 的 legal_* helper ----

// 这些 helper 是构造**非法** beat 的前提：一律先建合法的再手工覆写目标字段。
// 直接给 helper 传非法参数会在其内部 active_mask 的 assert 里 abort，
// 根本走不到 monitor。
class StubUhHelperTest : public StubTb {};

TEST_F(StubUhHelperTest, LegalArithHasExactMaskAndParam) {
  build(LinkParams{8, 4, Level::UH});
  const ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD),
                              0x11223344ull, /*src=*/1);
  EXPECT_EQ(a.opcode, OpA::ArithmeticData);
  EXPECT_EQ(a.param,  static_cast<uint8_t>(AriOp::ADD));
  EXPECT_EQ(a.size,   2);
  EXPECT_EQ(a.source, 1u);
  EXPECT_EQ(a.data,   0x11223344ull);
  // Table 22：mask 与 size/address 对应且自然对齐连续 -> 精确等于 active_mask
  EXPECT_EQ(a.mask,   active_mask(p_, 0x1000, 2));
  EXPECT_FALSE(a.corrupt);
}

TEST_F(StubUhHelperTest, LegalLogicHasExactMaskAndParam) {
  build(LinkParams{8, 4, Level::UH});
  const ChanA a = legal_logic(0x1008, 3, static_cast<uint8_t>(LogOp::SWAP),
                              0xDEADBEEFull, /*src=*/2);
  EXPECT_EQ(a.opcode, OpA::LogicalData);
  EXPECT_EQ(a.param,  static_cast<uint8_t>(LogOp::SWAP));
  EXPECT_EQ(a.mask,   active_mask(p_, 0x1008, 3));
  EXPECT_FALSE(a.corrupt);
}

TEST_F(StubUhHelperTest, LegalIntentHasZeroCorruptAndExactMask) {
  build(LinkParams{8, 4, Level::UH});
  const ChanA a = legal_intent(0x1000, 2,
                               static_cast<uint8_t>(HintOp::PrefetchWrite),
                               /*src=*/3);
  EXPECT_EQ(a.opcode, OpA::Intent);
  EXPECT_EQ(a.param,  static_cast<uint8_t>(HintOp::PrefetchWrite));
  EXPECT_EQ(a.mask,   active_mask(p_, 0x1000, 2));
  // Table 26："a_corrupt is Reserved; must be 0"
  EXPECT_FALSE(a.corrupt);
}

TEST_F(StubUhHelperTest, AckForCoversUhPairings) {
  build(LinkParams{8, 4, Level::UH});
  // Table 15/21：Atomic -> AccessAckData，Intent -> HintAck
  EXPECT_EQ(ack_for(legal_arith(0x1000, 2, 4, 0, 0)).opcode,
            OpD::AccessAckData);
  EXPECT_EQ(ack_for(legal_logic(0x1000, 2, 3, 0, 0)).opcode,
            OpD::AccessAckData);
  EXPECT_EQ(ack_for(legal_intent(0x1000, 2, 0, 0)).opcode, OpD::HintAck);
  // UL 的三条不能被改坏
  EXPECT_EQ(ack_for(legal_get(0x1000, 2, 0)).opcode,       OpD::AccessAckData);
  EXPECT_EQ(ack_for(legal_put_full(0x1000, 2, 0, 0)).opcode, OpD::AccessAck);
  EXPECT_EQ(ack_for(legal_put_partial(0x1000, 2, 0x0F, 0)).opcode,
            OpD::AccessAck);
  // size 与 source 必须回声（§6.4 / §7.2.4-5）
  const ChanA a = legal_intent(0x1008, 3, 1, /*src=*/7);
  EXPECT_EQ(ack_for(a).size,   3);
  EXPECT_EQ(ack_for(a).source, 7u);
  EXPECT_EQ(ack_for(a).param,  0);
}
```

再追加两条 stub slave 的自动应答测试。写在 `test/test_stubs.cc` 里既有的
`TEST_F(StubSlaveTest, AutoRespondPairsOpcodesPerTable15)`（第 131 行）**之后**，
沿用同一驱动模式（`StubSlaveTest` 是组合侧，`tick()` 前 A 侧信号必须已就位）：

```cpp
// auto_respond 之前硬编码 `Get ? AccessAckData : AccessAck`，那会把一条 Intent
// 应答成 AccessAck 从而触发 kDPairing —— 而错在 stub，不在被测者。这与
// 「stub_master 手写 valid && ready 打死 StubMasterRealSlaveTb」是同一类事故。
TEST_F(StubSlaveTest, AutoRespondPairsAtomicWithAccessAckData) {
  s_->set_auto_respond(0);
  ChanA a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = static_cast<uint8_t>(AriOp::ADD);
  a.address = 0x1000;
  a.size    = 2;
  a.source  = 5;
  a.data    = 1;
  a.mask    = active_mask(p_, 0x1000, 2);
  a_out_.sig   = a;
  a_out_.valid = true;
  tick();
  ASSERT_TRUE(s_->D.valid);
  EXPECT_EQ(s_->D.sig.opcode, OpD::AccessAckData);  // Table 21
  EXPECT_EQ(s_->D.sig.size,   2);
  EXPECT_EQ(s_->D.sig.source, 5u);
}

TEST_F(StubSlaveTest, AutoRespondPairsIntentWithHintAck) {
  s_->set_auto_respond(0);
  ChanA a;
  a.opcode  = OpA::Intent;
  a.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
  a.address = 0x1008;
  a.size    = 3;
  a.source  = 6;
  a.mask    = active_mask(p_, 0x1008, 3);
  a_out_.sig   = a;
  a_out_.valid = true;
  tick();
  ASSERT_TRUE(s_->D.valid);
  EXPECT_EQ(s_->D.sig.opcode, OpD::HintAck);  // Table 21：Intent -> HintAck
  EXPECT_EQ(s_->D.sig.size,   3);             // Table 28 回声
  EXPECT_EQ(s_->D.sig.source, 6u);
  EXPECT_EQ(s_->D.sig.param,  0);             // Table 28 恒 0
}
```

- [ ] **Step 2: 跑测试确认编译失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build -j 2>&1 | grep -E 'error' | head -5
```
期望：`error: 'legal_arith' was not declared in this scope`（或等价）。

- [ ] **Step 3: `tb/stub_tb.h` 加声明**

在 `StubTb` 的 `legal_put_partial` 声明之后：

```cpp
  // TL-UH。param 用 uint8_t 而非 AriOp/LogOp/HintOp：负向用例要能传越界值
  // （如 ArithmeticData 的 5）来触发 A_PARAM_RANGE，而枚举类型传不进去。
  ChanA legal_arith(uint64_t addr, uint8_t size, uint8_t param, data_t data,
                    uint32_t src = 0) const;
  ChanA legal_logic(uint64_t addr, uint8_t size, uint8_t param, data_t data,
                    uint32_t src = 0) const;
  ChanA legal_intent(uint64_t addr, uint8_t size, uint8_t param,
                     uint32_t src = 0) const;
```

- [ ] **Step 4: `tb/stub_tb.cc` 加实现并改 `ack_for`**

```cpp
ChanA StubTb::legal_arith(uint64_t addr, uint8_t size, uint8_t param,
                          data_t data, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = param;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  // Table 22：a_size / a_address / a_mask 必须相互对应，且 HIGH 位自然对齐
  // 且连续 -> 精确等于 active_mask，与 Get / PutFullData 同规则。
  a.mask    = active_mask(p_, addr, size);
  return a;
}

ChanA StubTb::legal_logic(uint64_t addr, uint8_t size, uint8_t param,
                          data_t data, uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::LogicalData;
  a.param   = param;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.data    = data;
  a.mask    = active_mask(p_, addr, size);   // Table 24，同上
  return a;
}

ChanA StubTb::legal_intent(uint64_t addr, uint8_t size, uint8_t param,
                           uint32_t src) const {
  ChanA a;
  a.opcode  = OpA::Intent;
  a.param   = param;
  a.address = addr;
  a.size    = size;
  a.source  = src;
  a.mask    = active_mask(p_, addr, size);   // Table 26
  // a_data 是 don't-care（Table 26 "Ignored; can be any value"），驱动 0
  // 使波形可复现。a_corrupt 保持默认 false —— Table 26 规定它是保留位。
  a.data    = 0;
  return a;
}

ChanD StubTb::ack_for(const ChanA& a) const {
  ChanD d;
  // Table 15/21 的强制配对从 op_info 表取，不再硬编码。
  // 加了 Atomic 与 Intent 之后，硬编码的 `Get ? AccessAckData : AccessAck`
  // 会把 Intent 应答成 AccessAck 从而触发 kDPairing —— 错在 helper，不在被测者。
  const uint8_t op = static_cast<uint8_t>(a.opcode);
  d.opcode = (op <= 7) ? kAInfo[op].response : OpD::AccessAck;
  d.size   = a.size;     // §7.2.4/5 回声
  d.source = a.source;   // §6.4 回声
  d.param  = 0;          // Table 19/20/28 恒 0
  return d;
}
```

`tb/stub_tb.cc` 顶部加 `#include "op_info.h"`。

- [ ] **Step 5: `tb/stub_slave.cc` 的 `auto_respond` 改查表**

把第 42-47 行替换为：

```cpp
      ChanD r;
      // Table 15/21：配对是唯一的，从 op_info 表取。
      // 硬编码 `Get ? AccessAckData : AccessAck` 会把 Intent 应答成 AccessAck，
      // 于是真 master 被 monitor 判成违反 kDPairing —— 错在 stub，不在被测者。
      const uint8_t aop = static_cast<uint8_t>(A.sig->opcode);
      r.opcode = (aop <= 7) ? kAInfo[aop].response : OpD::AccessAck;
      r.size   = A.sig->size;     // §7.2.4/5 回声
      r.source = A.sig->source;   // §6.4 回声
      r.param  = 0;               // Table 19/20/28 恒 0
```

`tb/stub_slave.cc` 顶部加 `#include "op_info.h"`。

> **不要动同文件的 D 侧逻辑**（第 52-80 行）。那段用 `D.valid && *D.ready` 做同周期
> 握手判定并带着一大段解释，与 monitor 的采样时刻对齐，是刻意的；改成 `has_fired()`
> 会因 master 先 tick 而错开一拍。

- [ ] **Step 6: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 238`（232 + 4 条 `StubUhHelperTest` + 2 条 `StubSlaveTest`）。

- [ ] **Step 7: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：238/238 通过。

- [ ] **Step 8: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/stub_tb.h tb/stub_tb.cc tb/stub_slave.cc test/test_stubs.cc
git commit -m "feat(tb): StubTb 加 legal_arith/legal_logic/legal_intent，配对改查表

Part 2 的全部 UH 负向自检都建立在这三个 helper 上：要构造非法 beat，一律
先建合法的再覆写目标字段——直接传非法参数会在 active_mask 的 assert 里
abort，根本走不到 monitor。param 参数取 uint8_t 而非枚举，否则负向用例
传不进越界值。

StubTb::ack_for 与 TlStubSlave 的 auto_respond 都改从 kAInfo[].response
取配对。硬编码的 'Get ? AccessAckData : AccessAck' 会把 Intent 应答成
AccessAck，于是被测者被判违反 kDPairing——错在 stub。这与 stub_master
手写 valid && ready 打死 StubMasterRealSlaveTb 是同一类事故。

stub_slave 的 D 侧同周期握手逻辑刻意未动。新增 6 条，238/238。"
```

---

## Part 1 完成条件

```bash
cd /workspace/zq/architecture/tilelink
cmake --build build --target check 2>&1 | tail -3
# 期望：100% tests passed, 0 tests failed out of 238

cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
# 期望：238/238
```

至此：类型与 DUT 契约就位、`OpInfo` 表成为唯一真相源、monitor 已表驱动且波形带 `a_param`、
stub 能构造任意 UH 激励。**尚未新增任何 UH 不变式，也尚未有任何依赖 DUT 的用例。**

继续 `docs/superpowers/plans/2026-08-05-tl-uh-atomic-hint-part2.md`。

---

## 附录：as-built 状态与交付后修正

**执行日期：** 2026-08-05。7 个 Task 全部完成，238/238（普通构建与 ASan/UBSan 构建各一遍）。
提交序列 `d68baa6` → `649bf7c`，与 Task 1-7 一一对应。

### 唯一的实质性偏离：Task 5 的 `op > 7` 不用 early return

**计划原文**（Task 5 Step 3/4）在 `check_a` / `check_d` 里写：

```cpp
if (op > 7) { fail(cycle, rule::kAOpcode, "..."); return; }
```

**实际实现**改为顶替一行「该编码不存在」的占位表项，不 return：

```cpp
constexpr AOpInfo kUnrepresentableA{"?", Level::None, false, 0, nullptr, OpD::AccessAck};
const AOpInfo& info = (op <= 7) ? kAInfo[op] : kUnrepresentableA;
```

两条理由：

1. **early return 会跳过 `out_` 记账。** `check_a` 末尾的 `out_[s.source] = ...` 与 `check_d` 末尾的
   `out_.erase(it)` 都在 return 之后。一个 opcode 非法的请求在线上照样占着 source id、照样会被应答——
   不登记会让它的合法响应被误报成 `D_SOURCE_ECHO`，不退休会让该 source 复用时再报一次
   `A_SOURCE_UNIQUE`。`monitor.cc` 另有两处注释（`out_` 覆盖策略、"畸形响应也退休条目"）明确反对
   这种「把一个错误级联成两个」，计划里的 early return 恰好违反了它。
2. 占位行的 `level = None` 让 `level_allows` 必然为假、自动报出 OPCODE 违规，`param_max = 0` 与
   `corrupt_rule = nullptr` 又让后续两项检查的行为与重构前**逐字一致**——这才真正兑现了 Task 5
   标题里的「行为等价重构」。

**连带修正计划里一处事实错误。** Task 5 Step 2 声称两条 `*OpcodeAboveSeven*` 守卫在重构前均应为绿，
实测 `DOpcodeAboveSevenIsReported` 为红：`d_opcode = 9` 同时触发 `kDOpcode` 与 `kDPairing`（9 不是
Get 的强制响应），共 **2** 条而非计划断言的 1 条。该守卫已改为 `ASSERT_GE(nviol(), 1u)` +
`violations()[0]`，与紧邻的 `DetectsIllegalDOpcodeFromHigherConformanceLevel` 同风格——断言"第一条是
D_OPCODE"，不去钉住级联出来的条数。改后重构前后皆绿，Step 2 的把关意图得以保留。

守卫仍然有效：若按 `kAInfo[op & 7]` 索引，opcode 9 会被别名成 PutPartialData 从而不报 `kAOpcode`，
两条测试都会红。

### 其它小差异（无需追认）

- Task 6 Step 2 期望两条波形测试均红，实测只有 `WaveformShowsAParamColumn` 红。
  `WaveformUsesOpInfoNames` 断言输出里不含 `?2/?3/?5`，而重构前的 `kOpA` 只在 opcode 恰为 2/3/5 时
  才打出这些占位名——该用例只 fire 了一条 Get，故重构前就已为绿。它是回归守卫，不影响把关。
- Task 6 的对齐已人眼复核：valid 与 invalid 两种行的 `|` 分隔符同在第 85 列。
- `test/test_types.cc` 无 `namespace tl { }` 包裹（用的是 `using namespace tl;`），6 条新用例直接追加
  在文件末尾的 `#endif // NDEBUG` 之后。
