# TileLink 消息 → 通道信号映射表

> 逐字段整理自 `tilelink_spec_1.8.1.pdf`：通道信号定义取 Table 2–10，
> 每条消息的字段约束取 Table 16–52，param 编码取 Table 23 / 25 / 27 / 31。
> 消息分类与强制响应配对见 [tilelink-messages.md](tilelink-messages.md)，本文只讲
> **每条消息把各信号驱动成什么值**。
>
> 末尾「spec 自身的错误」一节列出 12 处 PDF 排版/内容错误——本文表格已按正文
> 修正，与 PDF 逐字对照时以那一节为准。

## 1. 信号类型与 per-link 参数

Table 3 的信号类型决定方向与时序属性：

| 类型 | 方向 | 含义 |
|---|---|---|
| `X` | 双方输入 | clock / reset |
| `C` | 随通道方向 | **控制**信号，burst 各 beat 之间**不变** |
| `D` | 随通道方向 | **数据**信号，每 beat 可变 |
| `V` | 随通道方向 | `valid`——发送方提供一个 beat |
| `R` | **反向** | `ready`——接收方接受该 beat |

Table 4 的 per-link 参数（本项目取值见 `include/tl/types.h` 的 `LinkParams`）：

| 参数 | 含义 | 本项目 |
|---|---|---|
| `w` | 数据总线字节宽，须为 2 的幂 | 8（上限，见 `CLAUDE.md`） |
| `a` | 每个 address 域的位宽 | 64 |
| `z` | 每个 size 域的位宽 | —（`size` 存 log2 值） |
| `o` | 区分 per-link master source 所需位数 | `o = 4` → 16 个 ID |
| `i` | 区分 per-link slave sink 所需位数 | `i = 4` |

## 2. 五个通道的信号清单（Table 6–10）

方向：A / C / E 是 master → slave，B / D 是 slave → master（§4 开头）。

| 信号 | A | B | C | D | E | 类型 | 宽度 |
|---|:-:|:-:|:-:|:-:|:-:|---|---|
| `*_opcode` | ✓ | ✓ | ✓ | ✓ | — | C | 3 |
| `*_param` | ✓ | ✓ | ✓ | ✓ | — | C | **A/B/C 为 3，D 为 2** |
| `*_size` | ✓ | ✓ | ✓ | ✓ | — | C | `z` |
| `*_source` | ✓ | ✓ | ✓ | ✓ | — | C | `o` |
| `*_address` | ✓ | ✓ | ✓ | — | — | C | `a` |
| `*_sink` | — | — | — | ✓ | ✓ | C | `i` |
| `*_denied` | — | — | — | ✓ | — | C | 1 |
| `*_mask` | ✓ | ✓ | **—** | — | — | D | `w` |
| `*_data` | ✓ | ✓ | ✓ | ✓ | — | D | `8w` |
| `*_corrupt` | ✓ | ✓ | ✓ | ✓ | — | D | 1 |
| `*_valid` | ✓ | ✓ | ✓ | ✓ | ✓ | V | 1 |
| `*_ready` | ✓ | ✓ | ✓ | ✓ | ✓ | R | 1 |

三处易错的不对称：

- **`d_param` 只有 2 bit**，而 `a/b/c_param` 是 3 bit。D 通道上 param 只取 Cap
  类（toT=0 / toB=1 / toN=2），2 bit 刚好够；Grow / Prune / Report 的编码最大到 5，
  只出现在 3-bit 的 A / B / C 上。
- **C 通道没有 `c_mask`。** 写回消息的字节范围只由 `c_size` + `c_address` 决定。
- **E 通道只有 `e_sink`**，没有 opcode——故 `include/tl/types.h` 里没有 `OpE`。

## 3. 怎么读字段表：三种约束语义不能混

spec 在每条消息的字段表里只用三种措辞，含义严格不同，checker 能不能报违规完全取决于它：

| spec 措辞 | 含义 | checker 可否判违规 |
|---|---|---|
| **Must be X** | 固定值 | 可以 |
| **Reserved; must be 0** | **发送方义务**：必须驱动为 0 | 可以 |
| **Ignored; can be any value** | 发送方随意，**接收方不得依赖** | **不可以**（判了就是把合法 DUT 判红） |

下文矩阵里的记号：

| 记号 | 含义 |
|---|---|
| `=N` | 必须为常量 N |
| `0!` | Reserved，必须驱动 0（可判违规） |
| `–` | Ignored / don't-care，**不得断言** |
| `✓` | 该消息真正使用此字段 |
| `←x_f` | 从请求的 `x_f` 原样回声（echo） |

## 4. Channel A：请求（Master → Slave）

