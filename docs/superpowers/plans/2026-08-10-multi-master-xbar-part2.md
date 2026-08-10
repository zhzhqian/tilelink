# 多 master + Crossbar 实施计划 · Part 2：依赖 xbar DUT 的用例（红组）与基线切换

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended)
> or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax
> for tracking.

**Goal:** 交付 spec §8.3 红组全部用例：`test_multi_master.cc` / `test_multi_backpressure.cc` /
`test_multi_timing.cc` / `test_multi_fairness.cc`（共约 56 条），并把 `CLAUDE.md` 基线切换为
「351 绿 + 56 红」。

**Architecture:** 全部用例跑在 Part 1 的三个 fixture 上（`MultiMasterTb` / `RealXbarStubTb`）。
`src/xbar.cc` 仍是空骨架，这些用例**预期全红**——与前两轮同构的测试先行：红不是失败，
是待交付的规格。

**Tech Stack:** C++17、CMake ≥ 3.20、GoogleTest。

**规格出处：** `docs/superpowers/specs/2026-08-10-multi-master-xbar-design.md`。承接
`docs/superpowers/plans/2026-08-10-multi-master-xbar-part1.md`（Task 1-8，351/351 全绿）。

---

## 分工边界（硬约定）

| 目录 | 归属 |
|---|---|
| `include/tl/`、`src/` | 开发者实现（DUT）。本 Part **完全不碰** |
| `tb/`、`test/` | 本 Part 实现 |

## 两个基线口径

| 口径 | 数值 |
|---|---|
| Part 1 遗产（每个 Task 结束必须保持） | 351 条全绿，一条都不能红 |
| 本 Part 新增 | 约 56 条，**全部预期红**（xbar 骨架无行为） |

红的判据：失败项全部匹配 `Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure` 前缀
（gtest 的 suite 名）。每个 Task 结束跑：

```bash
cd /workspace/zq/architecture/tilelink/build
ctest 2>&1 | grep -E 'tests passed|tests failed'
ctest 2>&1 | grep '\*\*\*Failed' | grep -cvE 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure'
# 第二条期望输出 0：没有任何非红组用例失败
```

**注意**：骨架 xbar 下的红失败形态是 `run_until_idle` 超预算（ADD_FAILURE + 死锁报告）
叠加 checker 的 `XBAR_A_STALL`——这是预期噪音，不是 bug。若有红测试在骨架下**意外变绿**，
先确认它不是空转假绿（断言真的依赖转发结果），确认后再在 as-built 附录记录。

## 通用规则（沿用 Part 1）

- 用 `cmake --build build --target check`，不裸跑 `ctest`。
- **每个 Task 最后跑 sanitizer 构建**。红组在 ASan 下的失败也必须是干净的 gtest 断言失败，
  不能有 ASan 报告（骨架无行为，理论上碰不到内存错误；碰到就是 tb 自己的 bug）。
- timing 用例的串行化守卫预算规则（spec §8.4）：**budget >= 总请求条数**（下游 A 单通道，
  N 个 master 的请求最终都要串行通过它），不是每 master 的条数。

---

### Task 9：`test/test_multi_master.cc` —— 功能与并发（24 条，fixture `MultiMasterTest` = `MultiMasterTb`）

**Files:**
- Create: `test/test_multi_master.cc`

- [x] **Step 1: 24 条用例清单**

每个 master 用**可区分的 data pattern**（spec §8.3）：master i 的写数据统一为
`pattern(i, k) = (0xA0 + i) << 56 | k`，读回比对同一 pattern——「响应被对调」这类 bug
端到端数据比对抓不到，只有 pattern 区分才抓得到。

