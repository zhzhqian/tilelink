# TL-UH 第 1 轮实施计划 · Part 2：参考 ALU、scoreboard、UH 用例

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended)
> or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax
> for tracking.

**Goal:** 在 Part 1 的表驱动 monitor 之上补齐参考 ALU、scoreboard 的 atomic/hint 路径、`kAParamRange`
不变式，以及 spec §7.1-7.5 的全部 UH 用例。

**Architecture:** 参考 ALU（`tb/atomic_model.h`）与 `OpInfo` 表一样住在 `tb/`，**DUT 不得共用**——
共用等于让被测者自己出考卷。ALU 的契约是**操作数右对齐到 lane 0**，byte lane 搬运归 scoreboard，
这样宽度截断与符号扩展（本轮最富产 bug 的一块）能脱离协议单独单测。

**Tech Stack:** C++17、CMake ≥ 3.20、GoogleTest（`gtest_discover_tests`，每条 TEST 独立进程）。

**规格出处：** `docs/superpowers/specs/2026-08-05-tl-uh-atomic-hint-design.md`。本计划中的 `§x.y` /
`Table n` 一律指 `tilelink_spec_1.8.1.pdf`。承接
`docs/superpowers/plans/2026-08-05-tl-uh-atomic-hint-part1.md`（Task 1-7，已完成，238/238）。

---

## 分工边界（硬约定，改代码前先确认自己在哪一侧）

| 目录 | 归属 |
|---|---|
| `include/tl/`、`src/` | **用户实现（DUT）**。本计划只在 Task 8 动 `include/tl/types.h` 的两个内联搬运函数，**绝不碰 `src/*.cc`** |
| `tb/`、`test/` | 本计划实现 |

## 两个阶段，测试基线的含义不同

**这一点与 Part 1 不同，先读完再动手。**

| 阶段 | Task | 是否依赖 DUT | 每个 Task 结束时 |
|---|---|---|---|
| **A** | 8-13 | 否 | 测试数只增不减、**失败数恒为 0** |
| **B** | 14-15 | **是** | 新增用例**预期为红**，直到开发者实现 atomic/hint |

阶段 B 是**刻意的测试先行**，与本仓库 TL-UL 那轮（`初始提交：TL-UL testbench（测试先行，DUT 待实现）`
→ `实现 TL-UL DUT：213/213 全绿`）完全同构。**红不是失败，是待交付的规格。**

进入阶段 B 前请记录阶段 A 的绿数（应为 290），之后每次跑测试都按
「290 绿 + N 红，且红的**全部**属 `test_atomic.cc` / `test_hint.cc`」核对。
**任何一条阶段 A 的用例变红都是回归，必须先修。**

## 起始基线

```bash
cd /workspace/zq/architecture/tilelink
cmake -S . -B build && cmake --build build --target check 2>&1 | tail -3
# 期望：100% tests passed, 0 tests failed out of 238
```

## 通用规则（沿用 Part 1）

- 新增 `.cc` 后必须重跑 `cmake -S . -B build`，且用 `cmake --build build --target check` 而非裸 `ctest`
  ——后者会在旧测试清单上假绿并返回 0。
- **每个 Task 的最后一步都要跑 sanitizer 构建。** 本轮尤其重要：`1ull << 64` 是 UB，而 `w = 8, size = 3`
  （整总线宽 atomic）是最常用的一组参数，UBSan 的 `shift-exponent` 是这条的第二道网。
- 比对规则一律用 `violations_contain()` / `has_rule()` 做**文本**比较，不靠指针相等。
- 要构造**非法** beat，先用 `legal_*` helper 建合法的再手工覆写目标字段。直接传非法参数会在
  `active_mask` 的 assert 里 abort，根本走不到 monitor。

---

### Task 8：`Txn::param` 的往返搬运（补 Part 1 Task 2 的遗漏）

**Part 1 Task 2 给 `Txn` 加了 `param`，但没动 `ChanA::from_txn` / `to_txn`——这两个函数不复制
`param`。** 而 `src/master.cc:50` 用 `A.sig.from_txn(tx)` 发请求、`src/slave.cc:99` 用
`A.sig->to_txn()` 收请求，两侧都会把 `param` 丢掉。

后果是**静默给出错误答案**：一条 `push(ArithmeticData, param = ADD)` 会以 `a_param = 0`（`MIN`）上线，
monitor 判它完全合法（0 在 `param_max = 4` 之内），scoreboard 也按 `Txn::param`（正确的 ADD）去比对
——于是失败信息指向 slave 的 ALU，而真正的错误在一个谁都不会去看的搬运函数里。

这是本计划唯一一处改 `include/tl/` 的**行为**。理由：Part 1 加了字段却没让它导通，等于留了一个
必然被踩的坑；而修它是每侧一行。**仍然不碰 `src/*.cc`。**

**Files:**
- Modify: `include/tl/types.h`（`ChanA::to_txn` 与 `ChanA::from_txn` 各加一行）
- Test: `test/test_types.cc`

- [ ] **Step 1: 先写失败的测试**

追加到 `test/test_types.cc` 末尾（该文件用 `using namespace tl;`，**没有** `namespace tl { }` 包裹，
直接追加到文件末尾即可）：

```cpp
// ---- Txn <-> ChanA 的 param 往返 ----

// Part 1 给 Txn 加了 param，但 from_txn / to_txn 当时没跟着改。两侧 DUT
// （src/master.cc 的 from_txn、src/slave.cc 的 to_txn）都走这两个函数，漏一行
// 就意味着每条 atomic 都以 a_param = 0（MIN）上线，且 monitor 判它合法
// ——失败信息会指向 ALU，而错在搬运。
TEST(TypesTest, ChanAFromTxnCarriesParam) {
  Txn t;
  t.opcode  = OpA::ArithmeticData;
  t.param   = static_cast<uint8_t>(AriOp::ADD);
  t.address = 0x1000;
  t.size    = 2;
  t.source  = 3;
  t.data    = 0x11223344ull;
  t.mask    = active_mask(LinkParams{}, 0x1000, 2);

  ChanA a;
  a.from_txn(t);
  EXPECT_EQ(a.param,   static_cast<uint8_t>(AriOp::ADD));
  EXPECT_EQ(a.opcode,  OpA::ArithmeticData);
  EXPECT_EQ(a.size,    2);
  EXPECT_EQ(a.source,  3u);
  EXPECT_EQ(a.address, 0x1000ull);
  EXPECT_EQ(a.data,    0x11223344ull);
}

TEST(TypesTest, ChanAToTxnCarriesParam) {
  ChanA a;
  a.opcode  = OpA::Intent;
  a.param   = static_cast<uint8_t>(HintOp::PrefetchWrite);
  a.address = 0x1008;
  a.size    = 3;
  a.source  = 5;

  const Txn t = a.to_txn();
  EXPECT_EQ(t.param,  static_cast<uint8_t>(HintOp::PrefetchWrite));
  EXPECT_EQ(t.opcode, OpA::Intent);
  EXPECT_EQ(t.size,   3);
  EXPECT_EQ(t.source, 5u);
}
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build -j > /dev/null 2>&1 && \
  ./build/tl_tests --gtest_filter='*CarriesParam*' 2>&1 | tail -6
```
期望：2 条均 FAIL（`a.param` 是 0，不是 4 / 1）。

- [ ] **Step 3: 实现**

`include/tl/types.h` 的 `ChanA::to_txn()`，在 `pkt.corrupt = corrupt;` 之后加一行：

```cpp
    pkt.param = param;   // Part 1 加了字段却漏了这一行；见 test_types.cc 的说明
```

`ChanA::from_txn()`，在 `corrupt = tx.corrupt;` 之后加一行：

```cpp
    param = tx.param;    // 同上。漏了它每条 atomic 都会以 a_param = 0 上线
```

- [ ] **Step 4: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 240`（238 + 2）。

- [ ] **Step 5: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && \
  (cd build-asan && ctest 2>&1 | tail -3)
```
期望：240/240 通过。

- [ ] **Step 6: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add include/tl/types.h test/test_types.cc
git commit -m "fix(types): from_txn / to_txn 补上 param 的搬运

Part 1 Task 2 给 Txn 加了 param，却没动 ChanA 的两个内联搬运函数。
src/master.cc 用 from_txn 发请求、src/slave.cc 用 to_txn 收请求，两侧都会
把 param 丢掉——一条 push(ArithmeticData, ADD) 会以 a_param = 0（MIN）上线。

这个 bug 的恶劣之处在于它静默：monitor 判 param=0 完全合法（在 param_max=4
之内），scoreboard 又按 Txn::param 的正确值比对，于是失败信息指向 slave 的
ALU，而错在一个谁都不会去看的搬运函数。

新增 2 条往返断言，240/240。"
```

---

### Task 9：`tb/atomic_model.{h,cc}` —— 参考 ALU

**Files:**
- Create: `tb/atomic_model.h`
- Create: `tb/atomic_model.cc`
- Create: `test/test_atomic_model.cc`

- [ ] **Step 1: 先写失败的测试 —— `test/test_atomic_model.cc`**

```cpp
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "atomic_model.h"
#include "tl/types.h"

using namespace tl;

namespace {

// 2^size 字节的位宽掩码。**测试自己算一份**，不去复用 atomic_model.cc 里的
// 同名逻辑：参考模型的单测若借用被测者的辅助函数，两边一起错时测试全绿。
data_t wmask(uint8_t size) {
  const uint32_t bits = 8u * (1u << size);
  return (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
}

data_t ari(uint8_t param, uint8_t size, data_t old_val, data_t operand) {
  return atomic_apply(OpA::ArithmeticData, param, size, old_val, operand);
}
data_t lgc(uint8_t param, uint8_t size, data_t old_val, data_t operand) {
  return atomic_apply(OpA::LogicalData, param, size, old_val, operand);
}

}  // namespace

TEST(AtomicModelTest, AddWrapsAtWidth) {
  // size=2 -> 4 字节。0xFFFFFFFF + 1 必须回绕成 0，**不得**进位进高 32 位。
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), 2, 0xFFFFFFFFull, 1ull), 0ull);
  // 再要一条非零回绕，否则"永远返回 0"的实现也能通过上一行
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), 2, 0xFFFFFFFFull, 3ull), 2ull);
}

TEST(AtomicModelTest, AddAllSizes) {
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const data_t wm = wmask(size);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), size, wm, 1ull), 0ull);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), size, 1ull, 2ull), 3ull);
    // wm + wm 模 2^bits == wm - 1；进位不得漏到 2^size 字节以外
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::ADD), size, wm, wm), wm - 1);
  }
}

TEST(AtomicModelTest, MinMaxSigned) {
  // size=2：0x7FFFFFFF 是最大正数，0x80000000 是最小负数。
  const data_t pos = 0x7FFFFFFFull, neg = 0x80000000ull;
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN), 2, pos, neg), neg);
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAX), 2, pos, neg), pos);
  // 交换操作数位置，结论必须不变
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN), 2, neg, pos), neg);
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAX), 2, neg, pos), pos);
}

TEST(AtomicModelTest, MinMaxUnsigned) {
  // **同一对值**，结论与上一条恰好相反：无符号下 0x80000000 更大。
  // 两条并存才能定位错因：拿 64 位无符号比较冒充窄宽有符号比较时，
  // MinMaxSigned 红而本条绿；宽度截断漏了则两条一起红。
  const data_t pos = 0x7FFFFFFFull, neg = 0x80000000ull;
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MINU), 2, pos, neg), pos);
  EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAXU), 2, pos, neg), neg);
}

TEST(AtomicModelTest, MinMaxSignBoundaryPerSize) {
  // 每个 size 的符号位边界：size=0 -> 0x7F/0x80，size=1 -> 0x7FFF/0x8000 …
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const uint32_t bits = 8u * (1u << size);
    const data_t   wm   = wmask(size);
    const data_t   neg  = (bits >= 64) ? (1ull << 63) : (1ull << (bits - 1));
    const data_t   pos  = neg - 1;   // 该宽度下的最大正数
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN),  size, pos, neg), neg);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAX),  size, pos, neg), pos);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MINU), size, pos, neg), pos);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAXU), size, pos, neg), neg);
    // 全 1 即 -1：有符号下比任何数都小，无符号下比任何数都大
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MIN),  size, wm, 0ull), wm);
    EXPECT_EQ(ari(static_cast<uint8_t>(AriOp::MAXU), size, wm, 0ull), wm);
  }
}

TEST(AtomicModelTest, MinMaxEqualOperands) {
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const data_t v = 0x5A5A5A5A5A5A5A5Aull & wmask(size);
    for (AriOp op : {AriOp::MIN, AriOp::MAX, AriOp::MINU, AriOp::MAXU}) {
      SCOPED_TRACE("param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(ari(static_cast<uint8_t>(op), size, v, v), v);
    }
  }
}

TEST(AtomicModelTest, LogicalXorOrAnd) {
  const data_t a = 0xF0F0F0F0F0F0F0F0ull, b = 0xFF00FF00FF00FF00ull;
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const data_t wm = wmask(size);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::XOR), size, a, b), (a ^ b) & wm);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::OR),  size, a, b), (a | b) & wm);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::AND), size, a, b), (a & b) & wm);
    // 全 0 / 全 1 边界
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::OR),  size, 0ull, wm), wm);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::AND), size, wm, 0ull), 0ull);
    EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::XOR), size, wm, wm), 0ull);
  }
}

