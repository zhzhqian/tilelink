# TileLink 消息分类（按通道）

> 摘自早期 `tilelink.h` 的注释，已按 spec 1.8.1 校正。
> 本项目第一阶段只实现 TL-UL，即 A 通道的 Get / PutFullData / PutPartialData
> 与 D 通道的 AccessAck / AccessAckData。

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
| TL-C | AcquireBlock | 6 | 请求读写权限 |
| TL-C | AcquirePerm | 7 | 请求只读权限 |

## B 通道：探针（Slave → Master，仅 TL-C）

| 消息 | 说明 |
|---|---|
| ProbeBlock | 强制移除读写权限 |
| ProbePerm | 强制移除只读权限 |

另可复用 TL-UH 的 PutFullData / PutPartialData / Get，用于基于更新的协议。

## C 通道：缓存响应与写回（Master → Slave，仅 TL-C）

| 消息 | 说明 |
|---|---|
| ProbeAck | 探针确认（无数据） |
| ProbeAckData | 探针确认（附带写回数据） |
| Release | 自愿释放权限（块干净） |
| ReleaseData | 自愿释放权限（附带脏数据） |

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

| 消息 | 说明 |
|---|---|
| GrantAck | 确认权限转移完成 |

## 强制响应配对（Table 15，"the listed responses are the only ones possible"）

| 请求 | 唯一合法响应 |
|---|---|
| Get (4) | AccessAckData (1) |
| PutFullData (0) | AccessAck (0) |
| PutPartialData (1) | AccessAck (0) |

## 命名空间说明

§6.2：各通道的 opcode 命名空间**相互独立**。故 A 通道 opcode 1 是
PutPartialData，而 D 通道 opcode 1 是 AccessAckData。
