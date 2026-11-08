# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目定位

TileLink 的 cycle-accurate C++ 模型，最终服务于 CPU simulator。
拓扑为 **N master → `TlXbar`（仲裁 + source ID 重映射）→ 1 slave（模拟 cache）**
（N >= 1；`N == 1` 是合法退化情形）。多 slave / 宽度转换 / 协议降级不在范围内。

conformance level 由 `LinkParams::level` 门控（`Level{UL, UH, C, None}`，默认 `UL`）：
**TL-UL**、**TL-UH 的 Atomic + Hint**、多 master / crossbar、**TL-C** 全部完成
（testbench + DUT 两侧都已交付，见「当前状态」）。**TL-UH 的 burst 不做**——
cache 工程改走「加宽总线到 64B，line == beat == 一拍」的路线（决定 D1），
所以本模型里永远只有单 beat 消息。

**两级 cache 工程（L1 × 最多 4 + L2 + DRAM）。** R0（总线加宽到 w = 64）与
R1（单 L1 + L2 + DRAM）已实现；R2（4 × L1 + xbar）已完成 Siyuan 双核集成，
新增独立多 cache fixture 与 8 条回归。双核设计及验证范围见
`docs/superpowers/specs/2026-11-08-siyuan-dual-cache.md`。
R1 采用 TL-C 上游、data non-inclusive / metadata-inclusive L2，见
`docs/superpowers/specs/2026-08-22-cache-hierarchy-design.md`。
范围决定见 `docs/superpowers/specs/` 里该轮的设计文档。分工：加宽与全部测试用例由
设计方交付，`L1Cache` / `L2Cache` 两个 DUT 由开发者实现，DRAM 复用现成的 `TlSlave`。

项目采用**测试先行（TDD）**：testbench 与全部用例先写好，DUT 由开发者填。这条分工边界是硬约定：

| 目录 | 归属 | 内容 |
|---|---|---|
| `include/tl/`、`src/` | 开发者实现（DUT） | `TlMaster`、`TlSlave`、`TlXbar` |
| `tb/`、`test/` | 设计方提供（规格） | monitor、xbar checker、scoreboard、stub、fixture、全部用例 |

**改代码前先确认自己在哪一侧。** 测试只依赖 `include/tl/` 中的声明；当一条集成测试失败时，默认假设是
DUT 有 bug，而不是去改 `test/` 让它变绿——那等于删掉规格。

参考资料（`§x.y` / `Table n` 一律指 spec PDF）：

- `tilelink_spec_1.8.1.pdf` —— 仓库根目录，权威出处
- `docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md` —— 设计规格：tick 契约、20 条不变式、用例清单、附录 A 规则速查、附录 B spec 勘误
- `docs/superpowers/plans/2026-07-29-tl-ul-testbench-part{1,2}.md` —— 实施计划 + **附录：as-built 状态与交付后修正**（含端口接口被重新设计的记录）
- `docs/superpowers/specs/2026-08-05-tl-uh-atomic-hint-design.md` / `plans/...-part{1,2}.md` —— TL-UH Atomic + Hint 轮
- `docs/superpowers/specs/2026-08-10-multi-master-xbar-design.md` / `plans/...-part{1,2}.md` —— 多 master + crossbar 轮（本轮）
- `docs/tilelink-messages.md` —— 按通道的消息分类与强制响应配对表
- `docs/tilelink-signal-mapping.md` —— 每条消息 → 通道信号的逐字段映射（Must be /
  Reserved / Ignored 三种约束的区别、param 的四套编码、`Chan*` 结构与 spec 信号的对应、
  spec 自身的 12 处错误）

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
| 3 个 C fixture（`MultiCTb` / `StubCTb` / `RealXbarStubCTb`，`tb/multi_c_tb.h`） | 同上，但紧凑图是**五通道**（a/b/c/d/e 各 valid+ready）——少一列都会丢掉 Probe/GrantAck 的时序线索 |
| 4 个单 link fixture（`TlTb` / `StubTb` / `RealMasterStubSlaveTb` / `StubMasterRealSlaveTb`） | 只有一段 `完整信号图`。单 link 下紧凑图是它的真子集，加了只是噪音 |