TEST(AtomicModelTest, SwapIgnoresOldValue) {
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const data_t wm = wmask(size);
    const data_t b  = 0x0123456789ABCDEFull & wm;
    // 三个截然不同的旧值，写回值必须都等于 operand
    for (data_t a : {0ull, wm, 0x5A5A5A5A5A5A5A5Aull & wm}) {
      EXPECT_EQ(lgc(static_cast<uint8_t>(LogOp::SWAP), size, a, b), b);
    }
  }
}

TEST(AtomicModelTest, HighOperandBitsIgnored) {
  // Table 22："Any byte of a_data that is not masked by a_mask is ignored"。
  // 高于 2^size 的输入位不得影响结果 —— 这是**函数自身的性质**，不是调用方的义务。
  for (uint8_t size = 0; size < 3; ++size) {   // size=3 时无"高位"可言
    SCOPED_TRACE("size=" + std::to_string(size));
    const data_t wm   = wmask(size);
    const data_t dirt = ~wm;                   // 全部高位置 1
    const data_t a = 0x12ull & wm, b = 0x34ull & wm;
    for (AriOp op : {AriOp::MIN, AriOp::MAX, AriOp::MINU, AriOp::MAXU,
                     AriOp::ADD}) {
      const uint8_t p = static_cast<uint8_t>(op);
      SCOPED_TRACE("ari param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(ari(p, size, a | dirt, b), ari(p, size, a, b));
      EXPECT_EQ(ari(p, size, a, b | dirt), ari(p, size, a, b));
    }
    for (LogOp op : {LogOp::XOR, LogOp::OR, LogOp::AND, LogOp::SWAP}) {
      const uint8_t p = static_cast<uint8_t>(op);
      SCOPED_TRACE("log param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(lgc(p, size, a | dirt, b), lgc(p, size, a, b));
      EXPECT_EQ(lgc(p, size, a, b | dirt), lgc(p, size, a, b));
    }
  }
}

TEST(AtomicModelTest, ResultHighBytesAreZero) {
  // 右对齐契约：返回值中 >= 2^size 的字节恒 0。scoreboard 会把返回值直接
  // 左移 8*off 写回内存，高位有残留就会污染相邻 byte lane。
  for (uint8_t size = 0; size <= 3; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    const data_t wm = wmask(size);
    const data_t a = 0xFEDCBA9876543210ull & wm;
    const data_t b = 0x0123456789ABCDEFull & wm;
    for (AriOp op : {AriOp::MIN, AriOp::MAX, AriOp::MINU, AriOp::MAXU,
                     AriOp::ADD}) {
      SCOPED_TRACE("ari param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(ari(static_cast<uint8_t>(op), size, a, b) & ~wm, 0ull);
    }
    for (LogOp op : {LogOp::XOR, LogOp::OR, LogOp::AND, LogOp::SWAP}) {
      SCOPED_TRACE("log param=" + std::to_string(static_cast<int>(op)));
      EXPECT_EQ(lgc(static_cast<uint8_t>(op), size, a, b) & ~wm, 0ull);
    }
  }
}

#ifndef NDEBUG
TEST(AtomicModelDeathTest, IllegalParamAborts) {
  // Table 23 只到 4、Table 25 只到 3。越界 param 选择响亮崩掉而非静默返回 0：
  // 静默返回会让一条本该被 monitor 报 A_PARAM_RANGE 的用例在 scoreboard 侧
  // 悄悄"比对通过"，正是本仓库 assert 策略要消灭的静默假绿。
  EXPECT_DEATH(ari(5, 2, 0ull, 0ull), "ArithmeticData");
  EXPECT_DEATH(lgc(4, 2, 0ull, 0ull), "LogicalData");
}
#endif  // NDEBUG
```

- [ ] **Step 2: 跑测试确认编译失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build > /dev/null && \
  cmake --build build -j 2>&1 | grep -E 'error|fatal' | head -3
```
期望：`fatal error: atomic_model.h: No such file or directory`。

- [ ] **Step 3: 创建 `tb/atomic_model.h`**

```cpp
#pragma once

#include "tl/types.h"

namespace tl {

// Atomic 操作的参考 ALU（Table 23 / 25，§8.2.1-2）。
//
// 返回**写回值**。注意响应回给 master 的是**旧值**，不是这个返回值。
//
// 契约：old_val 与 operand 都已**右对齐到 lane 0**，即只有低 2^size 字节有意义、
// 高位为 0；返回值同样右对齐、高位为 0（`ResultHighBytesAreZero` 钉着这条）。
// byte lane 的搬运由调用方（scoreboard）负责。
//
// 这样切分是为了让 ALU 能脱离协议单独单测：宽度截断与符号扩展是本轮最富产 bug
// 的一块（拿 64 位比较代替窄宽比较、进位溢出操作数边界、MIN 与 MINU 在高位为 1
// 时分歧），它必须能被直接钉住，而不是只能透过一整条协议事务间接观察。
//
// **绝不放进 include/tl/。** DUT 与参考模型共用同一个 ALU，等于让被测者自己出
// 考卷 —— ALU 写错了两边一起错，测试全绿。这与「slave 必须自己硬编码 Table 15
// 的配对、不许读 tb/op_info.h」是同一条原则：tb/ 与 src/ 之间的重复是刻意的，
// 它就是验证独立性本身。
//
// size 覆盖 0..3 全范围，尽管本 slave 只在 size >= kMinAtomicSize 时调用它：
// 按宽度截断本来就是一个公式，特判反而更长；而 kMinAtomicSize 是**这个 slave**
// 的属性，不是**这个操作**的属性，参考模型不该被它污染。
//
// op 必须是 ArithmeticData 或 LogicalData，param 必须在该 opcode 的合法范围内，
// 否则 assert 崩掉。
data_t atomic_apply(OpA op, uint8_t param, uint8_t size,
                    data_t old_val, data_t operand);

}  // namespace tl
```

- [ ] **Step 4: 创建 `tb/atomic_model.cc`**

```cpp
#include "atomic_model.h"

#include <cassert>
#include <cstdint>

namespace tl {
namespace {

// 2^size 字节对应的位掩码。
//
// bits == 64 时 (1ull << 64) 是 **UB** —— 移位量必须严格小于被移类型的位宽。
// 这不是理论风险：w = 8 且 size = 3（整总线宽 atomic）是最常用的一组参数。
// 用 ~0ull 特判，而不是靠 unsigned 回绕侥幸。
data_t width_mask(uint8_t size) {
  const uint32_t bits = 8u * (1u << size);
  return (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
}

// 按 2^size 字节宽做符号扩展，供 MIN / MAX 的有符号比较使用。
//
// 用 (v ^ sign) - sign 而不是"左移到顶再算术右移"：后者对负值的行为在 C++17
// 里是实现定义的，而本函数的全部价值就在于窄宽符号语义的精确性。
int64_t sign_extend(data_t v, uint8_t size) {
  const uint32_t bits = 8u * (1u << size);
  if (bits >= 64) return static_cast<int64_t>(v);
  const data_t sign = 1ull << (bits - 1);
  return static_cast<int64_t>((v ^ sign) - sign);
}

}  // namespace

data_t atomic_apply(OpA op, uint8_t param, uint8_t size,
                    data_t old_val, data_t operand) {
  assert(size <= 3 && "size exceeds data_t width; widen data_t first");

  const data_t wm = width_mask(size);
  // 契约要求入参已右对齐且高位为 0，但这里**再截一次**，使
  // "高于 2^size 的输入位不影响结果"（Table 22）成为本函数自身的性质，
  // 而不是调用方的义务。HighOperandBitsIgnored 钉着这条。
  const data_t a = old_val & wm;
  const data_t b = operand & wm;

  if (op == OpA::ArithmeticData) {
    switch (static_cast<AriOp>(param)) {
      case AriOp::MIN:
        return (sign_extend(a, size) <= sign_extend(b, size)) ? a : b;
      case AriOp::MAX:
        return (sign_extend(a, size) >= sign_extend(b, size)) ? a : b;
      case AriOp::MINU: return (a <= b) ? a : b;
      case AriOp::MAXU: return (a >= b) ? a : b;
      case AriOp::ADD:  return (a + b) & wm;   // 模 2^bits 回绕
    }
    assert(false && "a_param out of range for ArithmeticData (Table 23: 0..4)");
    return 0;
  }

  assert(op == OpA::LogicalData &&
         "atomic_apply called with a non-atomic opcode");
  switch (static_cast<LogOp>(param)) {
    case LogOp::XOR:  return (a ^ b) & wm;
    case LogOp::OR:   return (a | b) & wm;
    case LogOp::AND:  return (a & b) & wm;
    case LogOp::SWAP: return b;                // 与旧值无关（Table 25）
  }
  assert(false && "a_param out of range for LogicalData (Table 25: 0..3)");
  return 0;
}

}  // namespace tl
```

- [ ] **Step 5: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build > /dev/null && \
  cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 251`（240 + 11）。

- [ ] **Step 6: sanitizer 构建（本 Task 尤其关键）**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build-asan -DTL_SANITIZE=ON > /dev/null && \
  cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：251/251 通过。**UBSan 的 `shift-exponent` 是 `1ull << 64` 的第二道网**，
`AddAllSizes` 与 `ResultHighBytesAreZero` 都跑 `size = 3`，若 `width_mask` 忘了特判，这里会红。

- [ ] **Step 7: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/atomic_model.h tb/atomic_model.cc test/test_atomic_model.cc
git commit -m "feat(tb): 加 atomic_apply 参考 ALU

契约是操作数右对齐到 lane 0，byte lane 搬运归 scoreboard —— 这样宽度截断与
符号扩展能脱离协议单独单测，而这正是本轮最富产 bug 的一块。

三处刻意设计：
- 住在 tb/ 且 DUT 不得共用。共用等于让被测者自己出考卷，ALU 错了两边一起
  错、测试全绿。与 op_info 表同一条原则。
- width_mask 对 bits == 64 特判：(1ull << 64) 是 UB，而 w=8 size=3 是最常用
  的参数组合，不是理论风险。
- sign_extend 用 (v ^ sign) - sign，不用左移+算术右移 —— 后者对负值在 C++17
  是实现定义的，而本函数的全部价值就是窄宽符号语义的精确性。

11 条单测覆盖全 size × 全 param，含 MIN/MINU 在同一对值上结论相反的对照
（钉住有符号与无符号不可混用）与越界 param 的死亡测试。251/251。"
```

---

### Task 10：`TlScoreboard` 的 atomic 与 hint 路径

**Files:**
- Modify: `tb/scoreboard.cc`（`check()` 加两条分支、`format_diff()` 的标题参数化、denied 的窄 atomic 例外）
- Test: `test/test_scoreboard.cc`（新增 6 条 + `ack()` helper 改查表）

#### 一处 spec 文档没覆盖到的坑，必须一起修

spec §6.3 写明「monitor 绝不能把 `size < kMinAtomicSize` 的 atomic 判成违规」，但**没说 scoreboard**。
而 `scoreboard.cc:90-97` 现有逻辑是：

```cpp
  if (r.denied) {
    if (ranged) { mism_.push_back("... was denied but addr ... is within the slave range"); }
    return;
  }
```

它假设 `denied ⟺ 越界`。加了 `kMinAtomicSize` 之后这个等价关系破了：一条 in-range 但 `size < 2` 的
atomic 被合法地 denied，scoreboard 会记一条**假失配**。后果与 §6.3 描述的完全同构 ——
`test_atomic.cc::SizeBelowMinIsDenied` 是**正向**用例，`TlTb::TearDown()` 会因这条假失配把它判红，
而失败信息指向 slave，实际错的是参考模型。

修法：把窄 atomic 列为 in-range 拒绝的合法例外。scoreboard 读 `TlSlave::kMinAtomicSize` 是正当的
——那个常量之所以是 `public`，正是为了不让这个门槛被散弹式写死（见 Part 1 Task 3 的注释）；
scoreboard 本来就已经知道 slave 的 `base_` / `bytes_`，这是同一类知识。

- [ ] **Step 1: 先写失败的测试 —— 改 `ack()` helper**

`test/test_scoreboard.cc` 顶部加两个 include（在 `#include "scoreboard.h"` 之后）：

```cpp
#include "atomic_model.h"
#include "op_info.h"
#include "tl/slave.h"
```

把 fixture 里的 `ack()`（`test/test_scoreboard.cc:33-42`）整段替换为：

```cpp
  Rsp ack(size_t idx, const Txn& t, data_t data = 0, bool denied = false) {
    Rsp r;
    r.txn_index = idx;
    r.source    = 0;
    // Table 15/21 的强制配对从 op_info 表取。硬编码 `Get ? AckData : Ack` 会把
    // Intent 应答成 AccessAck —— scoreboard 虽然按 Txn::opcode 分派、不读
    // Rsp::opcode，但一个自相矛盾的 Rsp 会让后来读这段代码的人误判 hint 的配对。
    r.opcode    = kAInfo[static_cast<uint8_t>(t.opcode)].response;
    r.size      = t.size;
    r.data      = data;
    r.denied    = denied;
    // §4.4：带数据的响应被 denied 时必须整条标 corrupt；不带数据的恒 0。
    r.corrupt   = denied && kDInfo[static_cast<uint8_t>(r.opcode)].carries_data;
    return r;
  }
```

- [ ] **Step 2: 追加 6 条新用例**

追加到 `test/test_scoreboard.cc` 末尾：

```cpp
// ================= TL-UH：atomic 与 hint =================

TEST_F(ScoreboardTest, AtomicWrongOldValueIsReported) {
  // 未经负向验证的 scoreboard 与未经负向验证的 checker 一样等于没有。
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn t;
  t.opcode  = OpA::ArithmeticData;
  t.param   = static_cast<uint8_t>(AriOp::ADD);
  t.address = 0x1000;
  t.size    = 2;                     // 低 4 字节 -> 旧值 0x44332211
  t.data    = 1;
  const size_t i = submit(t);

  sb_->check(ack(i, t, /*data=*/0xDEADBEEFull));   // 旧值错误
  ASSERT_EQ(nmis(), 1u);
}

TEST_F(ScoreboardTest, AtomicAppliesWriteBack) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = static_cast<uint8_t>(AriOp::ADD);
  a.address = 0x1000;
  a.size    = 2;
  a.data    = 1;
  const size_t ia = submit(a);
  sb_->check(ack(ia, a, /*data=*/0x44332211ull));  // 响应必须是**旧值**
  ASSERT_EQ(nmis(), 0u);

  // 参考内存现在必须是 0x44332212
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 2;
  const size_t ig = submit(g);
  sb_->check(ack(ig, g, /*data=*/0x44332212ull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, AtomicOnlyWritesActiveLanes) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn a;
  a.opcode  = OpA::LogicalData;
  a.param   = static_cast<uint8_t>(LogOp::SWAP);
  a.address = 0x1000;
  a.size    = 2;                     // 只碰 lane 0..3
  a.data    = 0xFFFFFFFFull;
  const size_t ia = submit(a);
  sb_->check(ack(ia, a, /*data=*/0x44332211ull));
  ASSERT_EQ(nmis(), 0u);

  // 高 4 字节必须**逐字节**不变
  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  const uint8_t want[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x66, 0x77, 0x88};
  EXPECT_EQ(std::memcmp(out, want, 8), 0);
}

TEST_F(ScoreboardTest, DeniedAtomicDoesNotWrite) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn a;
  a.opcode  = OpA::ArithmeticData;
  a.param   = static_cast<uint8_t>(AriOp::ADD);
  a.address = kBase + kBytes;        // 越界 -> 合法地被 denied
  a.size    = 2;
  a.data    = 1;
  const size_t ia = submit(a);
  sb_->check(ack(ia, a, /*data=*/0, /*denied=*/true));
  ASSERT_EQ(nmis(), 0u);             // §4.4：被拒不改内存，也不比对数据

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, init, 8), 0);
}

TEST_F(ScoreboardTest, InRangeNarrowAtomicMayBeDenied) {
  // spec 对 atomic 的 a_size 没有下限；kMinAtomicSize 是**这个 slave 实现**的
  // 能力边界，它用 denied 表达"我没处理"（§4.4）。这条链路完全合规，
  // scoreboard **不得**因"in-range 却被拒"记失配。
  //
  // 少了这条例外，test_atomic.cc::SizeBelowMinIsDenied（一条**正向**用例）会被
  // TearDown 判红，且失败信息指向 slave —— 而实际错的是参考模型。这与 spec
  // 文档 §6.3 对 monitor 的要求是同一件事的另一半。
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  for (uint8_t size = 0; size < TlSlave::kMinAtomicSize; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    Txn a;
    a.opcode  = OpA::ArithmeticData;
    a.param   = static_cast<uint8_t>(AriOp::ADD);
    a.address = 0x1000;              // **in range**
    a.size    = size;
    a.data    = 1;
    const size_t ia = submit(a);
    sb_->check(ack(ia, a, /*data=*/0, /*denied=*/true));
  }
  EXPECT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  EXPECT_EQ(std::memcmp(out, init, 8), 0);

  // 对照：in-range 的 **Get** 被拒仍必须记失配，这条例外不能扩大化
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  const size_t ig = submit(g);
  sb_->check(ack(ig, g, /*data=*/0, /*denied=*/true));
  EXPECT_EQ(nmis(), 1u);
}

TEST_F(ScoreboardTest, HintIgnoresGarbageData) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  Txn t;
  t.opcode  = OpA::Intent;
  t.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
  t.address = 0x1000;
  t.size    = 3;
  const size_t i = submit(t);
  // Table 28："d_data is ignored; can be any value"。喂垃圾也**不得**记失配。
  sb_->check(ack(i, t, /*data=*/0xDEADBEEFCAFEBABEull));
  EXPECT_EQ(nmis(), 0u);
}

TEST_F(ScoreboardTest, HintDoesNotWrite) {
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  for (HintOp h : {HintOp::PrefetchRead, HintOp::PrefetchWrite}) {
    SCOPED_TRACE("param=" + std::to_string(static_cast<int>(h)));
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = static_cast<uint8_t>(h);
    t.address = 0x1000;
    t.size    = 3;
    const size_t i = submit(t);
    sb_->check(ack(i, t, /*data=*/0xDEADBEEFCAFEBABEull));
  }
  ASSERT_EQ(nmis(), 0u);

  uint8_t out[8] = {};
  sb_->peek(0x1000, out, 8);
  // §8："they never modify the value of data"
  EXPECT_EQ(std::memcmp(out, init, 8), 0);
}
```

- [ ] **Step 3: 跑测试确认失败**

```bash
cmake --build build -j > /dev/null 2>&1 && \
  ./build/tl_tests --gtest_filter='ScoreboardTest.Atomic*:ScoreboardTest.Hint*:ScoreboardTest.InRange*' 2>&1 | tail -10
```
期望：`AtomicWrongOldValueIsReported`（未比对 -> 不报失配）、`AtomicAppliesWriteBack`（未写回）、
`AtomicOnlyWritesActiveLanes`、`InRangeNarrowAtomicMayBeDenied` 均 FAIL。
`HintIgnoresGarbageData` / `HintDoesNotWrite` 此刻可能已绿（Intent 掉进 Put 分支，`t.mask` 默认 0
所以恰好没写内存）——**它们仍是必须的**，因为实现里的 Intent 早退分支一旦漏写，
一条 `mask != 0` 的 Intent 就会污染内存。

- [ ] **Step 4: 实现 —— `tb/scoreboard.cc`**

顶部加 include：

```cpp
#include "atomic_model.h"
#include "tl/slave.h"
```

`format_diff()` 的标题改为按 opcode 派生（现有调用点无需改动）。把
`scoreboard.cc:47-53` 的 `std::snprintf(hdr, ...)` 替换为：

```cpp
  // 标题按 opcode 派生：一条 atomic 的失配打成 "Get data mismatch" 会把人
  // 引到完全错误的方向上。
  const char* what = (t.opcode == OpA::Get) ? "Get" : "Atomic old-value";
  std::snprintf(hdr, sizeof hdr,
                "%s data mismatch: addr=0x%llx size=%u (%lluB) "
                "active_mask=0x%02x\n",
                what,
                static_cast<unsigned long long>(t.address),
                static_cast<unsigned>(t.size),
                static_cast<unsigned long long>(1ull << t.size),
                static_cast<unsigned>(am));
```

`check()` 里的 denied 分支（`scoreboard.cc:90-97`）替换为：

```cpp
  if (r.denied) {
    // in-range 却被拒通常是 slave 的 bug —— 但有一个合法例外：本 slave 对窄
    // atomic 力不能及，用 denied 表达"我没处理"（§4.4："denied indicates
    // whether an attempted access was processed by the recipient or not"）。
    //
    // spec 对 atomic 的 a_size 没有下限，kMinAtomicSize 是**实现**的能力边界，
    // 不是协议约束。少了这个例外，SizeBelowMinIsDenied 这条**正向**用例会被
    // TearDown 判红，而失败信息指向 slave —— 与 spec 文档 §6.3 要求 monitor
    // 别报它，是同一件事的两半。
    const bool narrow_atomic =
        (t.opcode == OpA::ArithmeticData || t.opcode == OpA::LogicalData) &&
        t.size < TlSlave::kMinAtomicSize;
    if (ranged && !narrow_atomic) {
      mism_.push_back("txn " + std::to_string(r.txn_index) +
                      " was denied but addr=" + hex(t.address) +
                      " is within the slave range");
    }
    return;  // §4.4：被拒操作不得改变内存内容
  }
```

在 `if (!ranged) { ... }` 那一块**之后**、`const mask_t am = ...` 那一行**之前**，插入 Intent 早退：

```cpp
  // Intent 必须在这里早退，赶在任何数据比对与内存写入之前。
  //   * d_data 是 ignored（Table 28）。若让 HintAck 掉进下面比对 AccessAckData
  //     数据的分支，slave 驱动的任意值都会变成**随机假失败** —— 而假失败比假绿
  //     更难查，因为它看起来像 DUT 的锅。
  //   * 内存逐字节不变（§8："they never modify the value of data"）。
  if (t.opcode == OpA::Intent) return;
```

在 `const mask_t am = active_mask(p_, t.address, t.size);` 之后、`if (t.opcode == OpA::Get)` 之前，
插入 atomic 分支：

```cpp
  if (t.opcode == OpA::ArithmeticData || t.opcode == OpA::LogicalData) {
    // byte lane 搬运（§4.5）。ALU 的契约是操作数右对齐到 lane 0，故先把 t.data
    // 与参考内存都右移到 lane 0，算完再左移回去比对。
    const uint32_t off   = static_cast<uint32_t>(t.address & (p_.w - 1));
    const uint32_t bits  = 8u * (1u << t.size);
    // bits == 64 时 (1ull << 64) 是 UB。w=8 且 size=3 是最常用的一组参数，
    // 这不是理论风险 —— atomic_model.cc 里有同一处特判。
    const data_t   wmask = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);

    const data_t operand = (t.data >> (8 * off)) & wmask;
    data_t old_aligned = 0;
    for (uint32_t i = 0; i < (1u << t.size); ++i) {
      old_aligned |=
          static_cast<data_t>(mem_[t.address + i - base_]) << (8 * i);
    }

    // 响应携带的必须是**旧值**（§8.2.1），只比对 active lane（§4.5）。
    const data_t exp = old_aligned << (8 * off);
    data_t lane_bits = 0;
    for (uint32_t i = 0; i < p_.w; ++i) {
      if (am & (1u << i)) lane_bits |= static_cast<data_t>(0xFF) << (8 * i);
    }
    if ((r.data & lane_bits) != (exp & lane_bits)) {
      mism_.push_back(format_diff(t, exp, r.data, am));
    }

    // 写回运算结果，**只改 active lane**。注意 atomic_apply 返回的是写回值，
    // 不是上面那个 exp。
    const data_t nv =
        atomic_apply(t.opcode, t.param, t.size, old_aligned, operand);
    for (uint32_t i = 0; i < (1u << t.size); ++i) {
      mem_[t.address + i - base_] =
          static_cast<uint8_t>((nv >> (8 * i)) & 0xFF);
    }
    return;
  }
```

> **写回值的正确性 scoreboard 自己看不到**（它只有参考内存，没有 slave 内存）。所以
> `test_atomic.cc` 的每条 atomic 用例都必须要么跟一个 `Get`、要么 `slave_->peek()`，
> 两条路径都要有覆盖 —— 见 Task 14。

- [ ] **Step 5: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 258`（251 + 7）。

既有的 `ScoreboardTest` 用例（含 `OutOfRangeAddressWithoutDeniedIsRecorded`、
`UnknownTxnIndexIsRecorded`）必须全部保持绿：`ack()` 的改动只动了 `Rsp::opcode` 与 `Rsp::corrupt`，
而 `check()` 两者都不读，是纯粹的自洽性修正。

- [ ] **Step 6: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && \
  (cd build-asan && ctest 2>&1 | tail -3)
```
期望：258/258 通过。

- [ ] **Step 7: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/scoreboard.cc test/test_scoreboard.cc
git commit -m "feat(tb): scoreboard 支持 atomic 旧值比对/写回与 Intent 早退

atomic：按 active lane 比对**旧值**，写回 atomic_apply() 的结果且只改 active
lane。byte lane 搬运在 scoreboard 侧完成（ALU 的契约是右对齐到 lane 0）。

Intent：显式早退，赶在任何数据比对与内存写入之前。Table 28 的 d_data 是
ignored，若让 HintAck 掉进比对 AccessAckData 的分支会产生随机假失败——
假失败比假绿更难查，因为它看起来像 DUT 的锅。

**修一处 spec 文档没覆盖到的坑**：现有 denied 逻辑假设 denied <=> 越界，而
kMinAtomicSize 让 in-range 的窄 atomic 也能被合法拒绝。不加例外的话
SizeBelowMinIsDenied 这条**正向**用例会被 TearDown 判红、且矛头指向 slave。
这与 spec §6.3 要求 monitor 别报 size < kMinAtomicSize 是同一件事的两半。
例外严格限定在 atomic：in-range 的 Get 被拒仍照报，有对照用例钉住。

format_diff 的标题改按 opcode 派生——atomic 的失配打成 'Get data mismatch'
会把人引到完全错误的方向。新增 7 条（spec §7.4 的 6 条 + 上述缺口的 1 条），258/258。"
```

---

### Task 11：monitor 新增 `kAParamRange`

Part 1 Task 5 把 param 检查改成了查表，但越界一律报 `kAParam`。本 Task 把它拆成两条规则。

**为什么要两条而不是一条：** `param_max == 0` 的消息（`Get` / `Put*`）其 `a_param` 是**保留位**
（Table 16-18 "Reserved; must be 0"）；`param_max > 0` 的消息（`Atomic` / `Intent`）其 `a_param` 是
**有效编码**，越界属于取值超出该命名空间（Table 23/25/27）。Table 出处与语义都不同，合成一条会让
`test_checker.cc` 既有的 `kAParam` 断言与新增的 UH 断言互相无法区分。

**Files:**
- Modify: `tb/rules.h`（加 `kAParamRange`）
- Modify: `tb/monitor.cc`（`check_a` 的 param 分支）
- Test: `test/test_monitor.cc`（新增 2 条）

- [ ] **Step 1: 先写失败的测试**

追加到 `test/test_monitor.cc` 末尾（`MonitorTest` fixture 已提供 `fire_a` / `legal_get` / `nviol()` /
`last()` / `rebuild()`；`rebuild()` 用的是成员 `p_`，所以改 `p_.level` 后再 `rebuild()` 即可切到 UH）：

```cpp
// ---- TL-UH：param 范围 ----

TEST_F(MonitorTest, AtomicAndIntentParamRangeIsDistinctFromReservedParam) {
  p_.level = Level::UH;          // 否则 opcode 2/3/5 先被 A_OPCODE 拦下
  rebuild(WatchdogLimits{});

  // param_max > 0 的消息：越界报 A_PARAM_RANGE。
  // 每条用不同 source，避免 A_SOURCE_UNIQUE 混进来（这些请求都没有响应）。
  ChanA a = legal_get(0x1000, 2, /*src=*/0);
  a.opcode = OpA::ArithmeticData;
  a.param  = 5;                  // Table 23 只到 4
  fire_a(a);
  ASSERT_EQ(nviol(), 1u);
  EXPECT_STREQ(last().rule, rule::kAParamRange);

  ChanA l = legal_get(0x1000, 2, /*src=*/1);
  l.opcode = OpA::LogicalData;
  l.param  = 4;                  // Table 25 只到 3
  fire_a(l);
  ASSERT_EQ(nviol(), 2u);
  EXPECT_STREQ(last().rule, rule::kAParamRange);

  ChanA h = legal_get(0x1000, 2, /*src=*/2);
  h.opcode = OpA::Intent;
  h.param  = 2;                  // Table 27 只到 1
  fire_a(h);
  ASSERT_EQ(nviol(), 3u);
  EXPECT_STREQ(last().rule, rule::kAParamRange);

  // param_max == 0 的消息：仍报 A_PARAM（保留位），**不是** A_PARAM_RANGE。
  // 这一半是本条最重要的部分——它钉住"语义收窄"没有波及既有断言。
  ChanA g = legal_get(0x1000, 2, /*src=*/3);
  g.param = 1;
  fire_a(g);
  ASSERT_EQ(nviol(), 4u);
  EXPECT_STREQ(last().rule, rule::kAParam);
}

TEST_F(MonitorTest, LegalUhParamsAtUpperBoundProduceNoViolation) {
  // 边界值必须合法（**含**上限）：Table 23 的 4、Table 25 的 3、Table 27 的 1。
  // 少了这条，把判据写成 `param >= param_max` 的差一错误不会被发现。
  p_.level = Level::UH;
  rebuild(WatchdogLimits{});

  ChanA a = legal_get(0x1000, 2, /*src=*/0);
  a.opcode = OpA::ArithmeticData;
  a.param  = 4;
  fire_a(a);

  ChanA l = legal_get(0x1000, 2, /*src=*/1);
  l.opcode = OpA::LogicalData;
  l.param  = 3;
  fire_a(l);

  ChanA h = legal_get(0x1000, 2, /*src=*/2);
  h.opcode = OpA::Intent;
  h.param  = 1;
  fire_a(h);

  EXPECT_EQ(nviol(), 0u);
}
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cmake --build build -j 2>&1 | grep -E 'error' | head -3
```
期望：`error: 'kAParamRange' is not a member of 'tl::rule'`。

- [ ] **Step 3: `tb/rules.h` 加常量**

追加到 `namespace rule` 内、`kDCorruptHintAck` 之后：

```cpp
inline constexpr const char* kAParamRange =
    "A_PARAM_RANGE Table 23/25/27: a_param is outside the opcode's parameter "
    "namespace (ArithmeticData 0..4, LogicalData 0..3, Intent 0..1)";
```

- [ ] **Step 4: `tb/monitor.cc` 的 `check_a` 拆分 param 分支**

把 Part 1 留下的那一段：

```cpp
  // param_max == 0 的消息（Get / Put*）报 A_PARAM，与重构前完全一致；
  // Atomic / Intent 的越界 param 目前也复用该常量。
  if (s.param > info.param_max) {
    fail(cycle, rule::kAParam,
         "a_param=" + dec(s.param) + " max=" + dec(info.param_max) +
             " for a_opcode=" + dec(op));
  }
```

替换为：

```cpp
  // 两条规则而非一条：param_max == 0 的消息（Get / Put*）其 a_param 是**保留位**
  // （Table 16-18 "Reserved; must be 0"）；param_max > 0 的消息（Atomic / Intent）
  // 其 a_param 是**有效编码**，越界属于取值超出该命名空间（Table 23/25/27）。
  // Table 出处与语义都不同，合成一条会让既有的 A_PARAM 断言与新增的 UH 断言
  // 互相无法区分。
  //
  // 判据是 `>`（不是 `>=`）：param_max 是**含**上限。
  if (s.param > info.param_max) {
    fail(cycle, info.param_max == 0 ? rule::kAParam : rule::kAParamRange,
         "a_param=" + dec(s.param) + " max=" + dec(info.param_max) +
             " for a_opcode=" + dec(op));
  }
```

- [ ] **Step 5: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 260`（258 + 2）。

`test_monitor.cc::DetectsNonZeroAParam` 与 `test_checker.cc::DetectsNonZeroParam` 这两条既有的
`kAParam` 断言必须仍绿——它们注的是 `Get`，`param_max == 0`，走的还是原来那条规则。

- [ ] **Step 6: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && \
  (cd build-asan && ctest 2>&1 | tail -3)
```
期望：260/260 通过。

- [ ] **Step 7: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/rules.h tb/monitor.cc test/test_monitor.cc
git commit -m "feat(monitor): 新增 A_PARAM_RANGE，与保留位的 A_PARAM 区分开

param_max == 0 的消息（Get / Put*）其 a_param 是保留位（Table 16-18）；
param_max > 0 的消息（Atomic / Intent）其 a_param 是有效编码，越界是取值
超出该命名空间（Table 23/25/27）。Table 出处与语义都不同，合成一条会让
既有的 A_PARAM 断言与新增的 UH 断言互相无法区分。

不变式从 22 条增至 23 条。既有的两处 A_PARAM 断言注的都是 Get，行为不变。
新增 2 条：一条同时钉住三种越界与 Get 保留位走不同规则，一条钉住上限值
本身合法（防 >= 的差一错误）。260/260。"
```

---

### Task 12：`TlTb::validate_txn` 覆盖 param 范围与 level 门控

`push()` 的职责是**在事务进入 DUT 之前挡掉非法参数**，让手误在 fixture 层就带着可读理由退回，
而不是一路走到 monitor 报违规（矛头指向 DUT）或走到 `atomic_apply` 的 assert（整个进程 abort）。

**Files:**
- Modify: `tb/tb.cc`（`validate_txn`）
- Test: `test/test_tb.cc`（新增 3 条）

- [ ] **Step 1: 先写失败的测试**

追加到 `test/test_tb.cc` 末尾（`TbSelfTest` 就是 `TlTb`，`validate_txn` 是 protected 成员，
直接调用即可；沿用既有 `ValidateTxn*` 用例的写法）：

```cpp
// ---- TL-UH：level 门控与 param 范围 ----

TEST_F(TbSelfTest, ValidateTxnRejectsUhOpcodeOnUlLink) {
  build(LinkParams{}, /*latency_n=*/1, /*depth=*/1);   // 默认 level = UL
  std::string why;
  for (OpA op : {OpA::ArithmeticData, OpA::LogicalData, OpA::Intent}) {
    SCOPED_TRACE("opcode=" + std::to_string(static_cast<int>(op)));
    Txn t;
    t.opcode  = op;
    t.address = 0x1000;
    t.size    = 2;
    EXPECT_FALSE(validate_txn(t, &why));
    EXPECT_NE(why.find("level"), std::string::npos) << why;
  }
}

TEST_F(TbSelfTest, ValidateTxnRejectsParamOutsideOpcodeNamespace) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  std::string why;

  // 三个命名空间的上限各不相同（Table 23/25/27）
  const struct { OpA op; uint8_t bad; } cases[] = {
    {OpA::ArithmeticData, 5},
    {OpA::LogicalData,    4},
    {OpA::Intent,         2},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE("opcode=" + std::to_string(static_cast<int>(c.op)));
    Txn t;
    t.opcode  = c.op;
    t.param   = c.bad;
    t.address = 0x1000;
    t.size    = 2;
    EXPECT_FALSE(validate_txn(t, &why));
    EXPECT_NE(why.find("param"), std::string::npos) << why;
  }

  // Get / Put* 的 param 是保留位，非 0 同样要挡
  Txn g;
  g.opcode  = OpA::Get;
  g.param   = 1;
  g.address = 0x1000;
  g.size    = 2;
  EXPECT_FALSE(validate_txn(g, &why));
}

TEST_F(TbSelfTest, ValidateTxnAcceptsLegalUhTransactions) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  std::string why;

  // 全 param × size{2,3} × 合法 offset，含各命名空间的上限值
  for (uint8_t param = 0; param <= 4; ++param) {
    Txn t;
    t.opcode  = OpA::ArithmeticData;
    t.param   = param;
    t.address = 0x1000;
    t.size    = 2;
    EXPECT_TRUE(validate_txn(t, &why)) << "Ari param=" << unsigned(param)
                                       << ": " << why;
  }
  for (uint8_t param = 0; param <= 3; ++param) {
    Txn t;
    t.opcode  = OpA::LogicalData;
    t.param   = param;
    t.address = 0x1008;
    t.size    = 3;
    EXPECT_TRUE(validate_txn(t, &why)) << "Log param=" << unsigned(param)
                                       << ": " << why;
  }
  for (uint8_t param = 0; param <= 1; ++param) {
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = param;
    t.address = 0x1004;
    t.size    = 2;
    EXPECT_TRUE(validate_txn(t, &why)) << "Intent param=" << unsigned(param)
                                       << ": " << why;
  }

  // UL 的三条在 UH 链路上照旧合法
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  EXPECT_TRUE(validate_txn(g, &why)) << why;
}
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build -j > /dev/null 2>&1 && \
  ./build/tl_tests --gtest_filter='TbSelfTest.ValidateTxnRejectsUh*:TbSelfTest.ValidateTxnRejectsParam*' 2>&1 | tail -8
```
期望：2 条均 FAIL（`validate_txn` 目前对 opcode 与 param 一概放行）。
`ValidateTxnAcceptsLegalUhTransactions` 此刻已绿——它是防止新检查过严的对照。

- [ ] **Step 3: 实现 —— `tb/tb.cc` 的 `validate_txn`**

在函数**开头**（`if (t.size > p_.max_size())` 之前）插入：

```cpp
  // opcode 的 level 门控。放在最前面：一个 UL 链路上的 ArithmeticData 若被放行，
  // monitor 会报 A_OPCODE，矛头指向 DUT，而错在调用方。
  //
  // op > 7 必须先挡掉再查表 —— kAInfo 只有 8 项，且 op & 7 会把 9 别名成
  // PutPartialData（与 monitor 里同一条理由）。
  const uint8_t op = static_cast<uint8_t>(t.opcode);
  if (op > 7 || !level_allows(kAInfo[op].level, p_.level)) {
    *why = "opcode=" + std::to_string(op) +
           " 在 level=" + std::to_string(static_cast<uint8_t>(p_.level)) +
           " 的链路上非法（Table 12/13；UH 的 2/3/5 需要 level=1）";
    return false;
  }

  // param 范围。Get / Put* 的 param_max 是 0（保留位，Table 16-18）；
  // Atomic / Intent 各有自己的命名空间上限（Table 23/25/27）。
  //
  // 挡在这里而不是只靠 monitor：一个越界 param 会一路走到 atomic_apply 的
  // assert 并 abort 整个测试进程，丢掉其余用例的结果。
  if (t.param > kAInfo[op].param_max) {
    *why = "param=" + std::to_string(t.param) + " 超过 opcode=" +
           std::to_string(op) + " 的上限 " +
           std::to_string(kAInfo[op].param_max) + "（Table 23/25/27）";
    return false;
  }
```

`tb/tb.cc` 无需新增 include：`tb.h` → `monitor.h` → `op_info.h` 已经把 `kAInfo` 与 `level_allows`
带进来了。

> **副作用（spec §6.6 已记录）：** `validate_txn` 拒绝 UH-on-UL，意味着 master 义务 9 的那个
> `assert` **无法**经由 `TlTb::push()` 触发。Task 14 的 `AtomicOnUlLinkAborts` 因此必须直接
> 构造 `TlMaster` 并调用它的 `push()`，绕开 fixture。

- [ ] **Step 4: 跑测试确认通过**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 263`（260 + 3）。

既有的 4 条 `ValidateTxn*` 必须仍绿。特别注意 `ValidateTxnRejectsSizeGivenInBytes`：它构造的是
`Get`（level UL 合法、param 0），新加的两个检查会放行它，然后照旧落到 size 检查上。

- [ ] **Step 5: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake --build build-asan -j > /dev/null && \
  (cd build-asan && ctest 2>&1 | tail -3)
```
期望：263/263 通过。

- [ ] **Step 6: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add tb/tb.cc test/test_tb.cc
git commit -m "feat(tb): validate_txn 覆盖 level 门控与 param 范围

两个检查都挡在事务进入 DUT 之前：
- UL 链路上的 UH opcode 若被放行，monitor 会报 A_OPCODE，矛头指向 DUT，
  而错在调用方
- 越界 param 会一路走到 atomic_apply 的 assert 并 abort 整个测试进程，
  丢掉其余用例的结果

查表前先挡 op > 7，与 monitor 里同一条理由（op & 7 会把 9 别名成
PutPartialData）。

副作用：master 义务 9 的 assert 从此无法经 TlTb::push() 触发，对应的死亡
测试必须直接构造 TlMaster，绕开 fixture。新增 3 条，263/263。"
```

---

### Task 13：`test/test_uh_checker.cc` —— UH 部分的负向自检

**未经负向验证的 checker 等于没有。** Task 11 新增了 `kAParamRange`，Part 1 新增了
`kACorruptIntent` / `kDCorruptHintAck`，加上 level 门控与三条新配对——这些都必须被证明**真的会报**，
而不是写了个永不触发的分支。

本 Task 是**阶段 A 的最后一个**，全部基于 `StubTb`，不依赖 DUT，结束时应 290/290 全绿。

**Files:**
- Create: `test/test_uh_checker.cc`

- [ ] **Step 1: 写全部 27 条用例**

```cpp
#include <gtest/gtest.h>

#include <string>

#include "stub_tb.h"

using namespace tl;

// UH 负向自检：默认打开 expect_violations_，因为多数用例刻意制造违规。
// 正向对照用例会显式关掉它。
//
// 比对一律走 has_rule()（内部是 violations_contain() 的**文本**比较）。
// 不要写 EXPECT_EQ(last().rule, rule::kX)：rule::kX 是 inline constexpr
// const char*，字面量不保证跨 TU 合并，指针比较会恒空绿（见 CLAUDE.md）。
class UhCheckerTest : public StubTb {
 protected:
  void SetUp() override {
    build(LinkParams{8, 4, Level::UH});
    expect_violations_ = true;
  }

  // 切到 UL 链路重建。level 门控的用例需要它。
  // build() 不动 expect_violations_，故 SetUp 的设置得以保留。
  void rebuild_ul() { build(LinkParams{8, 4, Level::UL}); }

  // 注入一个 A beat 让它完成一次握手，随后撤回（避免下一拍重复 fire）。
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

TEST_F(UhCheckerTest, LegalUhTrafficProducesNoViolations) {
  // 全 param × 三种 UH opcode 走一遍，一条违规都不该有。
  // 缺了这条对照，一个"把所有 UH opcode 都判非法"的实现能让下面 26 条全绿。
  expect_violations_ = false;
  s_->set_auto_respond(1);
  uint32_t src = 0;   // 每条用不同 source（o=4 -> 16 个够用）
  for (uint8_t param = 0; param <= 4; ++param) {   // Table 23
    m_->drive_a(legal_arith(0x1000, 2, param, 0x11223344ull, src++), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  for (uint8_t param = 0; param <= 3; ++param) {   // Table 25
    m_->drive_a(legal_logic(0x1008, 3, param, 0xDEADBEEFull, src++), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  for (uint8_t param = 0; param <= 1; ++param) {   // Table 27
    m_->drive_a(legal_intent(0x1004, 2, param, src++), true);
    run(1);
    m_->drive_a(ChanA{}, false);
    run(3);
  }
  EXPECT_EQ(nviol(), 0u) << report();
}

TEST_F(UhCheckerTest, AtomicWithCorruptIsLegal) {
  // a_corrupt 的规则不对称：Atomic **带数据**，故 corrupt=1 合法（§4.4）；
  // 只有不带数据的 Get / Intent 把它保留为 0。这条对照防止 corrupt 检查
  // 被写成无条件的 `if (s.corrupt)`。
  expect_violations_ = false;
  ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0);
  a.corrupt = true;
  inject_a(a);
  ChanA l = legal_logic(0x1000, 2, static_cast<uint8_t>(LogOp::XOR), 0x22, 1);
  l.corrupt = true;
  inject_a(l);
  EXPECT_EQ(nviol(), 0u) << report();
}

// ================= A 侧：level 门控 =================

TEST_F(UhCheckerTest, UlLinkRejectsArithmeticData) {
  rebuild_ul();
  inject_a(legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0));
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(UhCheckerTest, UlLinkRejectsLogicalData) {
  rebuild_ul();
  inject_a(legal_logic(0x1000, 2, static_cast<uint8_t>(LogOp::SWAP), 0x11, 0));
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(UhCheckerTest, UlLinkRejectsIntent) {
  rebuild_ul();
  inject_a(legal_intent(0x1000, 2,
                        static_cast<uint8_t>(HintOp::PrefetchRead), 0));
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

TEST_F(UhCheckerTest, UhLinkStillRejectsTlcOpcode) {
  // level 门控是 <=，不是"只要不是 None 就放行"。TL-C 在 UH 下仍非法。
  ChanA a = legal_get(0x1000, 2, 0);
  a.opcode = static_cast<OpA>(6);      // AcquireBlock
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAOpcode)) << report();
}

// ================= A 侧：param 范围 =================

TEST_F(UhCheckerTest, ArithmeticParamAboveMaxIsReported) {
  ChanA a = legal_arith(0x1000, 2, /*param=*/5, 0x11, 0);   // Table 23 只到 4
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParamRange)) << report();
}

TEST_F(UhCheckerTest, LogicalParamAboveMaxIsReported) {
  ChanA a = legal_logic(0x1000, 2, /*param=*/4, 0x11, 0);   // Table 25 只到 3
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParamRange)) << report();
}

TEST_F(UhCheckerTest, IntentParamAboveMaxIsReported) {
  ChanA a = legal_intent(0x1000, 2, /*param=*/2, 0);        // Table 27 只到 1
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAParamRange)) << report();
}

// ================= A 侧：corrupt 与 mask =================

TEST_F(UhCheckerTest, IntentWithCorruptIsReported) {
  ChanA a = legal_intent(0x1000, 2,
                         static_cast<uint8_t>(HintOp::PrefetchRead), 0);
  a.corrupt = true;                    // Table 26："Reserved; must be 0"
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kACorruptIntent)) << report();
}

