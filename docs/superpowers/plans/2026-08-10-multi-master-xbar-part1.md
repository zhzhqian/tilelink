# 多 master + Crossbar 实施计划 · Part 1：DUT 契约、tb 基础设施与全绿用例

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended)
> or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax
> for tracking.

**Goal:** 按 `docs/superpowers/specs/2026-08-10-multi-master-xbar-design.md` 交付多 master 基础设施：
`TlXbar` 的完整声明与 TODO 骨架、`TlXbarChecker`（11 条跨 link 不变式）、注入式 `TlStubXbar`、
scoreboard 的多 master 化、三个新 fixture，以及全部**不依赖 xbar DUT** 的用例。

**Architecture:** 拓扑扩展为 N master → 1 `TlXbar` → 1 `TlSlave`。tick 顺序固定为
`master[0..N-1] → xbar → slave → monitors → checker`。xbar 上游是 slave 角色、下游是 master 角色，
义务表是两套现成义务的拼接（spec §3.4）。checker 与 stub_xbar 只住在 `tb/`；checker 的映射公式
是自己那份（spec §6.1，不得复用 DUT 的 private 版本）。

**Tech Stack:** C++17、CMake ≥ 3.20、GoogleTest（`gtest_discover_tests`，每条 TEST 独立进程）。

**规格出处：** `docs/superpowers/specs/2026-08-10-multi-master-xbar-design.md`（下文简称 spec）。
本计划中的 `§x.y` / `Table n` 一律指 `tilelink_spec_1.8.1.pdf`；`spec §x.y` 指上面那份设计文档。

---

## 分工边界（硬约定，改代码前先确认自己在哪一侧）

| 目录 | 归属 |
|---|---|
| `include/tl/`、`src/` | **开发者实现（DUT）**。本计划只新增 `include/tl/xbar.h`（声明 + 12 条义务注释）与 `src/xbar.cc`（TODO 骨架），**不改** master/slave/types/port |
| `tb/`、`test/` | 本计划实现 |

## 起始基线（每个 Task 结束都要对齐）

```bash
cd /workspace/zq/architecture/tilelink
cmake -S . -B build && cmake --build build --target check 2>&1 | tail -3
# 期望：100% tests passed, 0 tests failed out of 316
```

Part 1 的**每一个 Task 结束时测试总数只增不减、失败数恒为 0**。Part 1 不引入任何依赖 xbar DUT
行为的用例（`src/xbar.cc` 是空骨架，任何经过它的功能路径都会红，这不是本 Part 的内容）。

## 通用规则

- 新增 `.cc` 后必须重跑 `cmake -S . -B build`（`file(GLOB CONFIGURE_DEPENDS)` 通常自动，没生效就手动），
  且用 `cmake --build build --target check` 而非裸 `ctest`——后者会在旧测试清单上假绿并返回 0。
- **每个 Task 的最后一步都要跑 sanitizer 构建。** 本轮尤其重要：多 link 的互指裸指针比单 link
  更容易悬空（spec §4.1 的端口容器陷阱），已有三次 ASan-only 事故先例。
- 比对规则一律用 `violations_contain()` 做**文本**比较，不靠指针相等。
- 新增同型相邻字段一律**追加到末尾**（`WatchdogLimits` / `MultiTbConfig` 都属于这一类）。

---

### Task 1：`include/tl/xbar.h` 声明 + `src/xbar.cc` TODO 骨架

交付形态按 spec §1：完整声明 + 12 条实现义务注释；`src/xbar.cc` 可编译可链接但无转发行为。
骨架的取舍与前两轮 `master.cc` 骨架相同：**结构性、无行为自由度的部分实现**（构造断言、
端口容器、`ceil_log2`、映射公式——它们被义务 9 钉死，没有实现自由度），**行为部分留 TODO**
（`tick()` 空转、`idle()` 按无状态返回 true）。

**Files:**
- Create: `include/tl/xbar.h`
- Create: `src/xbar.cc`

- [x] **Step 1: 写 `include/tl/xbar.h`**

要点（完整文本见实现；这里是 load-bearing 的部分）：

```cpp
#pragma once
#include <cstdint>
#include <vector>
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 类注释：tick 契约（spec §3.4 表）、D 方向 +1 硬下界与 A 方向 +1 实现约定（spec §3.6）、
// 12 条实现义务逐条列出（spec §4.2 原文搬入，含义务 8b 的「实现约定而非 spec 要求」声明）。
class TlXbar {
 public:
  // up   —— 全部上游 link 共用的参数
  // down —— 下游 link 的参数；要求 down.o >= up.o + ceil_log2(n_masters)
  // a_buf_depth / d_buf_depth —— 下游方向的 A 输出缓冲与 D 输入缓冲深度，均 >= 1
  TlXbar(const LinkParams& up, const LinkParams& down, uint32_t n_masters,
         uint32_t a_buf_depth = 1, uint32_t d_buf_depth = 1);

  InPort<ChanA>&  up_a(uint32_t i);
  OutPort<ChanD>& up_d(uint32_t i);
  OutPort<ChanA> A;   // 下游发 A
  InPort<ChanD>  D;   // 下游收 D

  uint32_t n_masters() const;
  bool idle() const;   // A/D 缓冲皆空 && 无在途下游请求
  void tick();
  static uint32_t ceil_log2(uint32_t v);

 private:
  // 重映射公式。私有：testbench 侧的 checker 必须自己实现一份，不得调用这里（spec §6.1）。
  uint32_t map_source(uint32_t link_id, uint32_t up_source) const;
  uint32_t unmap_link(uint32_t down_source) const;
  uint32_t unmap_source(uint32_t down_source) const;

  LinkParams up_, down_;
  uint32_t n_masters_, a_buf_depth_, d_buf_depth_;
  // 端口容器在构造时一次性定尺寸，此后绝不 resize/push_back（spec §4.1 悬空陷阱）。
  std::vector<InPort<ChanA>>  up_a_;
  std::vector<OutPort<ChanD>> up_d_;
};
```

12 条义务注释从 spec §4.2 逐条搬入，一条不少；义务 8b 必须与纯 spec 下界（+1）并列写明
「这是实现约定，不是协议要求」。类注释还要写清 spec §3.5 的 skid buffer 论证结论
（`d_buf_depth >= 1` 是强制的，不是优化）。