| # | 用例 | 场景与断言 |
|---|---|---|
| 1 | `SingleMasterDegenerateMatchesDirectTb` | N=1：Get/PutFull 往返；`d_cycle == a_cycle + latency_n + 2`；`retire == d + 1`（spec §3.6 的退化路径，`1<<0`/`>>0` 边界） |
| 2 | `SingleMasterPutPartialRoundTrip` | N=1 PutPartialData 部分 lane 往返 |
| 3 | `TwoMastersIndependentRangesGet` | N=2 各 4 条 Get，地址区间不相交，pattern 比对 |
| 4 | `TwoMastersIndependentRangesPutFull` | 同上 PutFull，结束后 peek 内存逐 master 比对 |
| 5 | `TwoMastersIndependentRangesPutPartial` | 同上 PutPartial（mask 透传正确性） |
| 6 | `FourMastersIndependentRangesRoundTrip` | N=4 混合 opcode，down.o 自动推导 |
| 7 | `TwoMastersSameAddressWritesSerialize` | m0/m1 各 PutFull 同地址（数据 X≠Y）；两者都完成、无 scoreboard 失配；终值 ∈ {X, Y}（spec §7.2：串行化点顺序未知，但必须一致） |
| 8 | `TwoMastersSameAddressReadWriteTwoPhase` | 第一相只 push m0 Put X 并 run_until_idle；第二相 push m1 Get → 必返回 X（确定性） |
| 9 | `AtomicFromTwoMastersSameAddressSerializes` | 初值 0；m0/m1 各 ADD 1 同地址；两条响应旧值集合 == {0, 1}；终值 == 2 |
| 10 | `UhMixedAtomicAndHintThroughXbar` | level=UH：m0 ArithmeticData、m1 Intent、两 master 穿插 Get/Put；HintAck/旧值/内存效果全部按 UH 语义 |
| 11 | `SingleMasterSaturates16Sources` | N=1、slave depth=16、latency=1：一次 push 16 条 Get ⟹ 16 个 source 全在途；全部完成且 pattern 正确 |
| 12 | `FourMastersSaturateDownstreamSourceSpace` | N=4、down.o = up.o + 2 恰好、每 master 4 条在途：下游 source 值域打满；响应全部回到正确 master |
| 13 | `DeniedResponseRoutedToRequestingMaster` | m1 发范围外 Get；m1 收到 denied，m0 的响应不受影响 |
| 14 | `DeniedPutDoesNotCorruptMemory` | 跨 master：m0 denied Put 后 m1 读该地址仍是 poke 初值 |
| 15 | `DataPatternsDistinguishMasters` | N=4 全部写读同一组地址（各写各的 pattern 后各自读回）；done() 数据逐条与本 master pattern 比对——响应对调在此必红 |
| 16 | `ConcurrentBurstAllMasters` | N=4 × 8 条混合，独立区间，run_until_idle 成功 |
| 17 | `SourceReuseAcrossMastersIndependent` | m0/m1 都从 source 0 起（alloc 必然）；交叉 pattern 证明响应不串 |
| 18 | `PutPartialPartialLanesThroughXbar` | 多种 mask/size 组合经 xbar 后内存逐 lane 正确 |
| 19 | `GetSizeVariantsThroughXbar` | size 0..3 全扫 |
| 20 | `TwoMastersInterleavedPushOrder` | 交替 push m0,m1,m0,m1…；每 master 的 done() txn_index 集合 == push 集合（不比顺序，spec 未钉 per-link 重排） |
| 21 | `XbarIdleAfterAllDone` | run_until_idle 后显式断言 `xbar_->idle()`、两侧无悬空 valid |
| 22 | `PokePreloadVisibleToAllMasters` | poke 初值后 N 个 master 都读得到 |
| 23 | `MixedOpsContendedSmallRange` | N=4 全部打同一 64B 区域内的不同地址；完成且数据正确 |
| 24 | `SixteenOutstandingAcrossTwoMasters` | N=2 各 8 条在途（共 16），slave depth=16 |

- [x] **Step 2: 构建 + 验证基线形态**

```bash
cmake --build build --target check 2>&1 | tail -3
# 期望：351 绿 + 24 红，红全部是 MultiMasterTest.*
cd build && ctest 2>&1 | grep '\*\*\*Failed' | grep -cvE 'MultiMaster'   # 期望 0
```