TEST_F(UhCheckerTest, AtomicMaskSubsetIsReported) {
  // 附录 B-i：Table 22 要求 a_size/a_address/a_mask 相互对应且 HIGH 位自然
  // 对齐连续 -> 唯一解就是 active_mask，真子集非法（与 PutPartialData 不同）。
  ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0);
  a.mask = 0x07;                       // active 是 0x0F，少一个 lane
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAMaskExact)) << report();
}

TEST_F(UhCheckerTest, IntentMaskSubsetIsReported) {
  ChanA a = legal_intent(0x1000, 2,
                         static_cast<uint8_t>(HintOp::PrefetchRead), 0);
  a.mask = 0x07;                       // Table 26，同上
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAMaskExact)) << report();
}

TEST_F(UhCheckerTest, AtomicMisalignedAddressIsReported) {
  ChanA a = legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, 0);
  a.address = 0x1002;                  // size=2 需 4 字节对齐（§4.5）
  inject_a(a);
  EXPECT_TRUE(has_rule(rule::kAAddrAlign)) << report();
}

// ================= D 侧：opcode 与 level =================

TEST_F(UhCheckerTest, UlLinkRejectsHintAck) {
  rebuild_ul();
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::HintAck;             // UH 才有的编码
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

TEST_F(UhCheckerTest, UnassignedDOpcodeThreeIsReported) {
  // Table 13：D 通道只有 0,1,2,4,5,6。3 与 7 在**任何**级别都未分配。
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(3);
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

TEST_F(UhCheckerTest, UnassignedDOpcodeSevenIsReported) {
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = static_cast<OpD>(7);
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDOpcode)) << report();
}