波形的 `a_data` / `d_data` 两列**按 `w` 渲染**：`w <= 8` 时逐字符等于加宽前的 `0x%016llx`
（TL-C 之前那批波形仍可当 diff 基线；R0 的迁移就是靠「362 份波形逐字节不变」验收的），
`w > 8` 时是 `0x<首 8B>+<全拍指纹>`——一行一拍是硬约束，64 字节印不下 128 个十六进制字符。
指纹对任何字节的变化敏感，但要看具体差在哪一字节，去读 scoreboard 的逐字节 diff。
`a_mask` 列同理按 `ceil(w/4)` 位十六进制。

`TL_WAVE=all` 全跑约 360 份，不是 559 份——其中有相当一批根本不经过这 10 个 fixture
（`MonitorTest` 56、`ScoreboardTest` 25、`StubSlaveTest` 15、`WideBusTypesTest` 9 等直接测
组件或纯函数），没有周期数据可转储。实测 559 条产出 367 份，别去找那 192 个「丢失」的文件。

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

#### 崩溃波形 `wave_<Suite>.<Test>.crash.txt`

上面那套挂在 fixture 的 `TearDown()` 上，而 `assert()` → `abort()` 与段错误都让进程当场
死：gtest 不调 `TearDown()`、对象不析构、`std::cout` 攒下的输出连 flush 都没有。于是
**最需要波形的那类失败**（`ctest` 报 `Subprocess aborted` / `SEGFAULT`）本来一份都没有。

`tb/wave_log.{h,cc}` 的 `wave_arm_crash_dump()` / `wave_disarm_crash_dump()` 补上这条
路径：10 个 fixture 的 `build()` 末尾注册、`TearDown()` 开头注销，信号处理器在进程死
之前落一份带 `.crash` 后缀的波形并往 stderr 回显路径。不需要自定义 `main`（处理器在
第一次 arm 时惰性安装），所以 `CMakeLists.txt` 没动。

四条要点：

- **崩溃照旧向上传**：转储完恢复 `SIG_DFL` 再 `raise`，`ctest` 仍然看到
  `Subprocess aborted`（退出码 134）。绝不能把崩溃吞掉——那会让一次 abort 伪装成通过。
- **`.crash` 后缀不覆盖正常波形**。一次崩溃后目录里可能同时有两份同名文件，语义不同：
  没后缀那份可能是上一次跑绿时留的。数「本次崩了几个」要 `ls *.crash.txt`。
- **遵循 `TL_WAVE`**：判据是 `wave_should_write(true)`，`off` 时不写，但会往 stderr 说
  一句为什么没写——否则「off 生效」与「转储坏了」现象完全一样。
- **ASan 构建下只接管 `SIGABRT`**，不碰 `SIGSEGV`/`SIGBUS`/`SIGFPE`（`TL_WAVE_UNDER_ASAN`
  编译期分支）。ASan 自己装了 SIGSEGV 处理器，顶掉它等于拿一张波形换掉本项目最值钱的
  诊断。ASan 不接管 `SIGABRT`，所以 sanitizer 构建下 assert 一样有崩溃波形。

严格来说处理器不是 async-signal-safe（组装波形要拼字符串、要分配）。这是刻意取舍：
进程已经在崩溃路径上，拿到诊断比信号安全更值钱。处理器自带重入保护，里面再崩会直接
放行到默认处置。

### 当前状态

**当前基线：734 条（2026-11-08）= 协议层 559 + cache 自检 40 + cache DUT 135。**
原有协议层 559 条全部保留；R1 已结束预期红阶段，任何失败都是回归。
实现与验证记录：`docs/superpowers/plans/2026-11-08-cache-r1-implementation.md`；
双核集成：`docs/superpowers/plans/2026-11-08-siyuan-dual-cache-implementation.md`。