抽查 2 条失败输出：应为 run_until_idle 超预算 + XBAR_A_STALL 噪音，无 ASan 报告。

- [x] **Step 3: sanitizer + 提交**

```bash
git add test/test_multi_master.cc
git commit -m "test(xbar): 多 master 功能与并发 24 条（测试先行，DUT 待实现）"
```

---

### Task 10：`test/test_multi_backpressure.cc` —— 背压（14 条）

两个 fixture：`XbarBackpressureTest`（= `RealXbarStubTb`，stub master 可拨 d_ready pattern，
是唯一能触发「D beat 被拒后重新 present」的手段）与 `MultiMasterBackpressureTest`
（= `MultiMasterTb`，真 master 的有机背压 + slave depth×latency 矩阵）。

**Files:**
- Create: `test/test_multi_backpressure.cc`

- [x] **Step 1: `XbarBackpressureTest` 8 条**

1. `DRejectedThenRePresented`：master0 d_ready = `EveryK{k=4, offset=1}`（**offset=1 第一拍必拒**，
   CLAUDE.md 陷阱）；drive 一条 Get；最终 capture 成功；中途存在 `up_d(0).valid && !m_->D.ready`
   的拍（重新 present 的直接证据）；零违规。
2. `PerLinkDReadyPatternsMixed`：link0 Always、link1 EveryK{k=3, offset=1}、link2 Random{seed=42, percent=50}；
   三 link 各 drive 3 条；全部完成、零违规。
3. `DownstreamAStallThenRelease`：stub slave a_ready `Never`，drive 2 条跑 100 拍（beat 被 xbar
   收下、卡在内部）；切 `Always`；全部完成。（100 < xbar_a_forward_limit=512，不误报 NO_DROP。）
4. `DownstreamABackpressureEveryK`：slave a_ready `EveryK{k=2, offset=1}`；多条完成。
5. `UpstreamAndDownstreamBackpressureCombined`：上游 d_ready 随机 + 下游 a_ready EveryK。
6. `RandomDReadyFixedSeedReproducible`：同 seed 跑两遍（两个 build），逐拍 captured 序列与
   完成周期数完全一致。
7. `AllLinksContendForSingleDownstream`：N=4 同时 drive，slave latency=3；全部完成。
8. `XbarIdleAfterBackpressureDrains`：背压排空后 `xbar_->idle()`、无悬空 valid。

- [x] **Step 2: `MultiMasterBackpressureTest` 6 条**

9. `SlaveDepthLatencyMatrix`：循环 depth ∈ {1,2,4} × latency ∈ {0,1,3}（9 组），每组 rebuild，
   N=2 各 4 条；全部完成、零违规。
10. `FullLoadFourMastersSlaveDepthOne`：N=4 × 8 条，slave depth=1 latency=1，满负荷。
11. `MasterDBufferDepthOneAbsorbsConcurrentResponses`：cfg.d_buf_depth=1、slave latency=0 depth=4：
    响应可能在 master 侧堆积（latency 0 + 多笔在途）；全部完成。
12. `BackpressureDoesNotCorruptData`：depth=1 latency=2 + pattern 比对。
13. `SoakMixedLoadN4`：N=4 × 16 条混合 opcode，depth=2 latency=2；soak。
14. `NoWatchdogViolationsUnderWorstCombo`：最差组合跑完后显式断言 monitors + checker 零违规
    （尤其无 XBAR_A_STALL / NO_DROP）。

- [x] **Step 3: 构建 + 基线形态（351 绿 + 38 红，红全属 MultiBackpressure/Xbar 前缀）+ sanitizer + 提交**

```bash
git add test/test_multi_backpressure.cc
git commit -m "test(xbar): 多 master 背压 14 条（测试先行，DUT 待实现）"
```

---

