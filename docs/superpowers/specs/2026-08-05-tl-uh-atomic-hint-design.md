# TL-UH Testbench 设计规格（第 1 轮：Atomic + Hint）

- 日期：2026-08-05
- 状态：待用户审阅
- 参考：`tilelink_spec_1.8.1.pdf`（本仓库根目录）；`§x.y` / `Table n` 一律指该 PDF
- 前序：`docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md`（TL-UL 那轮，已交付，213/213 全绿）

---

## 1. 背景与目标

TL-UL 已完成并全绿。本轮把模型扩展到 **TL-UH**（Uncached Heavyweight）。

TL-UH 相对 TL-UL 加了**三样东西**（§8 开篇）：atomic operation、hint operation、burst messages。
三者对现有 testbench 的冲击差异极大，故**拆成两轮**：

| 轮次 | 内容 | 冲击 |
|---|---|---|
| **本轮** | Atomic（`ArithmeticData` / `LogicalData`）+ Hint（`Intent` / `HintAck`） | 小。全部单 beat，`Txn` / `Rsp` 的 payload 类型不变，4 个 fixture 结构不变 |
| 第 2 轮 | Burst | 大。`a_size` 解除总线宽限制、`Txn`/`Rsp` payload 变多 beat、monitor 加 burst 状态机 |

分工边界沿用前一轮，是硬约定：

| 目录 | 归属 | 内容 |
|---|---|---|
| `include/tl/`、`src/` | 开发者实现（DUT） | `TlMaster`、`TlSlave` |
| `tb/`、`test/` | 设计方提供（规格） | monitor、scoreboard、参考 ALU、stub、fixture、全部用例 |

拓扑仍固定为**一个 master + 一个 slave 直连，无 interconnect**。

---

## 2. 范围

### 2.1 本轮覆盖

- `ArithmeticData`（A opcode 2）→ `AccessAckData`，param 见 Table 23（MIN / MAX / MINU / MAXU / ADD）
- `LogicalData`（A opcode 3）→ `AccessAckData`，param 见 Table 25（XOR / OR / AND / SWAP）
- `Intent`（A opcode 5）→ `HintAck`（D opcode 2），param 见 Table 27（PrefetchRead / PrefetchWrite）
- `LinkParams::level` 门控：UL 链路上出现 UH opcode 必须被 monitor 报出
- ALU 的宽度语义：按 `2^a_size` 字节截断与符号扩展
- **同地址多在途 atomic 的串行化**（§6.5），含不可交换的 `SWAP` 链
- denied 路径：范围外地址、`a_size < TlSlave::kMinAtomicSize`
- 三条 D 消息**两两不同**的 `d_corrupt` 规则

### 2.2 本轮不覆盖

| 不覆盖 | 理由 |
|---|---|
| Burst（§8.3） | 第 2 轮。它改动 `Txn`/`Rsp` payload 类型与 monitor 结构，与本轮正交 |
| `a_size > log2(w)` | 见 §2.3。与 burst 一起放开 |
| 响应乱序返回（§6.5 允许任意乱序） | 独立一轮。与 Atomic/Hint 正交；捆在一起会让失败定位变难（一条红到底是 ALU 错了还是重排错了），且会动到现有 UL 用例的 `done()[i]` 下标断言 |
| **多 master 并发** | 见 §2.4 |
| TL-C（B/C/E 通道） | 后续 |
| interconnect / 仲裁 / source ID 重映射（§6.4） | 后续，与多 master 同一轮 |

### 2.3 刻意的欠覆盖：`Intent` 的 `a_size` 仍卡在 `log2(w)`

严格按 spec，`Intent` 与 `HintAck` **都不带数据**，所以 `Intent` 的 `a_size` **可以**超过总线宽度而仍是单
beat —— §8.3 把 burst 限定为 *"messages within Get, Put and Atomic operations that contain \*Data in their
name"*，`Intent` 不在其中，`HintAck` 也没有数据 payload。

本轮**仍把所有 opcode 的 `a_size` 统一卡在 `log2(w)`**，即 `rule::kASize` 一字不改。理由：放开它就要引入
「beat 相对地址」的概念（`active_mask()` 内部断言 `size <= max_size()`，而多 beat 下 mask 是逐 beat 计算的），
那正是第 2 轮 burst 的核心机制。为一个不带数据的消息提前引入半套 burst 机制，会让第 2 轮面对两套不一致的
size 处理。

这是**已知的欠覆盖，不是遗漏**。第 2 轮放开 `kASize` 时，`Intent` 的大 size 自动一起获得覆盖。

### 2.4 为什么不需要多 master

「实现原子操作是否应该考虑多 master 同时对一个 slave 发请求」是一个自然的疑问，答案是不需要，因为
**原子性由 slave 保证，不由链路保证**。§6.5：

> **Response-issuing agents are responsible for ensuring that there is a valid serialization of the
> operations they received.** ... it must ensure that there are only three visible states: the state
> before X and Y, the state after X and before Y, and the state after both X and Y.

即 read-modify-write 的不可分割性，是 slave 对**它收到的操作**做串行化的义务。加一个 master 不会给这条义务
增加任何新内容，只会引入一个 interconnect / arbiter（新 DUT + §6.4 的 source ID 重映射 + 仲裁公平性）——
那测的是 interconnect，不是 atomic。

真正需要覆盖的并发是**同一地址上多个在途操作**，而这单 master 就能构造（`depth >= 2`，master 用两个不同
source 打同一地址）。典型 DUT bug：slave 在 accept 时读旧值、在 response 时才写内存，于是两条 `ADD 1` 都
返回旧值 0、内存终值 1 而非 2。这个 bug 完全由 §7.2 的 5 条同地址用例覆盖，与 master 个数无关。

---

## 3. 关键决策记录

