# TileLink 消息分类（按通道）

> 摘自早期 `tilelink.h` 的注释，已按 spec 1.8.1 校正。
> 本项目的实现范围随轮次推进，当前覆盖 TL-UL 全部、TL-UH 的 Atomic + Hint、
> 以及 TL-C（testbench 已交付，DUT 在实现中）；TL-UH 的多拍 burst 尚未开始。
> 以 `CLAUDE.md`「当前状态」为准，本文只描述 spec 语义。
>
> 本文讲**有哪些消息、谁配对谁**。每条消息把各个信号驱动成什么值（逐字段的
> Must be / Reserved / Ignored 约束、param 的四套编码），见
> [tilelink-signal-mapping.md](tilelink-signal-mapping.md)。

## 通道汇总

| 通道 | 方向 | 消息数 | 存在于 |
|---|---|---|---|
| A | M → S | 8 | TL-UL、TL-UH、TL-C |
| B | S → M | 2（可复用 TL-UH） | TL-C |
| C | M → S | 4（可复用 TL-UH） | TL-C |
| D | S → M | 6 | TL-UL、TL-UH、TL-C |
| E | M → S | 1 | TL-C |

§2.2：通道优先级为 A < B < C < D < E，递增。该顺序保证消息流无环，是 TileLink
无死锁的必要条件。

## A 通道：请求（Master → Slave）

| 级别 | 消息 | opcode | 说明 |
|---|---|---|---|
| TL-UL | PutFullData | 0 | 完整写入 |
| TL-UL | PutPartialData | 1 | 部分写入（带 mask） |
| TL-UH | ArithmeticData | 2 | 原子算术操作（AMO） |
| TL-UH | LogicalData | 3 | 原子逻辑操作 |
| TL-UL | Get | 4 | 读取数据 |
| TL-UH | Intent | 5 | 提示操作（预取意图） |
| TL-C | AcquireBlock | 6 | 申请权限，**并要求把数据块取回** |
| TL-C | AcquirePerm | 7 | 只申请权限，**不要数据**（块将被整体覆写） |

> **`Block` / `Perm` 后缀指的是「要不要数据」，不是「权限等级」。** 申请到的权限
> 等级由 `a_param`（Grow: NtoB / NtoT / BtoT）决定，两个 opcode 都能申请到 T。
> 故 AcquireBlock 的响应可以是 Grant 或 GrantData，AcquirePerm **恒为 Grant**
> （§9.3.1 / §9.3.2）。B 通道的 ProbeBlock / ProbePerm 是同一套命名逻辑，见下。

## B 通道：探针（Slave → Master，仅 TL-C）

| 消息 | opcode | 说明 |
|---|---|---|
| ProbeBlock | 6 | 回收权限，**允许把脏数据带回**（响应 ProbeAck 或 ProbeAckData） |
| ProbePerm | 7 | 只回收权限，**永不返回数据**（响应只能是 ProbeAck） |

两者的字段语义完全相同：`b_param` 都取 Cap 类（toT / toB / toN，即降权目标与
opcode 无关）、`b_source` 都是**被探测 master** 的 ID（用于单播路由）、`b_address`
按 `b_size` 对齐、mask 必须连续、`b_data` 忽略、`b_corrupt` 必须为 0。两者都允许
把权限 cap 到比当前更宽松的等级，此时不产生权限变化，master 回 Report 类 param。

唯一的区别是数据（§9.3.3 / §9.3.4）：

- **`b_size` 语义不同**：ProbeBlock 若触发写回，`b_size` 是**那条 ProbeAckData 的
  size**，不是这条 B 消息自身的 size；ProbePerm 没有后续数据消息，`b_size` 只表示
  要探的字节数。
- **ProbePerm 的使用场景受限**：spec 明确「must only be used in situations where no
  copy of the data is required to complete the initiating operation」，典型即
  AcquirePerm（整块将被覆写）。因为 ProbePerm 探到脏副本并降到 N 时，脏数据是被
  **丢弃**的（master 只回 ProbeAck，param 报 TtoN）。**manager 不能拿 ProbePerm
  当通用回收手段替代 ProbeBlock**——那会静默丢数据。

