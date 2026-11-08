# 两级 Cache（L1 × N + L2 + DRAM）设计规格

> 状态（2026-11-08）：**R0、R1 已实现**；当前基线 726 条（协议 559、自检 40、cache DUT 127）。
> 本文定义 R1（单 L1 + L2 + DRAM），R2（4 × L1 + xbar）尚未专门验收。
>
> 分工（用户裁定，2026-08-22）：**加宽与全部测试用例由设计方交付，`L1Cache` / `L2Cache`
> 两个 DUT 由开发者实现，DRAM 复用现成 `TlSlave`。** 目录归属见 §9。
>
> 前置阅读：`CLAUDE.md`（tick 契约、tb/DUT 分工边界、Beat 加宽后的三条陷阱）、
> `docs/superpowers/specs/2026-08-11-tl-c-design.md`（B/C/E 三通道与 §9.2 序列化四条，
> 本轮直接继承）。`§x.y` / `Table n` 一律指 `tilelink_spec_1.8.1.pdf`。
>
> **2026-09-02 修订（取代原 D10）**：L2 改为 **data non-inclusive、metadata-inclusive**。
> directory 从 L2 data tag 中拆出，几何由上游 L1 推导：`sets=l1.sets`、
> `ways=l1.ways*n_l1`。本文中与该修订冲突的旧版“L2 data inclusive / data eviction
> 必须 back-invalidate”描述均以本修订及 §6.2 为准。

---

## 1. 背景与目标

TileLink 模型已经完成 UL / UH-Atomic-Hint / 多 master-xbar / TL-C 四轮，559 条基线全绿。
但它的两端都是"假"的：`TlMaster` 是一个没有 tag 的权限表，`TlSlave` 是一个 `unordered_map`
的后备内存。**TileLink 的存在意义是连接 cache**，而 cache 恰好是这个模型里唯一没有被建模的
东西。

本工程补上它：一个 cycle-accurate 的两级 cache 层次，L1 可配到 4 个，L2 之下是 DRAM。
目标是让整套东西能直接嵌进 CPU simulator——所以判据不是"功能对"，而是**每条请求在第几拍
退休都可预测**。

一句话范围：**cache 的 tag / set / way / 替换 / MSHR / 回写、独立 coherence
 directory 与 data residency 分离是本工程的新内容；TileLink 的线级协议一个字都不改。**

---

## 2. 范围

### 2.1 拷问决定 D1–D17

D1–D16 来自 2026-08-22 的拷问会话，逐条经用户确认；D17 是 R1 规格化过程中推出的修正
（见 §2.4）。

| # | 决定 | 依据 / 代价 |
|---|---|---|
| **D1** | 总线加宽到 **w = 64**，line = 64B = 1 beat，**不做 burst** | TL-UH burst 永久出范围。载荷 `struct Beat`（容量 64B，有效宽度运行时 `p.w`），`mask_t → uint64_t` |
| **D2** | `address_align(p, addr)` 按 `p.w` 参数化 | 原先取 `sizeof(ChanA::data)`，加宽后会让 w=8 链路静默变 64B 对齐 |
| **D3** | `active_mask` 为 `bytes == 64` 单开一支 | `1 << 64` 是 UB，而整 line 访问是 cache 工程**最常用**的参数组合 |
| **D4** | 既有 545 条全部留在 **w = 8**，判据不变 | 它们证明"加宽没改旧行为"；"加宽能用"由 R0 新增的 14 条证明（§10.1） |
| **D5** | 加宽迁移一人做完 `include/tl + src + tb + test` | 不留编译不过的中间态，否则 545 全绿这个判据在交接点上不可用 |
| **D6** | 新工程为同仓库顶层 **`cache/` 子项目**，独立测试二进制 | `src/` 逻辑零改动；cache 的红组不与 link 层的绿混在同一个数字里 |
| **D7** | L1 的 CPU 侧是 **`push(Txn)` / `done()` 直调**，非 TileLink | 放弃：CPU 侧无协议可查、无 ready 背压激励、L1 上游义务无法用 monitor 表达 |
| **D8** | 几何 / 策略 / 时序**全部钉进规格**，DUT 无自由度；tb 只断言线上可观测后果 | 撤销 `master.h:248`「替换策略是 DUT 设计参数」那条裁定。先例：xbar 的 source 重映射公式、`kMinAtomicSize` |
| **D9** | L1 = 16 set × 4 way × 64B = **4KB**，LRU，write-back + write-allocate | 同 set 步长 1KB，造一次冲突驱逐 = 5 条请求 |
| **D10（2026-09-02 修订）** | L2 data = 64 set × 8 way = **32KB，non-inclusive**；另设 metadata-inclusive directory：`l1.sets × (l1.ways*n_l1)` | L2 data 容量与聚合 L1 容量解耦；data way 替换不丢 holder 信息，也不因此 back-invalidate |
| **D11** | L1 **非阻塞，MSHR = 4**；**乱序退休**（按 `txn_index` 匹配）；**同 line 强制并入同一 MSHR**；**同地址按 push 序生效** | `Rsp::txn_index` 已存在正是为此；`multi_c_tb.cc:178` 的 `push_fifo_` 假定按 push 序占 source，那半边要重写 |
| **D12** | 数据阵列**单端口，fill 优先**，同拍的 CPU 访问推后 1 拍（可级联） | 参考模型要建端口占用日历，换来的是时序断言仍是**等式**而非上界 |
| **D13** | L2 **多 line 并发（`txn_slots` 槽）、同 line 严格串行**，沿用 §9.2 per-line 状态机 | 全串行会让 4 个 L1 的仲裁 / 公平性用例全部失去意义 |
| **D14** | DRAM = 现成 `TlSlave` @ UL，固定 `latency_n`，零新 DUT | 不建 bank / row buffer / refresh |
| **D15** | 波形 data 列 = 首 8B + 全拍指纹，保持一行一拍 | 具体字节差异归 scoreboard 的逐字节 diff |
| **D16** | **3 轮**：R0 加宽 → R1 单 L1 + L2 + DRAM → R2 4×L1 + xbar | 每轮一份 spec + 红组基线 |
| **D17** | **R1 的 L1↔L2 链路就是 TL-C**（含 B/C/E），不先做非一致性版本 | 见 §2.4。否则 R1 的 L1 DUT 会在 R2 被重写 |