// ================= D 侧：Table 15 强制配对 =================

TEST_F(UhCheckerTest, AtomicAnsweredWithAccessAckIsReported) {
  const ChanA a =
      legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;           // Table 21：必须是 AccessAckData
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, AtomicAnsweredWithHintAckIsReported) {
  const ChanA a =
      legal_logic(0x1000, 2, static_cast<uint8_t>(LogOp::OR), 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::HintAck;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, IntentAnsweredWithAccessAckIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAck;           // Table 21：必须是 HintAck
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, IntentAnsweredWithAccessAckDataIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::AccessAckData;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

TEST_F(UhCheckerTest, GetAnsweredWithHintAckIsReported) {
  // 反向也要钉：新增 HintAck 之后，一条 Get 被回 HintAck 同样必须报。
  const ChanA a = legal_get(0x1000, 2, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.opcode = OpD::HintAck;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDPairing)) << report();
}

// ================= D 侧：corrupt / denied / size / param =================

TEST_F(UhCheckerTest, HintAckWithCorruptIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.corrupt = true;                    // Table 28："Reserved; must be 0"
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDCorruptHintAck)) << report();
}

TEST_F(UhCheckerTest, HintAckWithCorruptAndDeniedIsReported) {
  // **denied 不是豁免。** Table 28 的 d_corrupt 恒 0 是无条件的，与
  // AccessAckData 的「denied ⟹ 必须 corrupt」恰好相反。三条 D 消息的
  // corrupt 规则两两不同，这是本轮最值得负向自检的一处。
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = true;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDCorruptHintAck)) << report();
}