- [x] **Step 2: 写 `src/xbar.cc` 骨架**

```cpp
// 构造：五条断言（n_masters >= 1、down.o >= up.o + ceil_log2(N)、down.w == up.w、
// down.level == up.level、两个 depth >= 1）+ up_a_/up_d_ resize 到 N。
// ceil_log2 / map_source / unmap_*：纯函数，直接实现（无行为自由度）。
// up_a/up_d/n_masters：访问器。
// idle()：骨架恒 true（无状态）——与 master.cc 骨架同理：让 run_until_idle 立即返回，
//         测试在「没有响应」上失败，比超时报死锁更贴近真相。
// tick()：空转 TODO。头注释写明：依赖它的集成测试（test/test_multi_*.cc）因此全部失败，
//         这是 TDD 的预期状态。
```

注意 `-Wconversion`：映射公式里的移位用 `uint32_t` 一路算完再返回，不要混入 `int`。

- [x] **Step 3: 构建并验证 316 全绿**

```bash
cd /workspace/zq/architecture/tilelink && cmake -S . -B build && cmake --build build --target check 2>&1 | tail -3
```
期望：`100% tests passed, 0 tests failed out of 316`。xbar.cc 进了 `tl` 库但无人引用，
测试数不变。

- [x] **Step 4: sanitizer 构建**

```bash
cmake -S . -B build-asan -DTL_SANITIZE=ON > /dev/null && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
```
期望：316/316。

- [x] **Step 5: 提交**

```bash
git add include/tl/xbar.h src/xbar.cc
git commit -m "feat(xbar): TlXbar 声明 + 12 条实现义务，src 留 TODO 骨架（测试先行）"
```

---

### Task 2：`rules.h` 追加 11 条规则 + `WatchdogLimits` 追加 3 字段 + monitor 的 `a_stall_limit == 0` 哨兵

三件事同源，放一个 Task。规则文本沿用「稳定短 id 开头」约定；字段追加到末尾；monitor 的
唯一改动是 spec §5.4 的哨兵——上游 monitor 看不见下游，`A_STALL` 的豁免判据在那里必然误报，
`a_stall_limit = 0` 表示禁用，由 `XBAR_A_STALL` 接管。

**Files:**
- Modify: `tb/rules.h`（追加 11 条到 `namespace rule` 末尾）
- Modify: `tb/monitor.h`（`WatchdogLimits` 追加 3 字段；`a_stall_limit` 注释补「0 = 禁用」）
- Modify: `tb/monitor.cc`（一行哨兵）
- Test: `test/test_monitor.cc`（+1）

- [x] **Step 1: `tb/rules.h` 追加**

```cpp
// ---- 多 master / xbar 新增（spec §5.2）----
inline constexpr const char* kXbarAPayload =
    "XBAR_A_PAYLOAD implementation convention: downstream A beat must equal "
    "the corresponding upstream A beat field-by-field except a_source";
inline constexpr const char* kXbarASourceMap =
    "XBAR_A_SOURCE_MAP implementation convention: down_source must equal "
    "(link_id << up.o) | up_source";
inline constexpr const char* kXbarANoInvent =
    "XBAR_A_NO_INVENT §5.1: every downstream A handshake must correspond to "
    "an upstream beat already handed over and not yet forwarded";
inline constexpr const char* kXbarANoDrop =
    "XBAR_A_NO_DROP §5 rule 2: an upstream A beat handed over to the xbar "
    "must appear on the downstream link within a bounded number of cycles";
inline constexpr const char* kXbarAStall =
    "XBAR_A_STALL §5 rule 3i / §5.2: while the downstream link has no "
    "unanswered request, the xbar must not keep rejecting a presented A beat";
inline constexpr const char* kXbarDRoute =
    "XBAR_D_ROUTE §6.4 + implementation convention: a downstream D beat must "
    "be forwarded to the upstream link d_source >> up.o";
inline constexpr const char* kXbarDPayload =
    "XBAR_D_PAYLOAD implementation convention: upstream D beat must equal the "
    "corresponding downstream D beat field-by-field except d_source";
inline constexpr const char* kXbarDSourceUnmap =
    "XBAR_D_SOURCE_UNMAP implementation convention: upstream d_source must "
    "equal down_d_source & ((1 << up.o) - 1)";
inline constexpr const char* kXbarDNoInvent =
    "XBAR_D_NO_INVENT §5.1: every upstream D beat must correspond to a "
    "downstream D handshake";
inline constexpr const char* kXbarDNoDrop =
    "XBAR_D_NO_DROP §5 rule 2: a downstream D beat handed over to the xbar "
    "must appear on the upstream link within a bounded number of cycles";
inline constexpr const char* kXbarLatencyMin =
    "XBAR_LATENCY_MIN obligation 8b + port protocol (spec §3.6): upstream "
    "d_cycle >= upstream a_cycle + 2 (pure-spec lower bound is +1; the "
    "registered-A convention makes it +2)";
```

- [x] **Step 2: `tb/monitor.h` `WatchdogLimits` 末尾追加**

```cpp
  // ---- xbar checker 用（多 master 轮新增，追加到末尾）----
  // A beat 从上游握手到出现在下游的周期上限。默认取宽：N=4 + slave depth=1 时
  // 队尾 beat 合法地等很久；具体用例可自行收紧。
  uint64_t xbar_a_forward_limit = 512;
  uint64_t xbar_d_forward_limit = 512;
  // 义务 11（下游无未答复请求时不得持续拒 A）的容忍周期数。
  uint64_t xbar_a_stall_limit = 256;
```

同时给 `a_stall_limit` 的注释补一句：**`0` 表示禁用该检测**——挂在 xbar 上游 link 时使用
（spec §5.4：上游 monitor 看不见下游，豁免判据会误报）。

- [x] **Step 3: `tb/monitor.cc` 哨兵**

`sample()` 里 A_STALL 段的外层条件加一个前置合取项：

```cpp
  // a_stall_limit == 0 是禁用哨兵（spec §5.4）：xbar 上游 link 的 monitor 用。
  if (w_.a_stall_limit != 0 && a_->valid && !*a_->ready && out_.empty()) {
```

其余分支一字不动。默认值 64 不变 ⟹ 316 条现有用例零影响。