| 决策 | 选择 | 理由 |
|---|---|---|
| 轮次切分 | 两轮：先 Atomic+Hint，后 Burst | 见 §1。每轮都能回到全绿基线 |
| conformance level 表达 | `LinkParams::level`，**单一 DUT** | UH 是 UL 的超集；CPU simulator 只需要一个 master 类。默认 `Level::UL` 保证现有 213 条用例语义不变 |
| payload 容器 | 本轮保持 `data_t`，第 2 轮再换 | Atomic/Hint 全单 beat，`data_t` 完全够用。不为尚未写出的 burst 用例猜接口——第 2 轮真写时才知道容器该是 beat 粒度还是 byte 粒度、要不要逐 beat 标 corrupt。代价是第 2 轮机械改约 40 处 `.data` |
| Atomic 操作数宽度 | 只支持 `size >= 2`，更小的 denied | 贴近真实硬件（RISC-V AMO 只有 32/64 位）。**参考 ALU 仍实现全 size** 并单测，见 §6.2 |
| 响应顺序 | 仍 FIFO | 乱序独立一轮。FIFO 使串行化顺序 == 请求顺序，同地址用例的期望值是确定的，不需要「验证某个合法串行化存在」那套机制 |
| monitor 结构 | **表驱动**：`AOpInfo` / `DOpInfo` 两张静态表 | opcode 合法性、响应配对、param 范围、corrupt 保留位这四组检查全部源自 Table 12/13/15 与各消息字段表。表驱动后第 2 轮只需给表加一列 `can_burst`，TL-C 只需加行。现有硬编码的 `kOpA[8]` / `kOpD[8]` 名字表已经是这种重复漂掉的证据（里面还留着 `"?2" "?3" "?5"`） |
| 参考 ALU 位置 | `tb/atomic_model.{h,cc}`，**DUT 不得共用** | 见 §6.2 |
| 新规则常量 | 净增 3 条（共 23 条），**不改任何现有常量名** | 见 §6.3。现有 45 处 `rule::kX` 断言零改动 |

### 3.1 已修正的设计错误（保留记录）

**`SlaveCaps { bool atomic; bool hint; }` —— 已删除。** 曾提议给 `TlSlave` 加能力声明构造参数，以便对
in-range 地址返回 denied。这是错的，理由有两层：

1. §6.2（p.38）："TL-UL conformance only requires supporting Get and Put Access operations.
   **TL-UH conformance requires all Hint and Access operations.**" —— 一个 `caps.atomic = false` 的 slave
   根本不是 TL-UH slave，那个开关表达的是一个**不存在的 conformance 级别**。
2. `processes_hint` 更没必要：§8 明确 *"The information provided by a Hint may always be safely ignored by
   any Slave Agent that receives it, though the recipient must still send an acknowledgement message"* ——
   「返回 `HintAck`、什么都不做」本身就是完全合规的实现，不需要开关来表达。

原提议把 §6.3「地址决定支持哪些操作」错套了：那句讲的是**同一网络里不同地址段归属不同能力的 slave**，
不是**单个 slave 声明自己不支持**。

结果：**`TlSlave` 的构造函数与 UL 那轮完全一致，一个新参数都不加。**

---

## 4. 类型与接口变更

### 4.1 `include/tl/types.h`

```cpp
// conformance level。既用于 LinkParams 声明链路级别，也用于 OpInfo 表标注
// 「该 opcode 由哪一级引入」。
//
// Level::None 必须是最大的枚举子：合法性判据是
//   info.level != Level::None && info.level <= link.level
// 而 None 靠「大于任何真实 level」使前半个条件在忘写时也不会误放行。
// 有 static_assert 钉住这个序。
enum class Level : uint8_t { UL = 0, UH = 1, C = 2, None = 3 };

enum class OpA : uint8_t {
  PutFullData    = 0,
  PutPartialData = 1,
  ArithmeticData = 2,   // ← TL-UH（注意 Table 13 印作 "ArithmeticLogic"，见附录 B）
  LogicalData    = 3,   // ← TL-UH
  Get            = 4,
  Intent         = 5,   // ← TL-UH
};

enum class OpD : uint8_t {
  AccessAck     = 0,
  AccessAckData = 1,
  HintAck       = 2,    // ← TL-UH
};

// a_param 的三个**互不相干**的命名空间（Table 23 / 25 / 27）。
//
// 做成三个 enum 而非一个，是因为 param = 2 在 ArithmeticData 下是 MINU、在
// LogicalData 下是 AND、在 Intent 下越界。混用不会产生任何编译期诊断，而
// 「MINU 当成 AND 执行」这种 bug 在数值上很容易巧合通过部分用例。
enum class AriOp  : uint8_t { MIN = 0, MAX = 1, MINU = 2, MAXU = 3, ADD = 4 };
enum class LogOp  : uint8_t { XOR = 0, OR  = 1, AND  = 2, SWAP = 3 };
enum class HintOp : uint8_t { PrefetchRead = 0, PrefetchWrite = 1 };

struct LinkParams {
  uint32_t w = 8;
  uint32_t o = 4;
  Level level = Level::UL;   // 追加到末尾；默认 UL 使现有用例语义不变

  uint8_t max_size() const;  // 不变
};
```

`Txn` 新增一个字段：

```cpp
struct Txn {
  /* ...现有字段全部不动... */
  uint64_t retire_cycle = 0;

  // a_param。Get / PutFullData / PutPartialData 恒 0；ArithmeticData / LogicalData
  // 存 ALU 操作码；Intent 存意图编码。
  //
  // 位置：**追加到末尾**，而非按 ChanA 的字段序插在 opcode 之后。后者可读性更好，
  // 但违反本仓库「新增字段一律追加到末尾」的约定（见 CLAUDE.md）。虽然实测目前
  // 没有任何一处对 Txn 做位置聚合初始化，安全性不该建立在「现在恰好没人这么写」上。
  uint8_t param = 0;
};
```

`Rsp` **完全不动**。`d_param` 在 UL/UH 下恒 0，scoreboard 需要知道请求是什么操作时，从 `txn_index` 查
已登记的 `Txn`（现有机制）。

`ChanA` / `ChanD` **完全不动**：两者早就有 `param` 域，且它们描述的是**线上一个 beat**，本轮不涉及。

### 4.2 `TlMaster` 新增义务

沿用现有六条，追加三条：

7. **`Atomic`**：`a_param` 由 `Txn::param` 透传；`a_mask` 自行计算为 `active_mask(p, address, size)`
   —— **精确相等，不是子集**（依据见 §6.3 与附录 B 的推断说明）；`a_data` 为操作数。

8. **`Intent`**：`a_mask` 同样为 `active_mask(...)`；`a_corrupt` **必须为 0**（Table 26 "Reserved; must be 0"）；
   `a_data` 是 don't-care（Table 26 "Ignored; can be any value"），但**建议驱动 0**，使波形可复现。

