# TL-C（缓存一致性）Testbench 设计规格

本文是 TL-C 轮的设计规格。体例沿用前两轮（`2026-07-29-tl-ul-testbench-design.md`、
`2026-08-10-multi-master-xbar-design.md`）：先钉死范围与契约，再给 DUT 实现义务、
testbench 组件设计、用例清单与交付基线。

文中 `§x.y` / `Table n` 一律指仓库根目录的 `tilelink_spec_1.8.1.pdf`。

**本轮全部关键决定已经过逐条拷问确认**（2026-08-11 grill 会话），记录在 §2 与附录 B，
改动前先读那里。

---

## 1. 背景与目标

TL-UL 与 TL-UH（Atomic + Hint）已完成；多 master + crossbar 轮已收尾（xbar DUT 落地，
423/423 全绿）。本轮把 conformance level 推到 `Level::C`：master 变成**带缓存的
coherence client**，slave 变成**一致性管理器（manager）**。

TL-C 与 UL/UH 的本质区别：不再是"master 发请求、slave 回响应"的单向结构。manager 会
**主动**向 master 发 Probe（B 通道），master 要回 ProbeAck / 自愿 Release（C 通道）、
收 Grant 后回 GrantAck（E 通道）。端口角色、tick 契约、仲裁与缓冲义务全部要扩展。

目标不变：按 TDD 分工，本轮交付 testbench（monitor 扩展 + 一致性 checker + stub 扩展 +
fixture + 全部用例）作为规格；DUT（`TlMaster` / `TlSlave` / `TlXbar` 的 C 级扩展）由
开发者实现，红的形态即实现指南。

---

## 2. 范围

### 2.1 本轮覆盖（拷问决定 D1–D9）

| # | 决定 |
|---|---|
| D1 | 拓扑直接上 **N master + xbar + 1 manager slave**，测试用 N ∈ {2, 3} 两档 |
| D2 | **全 TL-C**：B / C / E 三通道 + 全部 12 条新消息（Table 30） |
| D3 | **cache line = 8B = 总线宽度 `w`**。AcquireBlock / GrantData / ProbeAckData / ReleaseData 一律单拍，**本轮不引入多拍 burst**（UH burst 仍未做，是独立后续轮） |
| D4 | tb 侧建 **per-line × per-master 权限参考表**（新组件 `TlCohChecker`，§6.1），判定 T/B/N 迁移与脏数据归属 |
| D5 | slave 建**全 directory**（per-line → {holder 集合 + 权限 + 脏位}）；Probe **单播**：`b_source` = directory 中该 holder 的 Acquire source（重映射后值），xbar 按既有反映射路由 B（§4.3） |
| D6 | C 通道 source **按 opcode 解释**：`ProbeAck{,Data}` echo `b_source`；`Release{,Data}` 用 master 本地新分配 source。xbar 对 C **一律**做与 A 相同的 source 重映射（两种 opcode 都适用，见 §4.3 的推导） |
| D7 | 时序契约扩展：**跨通道消息生成只允许 A→D 同周期组合**（保留现有零延迟 slave 能力）；A→B、B→C、D→E、C→D 一律寄存，最早下一拍。通道内 ready 对 valid 的组合依赖规则不变（§4.1） |
| D8 | 自愿 Release × Probe 撞车单独成 suite（`CReleaseRaceTest`）；N ∈ {2, 3} |
| D9 | 不变式从 §4 / §5 / §6.4 / §9 逐条挖，每条标出处（§6、附录 A） |

### 2.2 本轮不覆盖

- **多拍 burst**（§8.3）：D3 已钉死 line = 8B。spec 里所有 "burst in progress" 规则本轮
  无对应物，monitor 不加相关检查。
- **§9.5（B / C 上转发 UL/UH 消息，update-based 协议）**：spec 明确这是可选的
  "implementations may choose"。本项目用 invalidation-based，B 只载 ProbeBlock/ProbePerm，
  C 只载 ProbeAck{,Data} / Release{,Data}。stub 注入其他 opcode 时 monitor 报 `B_OPCODE` /
  `C_OPCODE`。
- **TL-C 的 denied Grant 数据路径之外的错误模型**：`d_denied` 的 Grant 必须支持
  （权限不变，§9.3.7），但 corrupt 注入测试维持现有 UL/UH 覆盖面，不为 C 消息新增
  corrupt 激励维度。
- 多层缓存树（Trunk 中间节点）：拓扑只有一层 master，coherence tree 退化为
  root（manager）+ 叶子（master）。**权限与 §9.1 树位置的对应**：§9.1 的
  Nothing / Trunk / Tip / Branch 是相干树上的**位置**，而 Table 31 的权限编码只有
  三个值（None / Branch / Trunk）——位置 = 权限 × 在树上的地点。本项目
  master 恒为叶子、manager 恒为 root、xbar 不缓存，故：

  | 参考模型 Perm | spec 树位置 | 含义 |
  |---|---|---|
  | N | Nothing | 无副本，无权限 |
  | B | Branch | 只读副本 |
  | T | Tip | 读+写，可能有脏数据 |

  **Trunk 位置在本拓扑不可能出现**（它是 Tip 与 Root 之间的中间缓存节点，需多层
  缓存树），master 持 T 权限时恒为 Tip；"Tip with/without Branches" 也不是独立权限，
  只是 manager directory 里可见的全局形态（INV-P2 管的就是 no-Branches 形态）。