TEST_F(UhCheckerTest, AtomicDeniedWithoutCorruptIsReported) {
  // 对照上一条：AccessAckData **带数据**，被 denied 时必须整条标 corrupt
  // （§7.2.5 / §4.4）。
  const ChanA a =
      legal_arith(0x1000, 2, static_cast<uint8_t>(AriOp::ADD), 0x11, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.denied  = true;
  d.corrupt = false;
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDDeniedNeedsCorrupt)) << report();
}

TEST_F(UhCheckerTest, HintAckSizeMismatchIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.size = 3;                          // Table 28：回声 a_size
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDSize)) << report();
}

TEST_F(UhCheckerTest, HintAckWithNonZeroParamIsReported) {
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.param = 1;                         // Table 28：d_param 恒 0
  inject_d(d);
  EXPECT_TRUE(has_rule(rule::kDParam)) << report();
}

TEST_F(UhCheckerTest, HintAckWithGarbageDataAndSinkIsLegal) {
  // Table 28：d_data 与 d_sink 都是 ignored。monitor **不得**因它们报违规。
  // 这条防止有人给 HintAck 加一条"d_data 必须为 0"的臆想规则。
  expect_violations_ = false;
  const ChanA a = legal_intent(0x1000, 2, 0, /*src=*/1);
  inject_a(a);
  ChanD d = ack_for(a);
  d.data = 0xDEADBEEFCAFEBABEull;
  d.sink = 0xFF;
  inject_d(d);
  EXPECT_EQ(nviol(), 0u) << report();
}
```

- [ ] **Step 2: 跑测试确认全部通过**

```bash
cmake -S . -B build > /dev/null && \
  cmake --build build --target check 2>&1 | tail -3
```
期望：`0 tests failed out of 290`（263 + 27）。

**这些用例在实现侧已经就位（Part 1 Task 4-7 + Part 2 Task 11），所以本 Task 是"写测试，一次通过"。**
若有任何一条红，**是 checker 的 bug，不是测试的**——回去修 `monitor.cc`，不要改断言。

特别地：若 `AtomicWithCorruptIsLegal` 或 `HintAckWithGarbageDataAndSinkIsLegal` 红，说明某条规则
被写成了无条件检查；若 `LegalUhTrafficProducesNoViolations` 红，说明 `param_max` 或 level 门控写反了。

- [ ] **Step 3: 确认每条新规则都真的被触发过**

```bash
cd /workspace/zq/architecture/tilelink
./build/tl_tests --gtest_filter='UhCheckerTest.*' 2>&1 | tail -3
grep -c 'TEST_F(UhCheckerTest' test/test_uh_checker.cc   # 期望 27
```

- [ ] **Step 4: sanitizer 构建**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build-asan -DTL_SANITIZE=ON > /dev/null && \
  cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：290/290 通过。

- [ ] **Step 5: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add test/test_uh_checker.cc
git commit -m "test(tb): UH checker 的 27 条负向自检

未经负向验证的 checker 等于没有。本文件证明 level 门控、A_PARAM_RANGE、
A_CORRUPT_INTENT、D_CORRUPT_HINTACK 与三条新配对**真的会报**，而不是写了
个永不触发的分支。

两条正向对照同样关键：
- AtomicWithCorruptIsLegal —— Atomic 带数据，corrupt=1 合法，防止 corrupt
  检查被写成无条件的
- HintAckWithGarbageDataAndSinkIsLegal —— Table 28 的 d_data/d_sink 都是
  ignored，防止臆想规则
- LegalUhTrafficProducesNoViolations —— 全 param 走一遍，防止"把所有 UH
  opcode 都判非法"的实现让其余 26 条全绿

三条 D 消息的 corrupt 规则两两不同（AccessAck 恒 0、AccessAckData 的
denied 蕴含 corrupt、HintAck 恒 0 且 denied 不豁免），各有一条钉住。

阶段 A 完成，290/290。"
```