9. **`level == Level::UL` 时 `push()` 一个 UH opcode → `assert` 崩掉。** 依据与 `active_mask()` 对越界
   `size` 的处理一致：静默发出去会被 monitor 报成 `A_OPCODE` 违规，看起来像 monitor 或 slave 的锅，而
   真正的错误在调用方。配一个死亡测试（受 `#ifndef NDEBUG` 保护，与现有 4 个同款）。

### 4.3 `TlSlave` 新增义务

```cpp
class TlSlave {
 public:
  // 低于此宽度的 atomic 一律 denied。暴露成公开常量而非让测试写死 2 ——
  // 写死会让「调整这个门槛」变成一次跨文件的散弹式修改。
  static constexpr uint8_t kMinAtomicSize = 2;

  // 构造函数签名与 TL-UL 那轮完全一致，见 §3.1。
  TlSlave(const LinkParams& p, uint64_t base, uint64_t bytes,
          uint32_t latency_n, uint32_t depth = 1);
};
```

沿用现有六条，追加：

7. **`ArithmeticData` / `LogicalData`**（in-range 且 `size >= kMinAtomicSize`）：
   - 响应 `AccessAckData{data = **旧值**, denied = 0, corrupt = 0}`
   - 内存写回新值，**只影响 active byte lane**
   - `d_size = a_size`、`d_source = a_source`、`d_param = 0`

8. **`Atomic` 的 denied 情形**（`size < kMinAtomicSize`、或范围外地址）：
   - `AccessAckData{denied = 1, corrupt = 1}`（§7.2.5 + §4.4）
   - 内存**逐字节不变**（§4.4："must ... nor change its contents"）
   - **仍必须回声 `d_size`，不得降级成 `AccessAck`**（Table 15 的强制配对无 denied 例外）

9. **`Intent`**：
   - in-range → `HintAck{denied = 0, corrupt = 0}`，**什么都不做**（§8：hint 可被安全忽略）
   - 范围外 → `HintAck{denied = 1, corrupt = 0}`（Table 28："d_denied indicates that the slave did not
     process the hint"）
   - **两种情况下 `d_corrupt` 都必须为 0**，即使 `denied = 1`（Table 28 "Reserved; must be 0" 是无条件的）
   - `d_size = a_size`（Table 28："2^n bytes were hinted about"）
   - 内存**逐字节不变**（§8："they never modify the value of data"）

10. **同地址多在途操作必须串行化**（§6.5）：若两条同地址请求先后被接受，后者看到的必须是前者的效果。
    实现上的含义：**效果必须在 accept 时（或至少在后一条请求被接受之前）生效，不能推迟到响应发出时**。
    这是本轮最容易出的 DUT bug，见 §7.2 的 5 条用例。

11. **绝不能因「`level == UL` 却收到 UH opcode」而 `assert`。**

    这个防御性断言看着合理，但会打死 `StubMasterRealSlaveTb`：该 fixture 的唯一用途就是让 stub master
    往真 slave 上注入任意信号，包括 UL 链路上的 `ArithmeticData` —— 那种情况应当由 **monitor 报
    `A_OPCODE`**，而不是让 slave 崩掉。`assert` 只加在 `TlMaster::push()`（DUT 主动发起侧），不加在接收侧。

    这与 CLAUDE.md 记录的「`tb/stub_master.cc` 手写 `valid && ready` 导致 `StubMasterRealSlaveTb` 整个失效，
    真 slave 被误判成违反 §5 rule 2」是同一类事故：**接收侧的过度防御会把测试基础设施本身变成故障源。**

`ChanD::sink` 仍为 don't-care（Table 28："d_sink is ignored and can be assigned any value"）。

---

## 5. tick 契约

**完全不变。** Atomic 与 Hint 都是单 beat 请求配单 beat 响应，与 `Get` / `Put*` 在时序上同构：

- master 仍是寄存侧，slave 仍是组合侧
- `latency_n == 0` 的同周期 atomic 响应仍然合规（§4.2），master 的 D 输入缓冲照旧吸收
- `Rsp` 的三个周期字段语义不变：`a_cycle`、`d_cycle == a_cycle + N`、`retire_cycle == d_cycle + 1`

第 2 轮 burst 才会动这一节（首/末 beat 的 `d_cycle` 语义需要区分）。

---

## 6. Testbench 基础设施

### 6.1 `tb/op_info.h` —— Table 12 / 13 / 15 的唯一真相源

`AOpInfo::corrupt_rule` 要引用 `rule::kACorruptGet` 等常量，而 `namespace rule` 目前住在 `monitor.h` 里，
monitor 又必须包含 `op_info.h` —— 这是一个循环包含。故**先把 `namespace rule` 单独提出到 `tb/rules.h`**，
依赖方向变为 `monitor.h → op_info.h → rules.h`。`monitor.h` 包含 `rules.h`，所以现有测试里的 `rule::kX`
仍然可见，**零改动**。