### 2.3 一个需要审阅者点头的范围决定：§9.4 隐式 cap

§9.4 规定 C 级链路上的 UL/UH 消息带隐式权限 cap：Get 把请求方 cap 到 None；
Put*/Atomic 把持有者 cap 到非 Read+Write。也就是说 **C 链路上 Get/Put 依然合法**，
manager 必须先 Probe 掉脏持有者才能服务。

本轮**采纳**：`Level::C` 链路上 A 通道保留全部 UL/UH opcode，manager 用既有 Probe
机器先回收权限再服务（Get 前把脏持有者 Probe 到 B，Put/Atomic 前 Probe 到 N）。
用例给 ~6 条（§8.3 `CTtOpsTest` 内）。这是范围决策而非 spec 义务——若审阅时想砍，
manager 对这些 opcode 一律 `d_denied` 也是合规退路（§4.4），用例随之改为只验 denied 路径。

---

## 3. 架构

### 3.1 拓扑与角色

```
master[0..N-1]  ==(A/C/E →, ←B/D)==  TlXbar  ==(A/C/E →, ←B/D)==  TlSlave(manager)
   caching client                        路由/重映射                   coherence manager +  backing memory
```

每条 link 上五通道的角色（Table 2）：

| 通道 | 方向 | master 侧 | xbar 上游 | xbar 下游 | slave 侧 |
|---|---|---|---|---|---|
| A | m→s | sender（寄存） | receiver（组合收） | sender（寄存转发） | receiver（组合收） |
| B | s→m | receiver | sender | receiver | sender（寄存） |
| C | m→s | sender（寄存） | receiver（组合收） | sender（寄存转发） | receiver（组合收） |
| D | s→m | receiver | sender | receiver | sender（组合，A→D 零延迟保留） |
| E | m→s | sender（寄存） | receiver（组合收） | sender（寄存转发） | receiver（组合收） |

### 3.2 顶层 tick 顺序

**不变**：`master[0..N-1].tick()`（link_id 升序固定）→ `xbar.tick()` → `slave.tick()` →
各 monitor `sample()` → `TlXbarChecker::sample()` → `TlCohChecker::sample()`。

tick 顺序不变意味着新通道的组合/寄存属性被完全决定（与 xbar 轮 §3.4 同一推论方式）：

- **master 在 B 上是寄存侧接收方**：tick 开头读到的是上周期的 `*B.valid`，组合 `fire()`
  用的是上周期值；B 握手对 slave 而言最早下一拍 `has_fired()` 可见。
- **slave 在 C / E 上是组合侧接收方**（同今天的 A）：`C.ready` / `E.ready` 可组合依赖
  本周期 `*C.valid` / `*E.valid`。
- **slave 在 B 上是发送方**：`B.valid` 只读自身状态（D7：不得组合依赖本周期收到的 A）。
- **master 在 C / E 上是发送方**：`C.valid` / `E.valid` 只读自身状态
  （D7：ProbeAck 最早在收到 Probe 的下一拍 present；GrantAck 同理）。

### 3.3 消息生成寄存化规则（D7 的精确表述）

| 生成路径 | 规则 | 后果 |
|---|---|---|
| A→D（slave 服务请求） | **允许同周期组合**（现状保留，`latency_n == 0` 合规） | 现有 20 条 monitor 不变式与 timing 用例不动 |
| A→B（收到 Acquire 后发 Probe） | 寄存：Probe 最早 Acquire 握手**下一拍** present | manager 无组合环 |
| B→C（收到 Probe 后回 ProbeAck） | 寄存：ProbeAck 最早 Probe `fire()` **下一拍** present | 无 B→C 组合链 |
| D→E（收到 Grant 后回 GrantAck） | 寄存：GrantAck 最早 Grant 握手**下一拍** present | — |
| C→D（收到 Release 后回 ReleaseAck） | 寄存：ReleaseAck 最早下一拍 present | — |

这些全是**本项目的实现边界**（比 spec 严），与 xbar 轮义务 8b 同类：spec §4.1 并不禁止
B→C 组合链（C 优先级高于 B，低优先级 valid 依赖高优先级 valid 才被禁），钉死寄存化是为了
时序可断言、波形可读。

### 3.4 line = 8B 的推论（D3）

- `a_size` 对 AcquireBlock / AcquirePerm 恒 == `log2(8) == 3 == max_size()`；
  monitor 新增 `A_SIZE` 族检查按此判。
- `a_mask` 恒 `0xFF`（全 lane），`a_address` 恒 8B 对齐。Probe / ProbeAck / Release /
  Grant 的 size/address 回声检查同理。
