# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

TileLink 的 cycle-accurate C++ 模型，最终服务于 CPU simulator。
拓扑固定为**一个 master（模拟 CPU）+ 一个 slave（模拟 cache）直连**，无 interconnect。

conformance level 由 `LinkParams::level` 门控（`Level{UL, UH, C, None}`，默认 `UL`）：
**TL-UL** 全部完成；**TL-UH** 的 Atomic + Hint 已有 testbench、DUT 待实现（见下方「当前状态」）；
TL-UH 的 burst 与 TL-C 尚未开始。

项目采用**测试先行（TDD）**：testbench 与全部用例先写好，DUT 由开发者填。这条分工边界是硬约定：

| 目录 | 归属 | 内容 |
|---|---|---|
| `include/tl/`、`src/` | 开发者实现（DUT） | `TlMaster`、`TlSlave` |
| `tb/`、`test/` | 设计方提供（规格） | monitor、scoreboard、stub、fixture、全部用例 |

**改代码前先确认自己在哪一侧。** 测试只依赖 `include/tl/` 中的声明；当一条集成测试失败时，默认假设是
DUT 有 bug，而不是去改 `test/` 让它变绿——那等于删掉规格。

参考资料（`§x.y` / `Table n` 一律指 spec PDF）：

- `tilelink_spec_1.8.1.pdf` —— 仓库根目录，权威出处
- `docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md` —— 设计规格：tick 契约、20 条不变式、用例清单、附录 A 规则速查、附录 B spec 勘误
- `docs/superpowers/plans/2026-07-29-tl-ul-testbench-part{1,2}.md` —— 实施计划 + **附录：as-built 状态与交付后修正**（含端口接口被重新设计的记录）
- `docs/tilelink-messages.md` —— 按通道的消息分类与强制响应配对表

## 构建与测试

```bash
cmake -S . -B build && ln -sf build/compile_commands.json compile_commands.json  # 配置（新增文件后需重跑）
cmake --build build -j                    # 构建
cmake --build build --target check         # 构建 + 跑全部测试（推荐）
cd build && ctest --output-on-failure      # 只跑测试
cd build && ctest --rerun-failed --output-on-failure
cd build && ctest -R 'OpsTest.GetReturns*' --output-on-failure   # 单条 / 一组
./build/tl_tests --gtest_filter='MonitorTest.*'                  # 直接跑二进制（可进 gdb）
cmake -S . -B build -DTL_SANITIZE=ON      # ASan + UBSan（端口层持互指裸指针，值得随手开）
```

构建系统上的几处刻意设计，改动前请先读 `CMakeLists.txt` 里的注释：

- **`ctest` 会假绿。** 它只读已生成的测试清单：新增 `test/*.cc` 后不先 build 就跑，会在旧清单上报绿并返回 0。
  用 `check` 目标把构建和测试绑在一起。
- **源文件用 `file(GLOB)` 收集**（`CONFIGURE_DEPENDS`）。通常自动重配置，没生效时手动 `cmake -S . -B build`。
- **`NDEBUG` 被无条件移除**，无论 `CMAKE_BUILD_TYPE` 是什么。本项目的验证策略依赖 `assert()` 把静默假绿变成
  响亮崩溃，且有 4 个死亡测试受 `#ifndef NDEBUG` 保护。真要关 assert 才加 `-DTL_ALLOW_NDEBUG=ON`。
- `-Wall -Wextra -Wpedantic -Wconversion` 只加在本项目 target 上（不用 `add_compile_options`，那会重新打开
  googletest 刻意关掉的警告）。`-Wconversion` 在这里很值钱：`mask_t` 是 `uint8_t`、`size` 是 log2 值、地址 64 位。

### 当前状态

**TL-UL DUT 已实现完毕；TL-UH（Atomic + Hint）的 testbench 已交付，DUT 未实现。**

因此**基线不再是全绿**，而是「292 绿 + 24 红，且红的全部带 `Atomic` / `Hint` 前缀」：

```bash
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'   # 截至 2026-08-05：316 条，24 红
cd build && ctest 2>&1 | grep -E '^\s+[0-9]+ - ' | grep -vE 'Atomic|Hint'   # 必须无输出
```

**第二条命令才是真正的回归判据。** 那 24 条红是 TL-UH 的待实现规格（测试先行，与 TL-UL
那轮的「初始提交：testbench，DUT 待实现」→「实现 DUT：213/213」同构），**不是失败**；
而任何一条**不带** `Atomic` / `Hint` 前缀的红都是货真价实的回归。

不要为了让那 24 条变绿去改 `test/`——那等于删规格；要让它们变绿，只能按
`include/tl/master.h` 义务 7-9 与 `include/tl/slave.h` 义务 7-11 实现
`src/master.cc` / `src/slave.cc`，目标 316/316。