### Task 11：`test/test_multi_timing.cc` —— 时序（10 条，fixture `MultiTimingTest` = `MultiMasterTb`）

文件头注释**必须**写清两个数的区别（spec §3.6）：纯 spec 下界 `+1` vs 本项目约定 `+2`
（义务 8b 寄存转发）；`d_cycle >= a_cycle + latency_n + 2` 中 `latency_n` 是 fixture 配置，
checker 的 `XBAR_LATENCY_MIN` 只断言与配置无关的 `+2` 常量部分。

**Files:**
- Create: `test/test_multi_timing.cc`

- [x] **Step 1: 10 条用例**

1. `LowerBoundHoldsUnderNoBackpressure`：N=2，latency ∈ {0,1,2,3} 循环 rebuild；每条响应
   `d_cycle >= a_cycle + latency + 2`。
2. `EqualityHoldsWhenUncontended`：单 master 活跃（或 N master 依次独占），无背压：
   `d_cycle == a_cycle + latency + 2` **等号**（实现约定，文件头已标）。
3. `RetireIsDPlusOne`：全部用例场景下 `retire_cycle == d_cycle + 1` 恒成立。
4. `LowerBoundHoldsUnderContention`：N=4 并发满负荷；下界仍成立（实际值可远超）。
5. `LatencyZeroSlaveStillWorks`：latency=0、depth=2：`d == a + 2`；这是 D 方向 skid buffer
   义务（spec §3.5）最紧的形态。
6. `XbarABufferDepthDoesNotChangeLowerBound`：a_buf_depth ∈ {1, 4}：下界与无竞争等号均不变。
7. `XbarDBufferDepthDoesNotChangeLowerBound`：d_buf_depth ∈ {1, 4} 同上。
8. `DeeperXbarBuffersNeverSlower`：N=4 并发同场景，a_buf 1 vs 4 的总完成周期：deep <= shallow。
9. `SequentialSameMasterPipelined`：m0 连 push 8 条 Get，slave depth=8 latency=1；
   完成周期呈流水（相邻 d_cycle 间隔 <= 2），下界成立。
10. `SerializationGuardBudgetRule`：把 spec §8.4 陷阱钉成用例——2 master × 4 条、latency=6
    （>= 总条数 8 - 2），断言 `m0.done()[3].a_cycle < m0.done()[0].d_cycle` 成立且
    run_until_idle 预算取总条数 ×(latency+3) 足够。

- [x] **Step 2: 构建 + 基线形态（351 绿 + 48 红）+ sanitizer + 提交**

```bash
git add test/test_multi_timing.cc
git commit -m "test(xbar): 多 master 时序 10 条（测试先行，DUT 待实现）"
```

---

### Task 12：`test/test_multi_fairness.cc` —— quiescent 前进性（8 条，fixture `MultiFairnessTest` = `MultiMasterTb`）

文件头注释写清 spec §5.3：公平性**不是**协议不变式（§5.2 允许无限期拒 A），这里测的是
quiescent 前进性——有限请求 + 有限 budget 必须完成。

**Files:**
- Create: `test/test_multi_fairness.cc`

- [x] **Step 1: 8 条用例**

1. `QuiescentTwoMastersBothComplete`：N=2 各 4 条；run_until_idle（宽预算）成功。
2. `QuiescentFourMastersAllComplete`：N=4 × 6。
3. `SaturatedMasterDoesNotStarveSporadicOne`：m0 push 8 条；跑 10 拍；m1 push 1 条；
   run_until_idle 成功且 `m1.done().size() == 1`。
4. `AlternateBurstsComplete`：m0 burst → idle → m1 burst → idle → 双 master 同发 → idle。
5. `XbarAStallNeverFiresOnRealXbar`：满负荷长跑（N=4 × 12）后显式
   `!violations_contain(chk_->violations(), rule::kXbarAStall)` 且总违规为 0。
6. `CompletionCycleCountIsDeterministic`：同场景两遍 rebuild，run_until_idle 的完成周期相等
   （真路径无 RNG）。