### 2.2 本轮（R1）覆盖

- 拓扑：**1 × L1Cache → L2Cache → DRAM(`TlSlave`)**，无 xbar（§3.1）
- L1↔L2 = TL-C 链路（A/B/C/D/E 五通道）；L2↔DRAM = TL-UL 链路（A/D 两通道）
- tag / set / way / LRU、write-back + write-allocate、脏位
- MSHR：hit-under-miss、miss-under-miss、同 line 合并、满时反压、乱序退休
- 驱逐：clean → `Release`，dirty → `ReleaseData`；L2 驱逐 → DRAM `PutFullData`
- **directory/data 分离**：L2 data 可替换仍由 L1 持有的 line；directory 继续保留 holder
- `denied` 传播：DRAM 范围外 → 一路上传，**不 allocate、不改权限**
- 时序：§4 的三条延迟等式 + 单端口冲突的推后规则
- 背压与前进性：上下游任意 ready 模式下无死锁、无饿死

### 2.3 本轮不覆盖

| 不做 | 理由 |
|---|---|
| 多 L1 / xbar / 跨 L1 竞争 | R2 |
| burst / 多 beat 消息 | D1 永久出范围 |
| uncached / MMIO 区间、write-through、no-allocate | 无请求方；D8 要求策略入规格，不预留旋钮（见 `no-speculative-knobs`） |
| L2 之下的多 slave、地址交织 | 与 TileLink 模型既有范围一致（1 slave） |
| 预取（`Intent` 之外的自动预取） | `Intent` 按 §8 「什么都不做只回 HintAck」处理即可 |
| DRAM row buffer / bank 冲突 | D14 |
| L1 指令 / 数据分离、TLB、虚实地址 | 不在 cache 层次的判据里 |
| 真 exclusive L2（L1/L2 data 互斥） | 本轮采用 non-inclusive，而非严格 exclusive |
| 乱序内存模型（同地址重排） | D11 明令同地址按 push 序生效 |

### 2.4 一个需要审阅者点头的范围修正：D17

拷问会话里 D16 把 R1 写成「单 L1 + L2 + DRAM，**无一致性**」。规格化时这条不成立：

即使 L2 data non-inclusive，R1 也不能退化成 TL-UL：L2 仍是 coherence manager，
必须处理 Acquire/Grant/GrantAck、自愿 Release，以及 §9.4 隐式 cap。另一个关键场景是
L2 准备回写一份可能已被上游 Tip owner 修改的旧 data copy 时，必须先 Probe 收回最新数据；
这是**数据新鲜度 recall**，不是“为了腾 L2 data way 的 back-invalidate”。

所以 **R1 的 L1↔L2 链路直接是 TL-C**，R1 与 R2 的分界改为：

| | R1 | R2 |
|---|---|---|
| 分界 | **机制**：五通道全都要，但只有一个请求方 | **并发**：N 个请求方之间的竞争、仲裁、公平性 |
| 覆盖 | Acquire/Grant/GrantAck、自愿 Release、隐式 cap / 新鲜度 Probe、denied 传播 | 跨 L1 的 Probe（一个 L1 的 Acquire 逼另一个 L1 降权）、xbar 路由、饿死、Release 撞车 |

代价说清楚：R1 的 DUT 工作量比 D16 的字面描述大（L1 要写 Probe 响应，L2 要写 directory
与 Probe 发起）。收益是 R2 可复用 R1 的接口与机制，再增加 xbar 和跨 L1 的一致性验证。

---

## 3. 架构

### 3.1 拓扑与角色（R1）

```
   push(Txn) / done()          TL-C link (w=64)         TL-UL link (w=64)
  ┌──────────┐  A/D/B/C/E   ┌──────────┐   A/D        ┌──────────┐
  │ L1Cache  │◄────────────►│ L2Cache  │◄────────────►│ TlSlave  │
  │ 4KB      │              │ 32KB     │              │ (DRAM)   │
  │ MSHR=4   │              │ data N-I │              │ 256KB    │
  └──────────┘              └──────────┘              └──────────┘
      ▲ 上游：直调             ▲ 上游 slave 角色           ▲ slave
      └ 下游 master 角色       └ 下游 master 角色
```

| 部件 | 上游角色 | 下游角色 | 归属 |
|---|---|---|---|
| `L1Cache` | 直调（`push`/`done`，非端口） | TL-C caching master（同 `TlMaster`） | 开发者 |
| `L2Cache` | TL-C coherence manager（同 `TlSlave`） | TL-UL master（同 `TlMaster`） | 开发者 |
| DRAM | TL-UL slave | — | **复用 `TlSlave`**，零新代码 |

`L2Cache` 同时是上游的**组合侧**与下游的**寄存侧**，与 `TlXbar` 完全同构——四个端口角色的
可见性由 tick 顺序唯一决定，照抄 `include/tl/xbar.h` 头注那张表。

### 3.2 顶层 tick 顺序

```
l1.tick() → l2.tick() → dram.tick()
          → mon_up.sample(cycle) → mon_dn.sample(cycle)
          → coh.sample(cycle) → cache_chk.sample(cycle)
```

推论（**DUT 必须遵守，与 xbar 义务 1/5/6/8 逐条同构**）：

| 端口 | 组合可依赖本周期 | 禁止 |
|---|---|---|
| L2 上游 `A.ready` | 本周期 `*A.valid` / `*A.sig`、自身槽位余量 | 不得依赖下游 `A.ready`（DRAM 在它之后 tick，读到的是上周期值） |
| L2 上游 `D.valid/sig` | 本周期从 D 缓冲取出的内容（含旁路） | — |
| L2 下游 `A.valid/sig` | 只读自身状态 | 不得读 `*A.ready` / `*D.valid`（§4.1） |
| L2 下游 `D.ready` | 只读自身 D 缓冲余量 | 不得因下游 `A.valid` 为高而拉低（§4.2 点名的死锁源） |
| L1 下游 | 同 `TlMaster` 义务 1–6 | 同上 |