```cpp
struct AOpInfo {
  const char* name;          // 波形用；取代硬编码的 kOpA[8]
  Level       level;         // 引入该 opcode 的最低级别；None = 该编码不存在
  bool        carries_data;  // 决定 a_corrupt 是否允许为 1
  uint8_t     param_max;     // a_param 合法上限（含）
  const char* corrupt_rule;  // carries_data == false 时违规该报哪条规则；否则 nullptr
  OpD         response;      // Table 15 强制响应
};

struct DOpInfo {
  const char* name;
  Level       level;
  bool        carries_data;
  uint8_t     param_max;
  const char* corrupt_rule;
};

inline constexpr AOpInfo kAInfo[8] = {
  /*0 PutFullData   */ {"PutFull",  Level::UL,   true,  0, nullptr,               OpD::AccessAck},
  /*1 PutPartialData*/ {"PutPart",  Level::UL,   true,  0, nullptr,               OpD::AccessAck},
  /*2 ArithmeticData*/ {"AriData",  Level::UH,   true,  4, nullptr,               OpD::AccessAckData},
  /*3 LogicalData   */ {"LogData",  Level::UH,   true,  3, nullptr,               OpD::AccessAckData},
  /*4 Get           */ {"Get",      Level::UL,   false, 0, rule::kACorruptGet,    OpD::AccessAckData},
  /*5 Intent        */ {"Intent",   Level::UH,   false, 1, rule::kACorruptIntent, OpD::HintAck},
  // TL-C 两行：level 已足以让本轮判 opcode 6/7 非法，其余字段是占位。
  // response 尤其**不可当真** —— AcquireBlock 的响应是 Grant / GrantData，而
  // OpD 里还没有这两个枚举子可填。§7.6 的一致性测试因此只对这两行断言 level。
  /*6 AcquireBlock  */ {"AcqBlock", Level::C,    false, 0, nullptr,               OpD::AccessAck},
  /*7 AcquirePerm   */ {"AcqPerm",  Level::C,    false, 0, nullptr,               OpD::AccessAck},
};

inline constexpr DOpInfo kDInfo[8] = {
  /*0 AccessAck    */ {"Ack",        Level::UL,   false, 0, rule::kDCorruptAccessAck},
  /*1 AccessAckData*/ {"AckDat",     Level::UL,   true,  0, nullptr},
  /*2 HintAck      */ {"HintAck",    Level::UH,   false, 0, rule::kDCorruptHintAck},
  /*3 —            */ {"-",          Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 3
  /*4 Grant        */ {"Grant",      Level::C,    false, 0, nullptr},
  /*5 GrantData    */ {"GrantData",  Level::C,    true,  0, nullptr},
  /*6 ReleaseAck   */ {"ReleaseAck", Level::C,    false, 0, nullptr},
  /*7 —            */ {"-",          Level::None, false, 0, nullptr},  // Table 13：D 无 opcode 7
};
```

三点说明：

- **`corrupt_rule` 是这张表最值钱的一列。** 它让三条 corrupt 规则各自带着自己的 Table 出处
  （Table 16 / 19 / 26 / 28），同时避免把 `kACorruptGet` 改名成 `kACorruptNoData` —— 后者会动到
  `test_monitor.cc` 与 `test_checker.cc` 里各一处断言。
- **TL-C 的行现在是占位。** `level == Level::C` 已足以让本轮把 opcode 6/7 判非法；其余字段等 TL-C 那轮
  填。留着空行而不是缩短数组，是为了让 `kAInfo[op]` 可以无条件按 3-bit opcode 直接索引。
- **`tb/op_info.h` 属于 `tb/`，DUT 不得读它。** 见 §6.2 的同一条原则。

### 6.2 `tb/atomic_model.{h,cc}` —— 参考 ALU

```cpp
// 返回**写回值**。注意响应回给 master 的是**旧值**，不是这个返回值。
//
// 契约：old_val 与 operand 都已**右对齐到 lane 0**，即只有低 2^size 字节有意义、
// 高位为 0；返回值同样右对齐、高位为 0。byte lane 的搬运由调用方（scoreboard）负责。
//
// 这样切分是为了让 ALU 能脱离协议单独单测：宽度截断与符号扩展是本轮最富产 bug 的
// 一块（拿 64 位比较代替窄宽比较、进位溢出操作数边界、MIN 与 MINU 在高位为 1 时分歧），
// 它必须能被直接钉住，而不是只能透过一整条协议事务间接观察。
//
// 非法 param（ArithmeticData 用 >4、LogicalData 用 >3）触发 assert。
data_t atomic_apply(OpA op, uint8_t param, uint8_t size,
                    data_t old_val, data_t operand);
```

两个刻意的决定：

1. **ALU 对 `size` 0..`max_size()` 全部实现**，尽管 slave 只在 `size >= kMinAtomicSize` 时调用它。按宽度做
   截断/符号扩展本来就是一个公式，特判反而更长；而 `kMinAtomicSize` 是**这个 slave** 的属性，不是
   **这个操作**的属性，参考模型不该被它污染。全 size 都进单测（§7.1）。

2. **绝不放进 `include/tl/`。** DUT 与参考模型共用同一个 ALU，等于让被测者自己出考卷 —— ALU 写错了两边
   一起错，测试全绿。这与「slave 必须自己硬编码 Table 15 的配对、不许读 `tb/op_info.h`」是同一条原则：
   **`tb/` 与 `src/` 之间的重复是刻意的，它就是验证独立性本身。**

### 6.3 `TlMonitor` 的规则变化

| 规则常量 | 变化 | 说明 |
|---|---|---|
| `kAOpcode` | **文本泛化**，常量名不变 | 由 `op != 0 && op != 1 && op != 4` 改为查表：`level == None \|\| level > p_.level` 即违规。UL 链路上的 opcode 2/3/5 照旧报此规则 |
| `kDOpcode` | **文本泛化** | 同上。UH 下 `HintAck = 2` 合法；UL 下仍非法；3 与 7 在任何级别都非法 |
| `kDPairing` | 仅内部改为查表 | 文本已是通用的 Table 15 表述。`Atomic → AccessAckData`、`Intent → HintAck` 自动生效 |
| `kAParam` | **语义收窄**为「`param_max == 0` 的 opcode 带了非 0 param」 | 现有负向用例（往 `Get` / `Put*` 注 `param != 0`）**行为完全不变** |
| `kACorruptGet` | 不变 | 仍只管 `Get`，仍引 Table 16 |
| `kAMaskExact` / `kAMaskSubset` | **完全不变** | 现有实现是「`PutPartialData` 走子集检查，其余走精确相等」。opcode 2/3/5 落进 `else` 分支即为精确相等，正是 Table 22/24/26 的要求（推断依据见附录 B） |
| `kASize` | 不变 | 见 §2.3 |
| `kDDeniedNeedsCorrupt` | 不变 | 只管 `AccessAckData`，故 denied 的 `HintAck` 不会被它误判 |
| **`kAParamRange`** | **新增** | `a_param > param_max`：`ArithmeticData` 用 5、`LogicalData` 用 4、`Intent` 用 2 |
| **`kACorruptIntent`** | **新增** | Table 26：`Intent` 的 `a_corrupt` reserved, must be 0 |
| **`kDCorruptHintAck`** | **新增** | Table 28：`HintAck` 的 `d_corrupt` reserved, must be 0，**即使 denied** |

净增 3 条 → **共 23 条不变式**。**现有 45 处 `rule::kX` 断言零改动**（已核实全部经由常量比对，无一处写死文本）。

