# 多 master + Crossbar Testbench 设计规格

- 日期：2026-08-10
- 状态：待用户审阅
- 参考：`tilelink_spec_1.8.1.pdf`（本仓库根目录）；`§x.y` / `Table n` 一律指该 PDF
- 前序：
  - `docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md`（TL-UL，已交付）
  - `docs/superpowers/specs/2026-08-05-tl-uh-atomic-hint-design.md`（TL-UH Atomic + Hint，已交付，316/316 全绿）
- 本轮**兑现**前序 spec §2.2 中列为「后续，与多 master 同一轮」的那一项：
  interconnect / 仲裁 / source ID 重映射（§6.4）

---

## 1. 背景与目标

TL-UL 与 TL-UH（Atomic + Hint）均已全绿。下一个目标是 **TL-C**，但当前框架的拓扑被硬编码为
**一个 master + 一个 slave 直连**，而 TL-C 的核心机制（coherence manager 通过 B 通道 probe 其他
master）在单 master 下根本无法构造。

因此本轮**只做多 master 基础设施**，仍停在 UL/UH 级别。这是刻意的范围切分：

| 子项目 | 内容 | 轮次 |
|---|---|---|
| **本轮** | N master + crossbar + 1 slave，A 通道仲裁、source ID 重映射、D 通道反向路由 | 本文档 |
| 下一轮 | TL-C：B/C/E 通道、permission 状态机、probe / grant / release | 独立 spec |

把两者拆开的理由是失败定位：若捆在一起，一条红无法区分「仲裁错了」和「一致性协议错了」。
本轮做完应当能在 UL/UH 级别跑全绿，为 TL-C 提供一个已验证的多 master 底座。

分工边界沿用前两轮，是硬约定：

| 目录 | 归属 | 本轮内容 |
|---|---|---|
| `include/tl/`、`src/` | 开发者实现（DUT） | `TlMaster`、`TlSlave`、**新增 `TlXbar`** |
| `tb/`、`test/` | 设计方提供（规格） | monitor、**新增 xbar checker**、scoreboard、stub、fixture、全部用例 |

**本轮交付形态：只交 tb + 用例。** `include/tl/xbar.h` 给完整声明与实现义务注释，
`src/xbar.cc` 留 TODO 骨架。交付时基线是「350 绿 + 56 红」，红的全部带
`Xbar` / `MultiMaster` / `MultiTiming` / `MultiFairness` 前缀；开发者填完 DUT 后转全绿。

---

## 2. 范围

### 2.1 本轮覆盖

- 拓扑从「1 master + 1 slave 直连」扩展为「**N master → 1 crossbar → 1 slave**」
- 每条 link 有独立的 `LinkParams`（`source` 位宽可不同，§6.4 末段）
- A 通道 N→1 仲裁
- source ID 重映射：`down_source = (link_id << up.o) | up_source`
- D 通道 1→N 反向路由：`link_id = down_source >> up.o`
- xbar 的前进性义务（§5 rule 2 / rule 3i）与 payload 透传
- 多 master 并发下的功能正确性、背压、时序下界、quiescent 前进性
- scoreboard 的多 master 化，含**跨 master 同地址写的串行化点**（见 §7）

### 2.2 本轮不覆盖

| 不覆盖 | 理由 |
|---|---|
| **N → M（多 slave）** | 需要地址解码表，是另一件事。TL-C 只需要单个 coherence manager，YAGNI |
| TL-C 的 B/C/E 通道 | 下一轮独立 spec |
| xbar 的宽度转换（不同 `w`） | 全 link `w` 必须相同。宽度转换器会拆分/合并消息，与纯路由是不同的 agent 类别 |
| xbar 的协议降级（不同 `level`） | 全 link `level` 必须相同 |
| 组合透传（零延迟）xbar | 需要两相 tick，改动项目最核心的契约。§5.2 明确认可有状态低吞吐仲裁器合规，故寄存 xbar 足够 |
| Burst（§8.3） | 与前一轮相同，仍未开始 |
| 响应乱序返回 | 与本轮正交，独立一轮 |
| **仲裁公平性作为协议不变式** | 见 §5.3。spec 原文认可固定优先级仲裁，把公平性写成不变式会把合规实现判红 |

### 2.3 为什么 crossbar 而不是多端口 slave

「让 `TlSlave` 长出 N 组 A/D 端口」是一个更省代码的选项（无 interconnect、无 source 重映射、
现有 monitor 原样实例化 N 份即可）。本轮**不选它**，选真 crossbar，理由是覆盖面：

真 crossbar 引入两类多端口 slave 不会引入的 DUT 行为，而它们都是 TL-C 的直接前置：

1. **source ID 重映射**（§6.4 末段的 crossbar 例子）。TL-C 下 B 通道的 `b_source` 也要经过同一套
   映射反向下发，映射错误会导致 probe 发给错误的 master。这是本轮唯一能提前暴露的机制。
2. **N→1 仲裁与 §5 rule 3 的豁免链**。TL-C 的 C 通道（ProbeAck / Release）同样是 N→1，
   前进性论证与本轮的 A 通道同构。

---

## 3. 架构

### 3.1 拓扑

```
master[0]   ──A/D──┐
master[1]   ──A/D──┤   TlXbar   ──A/D──   TlSlave
   ...             │  (arb + remap)
master[N-1] ──A/D──┘
      上游 N 条 link                 下游 1 条 link
```

### 3.2 顶层 tick 顺序

```
for i in 0 .. N-1:  master[i].tick()
xbar.tick()
slave.tick()
for each link:      mon[link].sample(cycle)
xbar_chk.sample(cycle)
```

N 个 master 之间无端口耦合，顺序在语义上任意，但**必须固定为 link_id 升序**以保证波形可复现。