- `Txn` / `Rsp` 不加"第几拍"维度； GrantData / ProbeAckData / ReleaseData 的 data
  就是整条 line。

### 3.5 `types.h` 扩展

```cpp
// OpA 追加：AcquireBlock = 6, AcquirePerm = 7（TL-C）
// OpD 追加：Grant = 4, GrantData = 5, ReleaseAck = 6（TL-C）
enum class OpB : uint8_t { ProbeBlock = 6, ProbePerm = 7 };
enum class OpC : uint8_t { ProbeAck = 4, ProbeAckData = 5, Release = 6, ReleaseData = 7 };
// OpE 无 opcode 域（Table 10：E 只有 e_sink），不给枚举。

// a/b/c/d_param 的权限迁移命名空间（Table 31）。四个互不相干的 enum，
// 理由同 AriOp / LogOp / HintOp 的三 enum 先例：Cap 的 toT(0) 与 Grow 的 NtoB(0)
// 数值相同语义不同，混用不产生任何编译期诊断。
enum class Grow   : uint8_t { NtoB = 0, NtoT = 1, BtoT = 2 };            // AcquireBlock/Perm
enum class Cap    : uint8_t { toT = 0, toB = 1, toN = 2 };               // ProbeBlock/Perm、Grant/GrantData
enum class Prune  : uint8_t { TtoB = 0, TtoN = 1, BtoN = 2 };            // ProbeAck/Release（Shrink）
enum class Report : uint8_t { TtoT = 3, BtoB = 4, NtoN = 5 };            // ProbeAck/Release

struct ChanB { OpB opcode; uint8_t param; uint8_t size; uint32_t source;
               uint64_t address; mask_t mask; /* data/corrupt 保留恒 0 */ };
struct ChanC { OpC opcode; uint8_t param; uint8_t size; uint32_t source;
               uint64_t address; data_t data; bool corrupt; };
struct ChanE { uint32_t sink; };   // 唯一字段（Table 10）
```

`LinkParams` **追加到末尾**（同型相邻字段约定）：`uint32_t i = 4;`（sink 位宽，
§6.4；d_sink 值域 [0, 2^i)）。

权限枚举（coh checker 与 directory 共用定义，tb 与 DUT **各自实现一份**，共享禁令同
xbar 轮 §6.1）：`enum class Perm : uint8_t { N = 0, B = 1, T = 2 };`

---

## 4. 路由与 source / sink 语义

### 4.1 每通道的标识字段（§6.4 Table 14 的本项目实例化）

| 通道 | 消息 | 标识字段 | 谁分配 | xbar 动作 | 对端匹配方式 |
|---|---|---|---|---|---|
| A | Acquire* | a_source | master，在途唯一 | 重映射 `(link << up.o) \| src` | d_source 路由回上游 |
| B | Probe* | b_source | **manager 从 directory 取该 holder 的 Acquire source**（重映射值） | 反映射定 link，还原成 up source | master echo 进 c_source |
| C | ProbeAck* | c_source = echo b_source | （随 B） | 与 A 相同的重映射 | manager 按 (重映射 source, address) 对在途 Probe |
| C | Release* | c_source | master 本地分配，在途唯一 | 与 A 相同的重映射 | ReleaseAck d_source 路由回上游 |
| D | Grant* | d_source = echo a_source；**d_sink = manager 分配，在途 Grant 间唯一**（§6.4） | manager | source 反映射路由；sink 透传 | master 存 sink |
| D | ReleaseAck | d_source = echo c_source；d_sink 忽略 | manager | source 反映射路由 | master 按 source 对在途 Release |
| E | GrantAck | e_sink = echo d_sink | （随 D） | **透传，不重映射**（sink 是下游命名空间） | manager 按 sink 对在途 Grant |

### 4.2 为什么 C 通道两种 opcode 可以共用一套重映射（D6 的推导）

单播 B 时 xbar 已把 `b_source` 还原成该 master 的上游本地值；master echo 进
`c_source` 后，xbar 对 C 做与 A 完全相同的 `(link << up.o) | src` 重映射，得到的下游
值恰好就是当初 directory 存下的重映射 source——manager 直接拿它匹配在途 Probe。
自愿 Release 的 c_source 是 master 本地新分配的，经同一公式重映射后下游唯一。
§6.4 明文允许：A 与 C 是独立命名空间；C 对 B 的响应 "may use any b_source associated
with the sender"，且映射本身 implementation defined。

**冲突检查**：同一上游 link 上，在途 ProbeAck 的 echo source 与在途自愿 Release 的本地
source 数值可以相撞（spec 允许）。manager 必须先按 **opcode** 分流（ProbeAck{,Data} vs
Release{,Data}），再分别在「在途 Probe 表」/「新请求」里处理。这条写进 slave 实现义务。

### 4.3 xbar 的新职责

- **B 路由**：`link = b_source >> up.o`，上游 `b_source = down & ((1<<up.o)-1)`；
  逐字段透传其余内容（义务同 A/D 的"除 source 外逐字段"，§10 规则表）。