- [x] **Step 4: `test/test_monitor.cc` +1：`AStallCheckDisabledWhenLimitZero`**

用 `StubTb`：`build(p, w)` 传 `w.a_stall_limit = 0`，stub slave 的 a_ready 置 `Never`，
stub master 持续 drive 一个合法 Get（valid 恒高），跑 200 周期——远超默认门槛 64——断言
`!has_rule(rule::kAStall)`。对照相：同场景默认 `w` 必须报出 `kAStall`（若现有用例已覆盖
正向，此相可省；先 grep 确认）。

- [x] **Step 5: 构建验证 317 全绿 + sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 317/317
# sanitizer 同 Task 1 Step 4
git add tb/rules.h tb/monitor.h tb/monitor.cc test/test_monitor.cc
git commit -m "feat(tb): xbar 11 条规则常量、WatchdogLimits 追加 3 字段、a_stall_limit=0 禁用哨兵"
```

---

### Task 3：`TlScoreboard` 多 master 化（spec §7）

两族路径：旧 `expect/check`（retire 时求值，316 条用例在用）与新 `apply/check(master_id, ...)`
（**下游 A 握手时**求值 + 应用副作用，retire 时只比对）。两族不得在同一实例混用，首次调用锁定。

**Files:**
- Modify: `tb/scoreboard.h` / `tb/scoreboard.cc`
- Test: `test/test_scoreboard.cc`（+4）

- [x] **Step 1: `scoreboard.h` 接口追加**

```cpp
  // ---- 多 master 路径（spec §7）：串行化点是下游 A 握手，不是 retire ----
  // apply()：下游 A 握手成立那一周期调用。按参考内存求值、应用写副作用、存期望。
  // check(master_id, rsp)：retire 时调用，只比对实际响应与已存期望。
  // 与旧族（expect/check）互斥：构造后首次调用哪一族就锁定，另一族 assert。
  void apply(uint32_t master_id, size_t txn_index, const Txn& t);
  void check(uint32_t master_id, const Rsp& r);
```

内部追加：

```cpp
 private:
  static uint64_t mm_key(uint32_t master_id, size_t txn_index) {
    return (static_cast<uint64_t>(master_id) << 32) | txn_index;
  }
  struct Applied {
    Txn    t;
    data_t exp_data = 0;       // Get/atomic 在 apply 时刻的期望返回数据（active lane 已就位）
    bool   expect_denied = false;
    bool   data_meaningful = false;  // Get / in-range atomic 且非 denied
  };
  std::unordered_map<uint64_t, Applied> applied_;
  enum class Path { kUnset, kLegacy, kAcceptOrder } path_ = Path::kUnset;
```

- [x] **Step 2: `scoreboard.cc` 实现**

把现有 `check(const Rsp&)` 的求值逻辑拆成可复用的私有 helper，两族共用同一份语义：

- `apply()`：`assert(path_ != Path::kLegacy)`；`path_ = kAcceptOrder`。
  按现有 check() 的分支顺序求值：
  - `!ranged` → `expect_denied = true`，不动内存（含 narrow atomic 例外判定——与现有
    check() 的 `narrow_atomic` 分支同一套判据，ranged 且 narrow 也 `expect_denied = true`）。
  - ranged 且非 denied：Intent → 不动内存、`data_meaningful = false`；Get → 读 active lane
    存 `exp_data`、`data_meaningful = true`；atomic → 存旧值为 `exp_data`、`data_meaningful = true`、
    **应用写回**；Put → **应用写入**、`data_meaningful = false`。
  - 存入 `applied_[mm_key(...)]`。
- `check(uint32_t, const Rsp&)`：`assert(path_ != Path::kLegacy)`；查 key，缺失记 mismatch
  （带 master_id）。比对：
  - `r.denied && !expect_denied` → mismatch「in-range/可处理却被拒」；
  - `!r.denied && expect_denied` → mismatch「应拒未拒」;
  - `data_meaningful && !r.denied` → active lane 比对 `r.data` vs `exp_data`，失配用现有
    `format_diff`。
  - **不应用任何内存副作用**（apply 时已做）。erase 条目。
- 旧 `expect()` / `check(const Rsp&)` 开头各加 `assert(path_ != Path::kAcceptOrder)` 并置
  `path_ = kLegacy`。旧 check() 的求值/写入/比对保持原样（含其内部注释），只是现在它属于
  「legacy 族」。

关键点：apply 路径下 Get 的期望数据在 **apply 时刻**冻结——之后同地址被别的 master 改写
不影响它，这正是 spec §7.2 要求的串行化语义。

- [x] **Step 3: `test/test_scoreboard.cc` +4**

1. `MultiMasterKeysDoNotCollide`：`apply(0, 5, putA)`、`apply(1, 5, putB)` 同 txn_index 不同
   master → `pending() == 2`；分别 check 两条响应，零 mismatch，`pending() == 0`。
2. `AcceptOrderEvaluationSurvivesReversedRetire`：同地址先后 `apply(0, _, PutFull X)`、
   `apply(1, _, PutFull Y)`；**反序** check（先 master1 后 master0）→ 零 mismatch；peek 终值 == Y。
3. `AcceptOrderGetReadsApplyTimeMemory`：先 `apply(1, _, PutFull X)` 再 `apply(0, _, Get)`；
   check Get 带 data == X → 零 mismatch；另一实例同场景 check 带旧值 → 恰好 1 条 mismatch。
4. `MixingLegacyAndAcceptOrderPathsAsserts`（`#ifndef NDEBUG` 死亡测试）：`expect()` 之后
   `apply()` 崩；`apply()` 之后旧 `check(rsp)` 崩。