TL-UH 那轮的规格与实施记录见 `docs/superpowers/specs/2026-08-05-tl-uh-atomic-hint-design.md`
与 `docs/superpowers/plans/2026-08-05-tl-uh-atomic-hint-part{1,2}.md`（两份 plan 末尾各有
「as-built 状态与交付后修正」附录，记录了执行时对计划的偏离与理由）。

**sanitizer 构建必须一起跑，它不是可选项。** 本项目已经出现过三处只有 ASan/UBSan 才看得见、
普通构建照常报绿的 bug（denied 请求越界访存、空 queue 上 `front()`/`pop()` 取到垃圾 Txn）：

```bash
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j && (cd build-asan && ctest)
```

`.vscode/tasks.json` 里那条「仅非 DUT（应 163/163）」的排除清单**已经过期**，别当基线用；
现在按上面那两条命令核对。

## 架构要点

### tick 契约（最重要的一条，见 spec §5）

顶层每周期**严格按此顺序**推进，`master.tick()` → `slave.tick()` → `monitor.sample(cycle)`。
由此推出的不对称职责，两个 DUT 都必须遵守：

| | master（**寄存侧**） | slave（**组合侧**） |
|---|---|---|
| 算 `A.valid` / `A.sig` | 只读自身状态，**不得**读 `*A.ready` / `*D.valid` | — |
| 算 `A.ready` | — | **可**组合依赖本周期 `*A.valid` / `*A.sig`，也可依赖 `*D.ready` |
| 算 `D.valid` / `D.sig` | — | **可**组合依赖本周期 `*A.valid` → 支持 `latency_n == 0` |
| 算 `D.ready` | 只读自身状态（D 缓冲余量） | — |
| 检测握手 | `tick()` 开头读到的是**上周期**的 `D.ready`/`*D.valid` → 寄存输入 | 组合检测：`*A.valid && 本周期 A.ready` |

依据：§4.1 允许 `ready` 组合依赖 `valid` 但禁止反向；`a_ready` 可依赖 `d_ready` 而不可反之（D 优先级更高）；
§4.2 明确零延迟 slave 合规，并认可「在接收输入口放缓冲吸收同周期响应」。

三条最容易踩的推论：

1. **master 必须有至少一级 D 输入缓冲（skid buffer）**，否则接不住 `N=0` 的同周期响应。
2. **`D.ready` 只能由缓冲余量决定**，绝不能因 `A.valid` 为高而拉低——§4.2 点名这是死锁源；也不得无限期拉低
   （TL-UL 的 master D 侧没有更高优先级通道，§5 rule 3 的豁免不成立）。
3. **`Rsp` 的三个周期字段语义不同，不可混用**：`a_cycle`（A 握手周期）、`d_cycle == a_cycle + N`（线上 D 握手周期）、
   `retire_cycle == d_cycle + 1`（进入 `done()` 的周期，这 1 拍来自 D 寄存输入，与 `N` 无关，恒为 1）。

### 端口层：`fired` 是锁存，不是组合

`include/tl/port.h` 已由「两侧各算 `valid && ready`」改为**接收侧落锁、发送侧轮询并清除**：

- `InPort::fire()` 算出 `*valid && ready` 后，把对侧 `OutPort::fired` 置位
- `OutPort::has_fired()` 轮询，`clear_fire()` 退休该 beat（同时清 `fired` 与 `valid`）
- `bind(out, in)` 额外接一根 `in.fired = &out.fired`

`fired` **保持到 `clear_fire()`**，即使 valid/ready 早已落下——这正是为单相 tick 服务的：slave 在组合侧当拍
`fire()`，master 在寄存侧下一拍才 `has_fired()`。`OutPort::fire()` 已不存在。

**每一侧都必须走这套接口，手写 `valid && ready` 是 bug。** 手写版只是"自己知道握手了"，对侧的
`fired` 不会被置位，于是发送侧永远等不到 `has_fired()`、无限重复 present 同一个 beat。
`tb/stub_master.cc` 曾经就是这么写的，代价是 `StubMasterRealSlaveTb` 整个失效（真 slave 被判成
违反 §5 rule 2，其实是 tb 的锅）。同理，tb 里手工扮演对端的裸端口（如 `test_stubs.cc` 的
`StubMasterTest` fixture）也必须履行对端义务：接收侧调 `fire()`，发送侧 `has_fired()` + `clear_fire()`，
只设 `ready` / `valid` 是"半个对端"，会把协议卡死。

### testbench 组件与职责切分