- **C / E 合并**：N 上游 → 1 下游仲裁；C 重映射 source；E 透传 sink。
- **缓冲义务**（与义务 6 同一推论）：下游 B 输入缓冲 ≥ 1（slave 在 xbar 之后 tick，
  xbar 承诺接收时必然还看不见本周期 `b_valid`）；上游 C / E 方向与 A 同构，寄存转发。
- **B/C/E 一律寄存转发**（T 接受、T+1 present），与义务 8b 同为实现约定。

---

## 5. 一致性模型

### 5.1 权限与相干树（本项目退化形）

单层拓扑下相干树只有 root（manager）和叶子（master）。每 line 每 master 的权限 ∈
{N, B, T}，全局不变式（coh checker 的核心判据）：

- **INV-P1（写唯一）**：任一周期，一条 line 至多一个 master 持 T。
- **INV-P2（读写互斥）**：有 master 持 T ⟹ 其他 master 全为 N。
- **INV-P3（脏数据唯一来源）**：line 脏 ⟹ 恰一个 master 持 T 且其副本为最新；
  manager 的 backing memory 在脏期间允许过期。
- **INV-P4（manager 视图一致）**：directory 记录 ⟺ 各 master 实际权限（经在途消息
  折算后，见 §6.1 的"逻辑时间"定义）。

### 5.2 manager 的 directory 与事务序列化（D5 + §9.2）

directory：`line → { per-master Perm, dirty, data（backing） }`。
manager 对一个 Acquire 的处理流（Figure 27 实例化）：

1. 查 directory：无持有者或请求方已有所求权限 → 直接 Grant{,Data}。
2. 否则按目标权限对持有者逐个发 Probe（单播，§4.1）：求 T 须把所有持有者探到 N；
   求 B 须把 T 持有者探到 B（脏数据随 ProbeAckData 回写）。
3. 收齐全部 ProbeAck{,Data} 后才发 Grant{,Data}（§9.2："A slave should not issue a
   Grant if there is a pending ProbeAck on the block"）。
4. Grant 发出后，收 GrantAck 前不得再对该 line 发 Probe
   （§9.2："Once the Grant is issued, the slave should not issue Probes on that block
   until it receives a GrantAck"）——**GrantAck 是两个事务间的序列化点**。

§9.2 的四条并发限制全部转成 DUT 义务（§6.2 列全）与 coh checker 规则（§6.3）。

### 5.3 自愿 Release 撞车（Figure 30 实例化，D8）

master 已发 Release{,Data}、未收 ReleaseAck 期间收到同 line Probe：
**必须把 ProbeAck 推迟到 ReleaseAck 之后**（§9.2 Release 条）。manager 侧则必须：

- 接受该自愿 Release（不得因同 line 有在途 Acquire 事务而无限期拒收 C），
- 接受"在 Release 之前已被该 master 处理过的 Probe"所对应的、被 Release 超越的
  ProbeAck（§9.2 原文 "must accept ... any overtaken ProbeAcks"），
- ReleaseData 的脏数据可用于回应原始 Acquire，但 Grant 仍须等齐 ProbeAck。

这是整个 TL-C 最肥的一条 race，`CReleaseRaceTest` 专测（§8.3）。

### 5.4 GrantData 数据新鲜度

§9.2（Figure 29 说明）："Slaves must include an up-to-date copy of the data in Grants ...
unless they are certain that that master has not been probed since the Acquire was issued."
coh checker 用参考内存 + 各 master 脏副本折算"该 line 在 Grant 握手时刻的最新值"，
逐字节比对 GrantData.data。这是 scoreboard 的扩展点，不是 monitor 的。

---

## 6. DUT 侧义务

### 6.1 `TlMaster`（caching client）新增义务

在既有 9 条（master.h）之后追加，编号续接：

10. **权限表**：per-line 持有 {N, B, T} + 脏位 + line 数据。Get 类访问要求 ≥ B；
    Put/Atomic 要求 T（Table 29）。权限不足时先 Acquire 升级。
11. **Acquire**：Grow 参数必须大于当前权限（N 持 B 发 NtoB 是非法的——迁移表由
    coh checker 判）。同 line 已有在途 Acquire 未 Grant 时不得再发（§9.2 Acquire 条；
    本项目钉死：每 master 每 line 至多一个在途 Acquire，实现边界）。
12. **Probe 响应**：收到 ProbeBlock/ProbePerm 后按 Cap 参数收缩权限；有在途自愿
    Release 时推迟到 ReleaseAck 之后（§5.3）；有在途 Acquire（pending Grant）时
    **仍必须**响应（§9.2 Figure 29 step 3）。ProbeAck param 报实际迁移
    （Shrink/Report），脏且被要求到 B/N 时发 ProbeAckData。
13. **GrantAck**：收到 Grant{,Data}（非 denied）后有限拍内回 GrantAck，
    `e_sink = d_sink`。denied 的 Grant 权限不变（§9.3.7），同样要回 GrantAck。
14. **自愿 Release**：Shrink/Report 参数与实际迁移一致；发出后到 ReleaseAck 前不得
    对同 line 发 Acquire / 再发 Release / 回 ProbeAck（§9.2 Release 条）。