### 3.3 每条 link 独立的 `LinkParams`

§6.4 末段：

> The range of possible identifiers is local to a particular TileLink link. Thus, the width of the
> source or sink signal in channels can vary wildly between links. ... The width of source is
> common to all channels within a particular link.

因此上游 N 条 link 共用一份 `up`，下游用一份 `down`，约束在构造时 assert：

| 约束 | 理由 |
|---|---|
| `down.o >= up.o + ceil_log2(N)` | 位拼接映射的值域要求。不满足则两个 master 的 source 会碰撞 |
| `down.w == up.w` | 本项目实现约定：xbar 不做宽度转换（§2.2） |
| `down.level == up.level` | 本项目实现约定：xbar 不做协议降级（§2.2） |
| `N >= 1` | `N == 1` 是合法的退化情形，必须能跑（用例覆盖） |

`ceil_log2` 作为 `TlXbar` 的静态成员提供。注意 `N == 1` 时 `ceil_log2(1) == 0`，映射退化为恒等，
下游 source 与上游相同——这条退化路径必须有用例，因为 `1 << 0` 与 `>> 0` 是最容易写错的边界。

### 3.4 tick 契约：xbar「上游看像 slave、下游看像 master」

顶层顺序确定后，xbar 的四个角色**恰好与已有义务同构**，义务表是两套现成义务的拼接，
不需要新的 spec 论证：

| xbar 的角色 | 对侧 tick 顺序 | 可见性 | 同构于 |
|---|---|---|---|
| 上游收 A | master 在它之前 | 读到**本**周期 `a_valid` → 可组合检测握手；`a_ready` 可组合依赖 `a_valid`（§4.1） | slave 收 A |
| 上游发 D | master 在它之前 | 读到**本**周期 `d_ready` | slave 发 D |
| 下游发 A | slave 在它之后 | 只能读到**上**周期 `a_ready` → 寄存检测 | master 发 A |
| 下游收 D | slave 在它之后 | 只能读到**上**周期 `d_valid` → 寄存检测，**必须有输入缓冲** | master 收 D |

### 3.5 为什么下游 D 必须有输入缓冲（skid buffer）

这条最容易被误解，展开写。核心：**xbar 必须在还看不见 slave 本周期 `d_valid` 的时候就把下游
`d_ready` 定下来。它是「先承诺、后知道」，所以承诺的那一刻必须已经预留好落脚点。**

端口层约定是**接收侧调 `fire()`**，下游 D 上 xbar 是接收侧。xbar 在自己的 tick 里调 `D.fire()` 时，
读到的 `*D.valid` 还是 slave **上一周期**留下的值——slave 本周期的 `d_valid` 要等
`slave.tick()` 才被驱动，那已经在 xbar 之后了。于是 xbar 在周期 `T` 做的两件事是错位的：

- 它**设**的 `D.ready`，作用于周期 `T` 的握手
- 它**读**到的握手，是周期 `T-1` 发生的那个

拿 `latency_n = 0`（最紧的情形）走一遍：

| 周期 | slave 侧 | xbar 侧 |
|---|---|---|
| `T` | — | 上游 A 握手，收进 A 缓冲 |
| `T+1` | 组合看到 `a_valid`，接受，**同周期**驱动 `d_valid = 1` | present 下游 A；同时得决定 `D.ready`——此刻 `d_valid` 还没被驱动，**无从判断** |
| `T+2` | — | `D.fire()` 读到 `T+1` 的 `d_valid` → 得知**握手已在 `T+1` 成立** |

关键在最后一行：`T+1` 那一拍，beat 已经按 §4「both ready and valid raised concurrently」的定义
**交换完成**，slave 有权认为它已交付并退休。而 xbar 到 `T+2` 才知道。**这个承诺不可撤回。**

`T+2` 时这个 beat 要转发到上游 link i，而 master i 在 `T+2` 的 `d_ready` 是 xbar 在 `T+1` 承诺时
无法预知的（master 合法地短暂拉低 `d_ready` 是允许的）。此时 beat 出不去又已被接下，
**没有存储就只能丢掉**。丢一个 D beat 的后果不是数据错而是死锁：master i 的那条请求永远等不到
响应，monitor 报 `NO_PROGRESS`。

反过来，若 xbar 想靠「只在确信下一拍能立刻转发出去时才拉高 `d_ready`」来避免丢包——它无法确信，
上游 `d_ready` 是一拍之后的事。于是只能永久拉低 `d_ready`，slave 的 D beat 永远发不出去，
同样死锁（对应现有 `kDStall` 的 xbar 版本）。

两条路都堵死 ⟹ **`d_buf_depth >= 1` 是强制的，不是优化。**

这条与 `master.h` 义务 3 逐字同构，引文可复用（§4.2 p.22）：

> either proactively deal with the possibility of a concurrent response, or place a buffer on the
> receiving input port to absorb it.

**一处需要说实话的细节**：在本 C++ 模型里，`T+2` 时 beat 的 payload 仍能从 slave 的
`OutPort::sig` 直接读到（`clear_fire()` 要等发送侧轮询才发生），所以**顺利转发的那条路径可以不经过
缓冲**——这就是下面义务里说的「旁路」，它让最优情形的 D 方向延迟停在 `+1` 拍。但这不改变结论：
缓冲是为「转发不出去」那一支存在的。

### 3.6 延迟：一条硬下界 + 一条实现约定

要把两者分清，否则 timing 用例会建立在错误前提上。

**D 方向的 `+1` 是硬的**，由端口协议强制：