### 3.3 消息生成的寄存化规则

继承 TL-C 设计文档 §3.3，并补一条本轮的：

- **下游请求最早在 tag 判定拍的下一拍 present。** L1 在 accept + `l1_hit_latency` 拍知道
  hit/miss，故 Acquire 最早 accept + `l1_hit_latency` + 1 上线。L2 同理用 `l2_tag_latency`。
- ProbeAck 最早在 Probe 握手的下一拍；GrantAck 最早在 Grant 握手的下一拍（原样继承）。

这是**实现约定而非 spec 要求**（组合转发也合规），钉死它是为了让 §4 的延迟成为等式。

### 3.4 地址切分（D9 / D10）

line = 64B ⟹ offset = `addr[5:0]`。

| | sets | ways | index 位 | tag 位 | 同 set 步长 | 容量 |
|---|---|---|---|---|---|---|
| L1 | 16 | 4 | `addr[9:6]` | `addr[63:10]` | 1KB | 4KB |
| L2 | 64 | 8 | `addr[11:6]` | `addr[63:12]` | 4KB | 32KB |

DRAM 区间：`base = 0x10000`、`bytes = 0x40000`（256KB）。L2 的一条冲突驱逐用例要跨 36KB，
既有 fixture 那个 4KB 区间造不出来。

**几何是 config 参数，但默认值就是规格**：参考模型按同一组参数独立计算，两边不共用代码
（tb/DUT 分离禁令）。用例可以覆写成更小的几何来缩短波形，覆写的那条自己说明理由。

---

## 4. 时序契约

### 4.1 config 与它们的精确语义

| 参数 | 默认 | 语义（周期数） |
|---|---|---|
| `l1_hit_latency` | 1 | L1 accept → 数据阵列访问完成。**hit 时这一拍就产出 CPU 结果**；miss 时这一拍知道 miss |
| `l1_mshr_n` | 4 | 同时在途的 L1 miss 上限 |
| `l2_tag_latency` | 1 | L2 accept → 知道 hit/miss |
| `l2_hit_latency` | 4 | L2 accept → 上游 D present（hit 路径）。必须 ≥ `l2_tag_latency` |
| `l2_txn_slots` | 4 | L2 同时在途的上游事务数（不同 line） |
| `dram_latency` | 20 | `TlSlave::latency_n`，accept → D present |

### 4.2 三条延迟等式（无竞争、无背压、MSHR 未满、无端口冲突）

记 `T` = CPU 请求被 L1 accept 的周期（= `Rsp::a_cycle`），`R` = 进入 `done()` 的周期
（= `Rsp::retire_cycle`）。

**(E1) L1 命中**
```
R = T + l1_hit_latency                                    // 默认 T + 1
```

**(E2) L1 未命中、L2 命中**
```
R = T + l1_hit_latency + 1 + l2_hit_latency + 1           // 默认 T + 7
      └ tag 判定      └ A present └ Grant present  └ L1 寄存输入 = fill = 结果
```

**(E3) L1 未命中、L2 未命中（穿到 DRAM）**
```
R = T + l1_hit_latency + 1 + l2_tag_latency + 1 + dram_latency + 1 + 1
                                                          // 默认 T + 26
```
逐拍展开（默认参数）：

| 周期 | 事件 |
|---|---|
| T | L1 accept |
| T+1 | L1 tag 判定 = miss，分配 MSHR |
| T+2 | L1 上游 A present（`AcquireBlock`）；L2 组合 accept 同拍 |
| T+3 | L2 tag 判定 = miss |
| T+4 | L2 下游 A present（`Get`，整 line size=6）；DRAM 组合 accept 同拍 |
| T+24 | DRAM D present（`AccessAckData`） |
| T+25 | L2 D 寄存输入 → 填 L2 阵列 + 上游 `GrantData` present 同拍 |
| T+26 | L1 D 寄存输入 → 填 L1 阵列 + **CPU 结果同拍** ⟹ `R = T+26` |
| T+27 | L1 `GrantAck` present（E 通道，Grant 握手的下一拍） |

三条等式都是**上界也是下界**：背压、竞争、端口冲突只会让实际值变大，所以负向/压力用例断
言 `>=`，无竞争用例断言 `==`。

### 4.3 单端口冲突（D12）

数据阵列每周期只服务一次访问。**填充优先**：

- 一次 fill 占用第 F 拍的阵列端口。
- 任何"阵列访问拍"落在 F 的 CPU 请求推后到 F+1（其结果周期同步 +1）。
- 连续多拍 fill 可级联推后。
- **触发 fill 的那条请求自己不受影响**：它的结果从填充数据旁路产出，不读阵列。
- 并入同一 MSHR 的后续请求（§5.2）从 F+1 起**每拍一条**按 push 序退休——同样是单端口的
  直接后果。

参考模型为此维护一张端口占用日历（§7.1）。这是 D12 换来的东西：时序断言仍是等式。

### 4.4 `Rsp` 三个周期字段在 L1 上的语义

**与 `TlMaster` 不同，不可混用。** `TlMaster` 的 `retire == d_cycle + 1`（那 1 拍来自 D
通道寄存输入）；L1 的 CPU 侧没有 D 通道，所以：

| 字段 | `TlMaster`（TileLink 链路） | `L1Cache`（CPU 直调） |
|---|---|---|
| `a_cycle` | A 握手周期 | **accept 周期** |
| `d_cycle` | D 握手周期（线上） | **结果就绪周期**（hit：`a+l1_hit_latency`；miss：fill 拍） |
| `retire_cycle` | `d_cycle + 1` | **`== d_cycle`**（无寄存输入，同拍进 `done()`） |

`txn_index` 语义不变（push 序，从 0 递增）；**`done()` 按完成序追加，不再是 push 序**（D11）。

---

## 5. L1Cache 规格

### 5.1 接口