7. `SporadicDuringSustainedLoad`：m0 每 idle 就补货（4 轮），m1 开局 1 条；终态全部完成。
8. `N1QuiescentBaseline`：N=1 退化基线完成。

- [x] **Step 2: 构建 + 基线形态（351 绿 + 56 红）+ sanitizer + 提交**

```bash
git add test/test_multi_fairness.cc
git commit -m "test(xbar): quiescent 前进性 8 条（测试先行，DUT 待实现）"
```

---

### Task 13：`CLAUDE.md` 基线切换

**Files:**
- Modify: `CLAUDE.md`

- [x] **Step 1: 更新「当前状态」一节**

要点：
- 基线：**351 绿 + 56 红**（总 407）；红的判据 `grep -E 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure'`。
- 拓扑描述从「一个 master + 一个 slave 直连」改为「N master → TlXbar → 1 slave（本轮 N≥1，
  单 slave；TL-C 下一轮）」，并注明 `include/tl/xbar.h` 的 12 条义务是 DUT 规格。
- 历史判据更新：`Atomic|Hint` 红名单判据已成历史，新增本轮红名单判据；开发者填完
  `src/xbar.cc` 后改回「全绿 407/407，任何一条红都是回归」。
- 目录归属表加 `TlXbar`。
- 引用本轮 spec 与两份 plan。

- [x] **Step 2: 全量验证 + 提交**

```bash
cmake --build build --target check 2>&1 | tail -3          # 351 绿 + 56 红
cmake -S . -B build-asan -DTL_SANITIZE=ON > /dev/null && cmake --build build-asan -j > /dev/null && (cd build-asan && ctest 2>&1 | tail -3)
git add CLAUDE.md
git commit -m "docs: CLAUDE.md 基线切换 —— 351 绿 + 56 红（多 master xbar 测试先行）"
```

---

## Part 2 终态

```
407 条总数：351 绿 + 56 红
红全部匹配 Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure 前缀
普通构建与 ASan/UBSan 构建各验证一遍；ASan 报告为 0（红全是干净的 gtest 断言失败）
```

### 下一步（不在本计划内）

开发者按 `include/tl/xbar.h` 的 12 条义务实现 `src/xbar.cc`，目标 407/407 全绿。
56 条红即待实现清单；`XBAR_*` 规则文本与失败报告（死锁快照、波形）直接指出缺口。

---

## 附录：as-built 状态与交付后修正

**执行日期：** 2026-08-10。Task 9-13 全部完成。

### 终态

```
407 条总数：351 绿 + 56 红
红 = 24 MultiMasterTest + 8 XbarBackpressureTest + 6 MultiMasterBackpressureTest
   + 10 MultiTimingTest + 8 MultiFairnessTest
非红组失败项：0（ctest | grep Failed | grep -cvE 'Xbar|MultiMaster|MultiTiming|MultiFairness|MultiBackpressure'）
ASan/UBSan 报告：0 —— 红全部是干净的 gtest 断言失败（run_until_idle 超预算 +
死锁报告 + XBAR_A_STALL 预期噪音）
```

计划预测「约 56 条红」，实际恰好 56 条，且**无一条在骨架下意外变绿**——每条用例
都真实依赖 xbar 的转发行为，没有空转假绿。

### 与计划的偏差

无实质偏差。仅一处编译期修正：`&pattern(i, k)` 不能取临时对象的地址，
先落局部变量再 `poke`。

### 下一步

DUT 侧：按 `include/tl/xbar.h` 的 12 条义务实现 `src/xbar.cc`，目标 407/407 全绿。
56 条红即待实现清单；失败报告（死锁快照里的各 link valid/ready、跨 link 紧凑波形）
与 `XBAR_*` 规则文本直接指出缺口。实现时最易踩的两点（spec §3.5/§4.1）：
下游 D 的输入缓冲是强制项（先承诺后知道），以及端口容器的一次性定尺寸。