| 步骤 | 依据 |
|---|---|
| 下游 D 在周期 `X` 握手 | slave 驱动 `d_valid`，xbar 上一拍设的 `D.ready` 为高 |
| xbar 最早 `X+1` 才知道 | xbar 是接收侧，`D.fire()` 读到的 `*D.valid` 必然是上周期值（slave 在 xbar 之后 tick） |
| 上游 D 最早 `X+1` | 得知的那一拍可以旁路直接 present（§3.5 末段） |

**A 方向的 `+1` 是实现选择，不是下界。** xbar 在同一个 tick 里**先**组合捕获上游 A
（master 已 tick 过，`*a_valid` 是本周期值），**再**驱动下游 `A.valid`，完全可行——那是
valid→valid 路径，§4.1 只禁 ready→valid。所以一个组合转发 A 的 xbar 也是合规的。

于是有两个不同的数：

```
纯 spec 下界（对任何合规实现成立，含组合转发 A 的实现）：
    上游 d_cycle >= 上游 a_cycle + latency_n + 1

本项目对 DUT 的约定（义务 8b：寄存转发 A）：
    上游 d_cycle == 上游 a_cycle + latency_n + 2      （无背压、无竞争、缓冲深度 1）

两者共同的不变量：
    retire_cycle == 上游 d_cycle + 1                  （仍来自 master 的 D 寄存输入）
```

**为什么把 A 方向钉成寄存转发**（义务 8b）：用户选定的是「寄存 xbar，单相 tick」，而组合转发 A
会让延迟随实现摇摆，`test_multi_timing.cc` 就只能写弱断言。钉死之后 `+2` 成为可断言的等式。
这是**实现约定**，头文件注释里必须与纯 spec 下界并列写出，以免后来者当成协议要求。

**`Rsp` 三个周期字段的语义一字不改。** `retire = d_cycle + 1` 恒差 1 拍照旧成立，
`a_cycle` 仍指**上游** A 握手周期。

`XBAR_LATENCY_MIN` 断言 `+2`（依据是义务 8b + 端口协议，即约定 + 契约，**不是**纯 spec）。
纯 spec 下界 `+1` 记录在此备查：若将来要支持组合转发 A 的 xbar，改的是这条规则而非 timing 用例。

---

## 4. DUT 侧接口：`include/tl/xbar.h`

### 4.1 类声明

```cpp
class TlXbar {
 public:
  // up   —— 全部上游 link 共用的参数
  // down —— 下游 link 的参数；要求 down.o >= up.o + ceil_log2(n_masters)
  // a_buf_depth / d_buf_depth —— 下游方向的 A 输出缓冲与 D 输入缓冲深度，均 >= 1
  TlXbar(const LinkParams& up, const LinkParams& down, uint32_t n_masters,
         uint32_t a_buf_depth = 1, uint32_t d_buf_depth = 1);

  // 上游第 i 条 link（i < n_masters）。xbar 在上游是「slave 角色」：收 A、发 D。
  InPort<ChanA>&  up_a(uint32_t i);
  OutPort<ChanD>& up_d(uint32_t i);

  // 下游 link。xbar 在下游是「master 角色」：发 A、收 D。
  OutPort<ChanA> A;
  InPort<ChanD>  D;

  uint32_t n_masters() const;

  // A/D 缓冲皆空 && 无在途下游请求。fixture 的 run_until_idle 判据之一。
  bool idle() const;

  void tick();

  static uint32_t ceil_log2(uint32_t v);

 private:
  // 重映射公式。私有：testbench 侧的 checker 必须自己实现一份，不得调用这里。
  // 理由见设计文档 §6.1。
  uint32_t map_source(uint32_t link_id, uint32_t up_source) const;
  uint32_t unmap_link(uint32_t down_source) const;
  uint32_t unmap_source(uint32_t down_source) const;
  // ...
};
```

**端口容器的悬空陷阱**：上游端口必须用在构造函数里**一次性定尺寸**的容器持有
（`std::vector` + 构造时 `resize`，此后绝不 `push_back`）。`bind()` 存的是裸指针，
容器一旦重分配，全部 `sig` / `valid` / `ready` / `fired` 指针同时悬空。
普通构建大概率照常报绿，ASan 才会看见——本仓库已经有三次这类事故的先例。

### 4.2 实现义务（12 条，写进头文件注释）

**上游侧（角色同 slave）**

1. `a_ready[i]` 可组合依赖本周期 `*a_valid[i]` / `*a_sig[i]`（§4.1），但只能由「A 缓冲余量 + 仲裁
   grant」决定。**不得组合依赖下游 `a_ready`**——虽然 §4.1 允许 ready→ready，但 slave 在 xbar 之后
   tick，读到的是上周期值，依赖它会引入一拍错位。
2. `d_valid[i]` / `d_sig[i]` 可组合依赖本周期从 D 缓冲取出（含旁路）的内容。
3. 被拒的上游 D beat 必须最终重新 present（§5 rule 2）。§4.1 允许被拒后撤回或改 payload，
   但该消息最终仍要送达。
4. 不得让某条上游 link 的暂时拒收导致其他 link **永久**停滞。短暂阻塞（共享 D 缓冲的自然后果）
   是允许的，永久不是。

**下游侧（角色同 master）**

5. `A.valid` / `A.sig` 只读自身状态，**不得**读 `*A.ready` 或 `*D.valid`（§4.1）。
6. 下游 `D` 必须有至少一级输入缓冲（`d_buf_depth >= 1`）。依据见设计文档 §3.5 与 §4.2 p.22。
7. 下游 `D.ready` 只能由该缓冲余量决定：不得依赖上游任何 link 的 `d_ready`，也不得因下游
   `A.valid` 为高而拉低（§4.2 点名后者是死锁源）。允许在缓冲为空且上游当拍可接收时旁路转发，
   但缓冲槽位必须始终为「上游拒收」预留。