```bash
cmake --build build --target check
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'   # 期望 734 tests / 0 failed
```

559 = TL-C 轮交付时的 545 + **cache 工程 R0（Beat 加宽）的 14 条**
（`test/test_wide_bus.cc`：9 条 types 原语 + 5 条 w = 64 端到端）。545 那部分**全部
仍跑在 w = 8 上**，它们的作用是证明加宽没有改变旧行为；证明「w = 64 真的能用」是
新增那 14 条的职责。两件事不能混：只有前者时，宽链路要等到 R1 的 L1/L2 DUT 一起
上线才第一次被执行，那时一个失败分不清是载荷类型的锅还是 cache 状态机的锅。

TDD 的红组阶段已经结束：不再有「预期红」名单，也不必再按 suite 前缀分类失败。
`MultiCacheTest` 的 8 条新增用例保留六条链路的 monitor、xbar/coherence
checker 与全量失败/崩溃波形；普通、sanitizer 和 tidy 门槛均包含它们。

设计规格：`docs/superpowers/specs/2026-08-11-tl-c-design.md`（范围决定 D1–D9、
tick 契约扩展、directory 状态机、用例清单、规则速查都在里面）。
绿组（checker 负向自检，不依赖 C DUT）：`StubCTest` / `CohCheckerTest` / `CCheckerTest`。
红组（依赖 C DUT）：`COpsTest` / `CPermTest` / `CProbeTest` / `CContentionTest` /
`CReleaseRaceTest` / `CBackpressureTest` / `CTimingTest`。

**实现者先读 spec §6 的 DUT 义务与 §7.5 推出的事务契约**：pushed Acquire 的
done() 项来自 Grant{,Data}；pushed Get/Put/Atomic/Hint 一律原样上线 A 通道
（§9.4：manager 先 Probe 回收权限再服务），scoreboard 的 apply 点仍是下游 A
握手。红组用例全部按这个契约写，偏离它会让绿组判据失效。

历史判据不要再用：TL-C 轮交付期的 `grep -cvE 'COps|CPerm|CProbe|...'`（482 绿 + 63 红）、
多 master 轮的 `grep -cvE 'Xbar|MultiMaster|...'`（367 绿 + 56 红）、TL-UH 轮的
`grep -vE 'Atomic|Hint'`（292 绿 + 24 红）、xbar 轮的 423/423 全绿都已结束。

**两处规格侧裁定（2026-08-20，改的是 `test/` 而非 DUT，理由记在各自用例里）：**

- 线上 Get 对第三方 holder 的 probe cap 定为 `toB`（设计文档 §2.3），不是 `toT`。
  连带 `CReleaseRaceTest.WireGetDuringEvictionReleaseWindow` 的终态断言从「m0/m1 恰
  一个持 T」改成顺序无关的「m1 非 N、m0/m2 为 N」——持有者是 T 还是 B 取决于 Get 与
  peer Acquire 谁先被仲裁，那不是协议要求。
- `CReleaseRaceTest.VoluntaryReleaseEventuallyAckedUnderPressure` 的 `cap_lines` 由 1
  提到 2（该用例不再走 `build_cap1()`）。**代价**：cap 为 2 后它一条自愿 Release 都不
  再产生（实测 C 通道只剩 ProbeAck），用例名承诺的覆盖已由其余 4 条 `Eviction*` /
  `AlternatingEvictionPingPong` 承担。

红了先按上面的分工边界定位：**默认假设是 DUT 有 bug**，不要改 `test/` 让它变绿。
唯一的例外是能证明该断言**对任何合规 DUT 都不可能满足**——`test_atomic.cc` 的串行化
守卫就出过一次（`K=4, latency_n=3` 时 `ASSERT_LT(done()[K-1].a_cycle,
done()[0].d_cycle)` 恒假，因为 A 通道一周期只能握手一次 ⟹ 需要 `latency_n >= 请求条数`）。
门槛是「拿出恒假的证明」，不是「看起来 DUT 没错」。