15. **B 接收不得无限期推迟**（§5 rule 3ii 对 B 接收方无可用豁免——master 在 B 上是
    receiver，比它优先级高的通道上没有它能用来豁免的在途消息形态；看门狗兜底）。
16. `level == Level::C` 才允许 push Acquire 类；`level < C` 时 push 必须 assert
    （同义务 9 的取向：assert 只加在主动发起侧）。

master 的缓存容量 / 替换策略是 DUT 构造参数（如 `cap_lines`），**不是测试旋钮**——
与 `ReadyPattern 不得进 DUT` 的既有裁决一致。确定性撞车用 stub master 构造，不靠真
master 的策略巧合。

### 6.2 `TlSlave`（coherence manager）新增义务

在既有 11 条（slave.h）之后追加：

12. **directory**：§5.2 的结构；Probe 单播的 b_source 取自 directory（§4.1）。
13. **§9.2 序列化四条**：有 pending ProbeAck 不发 Grant；Grant 后未收 GrantAck 不发
    Probe；有 pending GrantAck 不发 Probe；Probe 未收 ProbeAck 不再发同 line Probe。
14. **撞车收纳**：§5.3 的三条（接受 Release、接受被超越的 ProbeAck、Grant 等齐 ack）。
15. **AcquirePerm → 恒 Grant**（不得 GrantData）；**ProbePerm → 只收 ProbeAck**
    （收到 ProbeAckData 是 master 违规，manager 不得崩）；denied Grant 的 d_param
    忽略、权限不变。
16. **§9.4 隐式 cap**：C 链路上的 Get/Put*/Atomic/Hint 先按 §2.3 规则 Probe 再服务
    （或走 denied 退路——审阅定）。
17. **C 通道按 opcode 分流 source**（§4.2 冲突检查）。
18. **绝不能因非法 C/B 消息 assert**（同既有义务 11：接收侧不做过度防御，交给
    monitor / checker 报违规）。

### 6.3 `TlXbar` 新增义务

在既有 12 条（xbar.h）之后追加：

13. B 路由与还原（§4.3）；C 合并 + source 重映射；E 合并 + sink 透传。
14. 下游 B 输入缓冲 ≥ 1（§4.3 缓冲义务）；B/C/E 一律寄存转发（义务 8b 扩展）。
15. B/C/E 与 A/D 间的优先级：仲裁内部不得让低优先级通道消息**永久**阻塞高优先级
    通道（A < B < C < D < E，§2.2）；暂时阻塞允许。
16. 同义务 12：接收侧绝不因 level/opcode 非法 assert。

---

## 7. Testbench 组件

### 7.1 `TlCohChecker`（新，`tb/coh_checker.{h,cc}`）

**为什么独立**：monitor 管单 link 线级合法性，xbar checker 管跨 link 路由，权限参考模型
是第三个层次——跨 link、跨通道、带状态（每 line 每 master 的权限 + 脏位 + 参考内存）。
沿用 xbar 轮 §5.1 的"独立组件"裁决。

**逻辑时间**：checker 在 `sample()`（每周期末）按"本周期各通道握手集合"折算权限。
在途消息的处理：Probe 发出即"预扣"manager 期望、ProbeAck 握手才改参考表——撞车
场景（§5.3）下参考表必须与 spec 允许的全部合法交错兼容，判据写成"实际迁移 ∈ 合法
迁移集合"而非单一期望值。

核心规则（完整表见附录 A）：

- **权限迁移合法性**：ProbeAck/Release 的 param 与参考表中的当前权限一致
  （Shrink/Report 且源权限匹配）。
- **Grow 合法性**：Acquire param 相对参考表当前权限是真升级。
- **Grant 一致性**：Grant param（Cap）≥ 请求方 Acquire 所求；GrantData ⟺ AcquireBlock；
  denied ⟹ 权限不变。
- **INV-P1..P4**（§5.1）。
- **§9.2 四条并发限制**的违规检出（master 侧与 manager 侧都查）。
- **脏数据核对**：ProbeAckData / ReleaseData 的数据 == 参考表中该 master 的最后写入；
  GrantData 的数据 == 折算最新值（§5.4）。

### 7.2 `TlMonitor` 扩展（线级，每 link）

既有 20 条不动。新增（每条对应 `namespace tl::rule` 一个新常量，追加到 `tb/rules.h`
末尾）：