```cpp
struct L1Config {            // 同型相邻字段一律追加到末尾（既有约定）
  uint32_t sets = 16;
  uint32_t ways = 4;
  uint32_t mshr_n = 4;
  uint32_t hit_latency = 1;
};

class L1Cache {
 public:
  L1Cache(const LinkParams& p, const L1Config& cfg);
  OutPort<ChanA> A; InPort<ChanD> D;
  InPort<ChanB> B; OutPort<ChanC> C; OutPort<ChanE> E;

  // push() 即 accept（见 §5.4）：必须在本周期 tick() 之前调用，且先问 can_accept()
  void push(const Txn& t);
  bool can_accept() const;            // CPU 侧的 ready：MSHR 余量 + 阵列端口未被填充占用
  bool idle() const;                  // 无在途 miss && 无在途驱逐 && 无待发 C/E
  const std::vector<Rsp>& done() const;
  void tick();
};
```

### 5.2 实现义务

沿用 `TlMaster` 的义务 1–16（`include/tl/master.h`），**新增**：

1. **CPU 请求的 opcode 域**：`Get` / `PutFullData` / `PutPartialData` / `ArithmeticData` /
   `LogicalData` / `Intent`。收到 `AcquireBlock` / `AcquirePerm` 必须 **assert 崩掉**——
   coherence 动作由 L1 自己决定，不由 CPU 指定（取向同 `TlMaster` 义务 9/16：断言只加在
   主动发起侧）。atomic 的 size 必须落在 `[kMinAtomicSize, kMaxAtomicSize]`。
2. **权限判据**：`Get`/`Intent` 要求 ≥ B；`Put*`/atomic 要求 T（Table 29）。不足则先
   `AcquireBlock`（`NtoB`/`NtoT`/`BtoT` 按当前权限算，Table 31）。整块覆写的
   `PutFullData` 且 size == 6 **可以**用 `AcquirePerm`（§9.3.2）——但本轮规格钉死
   **一律用 `AcquireBlock`**，理由见 §5.3。
3. **`push()` 即 accept**（§5.4），每周期至多一条；MSHR 满或阵列端口被 fill 占用时
   `can_accept()` 为假，此时被调用必须 assert。
4. **同 line 合并（D11）**：同 line 的后续请求并入已有 MSHR，不得重复取数。
   2026-11-08 补充：若读 Acquire 尚未 present，合并写将 Grow 提升为 NtoT；
   若 NtoB 已 present，则先完成它的 GrantAck，再串行发 BtoT。后者只升级权限，
   不发第二条 DRAM Get。任何时刻同 line 至多一条未完成 Acquire，合并队列按 push 序。
   原“永不发第二条 Acquire”在已上线 NtoB 后合并写时不可满足 Table 29 的写权限要求。
5. **同地址保序（D11）**：同一地址的多条请求按 push 序对数据阵列生效。跨地址无序要求。
6. **乱序退休（D11）**：`done()` 按完成序追加。命中不被在途 miss 阻塞（hit-under-miss）。
7. **MSHR 仲裁**：多个 MSHR 同时待发下游请求时，按**分配序**（最老优先）present。
8. **填充与产出**：D 寄存输入拍即填充拍，同拍产出该 MSHR 队首的结果；其余合并请求从下一
   拍起每拍一条（§4.3）。
9. **替换（D9）**：LRU，`used_cycle` 在每次命中/填充时更新。牺牲者选自目标 set 内
   `way` 中权限 != N 的条目；有空位时先用空位。
10. **驱逐**：牺牲者 dirty → `ReleaseData`（带整 line 数据），clean → `Release`；param 按
    实际迁移（`TtoN` / `BtoN`）。**不得静默驱逐**——理由见 §5.3。
11. **驱逐与填充的顺序**：同一 MSHR 内 `Release` 先于 `Acquire` present（相邻两拍）；
    两者的响应（`ReleaseAck` / `Grant`）**可乱序**到达，MSHR 在两者都完成后释放。
12. **Probe 响应**：即使 CPU 队列被 miss 堵住，也必须在有限拍内回 `ProbeAck{,Data}`
    （§5 rule 3ii；`TlMaster` 义务 15 的同一条）。脏且被要求到 B/N 时回 `ProbeAckData`。
    有在途自愿 `Release` 时 ProbeAck 推迟到 `ReleaseAck` 之后（§9.2 / Figure 30）。
13. **denied 的 Grant**：仍必须回 `GrantAck`，**不填充、不改权限**（§9.3.7），并把
    `denied` 原样传给 CPU 的 `Rsp`。

### 5.3 两处规格侧钉死（都是实现边界，不是协议约束）

- **一律用 `AcquireBlock`，不用 `AcquirePerm`。** `AcquirePerm` 只在"整块将被覆写"时合法，
  而判断"这条 Put 是否覆盖整条 line"要看 size 与 mask —— 一条 size=6 的 `PutFullData`
  满足，size=3 的不满足。把这个分支放进 R1 会让 fill 路径出现两种形态（有数据 / 无数据），
  而 R1 的用例清单并不覆盖"无数据填充之后 line 内容从哪来"。R2 之后如要放开，需同时补
  `AcquirePerm` + `ProbePerm` 的用例族。
- **不做静默驱逐。** 一条 clean 的 B 副本被换出时也必须 `Release(BtoN)`。理由不是 spec 强制
  （spec 允许 client 保留副本直到被 Probe），而是**本 tb 的架构强制**：`TlCohChecker` 的
  per-line × per-master 权限参考表是靠**线上握手**折算的，静默驱逐会让参考表与真实状态
  永久分叉，之后每一条 INV-P1/P2 判定都是垃圾。既有 `TlMaster::start_release()` 也是这个
  取向，两侧一致。

### 5.4 `push()` 即 accept（规格化时发现的一处漏洞）

D7 把 CPU 侧定成直调，于是**它没有 valid/ready 握手**。最初的写法是「`push()` 入队，
accept 发生在 `tick()` 里」——那样 **tb 永远不知道哪一拍 accept 了哪一条请求**，而参考
模型的全部预测（LRU 顺序、MSHR 合并判定、§4.2 三条等式）都以 accept 拍为原点。这不是
风格问题：`Rsp::a_cycle` 要到退休时才拿得到，那时预测已经没有意义了。