---

## 阶段 A 完成检查点

```bash
cd /workspace/zq/architecture/tilelink
cmake --build build --target check 2>&1 | tail -3      # 期望 290/290
cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```

**把 290 这个数字记下来。** 从 Task 14 起新增的用例预期为红，核对方式变成
「290 绿 + N 红，且红的全部属 `test_atomic.cc` / `test_hint.cc`」。

---

## 阶段 B：依赖 DUT 的用例（预期为红）

从这里起，新增用例**预期失败**，直到开发者按 `include/tl/master.h` 义务 7-9 与
`include/tl/slave.h` 义务 7-11 实现 atomic 与 hint。这是本仓库既定的测试先行流程。

**红的必须只出现在 `test_atomic.cc` / `test_hint.cc`。** 阶段 A 的 290 条任何一条变红都是回归。

---

### Task 14：`test/test_atomic.cc` —— 协议闭环

**Files:**
- Create: `test/test_atomic.cc`

- [ ] **Step 1: 写 14 条功能用例**

```cpp
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "atomic_model.h"
#include "tb.h"
#include "tl/master.h"

using namespace tl;

namespace {

// 只保留 active lane 的位，其余置零（inactive lane 是 don't-care）。
// 与 test_ops.cc 里的同名函数刻意重复：两个文件各自持有自己的判据，
// 一处写错不会连坐另一处。
data_t mask_lanes(data_t v, uint32_t am) {
  data_t out = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (am & (1u << i)) out |= v & (static_cast<data_t>(0xFF) << (8 * i));
  }
  return out;
}

Txn atomic_txn(OpA op, uint8_t param, uint64_t addr, uint8_t size,
               data_t operand) {
  Txn t;
  t.opcode  = op;
  t.param   = param;
  t.address = addr;
  t.size    = size;
  t.data    = operand;
  return t;
}

}  // namespace

// level = UH 的功能闭环。真 master + 真 slave + monitor + scoreboard。
class AtomicTest : public TlTb {
 protected:
  // 预置 [0x1000, 0x1008) 为 init，slave 与 scoreboard 同步。
  void poke8(uint64_t addr, const uint8_t (&b)[8]) { poke(addr, b, 8); }

  // 直接读 slave 内存 —— scoreboard 只有参考内存，**看不到**写回值的正确性，
  // 所以每条 atomic 用例都必须要么跟一个 Get、要么走这里。
  void expect_slave_bytes(uint64_t addr, const uint8_t (&want)[8]) {
    uint8_t out[8] = {};
    slave_->peek(addr, out, 8);
    EXPECT_EQ(std::memcmp(out, want, 8), 0)
        << "slave 内存与期望不符\n" << waveform();
  }
};

TEST_F(AtomicTest, ArithmeticDataReturnsOldValue) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, /*size=*/2, /*operand=*/1));
  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);   // Table 21
  EXPECT_EQ(r.size,   2);                    // §7.2.5 回声
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);
  // 响应携带的是**旧值**（§8.2.1），只比 active lane
  EXPECT_EQ(mask_lanes(r.data, active_mask(p_, 0x1000, 2)), 0x44332211ull);
}

TEST_F(AtomicTest, ArithmeticDataWritesNewValue) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, 2, 1));
  ASSERT_TRUE(run_until_idle(100));

  // 0x44332211 + 1 = 0x44332212，高 4 字节不动
  const uint8_t want[8] = {0x12, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  expect_slave_bytes(0x1000, want);
}

TEST_F(AtomicTest, LogicalDataReturnsOldValue) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                  0x1000, 2, 0xAABBCCDDull));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);
  EXPECT_EQ(mask_lanes(r.data, active_mask(p_, 0x1000, 2)), 0x44332211ull);

  const uint8_t want[8] = {0xDD, 0xCC, 0xBB, 0xAA, 0x55, 0x66, 0x77, 0x88};
  expect_slave_bytes(0x1000, want);
}

TEST_F(AtomicTest, AllArithParams) {
  // MIN / MAX / MINU / MAXU / ADD × size{2,3} × 全部合法 offset。
  // 每条都用 atomic_apply 独立算一遍期望值 —— slave 与参考 ALU 是两份实现。
  for (uint8_t param = 0; param <= 4; ++param) {
    for (uint8_t size = 2; size <= 3; ++size) {
      for (uint64_t off = 0; off < 8; off += (1ull << size)) {
        SCOPED_TRACE("param=" + std::to_string(param) +
                     " size=" + std::to_string(size) +
                     " off=" + std::to_string(off));
        build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
        const uint8_t init[8] = {0x11, 0x22, 0x33, 0x84,
                                 0x55, 0x66, 0x77, 0x88};
        poke8(0x1000, init);   // 0x84 让高位为 1，MIN 与 MINU 会分歧

        const uint64_t addr = 0x1000 + off;
        const data_t operand = 0x0F0F0F0F0F0F0F0Full;
        push(atomic_txn(OpA::ArithmeticData, param, addr, size, operand));
        ASSERT_TRUE(run_until_idle(100));
        ASSERT_EQ(master_->done().size(), 1u);

        const uint32_t bits = 8u * (1u << size);
        const data_t   wm   = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
        data_t old_aligned = 0;
        for (uint32_t i = 0; i < (1u << size); ++i) {
          old_aligned |= static_cast<data_t>(init[off + i]) << (8 * i);
        }
        const uint32_t am = active_mask(p_, addr, size);
        EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
                  mask_lanes(old_aligned << (8 * off), am));

        const data_t nv = atomic_apply(OpA::ArithmeticData, param, size,
                                       old_aligned, (operand >> (8 * off)) & wm);
        uint8_t want[8];
        std::memcpy(want, init, 8);
        for (uint32_t i = 0; i < (1u << size); ++i) {
          want[off + i] = static_cast<uint8_t>((nv >> (8 * i)) & 0xFF);
        }
        expect_slave_bytes(0x1000, want);
      }
    }
  }
}

TEST_F(AtomicTest, AllLogicalParams) {
  // XOR / OR / AND / SWAP × size{2,3} × 全部合法 offset。
  for (uint8_t param = 0; param <= 3; ++param) {
    for (uint8_t size = 2; size <= 3; ++size) {
      for (uint64_t off = 0; off < 8; off += (1ull << size)) {
        SCOPED_TRACE("param=" + std::to_string(param) +
                     " size=" + std::to_string(size) +
                     " off=" + std::to_string(off));
        build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
        const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44,
                                 0x55, 0x66, 0x77, 0x88};
        poke8(0x1000, init);

        const uint64_t addr = 0x1000 + off;
        const data_t operand = 0xF0F0F0F0F0F0F0F0ull;
        push(atomic_txn(OpA::LogicalData, param, addr, size, operand));
        ASSERT_TRUE(run_until_idle(100));
        ASSERT_EQ(master_->done().size(), 1u);

        const uint32_t bits = 8u * (1u << size);
        const data_t   wm   = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
        data_t old_aligned = 0;
        for (uint32_t i = 0; i < (1u << size); ++i) {
          old_aligned |= static_cast<data_t>(init[off + i]) << (8 * i);
        }
        const uint32_t am = active_mask(p_, addr, size);
        EXPECT_EQ(mask_lanes(master_->done()[0].data, am),
                  mask_lanes(old_aligned << (8 * off), am));

        const data_t nv = atomic_apply(OpA::LogicalData, param, size,
                                       old_aligned, (operand >> (8 * off)) & wm);
        uint8_t want[8];
        std::memcpy(want, init, 8);
        for (uint32_t i = 0; i < (1u << size); ++i) {
          want[off + i] = static_cast<uint8_t>((nv >> (8 * i)) & 0xFF);
        }
        expect_slave_bytes(0x1000, want);
      }
    }
  }
}

TEST_F(AtomicTest, AtomicOnlyTouchesActiveLanes) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);

  // 操作数在**全部** 8 个 lane 上都是 0xFF，但 size=2 @ off=0 只许碰低 4 字节
  push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                  0x1000, /*size=*/2, /*operand=*/~0ull));
  ASSERT_TRUE(run_until_idle(100));

  const uint8_t want[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x66, 0x77, 0x88};
  expect_slave_bytes(0x1000, want);   // 高 4 字节**逐字节**不变
}

TEST_F(AtomicTest, AtomicThenGetSeesNewValue) {
  // §6.5："slaves only send a response message once the effect of the
  // operation is completed" —— 响应发出后的 Get 必须看到新值。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, 3, 0x1234ull));
  ASSERT_TRUE(run_until_idle(100));

  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  push(g);
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 2u);
  EXPECT_EQ(master_->done()[1].data, 0x1234ull);
}

TEST_F(AtomicTest, SizeBelowMinIsDenied) {
  // spec 对 atomic 的 a_size 没有下限；kMinAtomicSize 是**本 slave 实现**的
  // 能力边界，用 denied 表达"我没处理"（§4.4）。这是一条**正向**用例：
  // monitor 与 scoreboard 都**不得**报任何问题。
  for (uint8_t size = 0; size < TlSlave::kMinAtomicSize; ++size) {
    SCOPED_TRACE("size=" + std::to_string(size));
    build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
    const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    poke8(0x1000, init);

    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, size, 1));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(master_->done().size(), 1u);

    const Rsp& r = master_->done()[0];
    // Table 15 的强制配对**无 denied 例外**：仍是 AccessAckData，不得降级
    EXPECT_EQ(r.opcode, OpD::AccessAckData);
    EXPECT_EQ(r.size,   size);          // 仍必须回声
    EXPECT_TRUE(r.denied);
    EXPECT_TRUE(r.corrupt);             // §7.2.5 + §4.4：带数据被拒必须标 corrupt

    expect_slave_bytes(0x1000, init);   // §4.4："nor change its contents"
  }
}

TEST_F(AtomicTest, OutOfRangeIsDenied) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  kBase + kBytes, /*size=*/3, /*operand=*/1));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::AccessAckData);   // **不得**降级成 AccessAck
  EXPECT_EQ(r.size,   3);
  EXPECT_TRUE(r.denied);
  EXPECT_TRUE(r.corrupt);
}

TEST_F(AtomicTest, LatencyParametrized) {
  for (uint32_t n : {0u, 1u, 2u, 5u}) {
    SCOPED_TRACE("latency_n=" + std::to_string(n));
    build(LinkParams{8, 4, Level::UH}, /*latency_n=*/n, /*depth=*/1);
    const uint8_t zero[8] = {};
    poke8(0x1000, zero);

    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, 2, 7));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(master_->done().size(), 1u);

    const Rsp& r = master_->done()[0];
    EXPECT_EQ(r.d_cycle,      r.a_cycle + n);   // 线上事件
    EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);   // D 寄存输入，恒差 1 拍，与 N 无关
  }
}

TEST_F(AtomicTest, MixedWithUlOps) {
  // Get / Put / Atomic 背靠背，多 source 在途。scoreboard 负责全部数据核对。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/4);
  const uint8_t init[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  poke8(0x1000, init);
  poke8(0x1008, init);

  Txn g;
  g.opcode = OpA::Get;      g.address = 0x1000; g.size = 3;
  Txn pf;
  pf.opcode = OpA::PutFullData; pf.address = 0x1008; pf.size = 3;
  pf.data = 0xAABBCCDDEEFF0011ull;
  const Txn a1 = atomic_txn(OpA::ArithmeticData,
                            static_cast<uint8_t>(AriOp::ADD), 0x1000, 2, 1);
  const Txn a2 = atomic_txn(OpA::LogicalData,
                            static_cast<uint8_t>(LogOp::XOR), 0x1004, 2, 0xFF);

  push(g);
  push(a1);
  push(pf);
  push(a2);
  ASSERT_TRUE(run_until_idle(/*budget=*/300));
  EXPECT_EQ(master_->done().size(), 4u);
  // 数据正确性由 scoreboard 在 TearDown 断言；这里只确认全部完成
}

TEST_F(AtomicTest, UnderBackpressure) {
  // 有机背压：latency_n × depth 的组合。TlTb 上没有测试专用旋钮，
  // 背压来自这两个参数本身（见 CLAUDE.md 的 fixture 表）。
  for (uint32_t n : {0u, 1u, 5u}) {
    for (uint32_t d : {1u, 2u, 4u}) {
      SCOPED_TRACE("latency_n=" + std::to_string(n) +
                   " depth=" + std::to_string(d));
      build(LinkParams{8, 4, Level::UH}, n, d);
      const uint8_t zero[8] = {};
      poke8(0x1000, zero);

      for (int i = 0; i < 8; ++i) {
        push(atomic_txn(OpA::ArithmeticData,
                        static_cast<uint8_t>(AriOp::ADD), 0x1000, 2, 1));
      }
      ASSERT_TRUE(run_until_idle(/*budget=*/500));
      ASSERT_EQ(master_->done().size(), 8u);

      uint8_t out[8] = {};
      slave_->peek(0x1000, out, 8);
      EXPECT_EQ(out[0], 8) << waveform();   // 8 次 +1
    }
  }
}

#ifndef NDEBUG
TEST(AtomicDeathTest, PushAtomicOnUlLinkAborts) {
  // master 义务 9：level == UL 时 push 一个 UH opcode 必须 assert 崩掉。
  //
  // **必须绕开 TlTb**：Task 12 之后 validate_txn 会先拒绝 UH-on-UL 并
  // ADD_FAILURE，assert 根本走不到（spec §6.6 已记录这个副作用）。
  //
  // 死亡消息不做精确匹配：master.h 的义务 9 只规定"必须 assert"，没规定
  // 措辞，钉死文本会让一次合理的措辞调整变成假失败。
  LinkParams p;                       // 默认 level = UL
  TlMaster m(p, /*d_buf_depth=*/1);
  Txn t;
  t.opcode  = OpA::ArithmeticData;
  t.param   = static_cast<uint8_t>(AriOp::ADD);
  t.address = 0x1000;
  t.size    = 2;
  t.data    = 1;
  EXPECT_DEATH(m.push(t), "");
}
#endif  // NDEBUG
```