- [x] **Step 4: 构建验证 321 全绿 + sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 321/321
git add tb/scoreboard.h tb/scoreboard.cc test/test_scoreboard.cc
git commit -m "feat(tb): scoreboard 多 master 化 —— master_id key + 下游 A 握手时刻求值路径（spec §7）"
```

---

### Task 4：把 `validate_txn` 提取为 `tb/` 自由函数（纯重构）

spec §8.2：`MultiMasterTb` 不是 `TlTb` 的派生类，校验逻辑要共享。提取 + 转发，
`test/test_tb.cc` 的 12 处成员调用一字不改。

**Files:**
- Modify: `tb/tb.h` / `tb/tb.cc`

- [x] **Step 1: 提取**

`tb/tb.h` 在 `class TlTb` 之前声明自由函数：

```cpp
// Txn 合法性谓词。原为 TlTb 成员，提取成自由函数供 MultiMasterTb 共享
// （spec §8.2）。这属于 tb 内部共享，与「tb/ 和 src/ 的重复是刻意的」不冲突。
bool validate_txn(const LinkParams& p, const Txn& t, std::string* why);
```

`tb/tb.cc`：把 `TlTb::validate_txn` 的函数体原样搬进自由函数（`p_` 改 `p`），成员版转发：

```cpp
bool TlTb::validate_txn(const Txn& t, std::string* why) const {
  return validate_txn(p_, t, why);
}
```

- [x] **Step 2: 构建验证 321 全绿 + sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 321/321，一条不多一条不少
git add tb/tb.h tb/tb.cc
git commit -m "refactor(tb): validate_txn 提取为自由函数，成员版转发（零行为变化）"
```

---

### Task 5：`tb/stub_xbar.{h,cc}` —— 注入式假 xbar（spec §6.2）

默认行为是**合法透传**（零违规），注入开关每个对应至少一条 checker 规则。
必须履行端口层对端义务：接收侧 `fire()`、发送侧 `has_fired()` + `clear_fire()`。

**Files:**
- Create: `tb/stub_xbar.h` / `tb/stub_xbar.cc`

- [x] **Step 1: `stub_xbar.h`**

```cpp
#pragma once
#include <cstdint>
#include <deque>
#include <vector>
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 注入开关。每个开关对应 spec §6.2 表里的一条 checker 规则。全 false 时是合法透传。
struct XbarInjections {
  bool corrupt_route     = false;  // D beat 发给错误的上游 link      -> XBAR_D_ROUTE
  bool tamper_a_payload  = false;  // 改写下游 A 的 data/address      -> XBAR_A_PAYLOAD
  bool tamper_d_payload  = false;  // 改写上游 D 的 denied/size       -> XBAR_D_PAYLOAD
  bool bad_source_map    = false;  // 错误公式映射下游 a_source       -> XBAR_A_SOURCE_MAP
  bool bad_source_unmap  = false;  // 上游 d_source 未正确还原        -> XBAR_D_SOURCE_UNMAP
  bool drop_a            = false;  // 吞掉上游 A beat                 -> XBAR_A_NO_DROP
  bool drop_d            = false;  // 吞掉下游 D beat                 -> XBAR_D_NO_DROP
  bool duplicate_a       = false;  // 上游 A beat 转发两次            -> XBAR_A_NO_INVENT
  bool invent_d          = false;  // 凭空造上游 D 响应               -> XBAR_D_NO_INVENT
  bool stall_a_forever   = false;  // 下游空闲也持续拒 A              -> XBAR_A_STALL
  bool fast_forward_d    = false;  // 同周期伪造上游 D 响应           -> XBAR_LATENCY_MIN(+NO_INVENT)
};

// 信号级假 xbar。不是 DUT。tick 顺序与真 xbar 相同：master 之后、slave 之前。
// 默认（无注入）行为：寄存转发 A（T 接受、T+1 present 下游）、正确映射/反映射、
// 被拒的 beat 保持 present 直到 fire —— checker 与全部 monitor 零违规。
class TlStubXbar {
 public:
  TlStubXbar(const LinkParams& up, const LinkParams& down, uint32_t n_masters);

  InPort<ChanA>&  up_a(uint32_t i);
  OutPort<ChanD>& up_d(uint32_t i);
  OutPort<ChanA> A;
  InPort<ChanD>  D;

  XbarInjections inj;   // 测试直接拨

  void tick();

 private:
  LinkParams up_, down_;
  uint32_t n_;
  std::vector<InPort<ChanA>>  up_a_;   // 构造时定尺寸，绝不 resize（spec §4.1）
  std::vector<OutPort<ChanD>> up_d_;

  struct UpBeat { uint32_t link; ChanA sig; };
  std::deque<UpBeat> a_q_;          // 已接受、待转发下游的上游 A
  bool a_presenting_ = false;       // A.valid 当前挂着 beat（等 fire）
  std::deque<ChanD> d_q_;           // 已从下游收下、待送上上游的 D
  // 每条上游 link 当前挂着的 D beat（被拒后保持）
  std::vector<bool>    d_presenting_;
  std::vector<ChanD>   d_sig_;
  std::vector<uint32_t> d_target_;  // 仅诊断用
  uint64_t cycle_ = 0;
};
}  // namespace tl
```

- [x] **Step 2: `stub_xbar.cc` tick() 骨架（顺序是 load-bearing 的）**

```
tick():
  1. 下游 A 发送侧轮询：if (A.has_fired()) { A.clear_fire(); a_presenting_ = false; }
  2. 各上游 D 发送侧轮询：if (up_d_[i].has_fired()) { clear_fire(); d_presenting_[i] = false; }
  3. 上游 A 接收：固定优先级 link 0..N-1，本周期至多接受一条：
       ready 条件 = !inj.stall_a_forever && a_q_ 未满(16) && 本周期尚未接受
       对每个 i：up_a_[i].ready = 条件；随后 if (up_a_[i].fire())：
         inj.drop_a → 丢弃；inj.fast_forward_d / invent_d → 伪造响应入上游 D 派发
         （fast_forward_d 当拍即 present；invent_d 延 2 拍）；
         否则入 a_q_（inj.duplicate_a 入两次）。
  4. 下游 D 接收：D.ready = true（无限缓冲）；if (D.fire())：
       inj.drop_d → 丢弃；否则入 d_q_。
  5. 下游 A 发送：!a_presenting_ && a_q_ 非空 → pop，映射 source
       （inj.bad_source_map → (link << (up.o+1)) | src 之类的错误公式），
       inj.tamper_a_payload → 改写 data/address，A.sig = ..., A.valid = true, a_presenting_ = true。
  6. 上游 D 发送：d_q_ 非空且目标 link 当前未 presenting → pop，反映射 source
       （inj.bad_source_unmap → 错一位/不 mask），inj.tamper_d_payload → 翻转 denied、改 size，
       inj.corrupt_route → target = (link + 1) % N，up_d_[target] present。
  7. ++cycle_;
```