三条 D 消息的 `d_corrupt` 规则两两不同，这是本轮最值得负向自检的一处：

| D 消息 | `d_corrupt` 规则 | 出处 |
|---|---|---|
| `AccessAck` | 恒 0，**即使 denied** | Table 19 |
| `AccessAckData` | `denied` ⟹ **必须** 1 | §7.2.5 / §4.4 |
| `HintAck` | 恒 0，**即使 denied** | Table 28 |

#### 本轮新增一条「明确不由 monitor 检测」

**`a_size < TlSlave::kMinAtomicSize` 的 atomic 不是协议违规，monitor 绝不能报它。**

spec 对 atomic 的 `a_size` 没有任何下限（Table 22/24 只说它是操作数宽度）。`kMinAtomicSize` 是**这个
slave 实现**的能力边界，slave 用 `denied` 表达「我没处理」（§4.4：*denied indicates whether an attempted
access was processed by the recipient or not*），这条链路上的信号序列**完全合规**。

把它写成 monitor 规则会造成一个很难查的后果：`test_atomic.cc::SizeBelowMinIsDenied` 是一条**正向**用例
（`expect_violations_ = false`），monitor 一报违规，`TlTb::TearDown()` 的兜底断言就会把它判红，而失败信息
指向的是 slave，实际错的是 monitor。

不检测的其余清单沿用 TL-UL 那轮 §2（两条结构性 + 一条故意不检测的 `valid` 保持性），本轮不增不减。

### 6.4 `waveform()` 必须加 `a_param` 列

现有注释写着「`a_param` 刻意省略：恒 0」—— **这个前提在 UH 下失效**。一条 atomic 的波形不带 param，就
分辨不出它是 `ADD` 还是 `SWAP`，而失败时最需要的恰是这个信息。

同时**删除**硬编码的 `kOpA[8]` / `kOpD[8]` 两张名字表，改为读 `kAInfo[].name` / `kDInfo[].name`。那两张表
本身就是重复源，里面残留的 `"?2" "?3" "?5"` 已经是它漂掉的证据。

列宽要重新对齐：valid 与 invalid 两个分支必须逐列一致，否则这份**唯一用途是被人眼扫读**的转储就失去意义。

### 6.5 `TlScoreboard` 的三条新路径

| 请求 | 期望响应数据 | 参考内存动作 |
|---|---|---|
| `Atomic`（未 denied） | **旧值**，按 `mask_lanes(r.data, am)` 比对（inactive lane 是 don't-care，复用现有机制） | 写回 `atomic_apply()` 的结果，只改 active lane |
| `Atomic`（denied） | **不比对**（`corrupt = 1`，数据无意义） | 不变 |
| `Intent`（denied 与否都一样） | **不比对**（Table 28：`d_data` ignored） | 不变 |

byte lane 搬运（scoreboard 侧，§4.5）：

```cpp
const uint32_t off  = static_cast<uint32_t>(address & (p_.w - 1));
const uint32_t bits = 8u * (1u << size);        // size <= 3 -> bits <= 64

// bits == 64 时 (1ull << 64) 是 UB —— 移位量必须严格小于被移类型的位宽。
// 这不是理论风险：w = 8 且 size = 3 是最常用的一组参数，即"整总线宽 atomic"。
// 用 ~0ull 特判，而不是靠 unsigned 回绕侥幸。
const data_t width_mask = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);

const data_t operand_aligned = (t.data >> (8 * off)) & width_mask;
const data_t old_aligned     = /* 参考内存 [address, address + 2^size) 按 little-endian 组装 */;
const data_t write_back      = atomic_apply(t.opcode, t.param, t.size,
                                            old_aligned, operand_aligned);
const data_t expect_rsp      = old_aligned << (8 * off);   // 再与 r.data 按 active_mask 比对
```

`atomic_apply()` 内部计算符号位与截断时会用到同一个 `bits`，因此**同一处 UB 在 ALU 里也存在**；
`test_atomic_model.cc` 的 `AddAllSizes` / `ResultHighBytesAreZero` 覆盖 `size = 3`，正是为了钉住它。
sanitizer 构建（UBSan 的 `shift-exponent`）是这条的第二道网。

两处必须写进代码注释的陷阱：

- **`Intent` 那条必须是显式的早退分支。** 若 `HintAck` 掉进现有比对 `AccessAckData` 数据的分支，会产生
  随机假失败 —— 而假失败比假绿更难查，因为它看起来像 DUT 的锅。
- **写回值的正确性 scoreboard 看不到**（它只有参考内存，没有 slave 内存）。所以每条 atomic 用例都要么
  跟一个 `Get`、要么 `slave_->peek()`；两条路径都要有覆盖。

`mismatches()` 不在内部 `ADD_FAILURE`，沿用现有约定（否则它自己的负向单测无法验证）。

### 6.6 Stub 与 fixture 的扩展

| 组件 | 改动 |
|---|---|
| `TlStubSlave::set_auto_respond()` | 响应 opcode 改为查 `kAInfo[op].response`，不再硬编码 `Get ? AccessAckData : AccessAck`。`d_size` 回声、`d_param = 0`。`AccessAckData` 的数据可任意（该 fixture 无 scoreboard，monitor 不检查 `d_data`） |
| `StubTb::ack_for()` | 同样查表，从而自动支持 `Atomic → AccessAckData`、`Intent → HintAck` |
| `StubTb` 新增 helper | `legal_arith(addr, size, param, data, src)`、`legal_logic(...)`、`legal_intent(addr, size, param, src)`。要构造**非法** beat 一律先用它们建合法的再覆写目标字段 —— 直接传非法参数会在内部 `active_mask` 的 assert 里 abort，根本走不到 monitor |
| `TlTb::validate_txn()` | 新增：`param` 是否在该 opcode 的合法集合内；`level == UL` 时拒绝 UH opcode。不通过时照旧 `ADD_FAILURE` + 返回 `kRejectedTxn`，不下发给 DUT 与 scoreboard |

4 个 fixture 的**结构完全不变**，`TlTb::TearDown()` 的兜底断言也不变。