8. 下游 A 握手用寄存检测：`tick()` 开头 `A.has_fired()` 反映的是**上周期**的握手
   （slave 在 xbar 之后 tick，它在周期 `T` 调 `A.fire()` 落的锁，xbar 到 `T+1` 才轮询到）。

8b. **寄存转发 A**：上游 A 在周期 `T` 被接受，下游最早在 `T+1` present。

   这是**实现约定，不是 spec 要求**——组合转发（同一个 tick 内先捕获上游、再驱动下游 `A.valid`）
   也是合规的，因为那是 valid→valid 路径而 §4.1 只禁 ready→valid。钉死它是为了让延迟成为
   可断言的等式，见设计文档 §3.6。

**路由与前进性**

9. source 重映射：`down_source = (link_id << up.o) | up_source`；
   反向 `link_id = down_source >> up.o`、`up_source = down_source & ((1 << up.o) - 1)`。
   §6.4 明说映射是 implementation defined，这里**选定**该形状作为本项目对 DUT 的规格。
10. 除 `source` 外**逐字段透传**：A 方向 `opcode` / `param` / `size` / `address` / `mask` / `data` /
    `corrupt`；D 方向 `opcode` / `param` / `size` / `sink` / `denied` / `data` / `corrupt`。
    不得凭空产生消息，也不得丢弃或重复转发（§5.1、§5 rule 2）。
11. 下游**无未答复请求**时，不得持续拒绝上游 present 的 A（§5 rule 3i）。
    反之，有未答复请求时可无限期拒绝——§5.2 明文允许，见本文档 §5.3。
12. **绝不能因「`level == UL` 却收到 UH opcode」而 assert。** 理由与 `slave.h` 义务 11 完全相同：
    `StubXbarTb` / `RealXbarStubTb` 的用途就是往 xbar 上注入任意信号，那种情况应由 monitor 报
    `A_OPCODE`，而不是让 xbar 崩掉。接收侧的过度防御会把测试基础设施本身变成故障源。

### 4.3 `TlMaster` / `TlSlave` 不改

- `TlMaster` 的 source 池是 link-local 的（`free_source_bit` 支持 64 个 ID，上游 `o = 4` 时用 16 个），
  N 个实例天然独立，无需任何改动。
- `TlSlave` 保持单端口。它看到的下游 link 只是 source 空间变宽了，`o` 由构造参数给出。

**这一点值得强调**：多 master 不需要动两个已交付的 DUT。若实施过程中发现必须改它们，
那是设计有问题的信号，应当先回来改这份文档。

---

## 5. Testbench：`TlXbarChecker`

### 5.1 为什么是独立组件而不是扩展 `TlMonitor`

三个候选：

| 方案 | 取舍 |
|---|---|
| **A. 独立 `TlXbarChecker`**（选定） | `TlMonitor` 保持单 link 语义、实例化 N+1 份；跨 link 规则进新组件。316 条现有用例零风险，且新组件能在「两侧全 stub」环境下被注入非法行为做负向自检 |
| B. 扩展 `TlMonitor` 支持多 link | 一个 checker、一份波形，但要动 387 行 `monitor.cc` 并牵连全部现有用例，且「单 link 不变式」这条清晰边界消失 |
| C. 跨 link 检查写进 fixture | 改动最小，但 checker 逻辑埋在 fixture 里**无法被负向自检**——「未经负向验证的 checker 等于没有」。直接排除 |

选 A 的决定性理由是负向自检能力：`TlXbarChecker` 是独立类，才能在 `StubXbarTb` 里被喂进错误路由、
篡改 payload、source 碰撞等真 DUT 永远不会产生的行为。

### 5.2 11 条不变式

规则文本沿用现有约定：以稳定短 id 开头，便于用 `violations_contain()` 精确比对。
每条标注依据，并**区分 spec 强制与本项目实现约定**——后者源于 §6.4 把映射留给实现，
而我们选定了一个具体映射。

**A 方向**

| 规则 | 内容 | 依据 |
|---|---|---|
| `XBAR_A_PAYLOAD` | 下游 A beat 除 `a_source` 外与对应上游 A beat 逐字段相等 | 实现约定 |
| `XBAR_A_SOURCE_MAP` | `down_source == (link_id << up.o) \| up_source` | 实现约定（§6.4 的例子是这个形状） |
| `XBAR_A_NO_INVENT` | 每个下游 A 握手必须对应一条上游已握手且尚未转发的 beat（不得凭空造、不得重复转发） | §5.1 |
| `XBAR_A_NO_DROP` | 上游握手的 A beat 必须在有限周期内出现在下游 | §5 rule 2 |
| `XBAR_A_STALL` | **下游无未答复请求时**，不得持续拒绝上游 present 的 A | §5 rule 3i + §5.2 |

**D 方向**

| 规则 | 内容 | 依据 |
|---|---|---|
| `XBAR_D_ROUTE` | 下游 D beat 必须转发到 `d_source >> up.o` 那条上游 link | §6.4 + 实现约定 |
| `XBAR_D_PAYLOAD` | 上游 D beat 除 `d_source` 外逐字段相等（含 `sink`） | 实现约定 |
| `XBAR_D_SOURCE_UNMAP` | `up_d_source == down_d_source & ((1 << up.o) - 1)` | 实现约定 |
| `XBAR_D_NO_INVENT` | 上游 D beat 必须对应一条下游已握手的 D beat | §5.1 |
| `XBAR_D_NO_DROP` | 下游握手的 D beat 必须在有限周期内出现在上游 | §5 rule 2 |

**时序**