所以 **`push()` 本身就是 accept**，L1 里不再有 CPU 队列：

| 直调接口 | 等价的握手语义 |
|---|---|
| `can_accept()` | `ready` |
| `push(t)` | `valid && ready`，且本周期生效 |
| `done()` 追加 | 结果就位 |

约定两条：`push()` 必须在**本周期 `tick()` 之前**调用；`can_accept()` 为假时调用
`push()` 必须 **assert 崩掉**（静默丢弃或静默排队会让一条请求凭空消失，而现象出现在
几百拍之后）。tb 侧的队列由 fixture 持有——激励该不该被吸收是 fixture 的决定，
不该藏在 DUT 里（同 `ReadyPattern` 不得进 DUT 的裁决）。

---

## 6. L2Cache 规格

### 6.1 接口

```cpp
struct L2Config {
  uint32_t sets = 64;
  uint32_t ways = 8;
  uint32_t tag_latency = 1;
  uint32_t hit_latency = 4;
  uint32_t txn_slots = 4;
};

class L2Cache {
 public:
  // up：上游 TL-C 链路参数；down：下游 TL-UL 链路参数。
  // up_o 的语义同 TlSlave（source 重映射的拆分点），R1 无 xbar 故退化成恒等，
  // 但接口先留着——R2 直接复用，不改签名。
  // 传完整 CacheParams：L2 data 用 cfg.l2，directory 用 cfg.l1 + cfg.n_l1。
  L2Cache(const LinkParams& up, const LinkParams& down,
          const CacheParams& cfg, uint32_t up_o = 0);
  InPort<ChanA>  up_a;  OutPort<ChanD> up_d;
  OutPort<ChanB> up_b;  InPort<ChanC>  up_c;  InPort<ChanE> up_e;
  OutPort<ChanA> dn_a;  InPort<ChanD>  dn_d;

  void poke(uint64_t addr, const uint8_t* src, size_t n);   // 只碰自己的数据阵列
  void peek(uint64_t addr, uint8_t* dst, size_t n) const;
  bool idle() const;
  void tick();
};
```

### 6.2 实现义务

沿用 `TlSlave` 的义务 1–18（coherence manager 那一半）与 `TlXbar` 的下游义务 5–8，
**新增**：

1. **L2 data tag / set / way + LRU**，几何见 §3.4。data tag 只携带
   valid、dirty、tag、LRU 时间戳，只描述数据是否驻留。
2. **独立 metadata-inclusive directory（D10 修订）**：几何为
   `sets=l1.sets`、`ways=l1.ways*n_l1`，每项至少记录 tag、sharer bitmap 与 Tip owner。
   `L1 holds => directory hit`，但不要求 `L1 holds => L2 data hit`。因此干净 L2 data
   victim 可直接替换且 L1 保持 resident；只有权限冲突或 stale writeback 风险才发 Probe。
3. **命中/未命中的时序**：accept + `tag_latency` 知道结果；hit 在 accept +
   `hit_latency` present 上游 D；miss 在 accept + `tag_latency` + 1 present 下游 A。
4. **下游请求形态**：填充读一律 `Get`、size = 6（整 line）、地址 = line 起点；
   回写一律 `PutFullData`、size = 6、mask = `full_mask(down)`。
   **不得**把上游那条请求的 size / address 原样转发（Probe 那条同样的坑，见
   `slave.cc` b_chan_tick 头注）。
5. **多 line 并发、同 line 串行（D13）**：`txn_slots` 个槽，不同 line 可同时在途；
   同一 line 的第二条上游请求必须等第一条走完 §9.2 的 per-line 状态机
   （Idle → ProbeSent → 收齐 ack → GrantSent → 收 GrantAck → Idle）。
6. **§9.4 隐式 cap**：C 链路上的 `Get`/`Put*`/atomic/`Intent`（非 Acquire）照旧先 Probe
   再服务。R1 的 L1 不会发这些（它只发 Acquire 与 Release），但 stub 会——**接收侧不得
   assert**（`TlSlave` 义务 11/18）。
7. **回写**：脏 line 被驱逐 → `PutFullData` 到 DRAM。`ProbeAckData` / `ReleaseData` 带回
   的脏数据写进 L2 阵列并置 dirty，**不立即穿透到 DRAM**（write-back）。
8. **denied 传播**：下游 `AccessAckData{denied}` → 上游 `Grant{denied}`（不是 GrantData），
   **不填充自己的阵列、不改 directory**。§9.3.7：denied 的 Grant 其 param 被忽略、权限
   不变，但 L1 仍须回 GrantAck。
9. **前进性**：上游无未答复消息时不得持续拒收 A（§5 rule 3i）；B/C/E 的转发与缓冲义务
   照抄 `TlXbar` 义务 14。

10. **L2 是 allocate-on-fill**：直到下游数据回来才挑 way、才驱逐。**L1 相反，是
    allocate-on-miss**（它必须在 Acquire 之前把牺牲者 Release 掉，义务 11）。
    两级刻意不同，理由是各自唯一的：

    | | 策略 | 为什么 |
    |---|---|---|
    | L1 | allocate-on-miss | 义务 11 要求 Release 先于 Acquire（相邻两拍），那就必须在 miss 当拍就定下牺牲者 |
    | L2 | allocate-on-fill | 一条 `denied` 的取数不该毁掉一条驻留的 line。allocate-on-miss 下 L2 会为一个越界地址先 Probe 回收 + 回写一条好 line，然后拿回 denied —— `DENIED_NO_ALLOC` 的字面意思（不 allocate）仍满足，但那条 line 白死了 |

    **代价说清楚**：L2 的脏 victim 回写（以及确有 stale-owner 风险时的 Probe 往返）
    串行在填充**之后**，而不是与下游取数并行。干净 data victim 不再有 Probe 延迟。
    真硬件通常会 overlap 回写；本轮选可预测性：
    §4.2 的三条等式覆盖"不触发 L2 驱逐"的路径，一旦触发，参考模型把
    `AccessPlan::timing_exact` 置假、用例改断言下界。