- **`tb/monitor.{h,cc}` `TlMonitor`** —— 常驻协议 checker，20 条不变式，每条对应 `namespace tl::rule` 里一个
  具名常量（规则文本以稳定短 id 开头，便于测试精确比对）。违规记入 `violations()`，不在内部 `ADD_FAILURE`。
  同时维护 32 周期环形波形缓冲（`waveform()`）与三个前进性看门狗（`WatchdogLimits`：`d_stall_limit`、
  `outstanding_limit`、`a_stall_limit`）。
  两条结构性规则（同周期 `ready`→`valid` 组合路径、payload 在 `ready` 拉低同周期改变）**无法采样观测**，由
  tick 契约保证，monitor 不假装覆盖。另有一条**故意不检测**：`valid` 保持性——TileLink 的 `valid` 可撤回
  （§4.1/§5.1），按 AXI 习惯断言会把合法实现判红。
- **`tb/scoreboard.{h,cc}` `TlScoreboard`** —— 参考内存模型，只管数据正确性；协议合法性归 monitor。失配记入
  `mismatches()`（同样不自行 `ADD_FAILURE`，否则它自己的负向单测无法验证）。
- **`tb/stub_master.{h,cc}` / `tb/stub_slave.{h,cc}`** —— 信号级驱动，可注入任意组合**包括非法值**，是 checker
  负向自检的前提（未经负向验证的 checker 等于没有）。
- **`tb/ready_pattern.{h,cc}` `ReadyPattern` / `ReadyGen`** —— 背压激励，**testbench-only**。两个 DUT 类不得有任何
  测试专用旋钮（曾把 `ReadyPattern` / `set_max_outstanding` 放进 DUT，已作为设计错误修正）。同 seed 必然同序列。

### 四个 fixture，按「谁被测、谁施压」选

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `TlTb`（`tb/tb.h`） | 真 master + 真 slave + monitor + scoreboard | 功能与有机背压（`latency_n × depth`） | 依赖 DUT |
| `StubTb`（`tb/stub_tb.h`） | stub ↔ stub + monitor | checker 负向自检，可构造任意非法信号 | **全绿** |
| `RealMasterStubSlaveTb` | 真 master + stub slave | 给 master 施加任意/随机 A 侧背压 | 依赖 DUT |
| `StubMasterRealSlaveTb` | stub master + 真 slave | 唯一能触发 slave「被拒后必须重新 present」（§5 rule 2）的手段 | 依赖 DUT |

`TlTb::TearDown()` 是兜底网：自动断言无违规、master `idle()`、两侧无悬空 `valid`，并在失败时补一份波形。
负向用例置 `expect_violations_ = true` 关掉它。`run_until_idle(budget, expect_timeout)` 的第二个参数用于故意
期待超时的负向用例——不加它，`EXPECT_FALSE(run_until_idle(...))` 会因内部 `ADD_FAILURE` 永远失败。

### 失败报告是刻意设计的

违规自带 spec 出处、失败时转储 ASCII 波形、scoreboard 按字节 diff 并标出 active lane（避免把 don't-care lane
的差异当 bug）、`run_until_idle` 超预算时打印在途事务表与两侧 valid/ready。定位 cycle-accurate 问题时**先读这些
输出再动手改代码**，而不是加 printf。

## 本仓库的约定与陷阱

- **`assert()` 不是调试辅助，是验证策略的一部分。** testbench 最坏的失败模式是静默假绿；越界 `size`、未 bind 的
  端口、范围外地址一律选择响亮崩掉，不做静默钳位。新增检查沿用这个取向。
- **同型相邻字段的聚合初始化会静默出错。** `WatchdogLimits`、`ReadyPattern`、`Rsp` 的周期字段都属于这一类：
  **新增字段一律追加到末尾**，插到中间会静默改变所有已有位置初始化的含义（`a_stall_limit`、`offset` 就是因此
  排在末尾而非按字母序）。`Rsp` 请逐字段按名赋值。
- **比对规则用 `violations_contain()`（`tb/stub_tb.h`），做文本比较，不要靠指针相等。** `rule::kX` 是
  `inline constexpr const char*`，字面量不保证跨 TU 合并且会被就地常量折叠——实测同一规则文本在二进制里有 4 份
  拷贝。后果不是漏报而是 `EXPECT_FALSE(...)` **恒空绿**。
- **要构造非法 beat，先用 `legal_get` / `legal_put_full` / `legal_put_partial` 建一个合法的，再手工覆写目标字段。**
  直接给 helper 传非法参数会在 helper 内部的 `active_mask` 断言里 abort，根本走不到 monitor。
- **总线宽度上限是 `w = 8`。** `mask_t` 是 `uint8_t`、`data_t` 是 `uint64_t`；要更宽必须同时把 data 换成
  `std::array`、mask 换成 `std::bitset`，只改中间量宽度不够。`active_mask` 有一条 assert 专门守这个前提。
- `EveryK` 背压的 `offset` 默认 0 意味着**第 0 周期就是高**。想制造「第一拍就被拒」需要 `offset = 1`，否则
  被拒/重新 present 的路径根本不会被走到，测试绿得毫无意义。