| 规则 | 内容 | 依据 |
|---|---|---|
| `XBAR_LATENCY_MIN` | 上游 `d_cycle >= 上游 a_cycle + 2` | 义务 8b + 端口协议（§3.6） |

**为什么是 `+2` 而不是 §3.6 的 `+ latency_n + 2`**：checker 只观察线上信号，**不知道 slave 的
`latency_n`**（那是 slave 的构造参数，checker 拿不到也不该拿）。`+2` 是把 `latency_n = 0` 代入
后得到的、与 slave 配置无关的常量部分。带 `latency_n` 的完整等式由 `test_multi_timing.cc` 断言
——那里 fixture 知道自己传了什么 `latency_n`。

**这一条的依据是「约定 + 契约」，不是纯 spec。** 纯 spec 下界是 `+1`（§3.6）：组合转发 A 的
xbar 也合规，只是本项目用义务 8b 排除了它。若将来要支持组合转发，改这条规则的常量，
**不要**去改 timing 用例。

看门狗阈值追加到 `WatchdogLimits` **末尾**（同型相邻字段的既有约定）：
`xbar_a_forward_limit`（A beat 从上游握手到出现在下游的周期上限）、
`xbar_d_forward_limit`（D 方向同理）、`xbar_a_stall_limit`（义务 11 的容忍周期数）。

### 5.3 明确不由 checker 检测的一条：仲裁公平性

本轮**故意不检测**仲裁公平性，沿用项目已有的「`valid` 保持性故意不检测」的先例。理由是
spec 原文（§5.2「Very slow arbiter (conforming)」）：

> Suppose the agent is either busy or has a presented incoming message. Then it has respectively
> either an unanswered or in-flight message on the forwarding link. As that link is higher priority
> than the incoming links, rule 3 applies and **it is legal for the agent to reject further presented
> A-channel requests indefinitely.**

只要 xbar 在下游还有未答复的请求，它就可以无限期拒绝任意上游 link 的 A。多 master 满负荷时
这个豁免几乎永远成立 ⟹ **纯固定优先级的 xbar 是合规的**。任何形式的「相对公平性」断言
（例如「其他 link 被 grant 了 K 次还没轮到你就算违规」）都会把合规实现判红。

这与前进性的定义并不矛盾，因为定义带限定词：

> **Forward progress in a quiescent TileLink network** requires adherence to these rules

spec 的保证只覆盖**最终安静**的网络——master0 停止发请求后，master1 自然轮得到。

**因此公平性降级为用例层面的 quiescent 断言**：有限条请求 + 有限 budget，
`run_until_idle()` 必须成功。见 §8 的 `test_multi_fairness.cc`。

这是一次刻意的检测能力削弱，代价是「不公平但不饿死」的仲裁（如固定优先级）不会被报出。
这个代价是 spec 逼出来的，不是疏漏。

### 5.4 连带修正：上游 monitor 必须禁用 `A_STALL`

现有 `kAStall` 的豁免判据是「**本 link** 的 outstanding 表非空」。挂在上游 link i 时，
正确的豁免应该是「xbar 在**下游**有未答复消息」（§5.2），而上游 monitor 根本看不到下游。
后果：xbar 因其他 link 竞争而拒绝 link i 的 A、此时 link i 的 outstanding 恰为空 → **误报**
`A_STALL`。

放宽 `a_stall_limit` 只是推迟误报，长时间满负荷测试照样会炸。正确做法是**上游 monitor 禁用该检测**，
由 `XBAR_A_STALL` 接管——它同时看到上下游，能按 §5.2 正确判豁免。

实现：`monitor.cc` 增加 `a_stall_limit == 0` 表示禁用的哨兵判断。这是本轮对 `TlMonitor` 的
**唯一**改动，不触碰任何现有逻辑分支，316 条用例的默认值（64）不变。

下游 link 的 monitor **照常启用** `A_STALL`：那里 xbar 是发送方、slave 是接收方，
现有豁免判据（slave 的 outstanding 表非空）正是 §5.2 的原意，语义完全正确。

---

## 6. Testbench：`stub_xbar` 与共享代码禁令

### 6.1 checker 必须自己实现一份映射公式

`TlXbarChecker` **不得**调用 `TlXbar` 的 `map_source` / `unmap_*`（所以后者是 private）。
这条与本仓库「`tb/` 与 `src/` 的重复是刻意的」是同一条原则：参考模型与 DUT 共用实现，
等于让被测者自己出考卷——若映射公式写错，两边同时错，用例全绿。

同理，`TlXbarChecker` 需要 `ceil_log2` 时自己算，不复用 `TlXbar::ceil_log2`。
这两份重复代码各约 3 行，是有意为之，**不要「顺手」重构掉**。

### 6.2 `tb/stub_xbar.{h,cc}`

信号级驱动的假 xbar，用于 checker 的负向自检。默认行为是合法透传（零违规），
另有一组注入开关，每个开关对应至少一条 §5.2 的规则：

| 开关 | 制造的违规 |
|---|---|
| `corrupt_route` | D beat 发给错误的上游 link → `XBAR_D_ROUTE` |
| `tamper_a_payload` | 改写下游 A 的 `data` / `address` → `XBAR_A_PAYLOAD` |
| `tamper_d_payload` | 改写上游 D 的 `denied` / `size` → `XBAR_D_PAYLOAD` |
| `bad_source_map` | 用错误公式映射 → `XBAR_A_SOURCE_MAP` |
| `bad_source_unmap` | 上游 `d_source` 未正确还原 → `XBAR_D_SOURCE_UNMAP` |
| `drop_a` / `drop_d` | 吞掉一条 beat → `XBAR_A_NO_DROP` / `XBAR_D_NO_DROP` |
| `duplicate_a` / `invent_d` | 重复转发 / 凭空造响应 → `XBAR_A_NO_INVENT` / `XBAR_D_NO_INVENT` |
| `stall_a_forever` | 下游空闲时仍持续拒 A → `XBAR_A_STALL` |
| `fast_forward_d` | 违反最小延迟 → `XBAR_LATENCY_MIN` |