| 消息 | `a_opcode` | `a_param` | `a_size` | `a_source` | `a_address` | `a_mask` | `a_data` | `a_corrupt` |
|---|---|---|---|---|---|---|---|---|
| Get | `=4` | `0!` | log2(读取字节) | 发起 master ID | 按 `a_size` 对齐 | 要读的 lane | `–` | `0!` |
| PutFullData | `=0` | `0!` | log2(写入字节) | 同上 | 同上 | 要写的 lane，**必须连续** | ✓ payload | ✓ 本 beat 是否损坏 |
| PutPartialData | `=1` | `0!` | log2(**最多**写入字节) | 同上 | **基**地址，按 `a_size` 对齐 | 要写的 lane，**可为任意子集** | ✓ payload | ✓ |
| ArithmeticData | `=2` | **Table 23** | log2(读+写字节) | 同上 | 同上 | 读写 lane | ✓ 操作数 | ✓ |
| LogicalData | `=3` | **Table 25** | log2(读+写字节) | 同上 | 同上 | 读写 lane | ✓ 操作数 | ✓ |
| Intent | `=5` | **Table 27** | log2(适用字节) | 同上 | 同上 | Hint 适用的 lane | `–` | `0!` |
| AcquireBlock | `=6` | **Grow** | log2(返回字节) | 同上 | 同上 | 要读的 lane | `–` | `0!` |
| AcquirePerm | `=7` | **Grow** | log2(返回字节) | 同上 | 同上 | 要读的 lane | `–` | `0!` |

`a_size` / `a_address` / `a_mask` 三者必须**互相自洽**（§4.5）：`a_address` 按 `a_size`
对齐，`a_mask` 落在该 size 圈定的 lane 内。除 PutPartialData 外，其余消息的 mask 就是
`active_mask(p, address, size)` 的精确值（本项目由 `A_MASK_EXACT` 判）。

## 5. Channel D：响应（Slave → Master）

| 消息 | `d_opcode` | `d_param` | `d_size` | `d_source` | `d_sink` | `d_denied` | `d_data` | `d_corrupt` |
|---|---|---|---|---|---|---|---|---|
| AccessAck | `=0` | `0!` | `←a_size` | `←a_source` | `–` | ✓ 无法服务 | `–` | `0!` |
| AccessAckData | `=1` | `0!` | `←a_size` | `←a_source` | `–` | ✓ | ✓ payload | ✓ |
| HintAck | `=2` | `0!` | `←a_size` | `←a_source` | `–` | ✓ | `–` | `0!` |
| Grant | `=4` | **Cap** | `←a_size` | `←a_source` | ✓ **manager 分配** | ✓ | `–` | `0!` |
| GrantData | `=5` | **Cap** | `←a_size` | `←a_source` | ✓ **manager 分配** | ✓ | ✓ payload | ✓ |
| ReleaseAck | `=6` | `0!` | `←c_size` | `←c_source` | `–` | `0!` | `–` | `0!` |

- **`d_sink` 只在 Grant / GrantData 上有意义**：manager 为每个在途 Grant 分配一个唯一
  值，master 在 `e_sink` 上回声（§6.4）。其余 D 消息上是 `–`，不得断言。
- `AccessAck` 即使 `d_denied = 1`，`d_corrupt` 仍是 `0!`（Table 19）——「拒绝服务」与
  「数据损坏」是两个正交维度。
- **`ReleaseAck` 的 `d_denied` 是 Reserved**：自愿写回不允许被拒。
- denied 的 Grant 权限**不变**（§9.3.7），`d_param` 忽略，但仍须回 GrantAck。

## 6. Channel B：探针（Slave → Master，仅 TL-C）

| 消息 | `b_opcode` | `b_param` | `b_size` | `b_source` | `b_address` | `b_mask` | `b_data` | `b_corrupt` |
|---|---|---|---|---|---|---|---|---|
| ProbeBlock | `=6` | **Cap** | log2(被探字节)；**若写回则为那条 ProbeAckData 的 size** | **被探 master 的 ID**（单播路由依据） | 按 `b_size` 对齐 | 必须**连续** | `–` | `0!` |
| ProbePerm | `=7` | **Cap** | log2(被探字节)，**永无后续数据** | 同上 | 同上 | 必须**连续** | `–` | `0!` |

**`b_source` 的方向和 A 通道相反**：它不是发送者（slave）的 ID，而是**接收者**——
被探测的那个 master 的 source ID，xbar 靠它把 B 单播到正确的 master（§6.4、§9.3.3）。

两条消息的区别只有数据一项（响应 `ProbeAck` 还是 `ProbeAck{,Data}`），详见
[tilelink-messages.md](tilelink-messages.md) 的 B 通道段。

## 7. Channel C：探针响应与写回（Master → Slave，仅 TL-C）

C 通道**没有 mask 信号**。