> `TlTb::validate_txn()` 拒绝 UH-on-UL 意味着 §4.2 义务 9 的那个 `assert` 无法经由 `TlTb::push()` 触发。
> 对应的死亡测试必须直接构造 `TlMaster` 并调用其 `push()`，绕开 fixture。

---

## 7. 用例清单

约 75 条新用例（§7.1 起依次 11 + 19 + 7 + 6 + 27 + 5；多条参数化，实际 test instance 远多于此）。
**现有 213 条必须保持全绿，任何一条红都是回归。**

### 7.1 新增 `test/test_atomic_model.cc` —— 纯 ALU，不含协议

| 用例 | 验证点 |
|---|---|
| `AddWrapsAtWidth` | `size = 2` 时 `0xFFFFFFFF + 1 == 0`，**不得**进位进高 32 位 |
| `AddAllSizes` | `size` 0..3 各自模 `2^(8 · 2^size)` 回绕 |
| `MinMaxSigned` | `0x7FFFFFFF` vs `0x80000000`（`size = 2`）：`MIN` 取后者、`MAX` 取前者 |
| `MinMaxUnsigned` | **同一对值**：`MINU` 取前者、`MAXU` 取后者 —— 与上一条结论恰好相反，钉住符号/无符号不可混用 |
| `MinMaxSignBoundaryPerSize` | 每个 size 的符号位边界（`size=0`: 0x7F/0x80；`size=1`: 0x7FFF/0x8000；…） |
| `MinMaxEqualOperands` | 相等时结果为该值 |
| `LogicalXorOrAnd` | 逐位，含全 0 / 全 1 操作数 |
| `SwapIgnoresOldValue` | `SWAP` 的写回值 == operand，与 old 无关 |
| `HighOperandBitsIgnored` | 高于 `2^size` 的输入位不影响结果（Table 22："Any byte of a_data that is not masked by a_mask is ignored"） |
| `ResultHighBytesAreZero` | 全 op × 全 size：返回值中 `>= 2^size` 的字节恒 0（钉住右对齐契约） |
| `IllegalParamAborts` | `ArithmeticData` param=5 / `LogicalData` param=4 → 死亡测试 |

### 7.2 新增 `test/test_atomic.cc` —— 协议闭环（`TlTb`，`level = UH`）

| 用例 | 验证点 |
|---|---|
| `ArithmeticDataReturnsOldValue` | `AccessAckData`、`d_size` 与 `d_source` 回声、返回值 == 旧值 |
| `ArithmeticDataWritesNewValue` | `slave_->peek()` 直接验证写回 |
| `LogicalDataReturnsOldValue` | opcode 3 同上 |
| `AtomicMaskIsExact` | 参数化 `size × offset`：断言 master 驱动的 `a_mask == active_mask`（**精确**，非子集） |
| `AllArithParams` | MIN / MAX / MINU / MAXU / ADD × `size{2,3}` × offset 全交叉，逐条核对返回值与内存 |
| `AllLogicalParams` | XOR / OR / AND / SWAP × `size{2,3}` × offset 全交叉 |
| `AtomicOnlyTouchesActiveLanes` | `size=2 @ offset 0`：高 4 字节**逐字节**不变 |
| `AtomicThenGetSeesNewValue` | §6.5：响应发出后的 `Get` 必须看到新值 |
| `SizeBelowMinIsDenied` | `size` 0/1 → `AccessAckData{denied=1, corrupt=1}`，内存逐字节不变 |
| `OutOfRangeIsDenied` | 同上，且**不得**降级成 `AccessAck`（Table 15 无 denied 例外） |
| `LatencyParametrized` | `latency_n ∈ {0,1,2,5}`：`d_cycle == a_cycle + N` **且** `retire_cycle == d_cycle + 1` |
| `MixedWithUlOps` | Get / Put / Atomic 混合背靠背，多 source 在途 |
| `UnderBackpressure` | `latency_n × depth` 组合 + 随机 A 侧背压 |
| `AtomicOnUlLinkAborts` | `level = UL` 时直接构造 `TlMaster` 并 `push(ArithmeticData)` → 死亡测试（`#ifndef NDEBUG`） |

#### 同地址串行化（§6.5）—— 本组是 atomic 语义的核心

| 用例 | 验证点 |
|---|---|
| `ConcurrentAtomicsSameAddressSerialize` | `depth>=2, latency_n>=2`，两条 `ADD 1` 打同一地址：返回旧值必须是 `0` 与 `1`，**不得**都是 0；内存终值 == 2 |
| `ConcurrentAtomicsChainOfFour` | 四条 `ADD 1` 同地址全部在途：旧值序列必须是 `0,1,2,3`，内存终值 4 |
| `SwapChainSameAddress` | 四条 `SWAP` 同地址：每条返回的旧值必须恰是上一条写入的值。**本组最值钱的一条** —— `ADD` 可交换，顺序错了有时仍巧合正确；`SWAP` 不可交换，顺序一错立刻暴露 |
| `AtomicThenPutSameAddressInFlight` | atomic 与 `PutFullData` 同地址重叠在途：按 FIFO 顺序只允许出现 §6.5 的三个可见状态 |
| `AtomicThenGetSameAddressInFlight` | 重叠的 `Get` 必须返回 atomic **之后**的完整值，不得出现半新半旧的撕裂字节 |

**这 5 条每一条都必须先断言重叠真的发生了：**

```cpp
// 少了这一条，用例在一个从不并发的链路上也会绿 —— 第二条请求在第一条响应之后才
// 发出时，串行化是平凡成立的，测试什么都没证明。
// 这与 EveryK 背压的 offset 默认 0 是同一类陷阱：不检查前提，绿得毫无意义。
EXPECT_LT(rsp[1].a_cycle, rsp[0].d_cycle) << waveform();
```

### 7.3 新增 `test/test_hint.cc`

| 用例 | 验证点 |
|---|---|
| `IntentReturnsHintAck` | `d_opcode == 2`、`d_size` 与 `d_source` 回声、`d_corrupt == 0`、`d_param == 0` |
| `IntentDoesNotModifyMemory` | 预置整段内存，`PrefetchRead` 与 `PrefetchWrite` 各跑一遍，逐字节比对不变 |
| `IntentMaskIsExact` | 参数化 `size × offset` |
| `OutOfRangeIsDenied` | `HintAck{denied=1, corrupt=0}` —— **`corrupt` 仍必须 0** |
| `LatencyParametrized` | `latency_n ∈ {0,1,2,5}` |
| `MixedWithUlOps` | 混合背靠背 |
| `IntentOnUlLinkAborts` | 死亡测试 |