fast_forward_d 的伪造响应：`AccessAckData{source = 映射前 up_source, size = a.size, data = 0}`，
**当拍**就 `up_d_[link].valid = true`——上游 D 握手与上游 A 握手同周期 ⟹ checker 报
`XBAR_LATENCY_MIN`（也顺带 `XBAR_D_NO_INVENT`，负向用例只断言目标规则）。

- [x] **Step 3: 构建（此时还没有它的测试，靠编译 + 321 全绿确认无回归）+ sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 321/321
git add tb/stub_xbar.h tb/stub_xbar.cc
git commit -m "feat(tb): 注入式假 xbar（TlStubXbar）—— checker 负向自检的激励源（spec §6.2）"
```

---

### Task 6：`tb/multi_tb.{h,cc}` —— 三个 fixture（spec §8.1/8.2）

| fixture | 组成 | 用途 |
|---|---|---|
| `MultiMasterTb` | N 真 master + 真 xbar + 真 slave + (N+1) monitor + checker + scoreboard | 功能/并发/背压/时序（Part 2 红） |
| `StubXbarTb` | N stub master + stub xbar + stub slave + (N+1) monitor + checker | checker 负向自检（本 Part 绿） |
| `RealXbarStubTb` | N stub master + 真 xbar + stub slave + (N+1) monitor + checker | 任意背压 + D 被拒重新 present（Part 2 红） |

**Files:**
- Create: `tb/multi_tb.h` / `tb/multi_tb.cc`

- [x] **Step 1: `multi_tb.h`**

```cpp
#pragma once
#include <gtest/gtest.h>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "monitor.h"
#include "scoreboard.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "stub_xbar.h"
#include "tb.h"                 // validate_txn 自由函数
#include "tl/master.h"
#include "tl/slave.h"
#include "tl/xbar.h"
#include "xbar_checker.h"

namespace tl {

struct MultiTbConfig {
  uint32_t       n_masters   = 2;
  LinkParams     up          = {};   // down.o 默认自动推导 = up.o + ceil_log2(N)，可覆写
  uint32_t       latency_n   = 1;
  uint32_t       depth       = 1;
  uint64_t       base        = 0x1000;
  uint64_t       bytes       = 0x1000;
  uint32_t       d_buf_depth = 1;    // master 侧 D 输入缓冲
  WatchdogLimits w           = {};
  // 新增字段一律追加到末尾（同型相邻字段的既有约定）
  uint32_t       xbar_a_buf_depth = 1;
  uint32_t       xbar_d_buf_depth = 1;
  uint32_t       down_o            = 0;  // 0 = 自动推导
};

class MultiMasterTb : public ::testing::Test { ... };
class StubXbarTb    : public ::testing::Test { ... };
class RealXbarStubTb: public ::testing::Test { ... };
}  // namespace tl
```

`MultiMasterTb` 成员与接口（spec §8.2）：

```cpp
 protected:
  void build(const MultiTbConfig& cfg = {});
  size_t push(uint32_t master_id, const Txn& t);   // 返回该 master 下的 txn_index
  void run(uint64_t cycles);
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);
  uint64_t cycle() const;
  void poke(uint64_t addr, const uint8_t* src, size_t n);
  std::string waveform() const;                    // 跨 link 紧凑图
  std::string waveform(uint32_t link_id) const;    // 单 link 完整图（该 monitor 的）
  void TearDown() override;
  static constexpr size_t kRejectedTxn = static_cast<size_t>(-1);

  MultiTbConfig cfg_;
  LinkParams up_, down_;
  std::vector<std::unique_ptr<TlMaster>>  masters_;
  std::unique_ptr<TlXbar>    xbar_;
  std::unique_ptr<TlSlave>   slave_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;
  std::unique_ptr<TlScoreboard>  sb_;
  // push 顺序 FIFO：上游第 k 次 A 握手 == 该 master 第 k 条 push（spec §7.3）
  std::vector<std::deque<size_t>> push_fifo_;
  std::vector<std::unordered_map<uint32_t, size_t>> src_to_idx_;  // per link: up_source -> txn_index
  std::vector<std::unordered_map<size_t, Txn>>      txn_by_idx_;  // per master: idx -> Txn 副本
  std::vector<size_t> checked_;   // per master: done() 喂 scoreboard 的进度
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
```

`StubXbarTb`：`build(n_masters = 2, up = {}, slave_latency = 1, w = {})`，成员
`m_`（N 个 stub master）、`xbar_`（stub）、`s_`（stub slave，auto_respond）、
`mon_up_/mon_dn_`、`chk_`、helper `legal_get/put_full/put_partial(addr, size, src)`、
`xbar_has_rule(rule)`、`report()`、`expect_violations_`、`run(cycles)`。

`RealXbarStubTb`：`build(n_masters = 2, up = {}, w = {})`，stub master + **真** `TlXbar` +
stub slave（auto_respond 可配 latency 与 a_ready pattern），无 scoreboard。

- [x] **Step 2: `multi_tb.cc` —— `MultiMasterTb::build`**

```
down_ = up_; down_.o = cfg.down_o ? cfg.down_o : up_.o + ceil_log2_local(N);
  （ceil_log2_local 是 multi_tb.cc 匿名命名空间里的 3 行函数——tb 自己那份，
   不复用 TlXbar::ceil_log2。构造 TlXbar 时它自己的断言会交叉验证两者一致。）
masters_[i] = TlMaster(up_, cfg.d_buf_depth)
xbar_ = TlXbar(up_, down_, N, cfg.xbar_a_buf_depth, cfg.xbar_d_buf_depth)
slave_ = TlSlave(down_, base, bytes, latency_n, depth)
bind: masters_[i]->A <-> xbar_->up_a(i); xbar_->up_d(i) <-> masters_[i]->D;
      xbar_->A <-> slave_->A; slave_->D <-> xbar_->D
mon_up_[i] = TlMonitor(up_, w_up)，其中 w_up = cfg.w 且 w_up.a_stall_limit = 0（spec §5.4）
mon_dn_ = TlMonitor(down_, cfg.w)   // 下游照常启用 A_STALL
chk_ = TlXbarChecker(up_, down_, N, cfg.w)
sb_ = TlScoreboard(up_, base, bytes)   // 参考内存与 slave 同区间
attach：mon_up_[i]->attach(masters_[i]->A, xbar_->up_d(i));
        mon_dn_->attach(xbar_->A, slave_->D);
        chk_->attach_up(i, masters_[i]->A, xbar_->up_d(i));
        chk_->attach_down(xbar_->A, slave_->D);