另可复用 TL-UH 的 PutFullData / PutPartialData / Get，用于基于更新（update-based）
的协议。本项目是 invalidation-based，B 通道只载 ProbeBlock / ProbePerm，
其他 opcode 由 monitor 报 `B_OPCODE`（§9.5 不在范围，见 TL-C 设计文档 §2.2）。

## C 通道：缓存响应与写回（Master → Slave，仅 TL-C）

| 消息 | opcode | 说明 |
|---|---|---|
| ProbeAck | 4 | 探针确认（无数据） |
| ProbeAckData | 5 | 探针确认（附带写回数据） |
| Release | 6 | 自愿释放权限（块干净） |
| ReleaseData | 7 | 自愿释放权限（附带脏数据） |

> **勘误：** 早期 `tilelink.h` 的 `msg_type_e` 把 `ProbeAck` 列在 B 通道注释下。
> 按 spec 它属于 **C 通道**——B 通道是 Slave → Master 的探针，C 通道才是
> Master → Slave 的探针响应。

## D 通道：响应与确认（Slave → Master）

| 级别 | 消息 | opcode | 说明 |
|---|---|---|---|
| TL-UL | AccessAck | 0 | 写确认（无数据） |
| TL-UL | AccessAckData | 1 | 读响应（带数据） |
| TL-UH | HintAck | 2 | 提示确认 |
| TL-C | Grant | 4 | 授予权限（无数据） |
| TL-C | GrantData | 5 | 授予权限（带数据） |
| TL-C | ReleaseAck | 6 | 释放确认 |

## E 通道：最终握手（Master → Slave，仅 TL-C）

| 消息 | opcode | 说明 |
|---|---|---|
| GrantAck | 无 | 确认权限转移完成（E 通道只有一种消息，Table 12 的 opcode 列记为 `-`） |

## 强制响应配对（Table 12，"the listed responses are the only ones possible"）

| 级别 | 请求 | 唯一合法响应 |
|---|---|---|
| TL-UL | Get (A4) | AccessAckData (D1) |
| TL-UL | PutFullData (A0) | AccessAck (D0) |
| TL-UL | PutPartialData (A1) | AccessAck (D0) |
| TL-UH | ArithmeticData (A2) | AccessAckData (D1) |
| TL-UH | LogicalData (A3) | AccessAckData (D1) |
| TL-UH | Intent (A5) | HintAck (D2) |
| TL-C | AcquireBlock (A6) | Grant (D4) **或** GrantData (D5) |
| TL-C | AcquirePerm (A7) | Grant (D4)（不得 GrantData） |
| TL-C | Grant / GrantData (D4/D5) | GrantAck (E) |
| TL-C | ProbeBlock (B6) | ProbeAck (C4) **或** ProbeAckData (C5) |
| TL-C | ProbePerm (B7) | ProbeAck (C4) |
| TL-C | Release / ReleaseData (C6/C7) | ReleaseAck (D6) |

表内 `A6` / `D4` 这类前缀是「通道 + opcode」，因为 opcode 命名空间按通道独立（见下）。

## 命名空间说明

§6.2：各通道的 opcode 命名空间**相互独立**。故 A 通道 opcode 1 是
PutPartialData，而 D 通道 opcode 1 是 AccessAckData。

## spec 1.8.1 自身的排版勘误

以下是 PDF 的标题错挂，不影响正文规则，读表时别被带偏：

- **Table 33** 标题写作 "Fields of ProbeBlock messages on Channel B"，但表体是
  **AcquirePerm 的 Channel A 字段**。ProbeBlock 的字段在 Table 34。
- **Table 35** 标题同样写作 "Fields of ProbeBlock messages"，表体实为
  **ProbePerm**（`b_opcode` 一行自己写着 "Must be ProbePerm (7)"）。

（TL-UL 轮的 spec 勘误另见 `superpowers/specs/2026-07-29-tl-ul-testbench-design.md` 附录 B。）