| 规则 | 内容 | 出处 |
|---|---|---|
| `B_OPCODE` / `C_OPCODE` / `E_*` | level 门控与 opcode 合法性（§9.5 排除项报违规） | §9.3 |
| `B_PARAM_CAP` | Probe 的 param ∈ Cap | Table 34/35 |
| `C_PARAM_SHRINK_REPORT` | ProbeAck/Release 的 param ∈ Shrink ∪ Report | Table 36/37/41/42 |
| `A_PARAM_GROW` | Acquire 的 param ∈ Grow | Table 32/33 |
| `D_PARAM_CAP` | Grant/GrantData 的 param ∈ Cap | Table 38/39 |
| `C_ACQ_MASK_FULL` | C 级 A 消息 mask 恒 0xFF、address 8B 对齐、size == max_size | §3.4（D3） |
| `*_ECHO` 族 | ProbeAck echo b_size/b_address；Grant echo a_size/a_source；GrantAck echo d_sink；ReleaseAck echo c_source/c_size 且 d_param=0、d_denied=0 | §9.3.5-12 |
| `*_RESERVED_ZERO` 族 | Acquire/Probe 的 corrupt=0；ReleaseAck 全保留域 0 等 | §9.3 各表 |
| `B_SOURCE_UNIQUE` | 在途 B 的 (b_source, b_address) 唯一 | §6.4 |
| `C_SOURCE_UNIQUE` | 在途自愿 Release 的 c_source 唯一（per link） | §6.4 |
| `D_SINK_UNIQUE` | 在途 Grant 的 d_sink 唯一 | §6.4 |
| 看门狗新增 | `b_stall_limit`（Probe 呈现未被接受）、`probeack_limit`（B 握手到 ProbeAck）、`grantack_limit`（Grant 握手到 GrantAck）、`releaseack_limit` | §5 rule 2/3 |

`WatchdogLimits` 新字段**追加到末尾**（同型相邻字段约定）。

### 7.3 `TlXbarChecker` 扩展

既有 11 条不动，新增：`XBAR_B_ROUTE` / `XBAR_B_PAYLOAD` / `XBAR_B_NO_INVENT` /
`XBAR_B_NO_DROP` / `XBAR_C_SOURCE_MAP` / `XBAR_C_PAYLOAD` / `XBAR_C_NO_INVENT` /
`XBAR_C_NO_DROP` / `XBAR_E_NO_INVENT` / `XBAR_E_NO_DROP` / `XBAR_B_LATENCY_MIN`
（寄存转发下界，同 `XBAR_LATENCY_MIN` 的推论方式）。

### 7.4 stub 扩展

- `stub_master`：能驱动 B 接收（`fire()` 对端义务）与 C/E 发送（含**任意非法值**：
  错 param、错 echo、越权 Acquire——负向用例的前提）；可脚本化"收到 Probe 后 K 拍
  回 ProbeAck"、"收到 Grant 后 K 拍回 GrantAck"、"第 T 拍发起自愿 Release"。
- `stub_slave`：能驱动 B 发送（任意 Probe，含向无权限 master 发 Probe 等非法管理器
  行为）与 C/E 接收；可脚本化"收到 Acquire 后先 Probe 再 Grant"的正常管理器流。
- 共享代码禁令不变：stub 与 checker 不得调用 DUT 的映射/权限函数（xbar 轮 §6.1）。

### 7.5 `TlScoreboard` 扩展

backing memory 的参考值增加"经在途/在缓存脏副本折算"路径：ProbeAckData 与
ReleaseData 到达时更新参考内存；GrantData 比对折算值（§5.4）。Get/Put 的既有比对
在 C 链路下走同一折算。

---

## 8. Fixture 与用例清单

### 8.1 三个新 fixture（既有 7 个全部不动）

| fixture | 组成 | 用途 | 终态 |
|---|---|---|---|
| `MultiCTb` | N 真 caching master + 真 xbar + 真 manager + (N+1) monitor + xbar checker + coh checker + scoreboard | 功能、权限迁移、竞争、撞车、背压、时序、quiescent | 依赖 C DUT |
| `StubCTb` | N stub master + stub xbar + stub manager + 全部 checker | coh checker / monitor / xbar checker 的负向自检 | **全绿** |
| `RealXbarStubCTb` | N stub master + 真 xbar + stub manager | 真 xbar 的 B/C/E 路由与背压；唯一能触发 xbar「B/C/E beat 被拒后重新 present」的手段 | 依赖 xbar C 扩展 |

### 8.2 用例清单（~100 条）

**全绿组（不依赖 C DUT）≈ 35 条**

| 文件（suite） | 内容 | 条数 |
|---|---|---|
| `test/test_stub_c.cc`（`StubCTest`） | stub B/C/E 自单元：默认透传零违规、脚本化时序、端口对端义务 | ~8 |
| `test/test_coh_checker.cc`（`CohCheckerTest`） | §7.1 每条规则一对（合法激励不报 + 注入报出）；逻辑时间折算的边界（Probe 在途时的 Report 判定） | ~14 |
| `test/test_c_checker.cc`（`CCheckerTest`） | §7.2 / §7.3 每条新规则一对：合法不报 + 注入报出 | ~13 |

**红组（依赖 C DUT）≈ 65 条**