```

- [x] **Step 3: `multi_tb.cc` —— `run()` 的每周期流水线（本 Task 的核心）**

```
for each cycle:
  for i: masters_[i]->tick()          // 升序固定（spec §3.2）
  xbar_->tick()
  slave_->tick()

  // ---- 上游 A 握手归档（xbar 在 tick 里 fire() 落了锁，此刻读得到）----
  for i: if (masters_[i]->A.has_fired()) {
           size_t idx = push_fifo_[i].front(); push_fifo_[i].pop_front();
           src_to_idx_[i][masters_[i]->A.sig.source] = idx;
         }
  // ---- 下游 A 握手：scoreboard 的串行化点（spec §7.2/7.3）----
  if (xbar_->A.has_fired()) {
    uint32_t ds = xbar_->A.sig.source;
    uint32_t link = TlXbarChecker::decode_link(up_, ds);
    uint32_t src  = TlXbarChecker::decode_source(up_, ds);
    查 src_to_idx_[link] 得 idx → sb_->apply(link, idx, txn_by_idx_[link][idx]);
    擦除 src_to_idx_[link][src]；
  }
  for each link monitor: mon_up_[i]->sample(cycle_); mon_dn_->sample(cycle_);
  chk_->sample(cycle_);
  ++cycle_;
  for i: 把 masters_[i]->done() 的新增喂 sb_->check(i, rsp)
```

注意顺序：归档上游 A 握手必须在读下游 A 握手**之前**吗？不——两者相差至少 1 拍
（义务 8b 寄存转发），同周期不会同时发生；但代码上仍按上面顺序写，保持「先上游后下游」
的可读性。`has_fired()` 读的是**本周期** xbar/slave tick 里落的锁，下一拍发送侧自己
`clear_fire()`，不会重复计数。

`run_until_idle`：idle 判据 = 所有 master `idle()` **且** `xbar_->idle()`。
超预算时 `deadlock_report()`：各 master done/registered、xbar 两侧 valid/ready、
checker 在途计数、各 monitor outstanding。

`TearDown()`：N+1 monitor 与 checker 零违规、scoreboard 零失配且 pending()==0、
所有 master 与 xbar idle、各 master `A.valid` / xbar `A.valid` / 各 `up_d(i).valid` /
slave `D.valid` 皆 false。失败时补波形（紧凑图）。`expect_violations_` 关掉兜底。

`waveform()` 紧凑图：表头 `cycle` + 每条 link 一列 `L{i}:aVR/dVR` + `dn:aVR/dVR`，
每周期一行，V/R 取 0/1；某通道 valid 为 1 时在该列追加 `s=<src>`。数据源是各 monitor
的环形缓冲——给 `TlMonitor` 加一个 `const std::vector<Beat>&` 只读出口？**不行**，那要动
monitor 的私有结构。改为：紧凑图自己采样——`MultiMasterTb::run()` 里每周期把各端口的
valid/ready/src 记进 `MultiMasterTb` 自己的环形缓冲（深度同 kWaveDepth=32）。不动 monitor。

- [x] **Step 4: `StubXbarTb` / `RealXbarStubTb` 的 build/run**

与 `MultiMasterTb` 同构，去掉 scoreboard 与 push_fifo（stub master 无事务层）。
`StubXbarTb::run` 的采样顺序相同；`RealXbarStubTb` 的 xbar 是真 `TlXbar`。
两个 fixture 的 TearDown：monitors + checker 零违规（`expect_violations_` 关掉）。

- [x] **Step 5: 构建验证 321 全绿（fixture 尚无测试引用，只验证编译无回归）+ sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 321/321
git add tb/multi_tb.h tb/multi_tb.cc
git commit -m "feat(tb): MultiMasterTb / StubXbarTb / RealXbarStubTb 三 fixture（spec §8.1/8.2）"
```

---

### Task 7：`test/test_stub_xbar.cc` —— stub_xbar 自身单元（约 8 条，全绿）

fixture 用 `StubXbarTb`。验证对象是 **stub 自己的信号级行为与端口层义务**，
「注入 → checker 报哪条规则」的配对留给 Task 8。

**Files:**
- Create: `test/test_stub_xbar.cc`

- [x] **Step 1: 8 条用例**

1. `DefaultPassthroughIsLegal`：N=2，link0 drive Get、link1 drive PutFull（可区分 data）；
   跑至静默；stub slave `accepted()` 恰 2 条且 source 为映射值；两个 stub master 各 capture
   1 条响应且 source 已还原；checker 与全部 monitor 零违规。
2. `DropAReachesNoDownstream`：`inj.drop_a = true`；drive 一条；跑 20 拍；
   `s_->accepted()` 为空。（checker 会报 NO_DROP → `expect_violations_ = true`。）
3. `DuplicateAForwardedTwice`：`inj.duplicate_a`；drive 一条；`accepted().size() == 2`。
4. `InventDProducesResponseWithoutRequest`：`inj.invent_d`；drive Get；master capture 1 条、
   `accepted()` 为空。
5. `TamperPayloadsAlterWireFields`：两段（各自 build）：`tamper_a_payload` → accepted[0] 的
   data/address ≠ driven；`tamper_d_payload` → captured[0] 的 denied/size 被改。
6. `BadSourceMappingObservedOnWires`：两段：`bad_source_map` → accepted[0].source ≠
   `(link << up.o) | src`；`bad_source_unmap` → captured[0].source ≠ src。
7. `StallAForeverKeepsReadyLow`：`inj.stall_a_forever`；drive 合法 beat 持续 present 10 拍；
   每拍采样 `xbar_->up_a(0).ready == false`、`accepted()` 为空。
8. `PortLayerFiredObligations`：两相：
   (a) A 侧锁存：drive beat → 跑 1 拍 → `m_[0]->a_fired_last_cycle()` 为真（发送侧
   `has_fired()` 被履行）；
   (b) D 侧重新 present：master0 的 d_ready 置 `EveryK{k=4, offset=1}`（第一拍必拒），
   drive Get 跑完——capture 成功，且中途至少存在一拍 `up_d(0).valid == true &&
   m_[0]->D.ready == false`（被拒仍保持 present，§5 rule 2 的 tb 侧镜像）。