11. **`denied` 仍然会驱逐 L1 的牺牲者。** 这是义务 10 两半的直接推论，不是 bug：L1 在
    miss 当拍就 Release 了牺牲者，而"这个地址越界"要到 DRAM 才知道。所以一条越界访问
    的净效果是「牺牲者被交回、新 line 没进来、CPU 收到 denied」。用例
    `CacheDeniedTest` 里有一条专门钉它——写成"不该有任何副作用"是错的。

### 6.3 递归驱逐

一条 CPU 请求最坏会连锁触发四件事，用例必须能覆盖到（§8.2 的 `CacheEvictionTest`）：

```
CPU store miss
  → L1 选牺牲者（dirty）→ ReleaseData ─┐
  → L1 AcquireBlock(NtoT) ─────────────┤
                                       ▼
                          L2 收到 Acquire，自己也 miss
                            → Get 请求整 line，等待 DRAM 数据
                            → 成功返回后选 data 牺牲者（dirty）
                              → 若上游 Tip owner 可能更新过它，Probe 收回最新数据
                              → PutFullData 回写；握手后复用 data way
                            → GrantData 给 L1
                            → 回写事务保留数据直到 DRAM AccessAck
```

这里的 Probe 由权限/数据新鲜度触发，而不是由 L2 data way 替换本身触发；
§9.2 的 per-line 串行化仍然适用。

---

## 7. Testbench 组件

复用不动：`port.h` / `TlMonitor` / `TlScoreboard` / `TlCohChecker` / `ReadyPattern` /
`WaveLog` / `stub_master` / `stub_slave` / `rules.h` / `beat_fmt`。

### 7.1 `CacheRefModel`（新，`cache/tb/ref_model.{h,cc}`）

按 D8 的裁定，它是"命中了没有 / 谁被换出 / 第几拍退休"这三个判据的**唯一权威来源**。

- 独立实现几何 + LRU + MSHR + 端口占用日历，**绝不读 DUT 内部状态**（CLAUDE.md 的分离
  禁令；`slave.h` 那条 private 线的理由）。
- 输入：`accept(txn_index, txn, cycle)`（fixture 在 accept 拍调用）。
- 输出：
  - `expect_level(txn_index)` → `{L1Hit, L2Hit, DramMiss}`
  - `expect_retire(txn_index)` → 周期数（§4.2 的等式 + §4.3 的日历修正）
  - `expect_downstream(txn_index)` → 该请求应当在线上产生的下游消息序列
  - `expect_victim(set, way)` → 本次替换的牺牲者（tag + dirty）
- **端口占用日历**是它与"一个普通功能模型"的唯一区别：每次 fill 在日历上占一拍，后续
  访问顺次推后。少了它，§4.2 的等式在任何有 fill 的用例里都会差 1~2 拍。

### 7.2 `CacheChecker`（新，`cache/tb/cache_checker.{h,cc}`）

只吃线上可观测量（两条 link 的五 + 二个通道）+ `done()`。规则文本见附录 A，全部以稳定
短 id 开头，比对一律走 `violations_contain()`（文本比较，不靠指针相等——`rule::kX` 会被
常量折叠成多份拷贝，指针比较是恒空绿）。

| id | 不变式 |
|---|---|
| `WB_NO_LOSS` | 每条被写过的 line 的最终值必须能在 DRAM 中被观测到（quiescent 后核对） |
| `WB_SINGLE_OWNER` | L1 持有 dirty 最新副本时，L2 不得把 stale data 写回 DRAM；clean holder 不阻止 L2 data 替换/回写 |
| `MSHR_NO_DUP` | 同一 line 不得有两条未完成的上游 Acquire（monitor 的 `A_SOURCE_UNIQUE` 是 per-source，管不到这个） |
| `MSHR_MERGE` | 同 line 的第二条 CPU 请求不得产生第二条下游请求 |
| `ORD_SAME_ADDR` | 同地址访问按 push 序生效（读到的必须是前一条写的值） |
| `TIME_E1/E2/E3` | 无竞争窗口内 §4.2 三条等式成立 |
| `L2_LINE_SERIAL` | 同一 line 的上游事务串行（§9.2 四条的 L2 实例化） |
| `DENIED_NO_ALLOC` | denied 的响应不得导致任何一级 allocate 或改权限 |

### 7.3 `TlScoreboard` 复用与扩展

数据正确性仍归 scoreboard。R1 的接入点：

- **apply 点 = L1 accept 拍**（不是下游 A 握手）。理由：CPU 请求的效果由 L1 决定顺序，
  而 D11 已经钉死"同地址按 push 序生效"——accept 序就是那个序。
- `check(master_id, rsp)` 在 `done()` 追加时调用，按 `txn_index` 匹配（已支持乱序）。
- `apply_writeback()` 复用：`ProbeAckData` / `ReleaseData` / L2→DRAM 回写三处握手时折算。

### 7.4 stub 扩展

- `stub_l1`：可脚本化的上游驱动（复用 `StubMaster` + C/E 通道），用于给真 L2 施压与注入
  非法行为。
- `stub_l2`：上游 slave 角色 + 下游 master 角色的可脚本化壳（形状同 `stub_xbar`），用于
  **CacheChecker 的负向自检**——能注入"脏 victim 不回写"、"同 line 两条 Acquire"、
  "denied 之后照样 allocate" 这些非法行为。
- 未经负向验证的 checker 等于没有：`StubCacheTb` 那一族必须**不依赖任何 cache DUT** 且
  全绿。

### 7.5 Fixture（3 个）

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `L1L2Tb` | 真 L1 + 真 L2 + 真 DRAM + 2 monitor + coh checker + cache checker + scoreboard + ref model | 功能、几何、MSHR、驱逐、directory/data 分离、时序、背压、随机 | 依赖 DUT |
| `StubCacheTb` | stub L1 + stub L2 + stub DRAM + 全部 checker | checker 负向自检 | **必须全绿** |
| `RealL2StubTb` | stub L1 + 真 L2 + stub DRAM | 给真 L2 施加任意上下游背压；唯一能触发 L2「D beat 被拒后重新 present」的手段 | 依赖 L2 DUT |