### 7.4 扩展 `test/test_scoreboard.cc` —— scoreboard 自身的负向验证

未经负向验证的 scoreboard 与未经负向验证的 checker 一样等于没有：

| 用例 | 验证点 |
|---|---|
| `AtomicWrongOldValueIsReported` | 喂一个旧值错误的 `Rsp` → **必须**记入 `mismatches()` |
| `AtomicAppliesWriteBack` | atomic 后紧跟 `Get`，参考内存已是新值 |
| `AtomicOnlyWritesActiveLanes` | 窄 atomic 后 `Get` 整个总线宽：非 active lane 必须原值 |
| `DeniedAtomicDoesNotWrite` | `denied` 的 atomic 后 `Get` 仍看到旧值 |
| `HintIgnoresGarbageData` | 喂一个 `d_data` 是垃圾的 `HintAck` → `mismatches()` **必须为空** |
| `HintDoesNotWrite` | hint 后 `Get` 看到旧值 |

### 7.5 新增 `test/test_uh_checker.cc` —— UH 部分的负向自检（`StubTb`，`expect_violations_ = true`）

比对规则一律用 `violations_contain()` 做**文本**比较，不靠指针相等（见 CLAUDE.md）。

A 侧注入（先建合法 beat 再覆写目标字段）：

| 注入 | 期望 |
|---|---|
| `level = UL` 下 opcode 2 / 3 / 5（三条用例） | `kAOpcode` —— level 门控生效 |
| `level = UH` 下 opcode 6 | `kAOpcode` —— TL-C 在 UH 下仍非法 |
| `ArithmeticData` param = 5 | `kAParamRange` |
| `LogicalData` param = 4 | `kAParamRange` |
| `Intent` param = 2 | `kAParamRange` |
| `Intent` 带 `a_corrupt = 1` | `kACorruptIntent` |
| `ArithmeticData` 带 `a_corrupt = 1` | **不得报违规**（它带数据，corrupt 合法） |
| `Atomic` / `Intent` 的 mask 为 active 真子集（两条） | `kAMaskExact` |
| `Atomic` 地址不对齐 | `kAAddrAlign` |

D 侧注入：

| 注入 | 期望 |
|---|---|
| `level = UL` 下 `HintAck` | `kDOpcode` |
| D opcode 3 / 7 | `kDOpcode` —— 这两个编码在任何级别都未分配 |
| `Atomic` 回 `AccessAck` / 回 `HintAck`（两条） | `kDPairing` |
| `Intent` 回 `AccessAck` / 回 `AccessAckData`（两条） | `kDPairing` |
| `Get` 回 `HintAck` | `kDPairing` —— 反向也要钉 |
| `HintAck` 带 `d_corrupt = 1`，`denied = 0` | `kDCorruptHintAck` |
| `HintAck` 带 `d_corrupt = 1`，`denied = 1` | `kDCorruptHintAck` —— **denied 不是豁免** |
| `Atomic` 回 `AccessAckData{denied=1, corrupt=0}` | `kDDeniedNeedsCorrupt` |
| `HintAck` 的 `d_size != a_size` | `kDSize` |
| `HintAck` 带 `d_param != 0` | `kDParam` |
| `HintAck` 带垃圾 `d_data` / 任意 `d_sink` | **不得报违规**（Table 28 两者均 ignored） |

### 7.6 表本身的一致性测试

`kAInfo` / `kDInfo` 现在是四组检查加波形的**唯一真相源**，它自己必须被测：

| 用例 | 验证点 |
|---|---|
| `OpInfoMatchesTable12And13` | 对 `level <= UH` 的行逐 opcode 断言 `name` / `level` / `carries_data` / `param_max` / `response` 与 Table 12/13/15 及各消息字段表一致 |
| `OpInfoTlcRowsAreMarkedC` | 对 opcode 6/7（A）与 4/5/6（D）**只**断言 `level == Level::C`。这两组的 `response` 等字段是占位（`Grant`/`GrantData` 尚无枚举子），断言它们会把占位值固化成规格 |
| `OpInfoUnassignedRowsAreNone` | D opcode 3 与 7 的 `level == Level::None` |
| `OpInfoPairingIsTotal` | 每个 `level <= UH` 的 A opcode 都有一个 `level <= UH` 的强制响应 |
| `LevelNoneIsLargestEnumerator` | `static_assert` 的运行时镜像 |

---

## 8. 文件结构

```
include/tl/types.h        改  Level / OpA·OpD 扩展 / AriOp·LogOp·HintOp / LinkParams::level / Txn::param
include/tl/master.h       改  义务 7-9（注释契约）
include/tl/slave.h        改  kMinAtomicSize + 义务 7-11
src/master.cc             ← 开发者实现
src/slave.cc              ← 开发者实现
tb/rules.h                新  namespace rule 从 monitor.h 提出（打破 op_info.h 的循环包含）
tb/op_info.h              新  AOpInfo / DOpInfo 两张静态表（monitor 与 stub_slave 共用；DUT 不得读）
tb/atomic_model.h/.cc     新  atomic_apply() 参考 ALU（DUT 不得共用）
tb/monitor.h/.cc          改  namespace rule 移出 + 查表 + 3 条新规则 + waveform 加 a_param 列 + 删两张硬编码名字表
tb/scoreboard.h/.cc       改  atomic 旧值比对与写回、Intent 早退不比 data
tb/stub_slave.h/.cc       改  auto_respond 的响应 opcode 改为查表
tb/stub_tb.h/.cc          改  ack_for 查表 + legal_arith / legal_logic / legal_intent
tb/tb.cc                  改  validate_txn 覆盖 param 范围与 level 门控
test/test_atomic_model.cc 新
test/test_atomic.cc       新
test/test_hint.cc         新
test/test_uh_checker.cc   新
test/test_scoreboard.cc   改  §7.4 六条
test/test_types.cc        改  新枚举取值、LinkParams::level 默认值
```