- [x] **Step 2: 构建验证 329 全绿 + sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 329/329
git add test/test_stub_xbar.cc
git commit -m "test(xbar): stub_xbar 自身单元 8 条 —— 默认透传、注入开关信号级效果、端口层义务"
```

---

### Task 8：`tb/xbar_checker.{h,cc}` + `test/test_xbar_checker.cc`（11 对 + 边界，约 22 条，全绿）

checker 与本 Part 的收官：先实现，再用 Task 7 验证过的 stub_xbar 做负向自检。
**checker 的映射公式、ceil_log2 全部自己实现**（spec §6.1），不得 include `tl/xbar.h`。

**Files:**
- Create: `tb/xbar_checker.h` / `tb/xbar_checker.cc`
- Create: `test/test_xbar_checker.cc`

- [x] **Step 1: `xbar_checker.h`**

```cpp
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include "monitor.h"      // Violation、WatchdogLimits
#include "rules.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 跨 link 不变式 checker（spec §5.2 的 11 条）。只观察线上信号，无 DUT 内省。
// 映射公式与 ceil_log2 是 tb 自己那份，刻意不复用 TlXbar（spec §6.1）。
class TlXbarChecker {
 public:
  // 断言与 TlXbar 构造相同：n >= 1、down.o >= up.o + ceil_log2(n)、down.o <= 31。
  TlXbarChecker(const LinkParams& up, const LinkParams& down, uint32_t n_masters,
                WatchdogLimits w = {});

  void attach_up(uint32_t i, const OutPort<ChanA>& master_a, const OutPort<ChanD>& xbar_d);
  void attach_down(const OutPort<ChanA>& xbar_a, const OutPort<ChanD>& slave_d);
  void sample(uint64_t cycle);

  const std::vector<Violation>& violations() const { return v_; }

  // tb 侧独立映射（fixture 的 apply 归档也用这两个反解，spec §7.3）。
  static uint32_t encode(const LinkParams& up, uint32_t link, uint32_t src) {
    return (link << up.o) | src;
  }
  static uint32_t decode_link(const LinkParams& up, uint32_t down_source) {
    return down_source >> up.o;
  }
  static uint32_t decode_source(const LinkParams& up, uint32_t down_source) {
    return down_source & ((1u << up.o) - 1u);
  }
  static uint32_t ceil_log2(uint32_t v);

 private:
  struct UpLink { const OutPort<ChanA>* a; const OutPort<ChanD>* d; };
  // 状态与匹配算法见 Step 2。
  ...
};
}  // namespace tl
```

- [x] **Step 2: `xbar_checker.cc` 的状态与匹配算法（本 Task 的核心，逐条写清）**

状态：

```cpp
struct UpAPending { ChanA sig; uint64_t cycle; };
std::map<std::pair<uint32_t,uint32_t>, UpAPending> pend_a_;   // (link, up_source)
std::map<std::pair<uint32_t,uint32_t>, uint64_t>   lat_;      // (link, up_source) -> 上游 a_cycle
std::map<uint32_t, ChanA>  down_out_;                          // down_source -> 在途下游 A payload
std::map<uint32_t, struct { ChanD sig; uint64_t cycle; }> pend_d_;  // down_source -> 待上行 D
bool stall_ = false; bool stall_reported_ = false; uint64_t stall_start_ = 0;
```

`sample(cycle)` 内事件处理**顺序**（load-bearing）：

1. **每条上游 link 的 D 握手**（先于本 link 的 A，避免同周期 source 复用串扰）：
   `(d_valid && *d_ready)` on link i，up_source = d.source：
   - 在 pend_d_ 里找「decode_link == i 且 decode_source == up_source」的条目：
     - 命中 → 逐字段比 payload（opcode/param/size/sink/denied/data/corrupt）→
       不等报 `XBAR_D_PAYLOAD`；再验 `up_source == decode_source(down_source)`
       （此分支按构造成立，真正的检查在 fallback 分支）；退休条目。
     - 未命中 → 用 payload 在 pend_d_ 全表找：
       - 找到且其 decode_link != i → `XBAR_D_ROUTE`；
       - 找到且 decode_link == i 但 decode_source != up_source → `XBAR_D_SOURCE_UNMAP`；
       - 找不到 → `XBAR_D_NO_INVENT`。
   - 延迟检查：`lat_[(i, up_source)]` 存在 ⟹ `cycle >= a_cycle + 2`，否则 `XBAR_LATENCY_MIN`；
     退休 lat_ 条目。
2. **每条上游 link 的 A 握手**：登记 `pend_a_[(i, source)] = {sig, cycle}`、
   `lat_[(i, source)] = cycle`。
3. **下游 D 握手**：`pend_d_[d.source] = {sig, cycle}`。
4. **下游 A 握手**：ds = A.source，(link, src) = decode：
   - `pend_a_[(link, src)]` 命中 → 逐字段比 payload（除 source）→ 不等报 `XBAR_A_PAYLOAD`；
     退休 pend_a_ 条目。
   - 未命中 → payload 全表找 pend_a_：
     - 找到（唯一）→ `XBAR_A_SOURCE_MAP`（真 beat、错编码）；退休该条目；
     - 找不到 → `XBAR_A_NO_INVENT`。
   - 登记 `down_out_[ds]`。
5. **下游在途退休**：下游 D 握手在步骤 3 已登记 pend_d_；对应 down_out_ 条目在此退休
   （down_out_ 的用途是 XBAR_A_STALL 的豁免判据与诊断）。
6. **看门狗扫描**：
   - `XBAR_A_NO_DROP`：pend_a_ 里 `cycle - entry.cycle > w.xbar_a_forward_limit` 的条目，
     每条报一次后移出（或标记已报）。
   - `XBAR_D_NO_DROP`：pend_d_ 同理，阈值 `xbar_d_forward_limit`。
   - `XBAR_A_STALL`：任一上游 `a_valid && !*a_ready`，且 `down_out_` 为空、`pend_a_` 为空
     （checker 视角无在途 ⟹ 无 §5.2 豁免）⟹ 累计停滞周期，超过 `xbar_a_stall_limit` 报一次。
     **豁免里必须含 pend_a_ 非空**：beat 被接受但尚未出现在下游时 xbar 是「busy」（§5.2），
     只看到线上信号的 checker 否则会误报。

`fail()` 与 monitor 同款：记 `Violation{cycle, rule, detail}`，不 ADD_FAILURE。

- [x] **Step 3: `test/test_xbar_checker.cc` —— 11 对 + 边界折叠（22 条）**

fixture 全部用 `StubXbarTb`。每对：`<Rule>LegalNotReported`（默认透传，断言零违规）+
`<Rule>InjectedReported`（拨对应注入开关，断言 `xbar_has_rule(目标规则)`）。
注入用例一律 `expect_violations_ = true`（注入常连带触发 monitor 规则，如 corrupt_route
会让上游 monitor 报 D_SOURCE_ECHO——那是预期噪音，只断言目标规则在 checker 清单里）。

| # | 合法相 | 注入相 | 注入开关 → 目标规则 |
|---|---|---|---|
| 1/2 | APayloadLegal | APayloadInjected | tamper_a_payload → XBAR_A_PAYLOAD |
| 3/4 | ASourceMapLegal（**用 N=1 退化**：down_source == up_source，spec §3.3 边界） | ASourceMapInjected | bad_source_map → XBAR_A_SOURCE_MAP |
| 5/6 | ANoInventLegal | ANoInventInjected | duplicate_a → XBAR_A_NO_INVENT |
| 7/8 | ANoDropLegal（**边界：上游 source 池打满**——link0 依次 drive 16 个不同 source 的 Get，slave latency 拉长使 16 条同时在途） | ANoDropInjected | drop_a → XBAR_A_NO_DROP |
| 9/10 | AStallLegal | AStallInjected | stall_a_forever → XBAR_A_STALL |
| 11/12 | DRouteLegal（**边界：down.o == up.o + ceil_log2(N) 恰好够**，N=2、up.o=4、down.o=5） | DRouteInjected | corrupt_route → XBAR_D_ROUTE |
| 13/14 | DPayloadLegal | DPayloadInjected | tamper_d_payload → XBAR_D_PAYLOAD |
| 15/16 | DSourceUnmapLegal | DSourceUnmapInjected | bad_source_unmap → XBAR_D_SOURCE_UNMAP |
| 17/18 | DNoInventLegal | DNoInventInjected | invent_d → XBAR_D_NO_INVENT |
| 19/20 | DNoDropLegal | DNoDropInjected | drop_d → XBAR_D_NO_DROP |
| 21/22 | LatencyMinLegal | LatencyMinInjected | fast_forward_d → XBAR_LATENCY_MIN |

合法相统一断言「checker 零违规 + monitors 零违规」；注入相断言目标规则命中。

- [x] **Step 4: 构建验证 351 全绿 + sanitizer + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3     # 351/351
git add tb/xbar_checker.h tb/xbar_checker.cc test/test_xbar_checker.cc
git commit -m "feat(tb): TlXbarChecker 11 条跨 link 不变式 + 22 条负向自检（spec §5.2/§6.1）"
```