波形段：跨 link 紧凑图（**七列**：上游 a/b/c/d/e + 下游 a/d 的 valid+ready）+ 两条 link 的
完整信号图。崩溃波形照旧在 `build()` 末尾 arm、`TearDown()` 开头 disarm。

---

## 8. 用例清单

2026-11-08 as-built：自检 **40 条**，cache DUT **127 条**，普通与 ASan/UBSan 构建全部通过。
以下 §8.1/§8.2 表保留初始 TDD 交付清单；新增回归见
`cache/test/test_cache_regression.cc`、`test_tb_ref_model.cc` 和 `test_tb_cache_checker.cc`。

### 8.1 不依赖 DUT 的（交付时必须全绿，36 条）

| suite | 条数 | 覆盖 |
|---|---|---|
| `RefModelTest` + `RefModelGeometryTest` | 13 | 几何计算、LRU 顺序、MSHR 合并、端口日历、三条等式的手算对照 |
| `CacheCheckerTest` | 15 | 十条不变式各自的**负向**注入（每条至少一条"该报"与一条"不该报"） |
| `StubCacheTest` | 8 | stub 自身的驱动/接收正确性（对端义务：`fire()` / `has_fired()` / `clear_fire()`） |

### 8.2 依赖 DUT 的红组（112 条）

| suite | 条数 | 覆盖要点 |
|---|---|---|
| `CacheBasicTest` | 15 | 读/写命中与未命中、填充、tag 匹配、整 line 与窄访问、`Intent`、atomic |
| `CacheGeometryTest` | 12 | set 索引、way 分配顺序、同 set 冲突、LRU 牺牲者、容量边界（第 5 条请求才驱逐） |
| `CacheMshrTest` | 18 | hit-under-miss、miss-under-miss、同 line 合并（含合并队列按 push 序退休）、MSHR 满反压、乱序退休、`txn_index` 匹配 |
| `CacheEvictionTest` | 14 | clean/dirty 驱逐、`Release`/`ReleaseData`、L2 驱逐、递归驱逐（§6.3 整条链）、驱逐与填充的乱序响应 |
| `CacheDirectoryTest`（文件名保留 `test_cache_inclusion.cc`） | 10 | L1 resident / L2 data absent、directory coverage、ReleaseData 重新安装 |
| `CacheTimingTest` | 15 | E1/E2/E3 等式、单端口冲突推后 1 拍与级联、`l2_hit_latency` 扫参、`dram_latency` 扫参 |
| `CacheDeniedTest` | 8 | 范围外地址一路 denied、不 allocate、denied Grant 仍回 GrantAck、被拒不改内存 |
| `CacheBackpressureTest` | 12 | `ReadyPattern` 施压上下游、§5 rule 2 的重新 present、零延迟下游、Probe 前进性（载体 `RealL2StubTb`） |
| `CacheRandomTest` | 8 | 随机地址/opcode 流 + scoreboard + 全部不变式（同 seed 必然同序列） |

**as-built（2026-08-24）**：**112 条全部交付**（basic 15 / geometry 12 / timing 15 /
mshr 18 / eviction 14 / directory-data 10 / denied 8 / random 8 / backpressure 12）。

`RealL2StubTb` 直接复用 `tb/stub_master.h` 与 `tb/stub_slave.h`，**没有新写
stub_l1 / stub_l2**：那两个既有类已经是"信号级 master / slave + 背压 pattern +
捕获"，恰好是这里要的两端；新写一遍等于把同一段转发逻辑再维护一份，而那一份没有
测试。同一个理由让 plan part1 的 T7 三次收窄（见该文档「T7 的形态变了」）。

它刻意**不挂**参考模型 / cache checker / scoreboard：这里没有 CPU 侧，stub L1 直接发
Acquire，没有 `push()` 也就没有 accept 拍，而参考模型的全部预测都以它为原点。
先例是 TL-C 轮的 `RealXbarStubCTb`。

DUT 落地之前红组**编译不了**（`cache_tests` 目标不生成），所以另有一个只编译不链接的
兜底目标——判据是它必须干净：

```bash
cmake --build build --target cache_red_compile     # 100 条的类型检查，无需 DUT
```

没有它，这 100 条在 DUT 落地前一个字符都不会被检查，而那时分不清是用例的锅还是 DUT
的锅。

### 8.3 交付时的判据

```bash
cmake --build build --target check                   # link 层：559/559 不许动
cd build && ctest -R '^Cache|^RefModel'             # cache 层：167/167，不再有预期红
```

红组的**每一条**都必须属于新文件；link 层任何一条变红都是回归，先查加宽而不是查 cache。

---

## 9. 文件结构与归属

```
cache/
  CMakeLists.txt                    设计方   独立 cache_tests 二进制
  include/cache/
    config.h                        设计方   L1Config / L2Config（几何即规格）
    l1.h                            设计方   端口声明 + 义务清单（§5.2），无实现
    l2.h                            设计方   同上（§6.2）
  src/
    l1.cc                           开发者   ← DUT
    l2.cc                           开发者   ← DUT
  tb/
    cache_rules.h                   设计方   规则短 id 与文本
    ref_model.{h,cc}                设计方   §7.1
    cache_checker.{h,cc}            设计方   §7.2
    stub_l1.{h,cc} stub_l2.{h,cc}   设计方   §7.4
    l1l2_tb.{h,cc}                  设计方   L1L2Tb / RealL2StubTb
    stub_cache_tb.{h,cc}            设计方   StubCacheTb
  test/
    test_cache_*.cc                 设计方   §8
```

根 `CMakeLists.txt` 加一行 `add_subdirectory(cache)`；`tl` 与 `tltb` 两个既有 target
直接链接，`include/tl` 与 `src/` **一行都不改**（D6）。

---

## 10. 交付基线与验证

### 10.1 R0（已完成，2026-08-22）