- [ ] **Step 2: 追加 5 条同地址串行化用例（本组是 atomic 语义的核心）**

追加到 `test/test_atomic.cc` 末尾：

```cpp
// ============ 同地址串行化（§6.5）============
//
// §6.5："there are only three visible states"。实现上的含义：效果必须在
// **accept 时**生效，不能推迟到响应发出时 —— 否则两条同地址 ADD 1 会都返回
// 旧值 0、内存终值 1 而非 2。
//
// **这 5 条每一条都必须先断言重叠真的发生了。** 少了那一行，用例在一个从不
// 并发的链路上也会绿：第二条请求在第一条响应之后才发出时，串行化是平凡成立的，
// 测试什么都没证明。这与 EveryK 背压的 offset 默认 0 是同一类陷阱。

TEST_F(AtomicTest, ConcurrentAtomicsSameAddressSerialize) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/2);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  for (int i = 0; i < 2; ++i) {
    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, /*size=*/2, /*operand=*/1));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);

  const Rsp& r0 = master_->done()[0];
  const Rsp& r1 = master_->done()[1];
  ASSERT_LT(r1.a_cycle, r0.d_cycle)
      << "两条请求并未重叠在途，本用例什么都没验证\n" << waveform();

  const uint32_t am = active_mask(p_, 0x1000, 2);
  EXPECT_EQ(mask_lanes(r0.data, am), 0ull) << waveform();
  EXPECT_EQ(mask_lanes(r1.data, am), 1ull) << waveform();   // **不得**也是 0

  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 2) << waveform();
}

TEST_F(AtomicTest, ConcurrentAtomicsChainOfFour) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/3, /*depth=*/4);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  for (int i = 0; i < 4; ++i) {
    push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                    0x1000, 2, 1));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 4u);

  ASSERT_LT(master_->done()[3].a_cycle, master_->done()[0].d_cycle)
      << "四条请求并未重叠在途\n" << waveform();

  const uint32_t am = active_mask(p_, 0x1000, 2);
  for (uint64_t i = 0; i < 4; ++i) {
    SCOPED_TRACE("rsp[" + std::to_string(i) + "]");
    EXPECT_EQ(mask_lanes(master_->done()[i].data, am), i) << waveform();
  }

  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 4) << waveform();
}

TEST_F(AtomicTest, SwapChainSameAddress) {
  // **本组最值钱的一条。** ADD 可交换，顺序错了有时仍巧合正确；SWAP 不可
  // 交换，顺序一错立刻暴露：每条返回的旧值必须恰是上一条写入的值。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/3, /*depth=*/4);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  const data_t vals[4] = {0x11111111ull, 0x22222222ull,
                          0x33333333ull, 0x44444444ull};
  for (data_t v : vals) {
    push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                    0x1000, 2, v));
  }
  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 4u);

  ASSERT_LT(master_->done()[3].a_cycle, master_->done()[0].d_cycle)
      << "四条请求并未重叠在途\n" << waveform();

  const uint32_t am = active_mask(p_, 0x1000, 2);
  EXPECT_EQ(mask_lanes(master_->done()[0].data, am), 0ull)     << waveform();
  EXPECT_EQ(mask_lanes(master_->done()[1].data, am), vals[0])  << waveform();
  EXPECT_EQ(mask_lanes(master_->done()[2].data, am), vals[1])  << waveform();
  EXPECT_EQ(mask_lanes(master_->done()[3].data, am), vals[2])  << waveform();

  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 0x44) << waveform();
  EXPECT_EQ(out[3], 0x44) << waveform();
}

TEST_F(AtomicTest, AtomicThenPutSameAddressInFlight) {
  // atomic 与 PutFullData 同地址重叠在途：按 FIFO 顺序，只允许出现 §6.5 的
  // 三个可见状态 —— 原值、atomic 之后、Put 之后。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/3, /*depth=*/2);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  push(atomic_txn(OpA::ArithmeticData, static_cast<uint8_t>(AriOp::ADD),
                  0x1000, /*size=*/3, /*operand=*/5));
  Txn pf;
  pf.opcode  = OpA::PutFullData;
  pf.address = 0x1000;
  pf.size    = 3;
  pf.data    = 0x99ull;
  push(pf);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);
  ASSERT_LT(master_->done()[1].a_cycle, master_->done()[0].d_cycle)
      << "两条请求并未重叠在途\n" << waveform();

  EXPECT_EQ(master_->done()[0].data, 0ull) << waveform();  // atomic 看到原值
  uint8_t out[8] = {};
  slave_->peek(0x1000, out, 8);
  EXPECT_EQ(out[0], 0x99) << waveform();                   // Put 最后落地
  EXPECT_EQ(out[1], 0x00) << waveform();
}

TEST_F(AtomicTest, AtomicThenGetSameAddressInFlight) {
  // 重叠的 Get 必须返回 atomic **之后**的完整值，不得出现半新半旧的撕裂字节。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/3, /*depth=*/2);
  const uint8_t zero[8] = {};
  poke8(0x1000, zero);

  push(atomic_txn(OpA::LogicalData, static_cast<uint8_t>(LogOp::SWAP),
                  0x1000, /*size=*/3, /*operand=*/0x0102030405060708ull));
  Txn g;
  g.opcode  = OpA::Get;
  g.address = 0x1000;
  g.size    = 3;
  push(g);

  ASSERT_TRUE(run_until_idle(200));
  ASSERT_EQ(master_->done().size(), 2u);
  ASSERT_LT(master_->done()[1].a_cycle, master_->done()[0].d_cycle)
      << "两条请求并未重叠在途\n" << waveform();

  EXPECT_EQ(master_->done()[0].data, 0ull) << waveform();
  EXPECT_EQ(master_->done()[1].data, 0x0102030405060708ull) << waveform();
}
```

- [ ] **Step 3: 加一条 mask 精确性用例（用 `RealMasterStubSlaveTb` 直接看线上信号）**

`TlTb` 上看不到 master 实际驱动的 `a_mask`（monitor 只在违规时才报）。用 stub slave
的 `accepted()` 直接取线上 beat。追加到 `test/test_atomic.cc` 末尾：

```cpp
// 直接检视 master 驱动到线上的 a_mask / a_param。
// TlTb 看不到这些（monitor 只在违规时才发声），而 Table 22/24 要求的是
// **精确相等**而非子集，值得正面钉一次。
class AtomicWireTest : public RealMasterStubSlaveTb {};

TEST_F(AtomicWireTest, AtomicMaskIsExactAndParamIsPassedThrough) {
  build(LinkParams{8, 4, Level::UH});
  s_->set_auto_respond(1);

  size_t n = 0;
  for (uint8_t size = 2; size <= 3; ++size) {
    for (uint64_t off = 0; off < 8; off += (1ull << size)) {
      SCOPED_TRACE("size=" + std::to_string(size) +
                   " off=" + std::to_string(off));
      Txn t;
      t.opcode  = OpA::ArithmeticData;
      t.param   = static_cast<uint8_t>(AriOp::MAXU);
      t.address = 0x1000 + off;
      t.size    = size;
      t.data    = 0x1122334455667788ull;
      m_->push(t);
      ASSERT_TRUE(run_until_idle(100));
      ASSERT_EQ(s_->accepted().size(), ++n);

      const ChanA& a = s_->accepted().back();
      // Table 22：a_size/a_address/a_mask 相互对应且 HIGH 位自然对齐连续
      // -> 唯一解就是 active_mask（附录 B-i）
      EXPECT_EQ(a.mask, active_mask(p_, 0x1000 + off, size));
      EXPECT_EQ(a.param, static_cast<uint8_t>(AriOp::MAXU));
      EXPECT_EQ(a.opcode, OpA::ArithmeticData);
      EXPECT_FALSE(a.corrupt);
    }
  }
}
```

- [ ] **Step 4: 构建并记录红的条数**

```bash
cmake -S . -B build > /dev/null && \
  cmake --build build --target check 2>&1 | tail -20
```

期望：`309` 条总数（290 + 19），其中**红的全部来自 `AtomicTest` / `AtomicDeathTest` /
`AtomicWireTest`**。用下面这条核对没有波及阶段 A：

```bash
cd /workspace/zq/architecture/tilelink/build
ctest 2>&1 | grep -E '^\s+[0-9]+ - ' | grep -v 'Atomic' | head
# 期望：无输出（所有失败项都带 Atomic 前缀）
```

- [ ] **Step 5: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add test/test_atomic.cc
git commit -m "test(uh): atomic 协议闭环 19 条（测试先行，DUT 待实现）

**本次提交起有红是预期的**，与本仓库 TL-UL 那轮的 '测试先行，DUT 待实现'
同构。阶段 A 的 290 条必须保持全绿。

14 条功能 + 5 条同地址串行化 + 1 条线上信号检视。三处刻意设计：

- 每条 atomic 都同时核对**返回旧值**与**写回新值**。scoreboard 只有参考
  内存、看不到 slave 内存，所以写回一律走 slave_->peek()。
- 串行化那 5 条每条都先 ASSERT_LT(rsp[n].a_cycle, rsp[0].d_cycle)。少了它，
  用例在一个从不并发的链路上也会绿——第二条请求在第一条响应之后才发出时，
  串行化平凡成立，测试什么都没证明。
- SwapChainSameAddress 是这组里最值钱的：ADD 可交换、顺序错了有时仍巧合
  正确，SWAP 不可交换，顺序一错立刻暴露。

AllArithParams / AllLogicalParams 用 atomic_apply 独立算期望值——slave 与
参考 ALU 是两份实现，这正是验证独立性。

PushAtomicOnUlLinkAborts 绕开 TlTb 直接构造 TlMaster：validate_txn 会先
拒绝 UH-on-UL，assert 走不到（spec §6.6 已记录）。"
```

---

### Task 15：`test/test_hint.cc`

**Files:**
- Create: `test/test_hint.cc`

- [ ] **Step 1: 写 7 条用例**

```cpp
#include <gtest/gtest.h>

#include <cstring>
#include <string>

#include "tb.h"
#include "tl/master.h"

using namespace tl;

// Hint 的全部语义可以压成一句：**回一个 ack，什么都不做。**
// §8："a hint may always be safely ignored ... though the recipient must
// still send an acknowledgement message"，以及 "they never modify the value
// of data"。下面每条用例都在钉这两半中的一半。
class HintTest : public TlTb {
 protected:
  void poke8(uint64_t addr, const uint8_t (&b)[8]) { poke(addr, b, 8); }

  Txn intent(uint64_t addr, uint8_t size, HintOp op) const {
    Txn t;
    t.opcode  = OpA::Intent;
    t.param   = static_cast<uint8_t>(op);
    t.address = addr;
    t.size    = size;
    // a_data 是 don't-care（Table 26 "Ignored; can be any value"），
    // 驱动 0 使波形可复现。
    t.data    = 0;
    return t;
  }
};

TEST_F(HintTest, IntentReturnsHintAck) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/1);
  push(intent(0x1000, /*size=*/3, HintOp::PrefetchRead));
  ASSERT_TRUE(run_until_idle(/*budget=*/100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::HintAck);   // Table 21
  EXPECT_EQ(r.size,   3);              // Table 28："2^n bytes were hinted about"
  EXPECT_FALSE(r.denied);
  EXPECT_FALSE(r.corrupt);             // Table 28：无条件为 0
}

TEST_F(HintTest, IntentDoesNotModifyMemory) {
  // §8："they never modify the value of data"。两种 intent 各跑一遍，
  // 整段内存**逐字节**比对。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/2);
  const uint8_t init[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  poke8(0x1000, init);
  poke8(0x1008, init);

  push(intent(0x1000, 3, HintOp::PrefetchRead));
  push(intent(0x1008, 3, HintOp::PrefetchWrite));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 2u);

  uint8_t out[16] = {};
  slave_->peek(0x1000, out, 16);
  EXPECT_EQ(std::memcmp(out,     init, 8), 0) << waveform();
  EXPECT_EQ(std::memcmp(out + 8, init, 8), 0) << waveform();
}