TL-UH 那轮的规格与实施记录见 `docs/superpowers/specs/2026-08-05-tl-uh-atomic-hint-design.md`
与 `docs/superpowers/plans/2026-08-05-tl-uh-atomic-hint-part{1,2}.md`（两份 plan 末尾各有
「as-built 状态与交付后修正」附录，记录了执行时对计划的偏离与理由）。

**sanitizer 构建必须一起跑，它不是可选项。** 本项目已经出现过三处只有 ASan/UBSan 才看得见、
普通构建照常报绿的 bug（denied 请求越界访存、空 queue 上 `front()`/`pop()` 取到垃圾 Txn）：

```bash
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j \
  && (cd build-asan && ctest --output-on-failure)
```

**`--output-on-failure` 不能省。** 不加它 `ctest` 会把测试输出整个吞掉，于是
`ctest 2>&1 | grep -c AddressSanitizer` **结构上恒为 0** —— 一份看起来干净的报告。
2026-08-11 那轮就是这么让一个真实的 heap-buffer-overflow（`run_until_captured` 越界读
`want[l]`）在错误判据下静默存活了好几轮的。判据本身也要 grep `ERROR: AddressSanitizer`
而非裸 `AddressSanitizer`，后者会被 ASan 自己的无害说明行匹配到。

`.vscode/tasks.json` 里那条「仅非 DUT（应 163/163）」的排除清单**已经过期**，别当基线用；
现在按上面那两条命令核对。

## 架构要点

### tick 契约（最重要的一条，见 spec §5）

顶层每周期**严格按此顺序**推进，`master.tick()` → `slave.tick()` → `monitor.sample(cycle)`。
多 master 拓扑扩展为 `master[0..N-1].tick()`（**link_id 升序固定**）→ `xbar.tick()` →
`slave.tick()` → 各 monitor `sample()` → `TlXbarChecker::sample()`。xbar 上游是 slave 角色、
下游是 master 角色，四个端口角色的组合/寄存属性由该顺序完全决定（见 `include/tl/xbar.h`
头注与 multi-master spec §3.4）。单 master 直连（`TlTb`）仍是上表的顺序。
由此推出的不对称职责，DUT 都必须遵守：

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

**端口成员一律通过访问器读写，不要直接碰 `sig` / `valid` / `ready` / `fired`。** 两侧各有一套，
按"谁驱动"分：

| | 发送侧 `OutPort`（驱动 sig/valid） | 接收侧 `InPort`（驱动 ready） |
|---|---|---|
| 驱动 | `set_signal(s)`、`signal().字段 = ...`、`set_valid()` / `unset_valid()` / `set_valid(b)` | `set_ready()` / `unset_ready()` / `set_ready(b)` |
| 读自身 | `is_valid()` | `is_ready()` |
| 读对侧 | `is_ready()` | `is_valid()`、`get_signal()` |
| 握手 | `has_fired()`、`clear_fire()` | `fire()`、`has_fired()` |
| 接线 | `is_bound()` | `is_bound()` |

四条要点：

1. **写用 `signal()`，读用 `get_signal()`**（后者返回 `const&`）。没有 `signal() const` 重载——
   于是 diff 里出现 `signal()` 就一定是写。
2. **未 bind 的端口读对侧会 assert**（具名诊断，不是段错误）。tb 里有意"只接一半"的可选通道
   （level < C 时不接 B/C/E）必须先问 `is_bound()`，见 `tb/stub_slave.cc` 的 C/E 守卫。
3. **`clear_fire()` 只在发送侧**。`InPort` 没有它：谁 present 谁退休，两侧各退休一次会把同一个
   beat 算作两次握手。
4. 唯一的例外是 `bind()` 自身与 `test/test_port.cc` 的两个接线自检用例——它们断言的就是那四根
   指针本身，`is_bound()` 只看其中一根，表达不出"每一根都为空"。

### testbench 组件与职责切分