| 文件（suite） | 内容 | 条数 |
|---|---|---|
| `test/test_c_ops.cc`（`COpsTest`） | 12 条新消息的合法往返（Acquire{Block,Perm}/Probe{Block,Perm}/Grant{,Data}/GrantAck/Release{,Data}/ReleaseAck/ProbeAck{,Data}）；echo 字段；AcquirePerm 收 Grant 而非 GrantData；ProbePerm 无数据；§9.4 的 Get/Put-under-C（~6） | ~14 |
| `test/test_c_permissions.cc`（`CPermTest`） | 迁移表驱动：N→B→T、T→B→N 全路径；双 master B+B 共享；T 被 Probe 到 B 再升回 T；denied Grant 权限不变 | ~14 |
| `test/test_c_probe.cc`（`CProbeTest`） | Probe 打断在途 Acquire（Figure 29：被探方有 pending Grant 仍必须应答）；ProbeAckData 脏回写后第三方能 Get 到新值；manager 自发性 Probe（容量驱逐策略） | ~8 |
| `test/test_c_contention.cc`（`CContentionTest`） | 双 master 同时 Acquire 同 line（manager 序列化 + 后到者等 GrantAck）；N=3 双 sharer 逐一被探；一方 AcquirePerm 覆盖写场景 | ~10 |
| `test/test_c_release_race.cc`（`CReleaseRaceTest`） | Figure 30 全场景：Release 与 Probe 同拍；ProbeAck 推迟到 ReleaseAck 后；被超越的 ProbeAck 被 manager 接受；ReleaseData 数据用于回应原始 Acquire；负向：Release 未Ack 就再 Acquire 同 line（stub 注入，checker 报出） | ~8 |
| `test/test_c_backpressure.cc`（`CBackpressureTest`） | B/C/E 各自的拒绝-重 present（`EveryK offset=1` 第一拍被拒路径）；manager 收 C 背压下的 ProbeAck/Release 混合；E 背压不阻塞新 Probe 的边界（§9.2 允许侧） | ~6 |
| `test/test_c_timing.cc`（`CTimingTest`） | §3.3 寄存化等式：Probe 最早 Acquire+1；ProbeAck 最早 Probe fire+1；GrantAck 最早 Grant+1；ReleaseAck 最早 Release+1；quiescent 前进性 | ~5 |

**既有陷阱提醒**（xbar 轮 §8.4 同族）：多 master 下串行化守卫的 budget 必须 ≥ 总请求
条数（下游 A 单通道）；C 轮还要加上 Probe/ProbeAck 的往返拍数，budget 要按
"Acquire → Probe → ProbeAck → Grant → GrantAck" 的最长链估。

### 8.3 红名单判据（交付时）

新增 suite 前缀：`StubCTest|CohCheckerTest|CCheckerTest` 全绿；
`COpsTest|CPermTest|CProbeTest|CContentionTest|CReleaseRaceTest|CBackpressureTest|CTimingTest` 全红（TDD 预期态）。

```bash
cd build && ctest 2>&1 | grep 'Failed' | grep -cvE 'COps|CPerm|CProbe|CContention|CReleaseRace|CBackpressure|CTiming'  # 期望 0
```

---

## 9. 文件结构

```
include/tl/types.h        扩展（OpB/OpC、OpA/OpD 追加、Param 四 enum、ChanB/C/E、LinkParams::i 追加末尾）
include/tl/master.h       扩展（义务 10-16、B/C/E 端口、权限表 TODO）
include/tl/slave.h        扩展（义务 12-18、directory TODO）
include/tl/xbar.h         扩展（义务 13-16、B/C/E 端口与缓冲 TODO）
src/*.cc                  DUT 实现（开发者）

tb/coh_checker.{h,cc}     新增（TlCohChecker，§7.1）
tb/monitor.{h,cc}         扩展（§7.2 新规则；WatchdogLimits 字段追加末尾）
tb/xbar_checker.{h,cc}    扩展（§7.3 新规则）
tb/stub_master.{h,cc}     扩展（B 接收 + C/E 发送 + 脚本化时序）
tb/stub_slave.{h,cc}      扩展（B 发送 + C/E 接收 + 管理器脚本）
tb/scoreboard.{h,cc}      扩展（§7.5 脏副本折算）
tb/rules.h                追加新规则常量到末尾
tb/multi_c_tb.{h,cc}      新增（3 个 fixture）
tb/op_info.h              追加 B/C/E opcode 的 Level::C 表项

test/test_stub_c.cc / test_coh_checker.cc / test_c_checker.cc        新增（全绿组）
test/test_c_ops.cc / test_c_permissions.cc / test_c_probe.cc /
  test_c_contention.cc / test_c_release_race.cc /
  test_c_backpressure.cc / test_c_timing.cc                          新增（红组）

CLAUDE.md                 更新基线、fixture 表、红名单判据
CMakeLists.txt            不改（GLOB CONFIGURE_DEPENDS），但必须重跑 cmake
```

---

## 10. 交付基线与验证

```
423 + 35 + 65 = 523 条，即 458 绿 + 65 红
红的全部带 §8.3 红名单前缀
```

验证命令（两个判据的 flag 仍然恰好相反，别统一）：