| 消息 | `c_opcode` | `c_param` | `c_size` | `c_source` | `c_address` | `c_data` | `c_corrupt` |
|---|---|---|---|---|---|---|---|
| ProbeAck | `=4` | **Prune ∪ Report** | `←b_size` | `←b_source` | `←b_address` | `–` | `0!` |
| ProbeAckData | `=5` | **Prune ∪ Report** | `←b_size` | `←b_source` | `←b_address` | ✓ 写回数据 | ✓ |
| Release | `=6` | **Prune ∪ Report** | log2(降级字节) | **master 本地新分配** | 按 `c_size` 对齐 | `–` | `0!` |
| ReleaseData | `=7` | **Prune ∪ Report** | log2(写回字节) | **master 本地新分配** | 按 `c_size` 对齐 | ✓ 写回数据 | ✓ |

**`c_source` 按 opcode 分两个命名空间**（§6.4，本项目设计文档 D6）：

- `ProbeAck{,Data}` —— echo 触发它的 `b_source`（那是被探 master 自己的 ID）
- `Release{,Data}` —— master **新分配**的 source，等 `ReleaseAck` 回收

所以 xbar 对 C 通道做 source 重映射时，两种 opcode 都要映射，但语义来源不同。

`c_param` 取 Prune（TtoB / TtoN / BtoN，即 spec 的 "Shrink"）或 Report（TtoT / BtoB /
NtoN）：**报实际发生的迁移**，而不是像 Cap 那样只说目标。被探到比请求更宽松的等级时
无权限变化，回 Report 类。

## 8. Channel E：最终握手（Master → Slave，仅 TL-C）

| 消息 | `e_sink` |
|---|---|
| GrantAck | `←d_sink`（原样回声，Table 40） |

E 通道只有这一个 C 类信号 + `e_valid` / `e_ready`。没有 opcode、没有 size、没有数据。

## 9. param 的四套编码

`*_param` 的含义**完全由 opcode 决定**，四套编码互不相干、数值重叠：

**权限迁移（Table 31）** —— 用于 Acquire / Probe / Grant / ProbeAck / Release：

| 类别 | 编码 | 用在 |
|---|---|---|
| Cap | toT=0, toB=1, toN=2 | `b_param`(Probe\*)、`d_param`(Grant{,Data}) |
| Grow | NtoB=0, NtoT=1, BtoT=2 | `a_param`(Acquire\*) |
| Prune（spec 的 "Shrink"） | TtoB=0, TtoN=1, BtoN=2 | `c_param`(ProbeAck\*、Release\*) |
| Report | TtoT=3, BtoB=4, NtoN=5 | `c_param`(ProbeAck\*、Release\*) |

权限本身（Permissions 类别）只有三个值：None / Branch / Trunk。

**ArithmeticData（Table 23）**：MIN=0, MAX=1, MINU=2, MAXU=3, ADD=4
**LogicalData（Table 25）**：XOR=0, OR=1, AND=2, SWAP=3
**Intent（Table 27）**：PrefetchRead=0, PrefetchWrite=1

> **数值重叠是真实的坑**：`param = 2` 在 ArithmeticData 下是 MINU、在 LogicalData 下
> 是 AND、在 Cap 下是 toN、在 Grow 下是 BtoT。`include/tl/types.h` 因此把它们做成
> **七个互不相干的 enum class**（`Grow` / `Cap` / `Prune` / `Report` / `AriOp` /
> `LogOp` / `HintOp`）而不是一个——混用不会产生任何编译期诊断，而「MINU 当成 AND
> 执行」在数值上很容易巧合通过一部分用例。

## 10. §9.5：B / C 上转发 UL/UH 消息（**本项目不覆盖**）

spec 允许在 B / C 上跑 UL/UH 消息以实现 update-based 协议（"implementations may
choose"）。本项目是 invalidation-based，B 只载 ProbeBlock / ProbePerm、C 只载
ProbeAck{,Data} / Release{,Data}，其他 opcode 由 monitor 报 `B_OPCODE` / `C_OPCODE`
（设计文档 §2.2）。此处仅为完整性登记，**实现时不要照着写**：

| 通道 | 消息 | opcode | 字段约束 |
|---|---|---|---|
| B | Get | 4 | 同 A 通道 Get，但 `b_source` 是被寻址的 master（Table 44） |
| B | PutFullData | 0 | 同 A 通道，mask 须连续（Table 45） |
| B | PutPartialData | 1 | 同 A 通道（Table 46） |
| B | ArithmeticData | 2 | `b_param` 取 Table 23（Table 49） |
| B | LogicalData | 3 | `b_param` 取 Table 25（Table 50） |
| B | Intent | 5 | `b_param` 取 Table 27（Table 51） |
| C | AccessAck | 0 | `c_param` `0!`（Table 47） |
| C | AccessAckData | 1 | `c_data` ✓（Table 48） |
| C | HintAck | 2 | `c_param` `0!`（Table 52） |