| 判据 | 结果 |
|---|---|
| 普通构建 | **559/559** |
| sanitizer 构建（`-DTL_SANITIZE=ON`，`ctest --output-on-failure`） | **559/559**，`ERROR: AddressSanitizer` 0 次、`runtime error:` 0 次 |
| 波形逐字节不变（`git stash` 前后各 `TL_WAVE=all` 一跑再 `diff -rq`） | **362 份全部一致** |
| w = 64 真的能用 | 新增 14 条（9 条 types 原语 + 5 条端到端） |

### 10.2 R1 交付判据

2026-11-08 实测：普通、ASan/UBSan、clang-tidy 构建的测试均 **726/726**。
clang-tidy 存量告警与本轮修正依据见
`docs/superpowers/plans/2026-11-08-cache-r1-implementation.md`。

```bash
cmake -S . -B build && cmake --build build --target check          # 726/726（含协议层 559）
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j \
  && (cd build-asan && ctest --output-on-failure)                 # 判据同上：726/726
```

`--output-on-failure` 不能省：不加它 `ctest` 吞掉全部输出，于是
`grep -c 'ERROR: AddressSanitizer'` **结构上恒为 0**（CLAUDE.md 记着这个事故）。

---

## 附录 A：本轮规则速查

| 短 id | 出处 | 一句话 |
|---|---|---|
| `WB_NO_LOSS` | §4.4 | 脏数据最终必须落到 DRAM |
| `WB_SINGLE_OWNER` | §6.5 | 同一 line 不得有两份不同的脏副本 |
| `MSHR_NO_DUP` | D11 | 同 line 不得两条在途 Acquire |
| `MSHR_MERGE` | D11 | 同 line 的第二条请求不得产生第二条下游请求 |
| `ORD_SAME_ADDR` | D11 | 同地址按 push 序生效 |
| `TIME_E1` / `E2` / `E3` | §4.2 | 三条延迟等式 |
| `L2_LINE_SERIAL` | §9.2 | 同 line 的上游事务串行 |
| `DENIED_NO_ALLOC` | §4.4 / §9.3.7 | denied 不得 allocate、不得改权限 |

## 附录 B：本轮的 spec 解读与拷问记录

### B.1 为什么 R1 就得上 TL-C
见 §2.4。即便 data non-inclusive，L2 仍需维护 metadata-inclusive directory，并为权限
冲突、隐式 cap 和 stale writeback 发 Probe；所以 R1 的 L1↔L2 仍必须是 TL-C。

### B.2 为什么不做静默驱逐
不是 spec 强制，是 tb 架构强制：`TlCohChecker` 的权限参考表靠线上握手折算，静默驱逐让它
与真实状态永久分叉。见 §5.3。

### B.3 为什么替换策略必须进规格
`master.h:248` 曾裁定「替换策略是 DUT 的设计参数而非测试旋钮」。那条裁定在只有权限表的
世界里成立（确定性撞车可以由 stub master 构造），但 cache 用例的核心判据就是"谁被换出"。
D8 撤销它，先例是 xbar 的 source 重映射公式与 `kMinAtomicSize`——都是"写进规格的实现
边界"。代价：DUT 的自由度变小；收益：`CacheGeometryTest` / `CacheEvictionTest` 这两族
（26 条）才有可断言的判据。

### B.4 为什么 `retire_cycle == d_cycle` 在 L1 上成立而在 `TlMaster` 上不成立
`TlMaster` 的那 1 拍来自 D 通道的**寄存输入**（义务 3 的 skid buffer）。L1 的 CPU 侧是直
调，没有通道、没有寄存输入，所以结果就绪拍就是进 `done()` 拍。见 §4.4 那张对照表——这是
两个类共用 `Rsp` 的代价，必须写在规格里，否则第一条时序用例就会差 1 拍。

## 附录 C：R0 as-built（加宽的实际落点）

| 改动 | 位置 | 为什么不是"换个 typedef" |
|---|---|---|
| `struct Beat`（容量 64B，隐式入、显式出） | `types.h` | 隐式入让 155 处 `t.data = 0x…` 原样编译（test/ 的 diff 接近空，"迁移无损"才证得动）；无隐式出让 `data >> 8` 这类整数运算编译失败 |
| 「高于 `w` 的字节恒 0」不变式 | `types.h` / `slave.cc read()` | `operator==` 靠它无条件比 64 字节；`beat_fill` 因此必须收 `LinkParams` |
| `full_mask(p)` | `types.h`，替换 6 处 `0xff` + 5 处 `(1u<<p.w)-1` | 前者在 w=64 上只盖住 1/8 条 line（scoreboard 只比 active lane，查不出来），后者是 UB |
| `address_align(p, addr)` | 签名从 `(addr)` 改成 `(p, addr)` | 原先取 `sizeof(ChanA::data)`，加宽后 w=8 链路会静默变 64B 对齐 |
| atomic ALU 改右对齐契约 | `slave.h atomic_apply` | 线上位置最远到第 56 字节，一个 u64 装不下「整拍 + 位置」；顺带与 `tb/atomic_model.h` 的契约对齐了 |
| `kMaxAtomicSize = 3` + scoreboard 镜像 | `slave.h` / `scoreboard.cc` | w=64 上 `a_size=6` 协议合法而两边 ALU 都只做 8 字节；参考模型比 DUT 宽松是最坏方向的不一致 |
| `TlMonitor::Beat` → `WaveSample` | `monitor.{h,cc}` | 它记的是**周期**（含空闲拍）不是 transfer；留着会在 `TlMonitor` 作用域内静默遮住 `tl::Beat` |
| 波形 data/mask 列按 `w` 渲染 | `monitor.cc` / `beat_fmt.{h,cc}` | `w<=8` 逐字符不变（362 份波形是 diff 基线），`w>8` 用「首 8B + 全拍指纹」保住一行一拍 |

**R0 过程中被 diff 抓到的一处真实回归**：`atomic_size_ok` 挡板一开始放在 `read()` 之前，
于是被拒的窄 atomic 不再把旧值驱上 `d_data`（`0x2211` → `0x0`）。两种都合规（denied 的
`AccessAckData` 必然 corrupt=1，data 是 don't-care），但 R0 的判据是逐位不变，所以挡板挪
到了 `read()` 之后。**这处差异只有波形 diff 抓得到——545 条全绿对它一无所知。**