- **`tb/monitor.{h,cc}` `TlMonitor`** —— 常驻协议 checker，每 link 的线级不变式，每条对应 `namespace tl::rule` 里一个
  具名常量（规则文本以稳定短 id 开头，便于测试精确比对）。违规记入 `violations()`，不在内部 `ADD_FAILURE`。
  同时维护 32 周期终端波形 + 全量落盘（`waveform()` / `waveform_full()`）与前进性看门狗（`WatchdogLimits`：
  `d_stall_limit`、`outstanding_limit`、`a_stall_limit`；TL-C 追加 `b_stall_limit`、`probeack_limit`、`grantack_limit`、
  `releaseack_limit`、`xbar_b/c/e_forward_limit`，**追加到末尾**）。`attach_c()` 挂上 B/C/E 三口后检查 C 级规则
  （opcode/param/echo/source-sink 唯一性，规则文本见 `tb/rules.h`）。
  两条结构性规则（同周期 `ready`→`valid` 组合路径、payload 在 `ready` 拉低同周期改变）**无法采样观测**，由
  tick 契约保证，monitor 不假装覆盖。另有一条**故意不检测**：`valid` 保持性——TileLink 的 `valid` 可撤回
  （§4.1/§5.1），按 AXI 习惯断言会把合法实现判红。
- **`tb/coh_checker.{h,cc}` `TlCohChecker`**（TL-C 新增）—— 权限参考模型 checker：per-line × per-master 的
  {N,B,T} 参考表按线上握手折算，查权限迁移合法性、INV-P1/P2、§9.2 序列化四条、GrantData 新鲜度
  （`COH_*` 规则族，设计文档 §7.1）。`perm_of(m, line)` 是测试可读的参考权限视图。
- **`tb/scoreboard.{h,cc}` `TlScoreboard`** —— 参考内存模型，只管数据正确性；协议合法性归 monitor。失配记入
  `mismatches()`（同样不自行 `ADD_FAILURE`，否则它自己的负向单测无法验证）。TL-C 追加 `apply_writeback()`：
  ProbeAckData/ReleaseData 下游握手时把脏 line 折算进参考内存。
- **`tb/stub_master.{h,cc}` / `tb/stub_slave.{h,cc}`** —— 信号级驱动，可注入任意组合**包括非法值**，是 checker
  负向自检的前提（未经负向验证的 checker 等于没有）。
- **`tb/ready_pattern.{h,cc}` `ReadyPattern` / `ReadyGen`** —— 背压激励，**testbench-only**。两个 DUT 类不得有任何
  测试专用旋钮（曾把 `ReadyPattern` / `set_max_outstanding` 放进 DUT，已作为设计错误修正）。同 seed 必然同序列。

### 十个 fixture，按「谁被测、谁施压」选

单 link（`tb/tb.h`、`tb/stub_tb.h`）：

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `TlTb`（`tb/tb.h`） | 真 master + 真 slave + monitor + scoreboard | 功能与有机背压（`latency_n × depth`） | 依赖 DUT |
| `StubTb`（`tb/stub_tb.h`） | stub ↔ stub + monitor | checker 负向自检，可构造任意非法信号 | **全绿** |
| `RealMasterStubSlaveTb` | 真 master + stub slave | 给 master 施加任意/随机 A 侧背压 | 依赖 DUT |
| `StubMasterRealSlaveTb` | stub master + 真 slave | 唯一能触发 slave「被拒后必须重新 present」（§5 rule 2）的手段 | 依赖 DUT |

多 master（`tb/multi_tb.h`，多 master + crossbar 轮加入）：

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `MultiMasterTb` | N 真 master + 真 xbar + 真 slave + (N+1) monitor + checker + scoreboard | 功能、并发、背压、时序、quiescent 前进性 | 依赖 xbar DUT |
| `StubXbarTb` | N stub master + stub xbar + stub slave | xbar checker 的负向自检，可注入任意非法 xbar 行为 | **全绿** |
| `RealXbarStubTb` | N stub master + 真 xbar + stub slave | 给真 xbar 施加任意上/下游背压；唯一能触发 xbar「D beat 被拒后重新 present」的手段 | 依赖 xbar DUT |