**必须履行端口层对端义务**：接收侧调 `fire()`，发送侧 `has_fired()` + `clear_fire()`。
手写 `valid && ready` 是 bug——`tb/stub_master.cc` 曾经就是这么写的，代价是
`StubMasterRealSlaveTb` 整个失效（真 slave 被判成违反 §5 rule 2，其实是 tb 的锅）。

---

## 7. Testbench：`TlScoreboard` 的多 master 化

### 7.1 key 加 `master_id`（不破坏现有用例）

现有接口是 `expect(size_t txn_index, const Txn&)` / `check(const Rsp&)`。多 master 下 `txn_index`
会跨 master 撞车。做法是**加重载、旧签名转发**：

```cpp
void expect(size_t txn_index, const Txn& t);                        // 旧，等价于 master_id = 0
void check(const Rsp& r);                                           // 旧

void apply(uint32_t master_id, size_t txn_index, const Txn& t);     // 新，见 §7.2
void check(uint32_t master_id, const Rsp& r);                       // 新
```

内部 key 用 `(uint64_t(master_id) << 32) | txn_index`，`unordered_map` 结构不变。
316 条现有用例零改动。

### 7.2 最微妙的一点：串行化点是**下游 A 握手**，不是 retire

现有实现在 `check(rsp)` 里同时做三件事：按参考内存求值、应用写副作用、比对返回数据。
单 master + 顺序响应时，**retire 顺序 == 下游 A 接受顺序**，所以这三件事挤在一起没问题。

多 master 下这个前提**不成立**。考虑 master0 和 master1 各写同一地址：

- slave 在**下游 A 接受**时应用效果（`slave.h` 义务 10：效果必须在 accept 时生效）
- 两条响应经 xbar 回到不同 master，而 master0 可能合法地慢一拍才接受 D
- ⟹ 上游 **retire 顺序可以与下游 accept 顺序相反**

若 scoreboard 仍在 retire 时求值，参考内存的写入顺序就与 slave 相反，终值不一致 →
一条**假红**，而且矛头会错误地指向 DUT。

**修正**：把「求值 + 应用副作用」从 retire 时刻前移到**下游 A 握手**时刻。

| 方法 | 调用时机 | 职责 |
|---|---|---|
| `apply(master_id, txn_index, txn)` | 下游 A 握手成立那一周期 | 按参考内存求值、应用写副作用、**存下期望响应** |
| `check(master_id, rsp)` | retire 时 | 只比对实际响应与已存期望 |

§6.5 支持这个选择：

> Response-issuing agents are responsible for ensuring that there is a valid serialization of the
> operations they received.

序列化点在 response-issuing agent 接受请求的地方，即下游 A 握手。

**两条路径不得在同一个实例上混用**（构造后首次调用哪一族就锁定，另一族 assert）。
保留旧路径而非全量迁移的理由：`TlTb` 没有 xbar，观察不到「下游 A 握手」，
而单 master 顺序响应下两者可证等价。强行统一会为了形式一致去改 316 条用例的前提。

### 7.3 fixture 如何知道某次下游 A 握手属于哪条 `(master_id, txn_index)`

不引入任何 DUT 内省接口（那会是「测试专用旋钮」，本仓库明确禁止）。用两步观察：

1. **上游侧**：`TlMaster` 按 push 顺序 FIFO 发出，所以「link i 上第 k 次 A 握手」==
   「master i 的第 k 条 push」。fixture 每条 link 维护一个计数器，握手时记下
   `(link_id, up_source) -> txn_index`。
2. **下游侧**：下游 A 握手时，用 checker 自己那份 `unmap_link` / `unmap_source` 反解出
   `(link_id, up_source)`，查上表得到 `txn_index`，调 `sb_->apply(link_id, txn_index, txn)`。

`(link_id, up_source)` 在该请求在途期间唯一（§6.4），所以查表无歧义。

---

## 8. Fixture 与用例清单

### 8.1 三个新 fixture

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `MultiMasterTb` | N 真 master + 真 xbar + 真 slave + (N+1) monitor + checker + scoreboard | 功能、并发、背压、时序、quiescent 前进性 | 依赖 DUT |
| `StubXbarTb` | N stub master + **stub xbar** + stub slave + (N+1) monitor + checker | checker 负向自检，可注入任意非法 xbar 行为 | **全绿** |
| `RealXbarStubTb` | N stub master + 真 xbar + stub slave | 给 xbar 施加任意上/下游背压；唯一能触发 xbar「D beat 被拒后重新 present」（§5 rule 2）的手段 | 依赖 DUT |

四个既有 fixture（`TlTb` / `StubTb` / `RealMasterStubSlaveTb` / `StubMasterRealSlaveTb`）**全部保留不动**。

### 8.2 `MultiMasterTb` 接口

`build()` 用一个 **config struct** 而不是位置参数——`TlTb::build` 已经 7 个参数，
再加 `n_masters` / `up` / `down` / `a_buf_depth` 会让位置聚合初始化变成雷区：

```cpp
struct MultiTbConfig {
  uint32_t       n_masters   = 2;
  LinkParams     up          = {};       // down.o 由 build 按 up.o + ceil_log2(N) 推导，可覆写
  uint32_t       latency_n   = 1;
  uint32_t       depth       = 1;
  uint64_t       base        = 0x1000;
  uint64_t       bytes       = 0x1000;
  uint32_t       d_buf_depth = 1;        // master 侧
  WatchdogLimits w           = {};
  // 新增字段一律追加到末尾（同型相邻字段的既有约定）
  uint32_t       xbar_a_buf_depth = 1;
  uint32_t       xbar_d_buf_depth = 1;
  uint32_t       down_o            = 0;  // 0 = 自动推导
};
```