构建注意（沿用 CLAUDE.md，不重复推导）：新增 `.cc` 后需重跑 `cmake -S . -B build`；用 **`check` 目标而非
裸 `ctest`**，否则会在旧测试清单上假绿；**sanitizer 构建必须一起跑**，本项目已出现过三处只有 ASan/UBSan
才看得见的 bug。

---

## 附录 A：TL-UH 规则速查（本轮部分）

| 项 | 值 / 规则 | 出处 |
|---|---|---|
| A opcode 新增 | `ArithmeticData = 2`、`LogicalData = 3`、`Intent = 5` | Table 12 / 21 |
| D opcode 新增 | `HintAck = 2` | Table 12 / 21 |
| 响应配对 | `Atomic → AccessAckData`；`Intent → HintAck`（唯一） | Table 21 / 15 |
| `a_param`（ArithmeticData） | `MIN=0, MAX=1, MINU=2, MAXU=3, ADD=4` | Table 23 |
| `a_param`（LogicalData） | `XOR=0, OR=1, AND=2, SWAP=3` | Table 25 |
| `a_param`（Intent） | `PrefetchRead=0, PrefetchWrite=1` | Table 27 |
| Atomic 语义 | 返回旧值，写回运算结果；操作数宽度 = `2^a_size` 字节 | §8 / Table 22 / 24 |
| Atomic 的 `a_mask` | 精确等于 active lanes；HIGH 位须自然对齐且**连续** | Table 22 / 24（推断见附录 B） |
| Atomic 的 `a_data` | 未被 mask 的字节被忽略、可为任意值 | Table 22 / 24 |
| Atomic 的 `a_corrupt` | 允许为 1（该消息带数据） | Table 22 / 24 |
| `Intent` 的 `a_data` | **Ignored; can be any value** | Table 26 |
| `Intent` 的 `a_corrupt` | Reserved; **must be 0** | Table 26 |
| `Intent` 的 `a_mask` | 与 `a_size`/`a_address` 对应 | Table 26（推断见附录 B） |
| `HintAck` 的 `d_data` | **Ignored; can be any value** | Table 28 |
| `HintAck` 的 `d_corrupt` | Reserved; **must be 0**，无条件 | Table 28 |
| `HintAck` 的 `d_denied` | 表示 slave 未处理该 hint | Table 28 |
| `HintAck` 的 `d_size` | 回声 `a_size`（"2^n bytes were hinted about"） | Table 28 |
| `HintAck` 的 `d_sink` | Ignored | Table 28 |
| Hint 可被忽略 | 可安全忽略，但**必须**回 ack | §8 |
| Hint 不改数据 | "they never modify the value of data" | §8 |
| TL-UH conformance | 要求**全部** Hint 与 Access 操作 | §6.2 |
| 同地址串行化 | 只允许三个可见状态；响应顺序可与串行化顺序不同 | §6.5 |
| 响应发出时机 | 效果完成后才可发响应 | §6.5 |
| denied 后 | 不得改变内容、不得触发副作用 | §4.4 |
| 带数据的响应被 denied | 必须把**所有 beat** 标 corrupt | §4.4 |
| burst 适用范围 | 仅 Get / Put / Atomic 操作中名字含 `*Data` 的消息 | §8.3（第 2 轮） |
| burst 的 Control 信号 | `*_address` / `*_size` / `*_param` 整个 burst 保持恒定 | §8.3（第 2 轮） |
| burst 的 Data 信号 | `*_data` / `*_mask` 可逐 beat 变化，含被拒的 beat | §8.3（第 2 轮） |

## 附录 B：spec 1.8.1 补充勘误与解释性推断

沿用 TL-UL 那轮附录 B 的 7 条，本轮补充：

### 勘误

8. **§8.1（p.54）连续两句都写 "Figure 22"**："Figure 22 shows a waveform containing both Atomic and Hint
   operations. Figure 22 shows the message flow employed by Atomic operations" —— 第二句应为 Figure 23
   （下文 "Figure 24 shows ... Hint operation" 可反证编号序）。
9. **§8.2.3（p.58）"A Intent message"** —— 冠词错误，应为 "An Intent message"。
10. **Table 13 把 A opcode 2 印作 "ArithmeticLogic"**，而 Table 12、Table 21、§8.2.1 一律作
    "ArithmeticData"。这一条 TL-UL 那轮已记录（附录 B 第 2 条），本轮实现时以 "ArithmeticData" 为准。

### 解释性推断（非逐字引用，实现时按此执行）

**B-i：`Atomic` 与 `Intent` 的 `a_mask` 必须精确等于 active lanes，而非其子集。**

spec 没有像 §7.2.1 对 `Get` 那样写出 "must be HIGH on every active byte lane"，只说：

> `a_size`, `a_address` and `a_mask` are required to correspond with one another. The HIGH bits of
> `a_mask` must also be naturally aligned and contiguous within that alignment.（Table 22 / 24）

> `a_mask` indicates the bytes to which the intention applies. `a_size`, `a_address` and `a_mask` are
> required to correspond with one another.（Table 26）

推断依据：`a_size` 被定义为**操作数宽度**（"a_size is the operand size"），若 `a_mask` 允许是真子集，则
实际参与运算的字节数会少于 `2^a_size`，与 `a_size` 的定义直接矛盾 —— 那正是 "required to correspond with
one another" 所排除的情形。加上「自然对齐且连续」的额外约束，在 `a_size` 与 `a_address` 已给定时，唯一
满足的 mask 就是 `active_mask(p, address, size)`。

后果：monitor 现有的「`PutPartialData` 走子集检查、其余走精确相等」分支结构**恰好正确**，opcode 2/3/5
落入 `else` 分支无需任何改动。若这条推断是错的，表现会是 `kAMaskExact` 对合法的窄 mask atomic 误报 ——
届时应把该 opcode 移入子集分支，而不是放宽 `kAMaskExact` 本身。

**B-ii：`Intent` 的 `a_size` 可以超过总线宽度而不构成 burst。**

依据：§8.3 把 burst 限定为 *"messages within Get, Put and Atomic operations that contain \*Data in their
name"*，`Intent` 不属于这三类操作，`HintAck` 也不带数据 payload。故一个 `a_size = 5` 的 `Intent` 在 8 字节
总线上仍是单 beat 请求配单 beat 响应。

本轮**不利用**这一点，理由见 §2.3。记录在此以免第 2 轮把它当成新发现。