```bash
cmake -S . -B build && cmake --build build --target check
cd build && ctest 2>&1 | grep -E 'tests passed|tests failed'
cd build && ctest 2>&1 | grep 'Failed' | grep -cvE 'COps|CPerm|CProbe|CContention|CReleaseRace|CBackpressure|CTiming'   # 不带 --output-on-failure，期望 0

# sanitizer 不是可选项：B/C/E 让互指裸指针翻倍（端口容器陷阱同 xbar 轮）
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j \
  && (cd build-asan && ctest --output-on-failure)   # 必须带 --output-on-failure
```

**as-built（2026-08-12 实测）**：545 条 = 482 绿 + 63 红，两个门禁同过
（红名单外失败 0；ASan/UBSan 0）。与估算 523 的差异：绿组实际交付 59 条
（`StubCTest` 7 + `CohCheckerTest` 20 + `CCheckerTest` 32，估算 ~35——checker
规则是一对一展开的，比估算密），红组实际 63 条（估算 ~65——§8.2 的
「Release 未 Ack 再 Acquire」stub 负向已在 `CohCheckerTest` 覆盖，
`CReleaseRaceTest` 不重复）。

---

## 附录 A：本轮规则速查

（coh checker 规则）

| 规则 | 一句话 | 出处 |
|---|---|---|
| `COH_PERM_LEGAL` | ProbeAck/Release param 与参考表当前权限一致 | Table 31/36/41 |
| `COH_GROW_LEGAL` | Acquire param 是真升级 | Table 31/32 |
| `COH_GRANT_MATCH` | Grant 的 opcode/param/denied 与 Acquire 配对一致 | §9.3.7-8 |
| `COH_WRITE_UNIQUE` | 任一时刻一条 line 至多一个 T | §9.1 |
| `COH_RW_EXCL` | 有 T ⟹ 其他全 N | §9.1 |
| `COH_DIRTY_DATA` | ProbeAckData/ReleaseData 的迁移前权限必须是 T（数据内容线上不可核对，由 GRANT_FRESH 端到端覆盖） | §9.1 |
| `COH_GRANT_FRESH` | GrantData 数据 == 折算最新值 | §9.2 Fig 29 |
| `COH_ACQ_SERIAL` | 同 master 同 line 在途 Acquire 唯一 | §9.2 + 实现边界 |
| `COH_PROBE_SERIAL` | Grant 未 Ack 不得探同 line；ProbeAck 未收不再探 | §9.2 |
| `COH_RELEASE_BLOCK` | Release 未 Ack 不得 Acquire/再 Release/回 ProbeAck 同 line | §9.2 |

（INV-P4 directory 一致性没有独立运行时规则：directory 是 DUT 内部状态，线上
不可见；其可观测后果——该探没探就 Grant——在 Grant 落权限时必然触发
`COH_WRITE_UNIQUE` / `COH_RW_EXCL`。）

（monitor / xbar checker 新规则见 §7.2 / §7.3 表，不再重复。）

**故意不检测**：§9.5 的 update-based 转发（范围外）；manager 的 Probe 最小化
（多探不违规，只判不错探/不漏探导致的权限错误）。

---

## 附录 B：本轮的 spec 解读与拷问记录

### B.1 为什么 B 能单播：directory 决定的逆转

拷问 Q8 最初的假设是"slave 不记持有者在哪 → 只能广播 Probe + 数齐 N 份 ack"。
Q13 逆转为全 directory：Probe 单播、`b_source` 取自 directory 中该 holder 的 Acquire
source（§9.3.3："b_source is the ID of the Master Agent that is the target"），xbar 用既有
反映射路由。广播方案（含"每 link 覆写 source + 数 ack"机器）随之作废。单播让
B:C 变成一一对应，撞车场景的状态机复杂度降一档。

### B.2 C 通道 source 的双命名空间不是设计怪癖，是 spec 本意

§6.4：A 与 C 的在途 source 是独立命名空间；C 对 B 的响应 "may use any b_source
associated with the sender"。D6 的"按 opcode 解释"只是把 spec 允许的两种来源
（echo B 的 / 本地分配的）落实成 manager 侧的分流规则（§4.2）。

### B.3 "零延迟仅限 A→D"是实现边界，比 spec 严

§4.1 只禁止"低优先级 valid 组合依赖高优先级 valid"。B→C 组合链（C 优先级更高）spec
并不禁止。D7 选择全寄存化的理由与 xbar 轮义务 8b 相同：时序可断言、波形可读、
组合环从结构上消失。写 timing 用例时不得把它当 spec 下界引用。

### B.4 GrantAck 是全局序列化点（Figure 29/30 的合流结论）

manager 对同 line 的"前一个事务 GrantAck 收齐"是"后一个事务发 Probe"的前置条件。
这把 manager 的 per-line 状态机钉成：Idle → ProbeSent → (collect acks) → GrantSent →
(wait GrantAck) → Idle。ReleaseRace 与 Contention 的全部用例都是这台状态机的
激励-响应对。

### B.5 §9.4 隐式 cap 的范围决定

见 §2.3。若审阅推翻，改动面：`COpsTest` 删 ~6 条、slave 义务 16 改 denied 退路、
§7.5 的 Get/Put 折算删除。