其余方法：

- `push(uint32_t master_id, const Txn& t)` → 返回该 master 下的 `txn_index`

  校验逻辑与 `TlTb::push` 相同，但 `validate_txn` 目前是 `TlTb` 的成员函数，
  `MultiMasterTb` 不是它的派生类。做法是**提取成 `tb/` 里的自由函数**
  `bool validate_txn(const LinkParams&, const Txn&, std::string* why)`，
  并让 `TlTb::validate_txn` 转发到它——`test/test_tb.cc` 有 12 处以成员形式调用，
  转发能让这 12 处一字不改。（这属于 tb 内部共享，与「`tb/` 和 `src/` 的重复是刻意的」不冲突：
  那条规则约束的是参考模型与 DUT 之间，不是 tb 内部。）
- `run(cycles)` / `run_until_idle(budget, expect_timeout = false)`
  —— idle 判据 = **所有** master `idle()` **且** `xbar.idle()`
- `poke(addr, src, n)` —— 同步 slave 与 scoreboard
- `TearDown()` 兜底：N+1 份 monitor 与 checker 皆无违规、scoreboard 无失配且 `pending() == 0`、
  所有 master 与 xbar `idle()`、两侧无悬空 `valid`
- **波形**：`waveform()` 打印一张**跨 link 紧凑图**（每周期一行，每条 link 两列 a/d 的
  valid/ready 缩写 + 下游一组），需要单条 link 的完整信号图时用 `waveform(link_id)`。
  不要把 N+1 份 33 行的图直接拼起来——N=4 就是 165 行，会把真正有用的几行埋掉
  （这是既有设计里「三个 `report_()` 都不内嵌波形」的同一条理由）。

### 8.3 用例清单

**全绿组（不依赖 xbar DUT）≈ 34 条**

| 文件 | 内容 | 条数 |
|---|---|---|
| `test/test_stub_xbar.cc` | stub_xbar 自身单元：默认透传零违规；§6.2 每个注入开关各一条；端口层对端义务（`fire` / `has_fired` / `clear_fire`）的履行 | ~8 |
| `test/test_xbar_checker.cc` | §5.2 的 11 条规则各一对（合法激励**不**报出 + 注入后**报出**）；边界：`N == 1` 映射退化、`down.o == up.o + ceil_log2(N)` 恰好够、上游 source 池打满 | ~22 |
| `test/test_scoreboard.cc`（扩展） | 同 `txn_index` 不同 `master_id` 不互相覆盖；旧签名等价于 `master_id = 0`；`apply` 与 `check` 混用时 assert；§7.2 的 accept-order 求值 | ~4 |

**红组（依赖 xbar DUT）≈ 56 条**

| 文件 | 内容 | 条数 |
|---|---|---|
| `test/test_multi_master.cc` | `N == 1` 退化与直连 `TlTb` 行为一致（除 §3.6 的 +2 拍）；`N = 2 / 4` 各 master 独立区间的 Get / PutFull / PutPartial 往返；跨 master 同地址竞争的串行化（§7.2）；UL + UH 混合经 xbar 透传（Atomic / Hint）；单 master 打满 16 个 source；`N = 4` 下游 source 空间饱和；denied 路径回传；**每个 master 用可区分的 data pattern**，以排除「响应被对调」这类端到端可能漏掉的 bug | ~24 |
| `test/test_multi_backpressure.cc` | 各上游 link 不同 `ReadyPattern`（`Always` / `EveryK offset = 1` / `Random` 固定 seed）；slave `depth × latency_n` 组合；`EveryK offset = 1` 触发 xbar 的 D beat 被拒后重新 present；下游 `depth = 1` + `N = 4` 满负荷 | ~14 |
| `test/test_multi_timing.cc` | `d_cycle >= a_cycle + latency_n + 2` 下界（普适）；无背压无竞争时**等号**成立（实现约定，文件头标清）；`retire_cycle == d_cycle + 1` 仍成立；`xbar_a_buf_depth` / `xbar_d_buf_depth` 对吞吐的影响 | ~10 |
| `test/test_multi_fairness.cc` | §5.3 的 quiescent 断言：有限条请求 + 有限 budget，`run_until_idle()` 必须成功；一个 master 满负荷 + 另一个偶发，偶发的那个最终必须完成；`XBAR_A_STALL` 在真 xbar 上不得触发 | ~8 |

### 8.4 一个必须避开的既有陷阱

`test_multi_timing.cc` 里任何形如「第 K 条请求的 `a_cycle` 早于第 0 条的 `d_cycle`」的串行化守卫，
**budget 必须 `>= 请求条数`**——A 通道一周期只能握手一次。这是 `test_atomic.cc` 已经踩过一次的
off-by-one（`K = 4, latency_n = 3` 时 `ASSERT_LT(done()[K-1].a_cycle, done()[0].d_cycle)` 恒假）。

多 master 下这个约束变成 `>= 总请求条数`（**不是**每 master 的条数），因为**下游 A 仍是单通道**，
N 个 master 的请求最终都要串行通过它。

---

## 9. 文件结构