注意这组消息使 **B / C 的 opcode 命名空间与 A / D 部分重合但不完全相同**：C 通道
opcode 0/1/2 是 AccessAck / AccessAckData / HintAck，而 4/5/6/7 是
ProbeAck / ProbeAckData / Release / ReleaseData——**opcode 3 在 C 上未定义**。

## 11. 本项目结构体 ↔ spec 信号

`include/tl/types.h` 的五个 `Chan*` 结构与 spec 信号一一对应，几处刻意的偏离：

| spec 信号 | 本项目 | 说明 |
|---|---|---|
| `*_valid` / `*_ready` | **不在 `Chan*` 里** | 由 `include/tl/port.h` 的 `OutPort` / `InPort` 承载；握手用 `fire()` / `has_fired()` / `clear_fire()`，**手写 `valid && ready` 是 bug**（见 `CLAUDE.md`） |
| `b_data` / `b_corrupt` | **不建模** | 两条 Probe 都是 `–` / `0!`，恒 0 的字段只会养出「设置了却没效果」的假旋钮 |
| `c_mask` | 不存在 | spec 本来就没有（Table 8） |
| `d_param` | `ChanD::param`，`uint8_t` | 注意它是 **2-bit** 域 |
| `a_size` 等 | `size`，log2 值 | **不是字节数**。填成 8 而非 3 会撞 `active_mask` 的 assert |
| `e_sink` | `ChanE::sink` | 唯一字段 |

`ChanB` / `ChanC` / `ChanE` 刻意不提供 `to_*` / `from_*` 转换助手：B/C/E 没有贯穿
DUT 与 tb 的事务描述符等价物（`Txn` / `Rsp` 是 A/D 的概念）。

本项目把 line 钉死为 8B = `w`（设计文档 D3），故 TL-C 消息恒单拍：`size` 恒
`max_size()`、`address` 恒 8B 对齐、`b_mask` 恒 `0xFF`。

## 12. spec 1.8.1 自身的错误

对照 PDF 时会撞上的 12 处排版/内容错误。本文表格已按各节正文修正：

**字段名/类型写错（会直接误导实现）**

1. **Table 6**：信号名写作 `a_code`，应为 `a_opcode`。
2. **Table 38（Grant）**：第 4 行的信号名写作 `d_size`（与第 3 行重复），按描述
   "The master source identifier..." 应为 **`d_source`**。
3. **Table 38（Grant）**：`d_data` 的类型/宽度写作 `C` / `z`，应为 **`D` / `8w`**。
4. **Table 41（Release）**：**漏了 `c_corrupt` 一行**。Release 无数据，按 Table 8 与
   同族消息应为 Reserved、必须 0。
5. **Table 49（ArithmeticData on B）**：`b_opcode` 写作 "Must be ArithmeticData
   **(3)**"，正文明确 "encoded as 2"，应为 **2**。
6. **Table 50（LogicalData on B）**：`b_source` 描述写作 "The **slave** source
   identifier"，应为 master source identifier。
7. **Table 42（ReleaseData）**：param 列首项写作 "**BtoB**, TtoN, BtoN, TtoT, BtoB,
   NtoN"，与 Table 41 对照应为 **TtoB**（且 BtoB 重复出现）。

**标题错挂**

8. **Table 33** 标题写作 "Fields of ProbeBlock messages on Channel B"，表体实为
   **AcquirePerm 的 Channel A 字段**（§9.3.2）。ProbeBlock 在 Table 34。
9. **Table 35** 标题同样写作 "Fields of ProbeBlock messages"，表体实为 **ProbePerm**
   （`b_opcode` 一行自己写着 "Must be ProbePerm (7)"）。

**拼写与残缺**

10. **Table 18**：`a_opcode` 写作 "Must be **PutParialData** (1)"；`a_source` 描述写作
    "source **identified** issuing"。
11. **Table 45 / 46**：opcode 写作 "Must be **PutFull** (0)" / "Must be **PutFull**
    (1)"，应为 PutFullData / PutPartialData。
12. **Table 7 / 8**：`b_param` / `c_param` 描述残缺——"Meaning depends on ;"，交叉引用
    的信号名（`b_opcode` / `c_opcode`）丢失。另 Table 17 的 opcode 只写 "Must be
    PutFullData."，未像同族表那样给出编码 (0)。

（TL-UL 轮整理的另一批 spec 勘误见
`superpowers/specs/2026-07-29-tl-ul-testbench-design.md` 附录 B；消息分类层面的勘误见
[tilelink-messages.md](tilelink-messages.md) 末节。）