---

## Part 1 终态

```
316 + 1（monitor 哨兵）+ 4（scoreboard）+ 8（stub_xbar）+ 22（checker）= 351 全绿
普通构建与 ASan/UBSan 构建各验证一遍
```

与 spec §10 的「350 绿」差 1：spec 的 34 条全绿是约数（~8/~22/~4），实际 35 条。
以 as-built 附录为准。

Part 2 承接：`docs/superpowers/plans/2026-08-10-multi-master-xbar-part2.md`。

---

## 附录：as-built 状态与交付后修正

**执行日期：** 2026-08-10。Task 1-8 全部完成。

### 终态

```
351 条全绿：316（遗产）+ 1（monitor 哨兵）+ 4（scoreboard）+ 8（stub_xbar）+ 22（checker）
普通构建与 ASan/UBSan 构建各验证一遍，ASan 报告为 0。
```

每个 Task 的测试数与计划预测逐条吻合：316 → 317 → 321 →（validate_txn 纯重构，不变）→
329 → 351。与 spec §10 的「350 绿」差 1：spec 的 34 条全绿是约数，monitor 哨兵测试
（`AStallCheckDisabledWhenLimitZero`）是计划内 +1。

### 交付后修正（执行中发现并修复的 3 个真 bug）

1. **stub_xbar 的组合转发 bug**（`StubXbarTest.PortLayerFiredObligations` 抓出）：
   tick() 内「上游 A 接收」原本排在「下游 A 发送」之前，当拍接受的 beat 当拍就
   present 下游——stub 退化成组合转发，延迟形状少一拍，`latency_n = 0` 时默认行为
   会自触 `XBAR_LATENCY_MIN`，「合法透传零违规」不再成立。修正：两步交换顺序，
   恢复寄存转发（T 接受、T+1 present）。这正是 plan Task 5 Step 2 注释里写的
   「顺序是 load-bearing」，但初版代码写反了——负向自检体系第一战就抓到了自己的
   激励源。
2. **checker 的采样顺序 bug**（`LatencyMinInjectedReported` 抓出）：sample() 原本
   先处理上游 D 再处理上游 A，`fast_forward_d` 注入的同拍 A/D 握手里，延迟检查
   读不到本拍刚登记的 `a_cycle`，`XBAR_LATENCY_MIN` 被跳过（只报了 NO_INVENT）。
   修正：上游 A 登记先行。合法 DUT 不受影响——master 要到响应周期的下一拍才能
   复用 source，合法行为里这两个事件永不同拍。
3. **`pending()` 漏数 accept-order 路径**（`MultiMasterKeysDoNotCollide` 抓出）：
   原实现只数 legacy 的 `pend_`，新路径的 `applied_` 未计入。修正为两族合计。

另有一处语言陷阱：`validate_txn` 成员版转发必须写 `::tl::validate_txn(...)`——
成员名会遮蔽同名自由函数。

### 与计划的偏差：Task 顺序

checker（计划 Task 8）提前到 multi_tb（计划 Task 6）之前实现：`multi_tb.h` 需要
`TlXbarChecker` 的静态反解函数（`decode_link` / `decode_source`）做下游 A 握手归档
（spec §7.3）。提交序列按实际依赖顺序组织，内容无变化。