TEST_F(HintTest, OutOfRangeIsDenied) {
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/1, /*depth=*/1);
  push(intent(kBase + kBytes, /*size=*/3, HintOp::PrefetchRead));
  ASSERT_TRUE(run_until_idle(100));
  ASSERT_EQ(master_->done().size(), 1u);

  const Rsp& r = master_->done()[0];
  EXPECT_EQ(r.opcode, OpD::HintAck);   // 仍是 HintAck，不得降级
  EXPECT_EQ(r.size,   3);
  EXPECT_TRUE(r.denied);
  // **corrupt 仍必须是 0**（Table 28 无条件），与被拒的 AccessAckData
  // 恰好相反。三条 D 消息的 corrupt 规则两两不同，这是最容易写错的一处。
  EXPECT_FALSE(r.corrupt);
}

// mask 精确性要看 master 驱动到**线上**的 a_mask，而 TlTb 看不到它
// （monitor 只在违规时才发声）。故这条换 RealMasterStubSlaveTb，用 stub
// slave 的 accepted() 直接取线上 beat —— 一个 TEST_F 只能绑一个 fixture，
// 所以它是独立的一个类。
class HintWireTest : public RealMasterStubSlaveTb {};

TEST_F(HintWireTest, IntentMaskIsExactAndCorruptIsZero) {
  build(LinkParams{8, 4, Level::UH});
  s_->set_auto_respond(1);

  size_t n = 0;
  for (uint8_t size = 0; size <= 3; ++size) {
    for (uint64_t off = 0; off < 8; off += (1ull << size)) {
      SCOPED_TRACE("size=" + std::to_string(size) +
                   " off=" + std::to_string(off));
      Txn t;
      t.opcode  = OpA::Intent;
      t.param   = static_cast<uint8_t>(HintOp::PrefetchWrite);
      t.address = 0x1000 + off;
      t.size    = size;
      m_->push(t);
      ASSERT_TRUE(run_until_idle(100));
      ASSERT_EQ(s_->accepted().size(), ++n);

      const ChanA& a = s_->accepted().back();
      EXPECT_EQ(a.mask, active_mask(p_, 0x1000 + off, size));  // Table 26
      EXPECT_EQ(a.param, static_cast<uint8_t>(HintOp::PrefetchWrite));
      EXPECT_FALSE(a.corrupt);   // Table 26："Reserved; must be 0"
    }
  }
}
```

回到 `HintTest`，写完其余用例：

```cpp
TEST_F(HintTest, LatencyParametrized) {
  for (uint32_t n : {0u, 1u, 2u, 5u}) {
    SCOPED_TRACE("latency_n=" + std::to_string(n));
    build(LinkParams{8, 4, Level::UH}, /*latency_n=*/n, /*depth=*/1);
    push(intent(0x1000, 3, HintOp::PrefetchRead));
    ASSERT_TRUE(run_until_idle(100));
    ASSERT_EQ(master_->done().size(), 1u);

    const Rsp& r = master_->done()[0];
    EXPECT_EQ(r.d_cycle,      r.a_cycle + n);   // 线上事件
    EXPECT_EQ(r.retire_cycle, r.d_cycle + 1);   // 恒差 1 拍，与 N 无关
  }
}

TEST_F(HintTest, MixedWithUlOps) {
  // hint 混在正常流量里既不能丢、也不能改数据。
  build(LinkParams{8, 4, Level::UH}, /*latency_n=*/2, /*depth=*/4);
  const uint8_t init[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  poke8(0x1000, init);

  Txn g;
  g.opcode = OpA::Get;  g.address = 0x1000;  g.size = 3;
  Txn pf;
  pf.opcode = OpA::PutFullData;  pf.address = 0x1008;  pf.size = 3;
  pf.data   = 0xAABBCCDDEEFF0011ull;

  push(intent(0x1000, 3, HintOp::PrefetchRead));
  push(g);
  push(intent(0x1008, 3, HintOp::PrefetchWrite));
  push(pf);
  ASSERT_TRUE(run_until_idle(/*budget=*/300));
  ASSERT_EQ(master_->done().size(), 4u);

  EXPECT_EQ(master_->done()[0].opcode, OpD::HintAck);
  EXPECT_EQ(master_->done()[1].opcode, OpD::AccessAckData);
  EXPECT_EQ(master_->done()[2].opcode, OpD::HintAck);
  EXPECT_EQ(master_->done()[3].opcode, OpD::AccessAck);
  // 那条 Get 必须看到 hint **之前**就在的原值 —— hint 不改数据
  EXPECT_EQ(master_->done()[1].data, 0x0807060504030201ull) << waveform();
}

#ifndef NDEBUG
TEST(HintDeathTest, PushIntentOnUlLinkAborts) {
  // master 义务 9。与 PushAtomicOnUlLinkAborts 同理，必须绕开 TlTb：
  // validate_txn 会先拒绝 UH-on-UL，assert 走不到（spec §6.6）。
  LinkParams p;                       // 默认 level = UL
  TlMaster m(p, /*d_buf_depth=*/1);
  Txn t;
  t.opcode  = OpA::Intent;
  t.param   = static_cast<uint8_t>(HintOp::PrefetchRead);
  t.address = 0x1000;
  t.size    = 3;
  EXPECT_DEATH(m.push(t), "");
}
#endif  // NDEBUG
```

- [ ] **Step 2: 构建并核对红的范围**

```bash
cmake -S . -B build > /dev/null && \
  cmake --build build --target check 2>&1 | tail -20
```
期望：总数 `316`（309 + 7），红的全部来自 `AtomicTest` / `AtomicDeathTest` /
`AtomicWireTest` / `HintTest` / `HintWireTest` / `HintDeathTest`。

```bash
cd /workspace/zq/architecture/tilelink/build
ctest 2>&1 | grep -E '^\s+[0-9]+ - ' | grep -vE 'Atomic|Hint'
# 期望：无输出
```

- [ ] **Step 3: 提交**

```bash
cd /workspace/zq/architecture/tilelink
git add test/test_hint.cc
git commit -m "test(uh): Intent / HintAck 7 条（测试先行，DUT 待实现）

Hint 的全部语义压成一句：回一个 ack，什么都不做。每条用例钉这两半中的一半。

最容易写错的是 OutOfRangeIsDenied：HintAck 被 denied 时 d_corrupt **仍必须
是 0**（Table 28 无条件），与被拒的 AccessAckData 恰好相反。三条 D 消息的
corrupt 规则两两不同。

IntentMaskIsExactAndCorruptIsZero 走 RealMasterStubSlaveTb 的 accepted()：
TlTb 看不到线上 a_mask，而 Table 26 要求精确相等（附录 B-i）。

阶段 A 的 290 条保持全绿；红的 26 条全部属 atomic/hint，是待交付的规格。"
```

---

## Part 2 完成条件

```bash
cd /workspace/zq/architecture/tilelink
cmake --build build --target check 2>&1 | tail -5
# 期望：316 条总数，290 绿 + 26 红

cd build && ctest 2>&1 | grep -E '^\s+[0-9]+ - ' | grep -vE 'Atomic|Hint'
# 期望：无输出 —— 红的全部属 atomic/hint

cd /workspace/zq/architecture/tilelink
cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
# 期望：同样 290 绿 + 26 红，且**没有任何 ASan/UBSan 报告**
# （红应当是断言失败，不是内存错误或 shift-exponent）
```

至此 testbench 侧全部就位：

| 交付物 | 状态 |
|---|---|
| 参考 ALU（`tb/atomic_model.h`） | 全 size × 全 param 单测覆盖（11 条） |
| scoreboard 的 atomic / hint 路径 | 7 条负向自检 |
| 23 条不变式（+`kAParamRange`） | 27 条 UH 负向自检 |
| `TlTb::validate_txn` 的 level 与 param 门控 | 3 条 |
| atomic 协议闭环 + 同地址串行化 | 19 条，**待 DUT** |
| Intent / HintAck | 7 条，**待 DUT** |

**下一步交给 DUT 侧**：按 `include/tl/master.h` 义务 7-9 与 `include/tl/slave.h` 义务 7-11
实现 `src/master.cc` / `src/slave.cc`，目标 316/316 全绿。

实现时最容易踩的三条（均已在头文件契约里写明，此处只作索引）：

1. **运算宽度是 `2^a_size` 字节**，不是 64 位。1 字节 ADD 要模 256 回绕，MIN 要按 int8 比较。
   `AllArithParams` 会逐 size 逐 param 抓这个。
2. **效果必须在 accept 时生效**，不能推迟到响应发出时（§6.5）。`SwapChainSameAddress` 专抓这个。
3. **denied 时不得降级 opcode**（Table 15 无 denied 例外），且 `HintAck` 的 `d_corrupt`
   即使 denied 也必须为 0（Table 28），而 `AccessAckData` 恰好相反（§4.4）。

---

## 附录：本计划对 spec 的两处补充

写作本计划时发现 spec 文档 §6.5 / §6.6 有两处没覆盖到的实现后果，均已在对应 Task 里就地修正
并给出理由，此处汇总便于回查：

1. **`ChanA::from_txn` / `to_txn` 不搬运 `param`（Task 8）。** Part 1 加了 `Txn::param` 却没让它导通，
   两侧 DUT 都走这两个函数。后果是静默给出错误答案，且失败信息指向 ALU 而非搬运。

2. **scoreboard 的 denied 逻辑假设 `denied ⟺ 越界`（Task 10）。** `kMinAtomicSize` 让 in-range 的窄
   atomic 也能被合法拒绝。spec §6.3 只写了「monitor 绝不能报它」，漏了 scoreboard 这一半 ——
   不修的话 `SizeBelowMinIsDenied` 这条**正向**用例会被 `TearDown` 判红，矛头指向 slave。

---

## 附录：as-built 状态与交付后修正

**执行日期：** 2026-08-05。Task 8-15 全部完成。提交序列 `88382d6` → `14bae4a`。

### 终态

```
316 条总数：292 绿 + 24 红
阶段 A（Task 8-13）：290 条全绿，普通构建与 ASan/UBSan 构建各一遍
阶段 B（Task 14-15）：26 条新增，24 红 2 绿
非 atomic/hint 的失败项：0（ctest | grep -vE 'Atomic|Hint' 输出为空）
ASan/UBSan 报告：0 —— 红全部是干净的 gtest 断言失败
```

阶段 A 每个 Task 的测试数与计划预测**逐条精确吻合**（240 → 251 → 258 → 260 → 263 → 290），
无需任何纠偏。

### 与计划的唯一偏差：预测 26 红，实际 24 红

`AtomicWireTest.AtomicMaskIsExactAndParamIsPassedThrough` 与
`HintWireTest.IntentMaskIsExactAndCorruptIsZero` **合法为绿**，不是假绿。

原因：这两条只考真 master 的 **A 侧线上行为**，而 master 走的是通用路径 ——

- `src/master.cc:48` 是 `if (tx.opcode != OpA::PutPartialData) tx.mask = make_bit_mask(...)`，
  即除 `PutPartialData` 外**一切** opcode 都按 `active_mask` 算 mask，Atomic 与 Intent
  自动满足 Table 22/24/26 的精确相等要求
- `a_param` 由 `ChanA::from_txn` 透传，Task 8 已补上
- `a_corrupt` 默认 false，满足 Table 26

所以 UH 在 A 侧本就正确，尚未实现的只有 slave 的 atomic/HintAck 与 master 的 UL 门控
assert。这两条现在是**回归守卫**：DUT 实现过程中若有人给 atomic 单独写一条 mask 计算
路径并写错，它们会立刻变红。

> 计划里「26 红」那个数字属于对 DUT 现状的预测，不是规格。核对时应以
> 「阶段 A 的 290 条全绿 + 红的全部带 Atomic/Hint 前缀」为准，这两条判据都成立。

### 执行方式上的一处事故（不影响产物）

Task 14 / 15 原计划各派一个 subagent 并行执行。两者并发在同一个 `build/` 目录上跑
cmake/make 存在冲突隐患；实际发生的是另一回事 —— Task 14 的 subagent 因 API 配额上限
中途终止，文件已写完但**未做任何验证**。该文件随后由主会话逐项验证后才提交
（编译零 warning、失败范围核对、失败原因抽查、sanitizer 全过）。

教训：subagent 交回的产物在它自己没跑完验收步骤时，必须重跑一遍完整验收，不能只看它的
报告。下次并行派发共享构建目录的任务，应让各 agent 用独立的 build 目录，或改为串行。

### 下一步

DUT 侧：按 `include/tl/master.h` 义务 7-9 与 `include/tl/slave.h` 义务 7-11 实现
`src/master.cc` / `src/slave.cc`，目标 316/316 全绿。

当前 24 条红给出的正是待实现清单，其中最典型的一条失败信息（`ArithmeticDataReturnsOldValue`）
已经直接指出了现状：slave 把 `ArithmeticData` 当未知 opcode 回了
`AccessAck{denied=1}`，monitor 随即报 `D_PAIRING`（`d_opcode=0 expected=1 for a_opcode=2`）。