```
include/tl/xbar.h              新增（声明 + 12 条实现义务）
src/xbar.cc                    新增（TODO 骨架）
include/tl/master.h            不改
include/tl/slave.h             不改
include/tl/types.h             不改
include/tl/port.h              不改

tb/xbar_checker.{h,cc}         新增（TlXbarChecker，11 条跨 link 不变式）
tb/stub_xbar.{h,cc}            新增（注入式假 xbar）
tb/multi_tb.{h,cc}             新增（3 个 fixture）
tb/rules.h                     追加 11 条规则常量到末尾
tb/monitor.h                   WatchdogLimits 追加 3 个字段到末尾
tb/monitor.cc                  一行：a_stall_limit == 0 表示禁用（§5.4）
tb/scoreboard.{h,cc}           加 master_id 重载 + accept-order 求值路径（§7）

test/test_stub_xbar.cc         新增
test/test_xbar_checker.cc      新增
test/test_multi_master.cc      新增
test/test_multi_backpressure.cc 新增
test/test_multi_timing.cc      新增
test/test_multi_fairness.cc    新增
test/test_scoreboard.cc        扩展

CMakeLists.txt                 不改（GLOB CONFIGURE_DEPENDS），但**必须重跑 cmake**
CLAUDE.md                      更新基线数字、红名单判据、目录归属
```

---

## 10. 交付基线与验证

```
316 + 34 + 56 = 406 条，即 350 绿 + 56 红
红的全部带 Xbar / MultiMaster / MultiTiming / MultiFairness 前缀
```

验证命令：

```bash
cmake -S . -B build && cmake --build build --target check          # GLOB 收了新文件，必须重跑 cmake
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'

# sanitizer 不是可选项：多 link 的互指裸指针比单 link 更容易悬空（见 §4.1 的端口容器陷阱）
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j && (cd build-asan && ctest)
```

交付后 `CLAUDE.md` 的「当前状态」一节改为本轮的红名单判据；开发者填完 `src/xbar.cc` 后
再改回「全绿 406/406，任何一条红都是回归」。

---

## 附录 A：本轮规则速查

| 规则 | 一句话 | 出处 |
|---|---|---|
| `XBAR_A_PAYLOAD` | 下游 A 除 source 外逐字段等于上游 A | 实现约定 |
| `XBAR_A_SOURCE_MAP` | `down = (link << up.o) \| up` | 实现约定 |
| `XBAR_A_NO_INVENT` | 下游 A 必须有对应的、未转发过的上游 A | §5.1 |
| `XBAR_A_NO_DROP` | 上游 A 必须有限周期内到下游 | §5 rule 2 |
| `XBAR_A_STALL` | 下游空闲时不得持续拒 A | §5 rule 3i、§5.2 |
| `XBAR_D_ROUTE` | D 必须回到 `d_source >> up.o` | §6.4 + 实现约定 |
| `XBAR_D_PAYLOAD` | 上游 D 除 source 外逐字段等于下游 D | 实现约定 |
| `XBAR_D_SOURCE_UNMAP` | `up = down & ((1 << up.o) - 1)` | 实现约定 |
| `XBAR_D_NO_INVENT` | 上游 D 必须有对应的下游 D | §5.1 |
| `XBAR_D_NO_DROP` | 下游 D 必须有限周期内到上游 | §5 rule 2 |
| `XBAR_LATENCY_MIN` | 上游 `d_cycle >= a_cycle + 2` | 义务 8b + 端口协议 §3.6（纯 spec 下界是 `+1`） |

**故意不检测**：仲裁公平性（§5.3）。

---

## 附录 B：本轮的 spec 解读记录

### B.1 §5.2 允许无限期拒绝 A，因此公平性不是协议不变式

这是本轮最容易搞错的一条，且直觉与之相反。§5.2「Very slow arbiter (conforming)」明文：
只要 agent 在转发链路上有未答复或在途消息，rule 3 的豁免成立，**可以无限期拒绝上游 A**。
配合前进性定义中的限定词「in a quiescent TileLink network」，结论是：

- 纯固定优先级 crossbar **合规**
- 任何「相对公平性」断言都会误判合规实现
- 公平性只能以 quiescent 形式测试（有限请求 + 有限 budget 必须完成）

详见 §5.3。

### B.2 §6.4 的 source 映射是 implementation defined，但必须可逆

原文：「The mapping performed by an agent on transaction identifiers is completely implementation
defined.」并给了一个「M 用 0-2、N 重映射到 4-5、故意留空 3 以简化解码」的例子。

本项目**选定**位拼接作为对 DUT 的规格（义务 9），理由是可测性：不写死的话，
「两个 master 的响应被对调」这类 bug 只能靠数据模式差异间接发现，而无法直接断言。
这个选择是**本项目的实现边界，不是协议约束**——与 `TlSlave::kMinAtomicSize` 同类，
头文件注释里必须写清，以免后来者把它当成 spec 要求。

### B.3 xbar 的 tick 位置不是自由选择

`master → xbar → slave` 这个顺序一旦确定，xbar 四个端口角色的组合/寄存属性就被完全决定
（§3.4），下游 D 的输入缓冲随之成为强制项（§3.5），**D 方向的最小延迟 `+1` 也随之成为硬下界**
（§3.6）。换成 `master → slave → xbar` 会让 xbar 的下游 A 变成组合侧、上游 D 变成寄存侧，
义务表整体翻转。**改这个顺序等于改整份义务表**，不要当作实现细节调整。

**但 A 方向的 `+1` 不在这份推论里**——它是义务 8b 单独钉下的实现约定。写 plan 时逐周期核对
端口协议才发现这一点：本文档初稿把它误算成硬下界，理由是「xbar 在周期 `T` 的 tick 里已算完
下游 `a_valid`」。那个理由不成立，因为 xbar 可以在同一个 tick 内**先**组合捕获上游 A、**再**
驱动下游 `A.valid`。留此记录，因为「某个延迟是 spec 强制还是我们选的」这个区分，一旦搞错就会
让 timing 用例建立在错误前提上。