TL-C（`tb/multi_c_tb.h`，TL-C 轮加入；全部带 coh checker，除 `RealXbarStubCTb`——脚本化片段流会让权限参考表误报）：

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `MultiCTb` | N 真 caching master + 真 xbar + 真 manager + (N+1) monitor + xbar checker + coh checker + scoreboard | C 功能、权限迁移、竞争、Release 撞车、时序、quiescent | 依赖 C DUT |
| `StubCTb` | N stub master + stub xbar + stub manager + 全部 checker | coh/monitor/xbar checker 的 C 规则负向自检 | **全绿** |
| `RealXbarStubCTb` | N stub master + 真 xbar + stub manager | 真 xbar 的 B/C/E 路由与背压；唯一能触发 xbar「B/C/E beat 被拒后重新 present」的手段 | 依赖 xbar C 扩展 |

`TlTb::TearDown()` 是兜底网：自动断言无违规、master `idle()`、两侧无悬空 `valid`，并在失败时补一份波形。
负向用例置 `expect_violations_ = true` 关掉它。`run_until_idle(budget, expect_timeout)` 的第二个参数用于故意
期待超时的负向用例——不加它，`EXPECT_FALSE(run_until_idle(...))` 会因内部 `ADD_FAILURE` 永远失败。

### 失败报告是刻意设计的

违规自带 spec 出处、失败时转储 ASCII 波形、scoreboard 按字节 diff 并标出 active lane（避免把 don't-care lane
的差异当 bug）、`run_until_idle` 超预算时打印在途事务表与两侧 valid/ready。定位 cycle-accurate 问题时**先读这些
输出再动手改代码**，而不是加 printf。

终端里那份 ASCII 波形只有尾部 32 拍——**全量周期历史另有落盘**，在
`<构建目录>/wave/wave_<Suite>.<Test>.txt`，见上面「[波形落盘](#波形落盘)」。跑几百拍才失败的
用例，终端那 32 拍往往全是空闲态，必须去读文件。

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
- **总线宽度上限是 `w = 64`**（cache 工程 R0 从 8 提上来的）。`mask_t` 是 `uint64_t`；载荷是
  `struct Beat`（容量恒 64 字节、有效宽度是运行时的 `p.w`）。三条要点，改任何一处前先读 `types.h` 的头注：
  - **`Beat` 的隐式转换是单向的**：`uint64_t -> Beat` 隐式（于是 `t.data = 0x1122...` 原样编译），
    `Beat -> uint64_t` 只有具名的 `beat_get_u64` / `u64_of_beat`。把 `data` 当整数算（`>>`、`&`、`^`）
    一律编译失败——那正是需要人重新想一遍的站点。
  - **「高于 `w` 的字节恒 0」是不变式**，`operator==` 靠它无条件比全部 64 字节（`beat_fill` 因此必须收
    `LinkParams`）。破坏它的后果是 w = 8 的比对在看不见的字节上失配。
  - **整拍掩码写 `full_mask(p)`，别写 `0xff` 或 `(1u << p.w) - 1`**：前者在 w = 64 上只盖住 1/8 条 line
    （而 scoreboard 只比 active lane，查不出来），后者是 UB。同理 line 对齐写 `address_align(p, addr)`，
    它的粒度来自 `p.w` 而不是 `sizeof`。
- **atomic 的宽度是 `[kMinAtomicSize, kMaxAtomicSize]` = 4B..8B 两端都有界。** 上界是 R0 加的：w = 64 上
  `a_size = 6` 协议合法，而两边的 ALU 都在 `uint64_t` 上算。DUT 回 `denied`，scoreboard 必须镜像同一条
  上界——参考模型比 DUT 宽松是最坏方向的不一致。
- `EveryK` 背压的 `offset` 默认 0 意味着**第 0 周期就是高**。想制造「第一拍就被拒」需要 `offset = 1`，否则
  被拒/重新 present 的路径根本不会被走到，测试绿得毫无意义。
