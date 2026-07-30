# TL-UL Testbench 设计规格

- 日期：2026-07-29
- 状态：待用户审阅
- 参考：`tilelink_spec_1.8.1.pdf`（本仓库根目录）

---

## 1. 背景与目标

正在开发一个 TileLink 实现，最终用于 cycle-accurate CPU simulator。第一阶段只做 **TL-UL**（Uncached Lightweight）级别。

本文档规定的是**测试先行（TDD）**的产出：接口定义 + 完整测试用例。测试即规格，实现体由开发者填写。

拓扑固定为**一个 master（模拟 CPU）+ 一个 slave（模拟 cache）**，直连，无 interconnect。

### 分工边界

| 目录 | 归属 | 内容 |
|---|---|---|
| `include/tl/`、`src/` | 开发者实现 | `TlMaster`、`TlSlave` |
| `tb/`、`test/` | 本设计提供 | monitor、scoreboard、stub、fixture、全部用例 |

这条边界就是 TDD 的契约面。测试只依赖 `include/tl/` 中的声明，实现细节可自由重构。

---

## 2. 范围

### 本轮覆盖

- 三个 TL-UL 命令组：`Get→AccessAckData`、`PutFullData→AccessAck`、`PutPartialData→AccessAck`
- `size` / `mask` / `address` 全组合的数据正确性
- A 通道背压（`a_ready` 拉低）与 D 通道背压（`d_ready` 拉低）
- 常驻协议 checker（20 条不变式，全部带 spec 出处）
- checker 负向自检
- 零延迟 slave（`N=0`）等时序角落
- `denied` 路径（范围外地址）

### 本轮不覆盖

- 响应乱序返回（slave 按 FIFO 返回；spec §6.5 允许任意乱序，留待下一轮）
- 主动的 `corrupt` / `denied` 错误注入（仅覆盖范围外地址这一自然来源）
- TL-UH（`ArithmeticData` / `LogicalData` / `Intent`）与 TL-C（B/C/E 通道）
- 多 master / 多 slave / interconnect 仲裁
- 多 beat burst（TL-UL 本身禁止，见 §7 引用）

### 结构性规则：明确不由 checker 检测

以下 spec 规则是**结构性**的，无法通过采样波形观测，由 §5 的 tick 契约保证。monitor 源码中会注释说明，不假装覆盖：

- 同周期 `ready` → `valid` 组合路径（§4.1）
- payload 在 `ready` 拉低的**同一周期**改变（§5.1）

另有一条是**故意不检测**：

- **`valid` 保持性。** §4.1（p.19）："the sender may change the contents of the control and data signals when a message was not accepted"；§5.1（p.28）："the sender may retract that beat by lowering `valid` or modifying the control or data signals on the next cycle"。TileLink 的 `valid` **不是** irrevocable（与 AXI 不同）。若按 AXI 习惯断言"`valid` 拉高后必须保持到 `ready`"，会把合法实现判成失败。

---

## 3. 关键决策记录

| 决策 | 选择 | 理由 |
|---|---|---|
| 测试与实现的关系 | TDD：先定接口写测试，实现留给开发者 | 测试即规格 |
| 时钟模型 | 单相 `tick()`，固定顺序 master → slave | 见 §5；配合固定顺序可完整建模含零延迟 slave 的全部合法行为 |
| 测试框架 | GoogleTest | fixture + 参数化测试适合批量跑 size/mask 组合 |
| 覆盖范围 | 命令组 + 背压 + 协议 checker | 不含乱序与错误注入 |
| slave 时序 | 可配置固定延迟 `N`（含 `N=0`） | `N=0` 是 spec 明确允许且最易踩坑的情形 |
| testbench 架构 | 事务级为主 + 信号级逃生舱 | 功能测试保持可读，时序角落不丢，职责不混 |
| `source` 分配 | 由 master 自行分配 | 让唯一性与复用时机成为被测行为 |
| `mask` 生成 | Get/PutFullData 由 master 自行计算 | spec 中它被 `size`+`address` 完全决定，无自由度，是 master 的义务 |
| 背压激励位置 | 全在 stub 侧，DUT 类无 testbench 旋钮 | 激励不是被测行为；曾把 `ReadyPattern` / `set_max_outstanding` 放进 DUT，已修正 |
| 版本控制 | 暂不使用 git | 用户决定 |

### 已修正的设计错误（保留记录）

1. **"跨模块信号必须全部是寄存器输出"** —— 约束下得过紧。§4.1 明确 `ready` **允许**组合依赖 `valid`；§4.2（p.21）明确零延迟 slave（`d_valid←a_valid`、`a_ready←d_ready`）是 conforming 的。正确约束见 §5。

2. **`TlMaster::set_max_outstanding()`** —— 声称用于制造 `d_ready` 背压，实际节流的是 A 侧发起，不会导致 master 拉低 `d_ready`。功能上也与 slave 的 `depth` + source 池上限重复。已删除。

3. **`TlSlave::set_ready_pattern()`** —— `a_ready` 已由 `depth` + `latency_n` 自然决定，该接口是叠加的人为拒绝，属于**激励**而非被测行为，放进 DUT 违反方案 C 自身的分工原则。已删除，`ReadyPattern` 类型移入 `tb/`。

---

## 4. 文件结构

```
tilelink/
  CMakeLists.txt              # GoogleTest via FetchContent
  docs/tilelink-messages.md   # 原 tilelink.h 顶部的消息分类表
  include/tl/
    types.h                   # opcode 枚举、LinkParams、ChanA、ChanD、Txn、Rsp、active_mask()
    port.h                    # InPort / OutPort / bind
    master.h                  # TlMaster 声明   ← 契约
    slave.h                   # TlSlave  声明   ← 契约
  src/
    master.cc                 # ← 开发者实现（留骨架 + TODO，可编译、测试全红）
    slave.cc                  # ← 开发者实现
  tb/
    ready_pattern.h           # ReadyPattern（testbench-only 激励）
    monitor.h / .cc           # 常驻协议 checker
    scoreboard.h / .cc        # 参考内存模型
    stub_master.h / .cc       # 信号级驱动
    stub_slave.h / .cc        # 信号级响应注入（含非法值）
    tb.h                      # GoogleTest fixture
  test/
    test_ops.cc
    test_backpressure.cc
    test_timing.cc
    test_checker.cc
  main.cc                     # 最小 demo
```

### 现有代码的处置

`tilelink.h` 拆解，同时修掉以下已确认的问题：

- `send_get` / `send_put_full_data` / `send_put_data` 只有声明无定义 → 链接失败
- `chann_A` / `chann_D` / `inp_port` / `out_port` 成员默认 `private` → `bind_port` 访问 `out.sig` 编译失败
- `out_port` 中 `bool vliad` 拼写错误，而 `bind_port` 中写的是 `out.valid`
- `tl_master` / `tl_slave` 中 `vector<tl_slave>` / `vector<tl_master>` 使用不完整类型
- 无任何时钟推进接口
- `msg_type_e` 中 `ProbeAck` 被列在 B 通道注释下，按 spec 它属于 C 通道（移入 `docs/tilelink-messages.md` 时修正）

顶部两大段消息分类表信息有价值，移至 `docs/tilelink-messages.md`，头文件保持干净。

---

## 5. tick 契约

顶层每周期严格按此顺序：

```cpp
for (cycle = 0; ...; ++cycle) {
  master.tick();            // 1
  slave.tick();             // 2
  monitor.sample(cycle);    // 3  信号已稳定，检查不变式
}
```

由该顺序推出的规则，两个实现都必须遵守：

| | master（寄存侧） | slave（组合侧） |
|---|---|---|
| 算 `A.valid` / `A.sig` | 只读自身状态，**不得**读 `*A.ready` 或 `*D.valid` | — |
| 算 `A.ready` | — | **可**组合依赖本周期 `*A.valid` / `*A.sig`；**可**依赖 `*D.ready` |
| 算 `D.valid` / `D.sig` | — | **可**组合依赖本周期 `*A.valid` → 支持 `N=0` |
| 算 `D.ready` | 只读自身状态（D 缓冲余量） | — |
| 检测握手 | `tick()` 开头读 `D.ready && *D.valid`，两者均为**上周期**值 → 寄存输入 | `*A.valid && a_ready_本周期` → 组合检测 |

### 依据

- §4.1（p.19）："It is acceptable for a receiver to drive `ready` in response to `valid`" —— `ready` 可组合依赖 `valid`
- §4.1（p.18）："`valid` must never depend on `ready`... there must be no combinational path from `ready` to `valid`" —— 反向禁止
- §4.1（p.18）："A high priority `ready` may not combinationally depend on a low priority `ready`" —— D 优先级高于 A，故 `a_ready` **可**依赖 `d_ready`，反之不可
- §4.2（p.21）："a TL-UL–conforming slave interface may have connected `d_valid` and `d_ready` to `a_valid` and `a_ready` respectively" —— 零延迟 slave 合规
- §4.2（p.22）："either proactively deal with the possibility of a concurrent response, **or place a buffer on the receiving input port to absorb it**" —— master 的寄存输入是 spec 明确认可的做法

### 推论

- **master 必须有至少一级 D 输入缓冲（skid buffer）。** slave 可能在与请求同一周期完成 D 握手，而 master 要到下一个 `tick()` 才看得到。
- **即使 `N=0`，master 观察到的最小往返也是 1 周期。** 这里有两个不同的时间点，必须分开断言，不可混用：
  - `d_cycle == a_cycle + N` —— **线上**事件，D 握手成立的周期。`N=0` 时等于 `a_cycle`。
  - `retire_cycle == d_cycle + 1` —— master 把响应放入 `done()` 的周期。这多出的 1 拍来自 D 寄存输入，与 `N` 无关，恒为 1。
- 好处：§4.1 的"无 `ready`→`valid` 组合路径"由 tick 契约**结构性**保证。
- 代价：§2 列出的两条结构性规则无法由 monitor 检测。
- master 与 slave 的握手检测方式不对称，这是单相 tick 的固有代价。

### reset

§3.2.2：`a_valid` 由 master 驱动为 LOW，`d_valid` 由 slave 驱动为 LOW，且"must be driven LOW for at least 100 cycles while reset is asserted"。testbench 中所有端口默认构造即 `valid = false`，不单独建模 reset 序列。

---

## 6. 接口定义

### 6.1 `include/tl/types.h`

```cpp
namespace tl {

// Table 12 / 13：A、D 通道 opcode 命名空间独立
enum class OpA : uint8_t { PutFullData = 0, PutPartialData = 1, Get = 4 };
enum class OpD : uint8_t { AccessAck   = 0, AccessAckData  = 1 };

// TL-UL 单 beat，故 data 恰好一拍。
// 先按 w <= 8 定（YAGNI）。将来需要 cache line 宽度时，
// 把 data 换成 std::array<uint8_t, W>、mask 换成 std::bitset<W>。
using mask_t = uint8_t;
using data_t = uint64_t;   // little-endian naturally aligned（§4.5）

struct LinkParams {
  uint32_t w = 8;   // 数据总线字节宽，须为 2 的幂
  uint32_t o = 4;   // source 位宽 → 16 个 ID
  uint8_t  max_size() const;   // = log2(w)，即 a_size 上限（§7.2.1）
};

struct ChanA {
  OpA      opcode  = OpA::Get;
  uint8_t  param   = 0;      // TL-UL 恒 0（Table 16-18 "Reserved; must be 0"）
  uint8_t  size    = 0;      // log2(bytes)
  uint32_t source  = 0;
  uint64_t address = 0;      // 必须按 size 对齐
  mask_t   mask    = 0;
  data_t   data    = 0;      // Get 时 don't-care（Table 16）
  bool     corrupt = false;  // Get 时恒 0（Table 16）
};

struct ChanD {
  OpD      opcode  = OpD::AccessAck;
  uint8_t  param   = 0;      // TL-UL 恒 0。注意这是 2-bit 域（a_param 是 3-bit）
  uint8_t  size    = 0;
  uint32_t source  = 0;
  uint32_t sink    = 0;      // TL-UL don't-care（Table 19/20 "Ignored; can be any value"）
  bool     denied  = false;
  data_t   data    = 0;      // AccessAck 时 don't-care
  bool     corrupt = false;  // AccessAck 时恒 0，即使 denied（Table 19）
};

// active byte lanes（§4.5）。address 已按 size 对齐，故 bytes + off <= w。
inline uint32_t active_mask(const LinkParams& p, uint64_t address, uint8_t size) {
  const uint32_t bytes = 1u << size;                  // <= p.w
  const uint32_t off   = uint32_t(address & (p.w - 1));
  // w <= 8 时 bytes <= 8，(1u << bytes) 安全。
  // 若将来 w >= 32，需改用 uint64_t 中间量并对 bytes == 32/64 特判。
  return ((1u << bytes) - 1u) << off;
}

struct Txn {
  OpA      opcode;
  uint64_t address;
  uint8_t  size;            // log2(bytes)，须 <= params.max_size()
  mask_t   mask    = 0;     // 仅 PutPartialData 有意义
  data_t   data    = 0;     // Get 时忽略
  bool     corrupt = false;
};

struct Rsp {
  uint32_t source;
  OpD      opcode;
  uint8_t  size;
  data_t   data;
  bool     denied;
  bool     corrupt;
  uint64_t a_cycle;         // A 握手成立的周期
  uint64_t d_cycle;         // D 握手成立的周期（线上事件）
  uint64_t retire_cycle;    // master 将本条放入 done() 的周期（= d_cycle + 1）
  size_t   txn_index;       // 对应 push 的第几个事务
};

}  // namespace tl
```

`txn_index` 供 scoreboard 在响应乱序时匹配。本轮 slave 不乱序，但字段保留不增加成本。

### 6.2 `include/tl/port.h`

```cpp
template <class SIG> struct OutPort {   // 发送侧
  SIG  sig{};                   // owner 驱动
  bool valid = false;           // owner 驱动
  const bool* ready = nullptr;  // peer 驱动，只读
  bool fire() const { return valid && *ready; }
};

template <class SIG> struct InPort {    // 接收侧
  const SIG*  sig   = nullptr;  // peer 驱动，只读
  const bool* valid = nullptr;
  bool ready = false;           // owner 驱动
  bool fire() const { return *valid && ready; }
};

template <class SIG> void bind(OutPort<SIG>& out, InPort<SIG>& in);
```

相对原骨架的修正：改为 `struct`（公开成员，`bind` 可编译）、修正 `vliad` 拼写、指针加 `const` 使接收方无法改写发送方 payload。

---

## 7. 实现契约

### 7.1 `TlMaster`

```cpp
class TlMaster {
public:
  TlMaster(const LinkParams& p, uint32_t d_buf_depth = 1);

  OutPort<ChanA> A;
  InPort<ChanD>  D;

  void push(const Txn& t);               // 排入待发队列
  bool idle() const;                     // 待发空 && 无在途 && D 缓冲空
  const std::vector<Rsp>& done() const;  // 按完成顺序追加

  void tick();
};
```

义务：

1. **`source` 自行分配。** 从 `[0, 2^o)` 池取空闲 ID。响应被接受的**那一周期还不能放回**，下一周期才可复用 —— §6.4："An identifier is said to be outstanding if a request using the identifier has not yet been answered, **including the cycle on which the response is received by the original sender**"。
2. **`Get` / `PutFullData` 的 `mask` 自行计算**为 `active_mask(p, address, size)`。`Txn.mask` 仅在 `PutPartialData` 时被读取。
3. `tick()` 开头先处理 D：此时 `D.ready` 与 `*D.valid` 均为上周期值，同真即上周期握手成立，将 `*D.sig` 收入缓冲。
4. `D.ready` 只能由自身缓冲余量决定，**绝不能因 `A.valid` 为高而拉低** —— §4.2（p.21）点名这是死锁源。
5. 至少一级 D 输入缓冲。
6. 不得无限期拉低 `D.ready`。§5 rule 3 的豁免只适用于"有更高优先级消息在途"的情形，而 master 在 TL-UL 中的 D 接收侧没有更高优先级通道，故必须无条件最终接受。

### 7.2 `TlSlave`

```cpp
class TlSlave {
public:
  TlSlave(const LinkParams& p, uint64_t base, uint64_t bytes,
          uint32_t latency_n, uint32_t depth = 1);

  InPort<ChanA>  A;
  OutPort<ChanD> D;

  void poke(uint64_t addr, const uint8_t* src, size_t n);  // 绕过协议预置内存
  void peek(uint64_t addr, uint8_t* dst, size_t n) const;

  void tick();
};
```

行为约定：

1. **`latency_n`**：请求在周期 `T` 被接受，响应在周期 `T+N` 出现在 D 上（`N=0` 即同周期，走组合路径）。
2. **`depth`**：可同时容纳的在途请求数，响应按 **FIFO 顺序**返回。默认 1（单 outstanding，忙时拉低 `a_ready`）。§5.2 "Very slow arbiter (conforming)"：因 D 优先级高于 A，slave 在有未答复 D 消息时无限期拒绝 A 请求是合规的。
3. **范围外地址 → `denied`**：
   - `Get` → `AccessAckData{denied=1, corrupt=1}`（§7.2.5："If `d_denied` is HIGH then `d_corrupt` must also be high"）
   - `Put*` → `AccessAck{denied=1, corrupt=0}`（Table 19 的 `d_corrupt` "Reserved, must be 0" 优先，无条件）
   - denied 操作**不得改变内存内容**（§4.4："must have no effect on the permissions of the data block, nor change its contents"）
   - 仍必须返回强制配对的 opcode 与 size，不得以 `AccessAck` 替代 `AccessAckData`（§4.4 + Table 15）
4. `a_ready` 可组合依赖 `*A.valid`，也可依赖 `*D.ready`。
5. 被拒的 D beat 必须最终重新 present（§5 forward progress rule 2："Agents must eventually present all beats of a received message"）。
6. 响应必须在操作**效果完成后**才发出（§6.5："slaves only send a response message once the effect of the operation is completed"）。

两个类均**无 testbench 专用接口**：行为完全由构造参数决定。

---

## 8. Testbench 基础设施

### 8.1 `TlMonitor`

```cpp
struct Violation {
  uint64_t    cycle;
  const char* rule;     // spec 出处，如 "§7.2.1 a_address must be aligned to a_size"
  std::string detail;   // 实际值
};

class TlMonitor {
public:
  TlMonitor(const LinkParams& p, WatchdogLimits w = {});
  void attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d);
  void sample(uint64_t cycle);
  const std::vector<Violation>& violations() const;
};
```

只读挂在同一组线上，在两个 `tick()` 之后采样。A fire 判据 `a.valid && *a.ready`，D fire 判据 `d.valid && *d.ready`。

#### A 握手成立时

| 断言 | 出处 |
|---|---|
| `a_opcode ∈ {0, 1, 4}` | Table 12/13；`2,3,5` 为 TL-UH，`6,7` 为 TL-C |
| `a_param == 0` | Table 16-18 |
| `a_size <= log2(w)` | §7.2.1-3："In TL-UL, `a_size` cannot be larger than the width of the physical data bus" |
| `(address & ((1 << size) - 1)) == 0` | Table 6 / §4.5 / §7.2.1-3 |
| `a_source < 2^o` | §6.4 |
| `a_source` 当前不在途 | §6.4 唯一性 |
| Get / PutFullData：`mask == active_mask` **精确相等** | §4.5 / §7.2.1-2 |
| PutPartialData：`(mask & ~active_mask) == 0`（子集，允许不连续） | §7.2.3："the HIGH bits do not have to be contiguous" |
| Get ⟹ `a_corrupt == 0` | Table 16 |

#### D 握手成立时

| 断言 | 出处 |
|---|---|
| `d_opcode ∈ {0, 1}` | Table 12；`2` 为 TL-UH，`4,5,6` 为 TL-C |
| `d_param == 0` | Table 19/20 |
| `d_source` 命中某个在途请求（即 `a_source` 回声正确） | §6.4 / Table 14 回声要求；§5.1："it is illegal to receive a response without receiving the request" |
| 配对唯一：Get→AccessAckData，Put*→AccessAck | Table 15："The listed responses are the only ones possible" |
| `d_size == 对应请求的 a_size` | §7.2.4/5："`d_size` and `a_size` must always correspond" |
| AccessAck ⟹ `d_corrupt == 0`，**即使 `denied == 1`** | Table 19 |
| AccessAckData && `d_denied` ⟹ `d_corrupt == 1` | §7.2.5 / §4.4 |

#### 时序类

| 断言 | 出处 |
|---|---|
| D fire 周期 `>=` 对应 A 的 fire 周期 | §4.2："on the same cycle... but not before" |
| `A.valid && !A.ready` 时该事务的 D 不得 fire | §4.2："valid high and ready low on the request channel is illegal if valid high and ready high are on the response channel" |
| D fire 那一周期不得出现同 `source` 的新 A fire | §6.4 "including the cycle on which the response is received" |
| `d_valid` 连续高 > `d_stall_limit` 周期而 `d_ready` 一直低 → master 违规 | §5 rule 3 |
| 事务在途 > `outstanding_limit` 周期无响应 → 报 | §5 forward progress |

不检测的三条见 §2。

#### 看门狗阈值

两个阈值由 `TlMonitor` 构造参数给出，因为重背压测试会合法地拉长在途时间，写死会误报：

```cpp
struct WatchdogLimits {
  uint64_t d_stall_limit    = 64;    // master 拉低 d_ready 的容忍上限
  uint64_t outstanding_limit = 1000; // 单事务在途周期上限
};
```

默认值的依据：`d_stall_limit` 只受 master 自身 D 缓冲行为影响，与背压无关，64 已远超任何合法实现所需；`outstanding_limit` 需覆盖最差背压组合（`percent=10` 随机 + `latency_n=5` + `depth=1`），1000 留了充足余量。`NeverReadyIsDetected` 这类负向用例会显式调小阈值以缩短测试时间。

### 8.2 `TlScoreboard`

```cpp
class TlScoreboard {
public:
  TlScoreboard(const LinkParams& p, uint64_t base, uint64_t bytes);
  void expect(size_t txn_index, const Txn& t);   // push 时登记
  void check(const Rsp& r);                      // 完成时比对
};
```

参考内存语义：

- `PutFullData`：写满 `[addr, addr + 2^size)`（§7.2.2："The entire contents ... **will** be written"）
- `PutPartialData`：**只写 `mask` 置位的 byte lane，其余字节必须不变**（§7.2.3："**Some subset** of the contents ... will be written"）—— mask 语义的核心验证点
- `Get`：预测值与 `d_data` 比对时**必须先屏蔽 inactive lane**，因其为 don't-care。不屏蔽会在 `size < log2(w)` 时产生假失败
- `denied` 响应：参考内存**不得变化**
- byte lane `i` ↔ 地址 `(addr & ~(w-1)) + i`，little-endian naturally aligned（§4.5："the zeroth byte lane carries the data found at the address specified by the operation"）

### 8.3 Stub

```cpp
class TlStubMaster {
  OutPort<ChanA> A;  InPort<ChanD> D;
  void drive_a(const ChanA& sig, bool valid);   // 下一 tick 生效
  void set_d_ready_pattern(ReadyPattern p);
  const std::vector<ChanD>& captured() const;
  void tick();
};

class TlStubSlave {
  InPort<ChanA> A;  OutPort<ChanD> D;
  void set_a_ready_pattern(ReadyPattern p);
  void set_auto_respond(uint32_t latency_n);
  void drive_d(const ChanD& sig, bool valid);   // 可注入任意值，含非法值
  void tick();
};

struct ReadyPattern {   // tb/ready_pattern.h，testbench-only
  enum Kind { Always, EveryK, Random } kind = Always;
  uint32_t k = 1;          // EveryK：每 k 周期 ready 一次
  uint32_t seed = 0;       // Random：固定 seed 的 LCG，可复现
  uint32_t percent = 50;   // Random：ready 概率
};
```

`drive_d` 能注入非法值是 §9.4 checker 自检的前提。

### 8.4 背压职责矩阵

| 测什么 | 谁被测 | 谁施压 |
|---|---|---|
| A 侧**有机**背压下 master 的重试路径 | 真 master + 真 slave | `latency_n × depth` 组合 |
| A 侧**任意/随机** pattern 下 master 的鲁棒性 | 真 master | `TlStubSlave` |
| D 侧背压下 slave 重新 present | 真 slave | `TlStubMaster` |
| master 不得无限期拉低 `d_ready` | 真 master | monitor 活锁看门狗 |

### 8.5 `TlTb` fixture

```cpp
class TlTb : public ::testing::Test {
protected:
  void build(const LinkParams& p, uint32_t latency_n, uint32_t depth);
  void run(uint64_t cycles);
  bool run_until_idle(uint64_t budget);   // 超预算 → false，即死锁/活锁
  uint64_t cycle() const;
  void TearDown() override;

  bool expect_violations_ = false;        // 负向测试置 true
};
```

`run_until_idle(budget)` 的两个作用：

1. 测试主体无需手算事务耗时。在 `latency_n × depth × 随机背压` 参数化下这个数字无法写死。
2. 把死锁/活锁变成一次明确的测试失败，而非让进程挂死。§4.3 禁止 TileLink **内部**产生超时（"agents waiting on other TileLink agents must be infinitely patient"），但 testbench 必须有。

返回 `bool` 而非内部断言，以便负向测试故意期待 `false`。

`TearDown()` 是每个 `TEST_F` 后自动执行的兜底网：

```cpp
void TlTb::TearDown() {
  if (expect_violations_) return;
  EXPECT_TRUE(monitor_->violations().empty()) << format_violations(...);
  EXPECT_TRUE(master_->idle());       // 无残留在途
  EXPECT_FALSE(master_->A.valid);     // 无悬空 valid
  EXPECT_FALSE(slave_->D.valid);
}
```

放在 `TearDown` 而非每个用例结尾手写，是因为 checker 的价值恰在于捕捉未预料到的违规 —— 要求显式调用迟早会漏，而漏掉的那个用例往往正是唯一触发 bug 的那个。

---

## 9. 测试用例清单

### 9.1 `test_ops.cc`

| 用例 | 验证点 |
|---|---|
| `GetReturnsAccessAckData` | 基本 Get 闭环：opcode / size / source / data |
| `PutFullDataReturnsAccessAck` | 基本写闭环，`peek` 验证内存 |
| `PutPartialDataReturnsAccessAck` | mask 部分置位，**只有 masked 字节改变** |
| `MasterGeneratesActiveMask` | 参数化 `size × 地址偏移`，显式断言 master 算出的 mask |
| `AllOpcodesAllSizesAllOffsets` | `opcode(3) × size[0..log2(w)] × 对齐偏移` 全组合 |
| `PutPartialMaskExhaustive` | `w=8` 时 mask `0x00..0xFF` 全 256 种，逐字节验证（含 `mask==0` 不写任何字节） |
| `PutThenGetSameAddress` | §6.5 serialization：响应发出后的新操作必须看到新值 |
| `BackToBackMixedTransactions` | 连续混合事务全部完成、数据正确 |
| `DeniedOutOfRange` | Get→`AccessAckData{denied,corrupt}`；Put→`AccessAck{denied,!corrupt}`；内存不变 |
| `LatencyParametrized` | `latency_n ∈ {0,1,2,5}`，断言 `d_cycle == a_cycle + N` **且** `retire_cycle == d_cycle + 1` |
| `MultipleOutstandingUsesDistinctSources` | `depth=4`，断言确实用了多个 source ID |
| `SourceReuseAfterCompletion` | 事务数 > `2^o`，验证 ID 被复用且时机合法 |

参考用例（`w=8`，byte lane 0 = 最低地址 = `data_t` 的 LSB）：

```cpp
uint8_t init[8] = {0xDE,0xAD,0xBE,0xEF,0x01,0x02,0x03,0x04};
slave_->poke(0x1000, init, 8);
master_->push(Txn{OpA::Get, 0x1000, /*size=*/3});
ASSERT_TRUE(run_until_idle(100));
EXPECT_EQ(master_->done()[0].data, 0x04030201EFBEADDEull);
```

### 9.2 `test_backpressure.cc`

| 用例 | 验证点 |
|---|---|
| `OrganicBackpressure` | `latency_n × depth` 全组合，大量事务全部完成 |
| `StubSlaveEveryK` | `a_ready` 每 `k` 周期一次，`k ∈ {1,2,3,8}` |
| `StubSlaveRandom` | seed `∈ {1,7,42,1337}` × `percent ∈ {10,50,90}`，可复现 |
| `NeverReadyIsDetected` | `a_ready` 恒低 → `run_until_idle` 返回 `false` 且看门狗报 forward-progress（负向，验证看门狗本身有效；用调小的 `outstanding_limit` 缩短耗时） |
| `DReadyBackpressureSlaveRePresents` | stub master 拉低 `d_ready` 数周期，验证真 slave 重新 present 并最终完成（§5 rule 2） |
| `MasterEventuallyAcceptsD` | stub slave 持续拉高 `d_valid`，断言真 master 在 `d_stall_limit` 周期内拉高 `d_ready`（§5 rule 3） |

### 9.3 `test_timing.cc`（stub master 信号级）

| 用例 | 验证点 |
|---|---|
| `ZeroLatencySameCycleResponse` | `N=0`，断言同周期 `a_valid && a_ready && d_valid && d_ready`（§4.2 明示合法） |
| `RetractValidAfterReject` | 拉高 `a_valid`（slave ready 低），下周期撤回换成另一请求 → **checker 不得报错**，且第一个请求无响应（§4.1 / §5.1） |
| `AReadyMayDependOnAValid` | stub slave 仅在 `a_valid` 时拉 `ready`，正常工作无组合环 |
| `NoResponseWhileRequestRejected` | `A.valid && !A.ready` 时该事务的 D 不得 fire（§4.2） |
| `MasterAbsorbsConcurrentResponse` | `N=0` + 真 master，验证 D 输入缓冲吸收同周期响应无丢失 |

### 9.4 `test_checker.cc`（负向自检，`expect_violations_ = true`）

每条通过 stub 注入一个**确定的**违规，断言 checker 恰好报出对应规则。

A 侧（`TlStubMaster`）：地址不对齐 / Get 的 `mask != active_mask` / PutPartial mask 越界 / `a_param != 0` / 非法 opcode（`6` = AcquireBlock）/ Get 带 `a_corrupt` / `a_size` 超总线宽 / `source` 在途时复用

D 侧（`TlStubSlave::drive_d`）：配对错误（Get 回 `AccessAck`）/ `d_size != a_size` / `d_source` 无对应请求 / `AccessAckData{denied=1, corrupt=0}` / `AccessAck{corrupt=1}` / A 从未 fire 就发 D / `d_param != 0`

这一组是整个 testbench 中优先级最高的部分：**未经负向验证的 checker 等于没有**。§8.1 的不变式若有一条写反（例如把 `denied ⟹ corrupt` 误写成通用规则），正向测试全绿也无法发现。

---

## 10. 失败报告

cycle-accurate 的 bug 靠 `EXPECT_EQ` 默认输出难以定位，故失败信息专门设计：

1. **Violation 自带 spec 出处。** `rule` 字段形如 `"§7.2.1 a_address must be aligned to a_size"`，直接指向章节。

2. **ASCII 波形转储。** monitor 环形缓冲最近 32 周期全部信号，失败时打印：

```
cycle  a_val a_rdy a_op a_addr   a_size a_mask | d_val d_rdy d_op d_src d_size d_data
  41     1     0    Get  0x1000    3     0xFF  |   0     1    -     -     -      -
  42     1     1    Get  0x1000    3     0xFF  |   0     1    -     -     -      -
  43     0     1     -      -      -      -    |   1     1   AAD    0     2    0x0403...
                                                                        ^^ VIOLATION
       §7.2.4 d_size and a_size must always correspond: d_size=2, a_size=3 (req @cycle 42)
```

3. **scoreboard 失配打印按字节 diff 并标出 active lane**，避免把 don't-care lane 的差异误当成 bug：

```
addr 0x1000 size=2 (4B) active lanes [0..3]
  expect: DE AD BE EF | -- -- -- --
  actual: DE AD BE 00 | 12 34 56 78
                   ^^   ^^^^^^^^^^^ don't-care, ignored
```

4. **`run_until_idle` 超预算时打印在途事务表 + 两侧 valid/ready**，直指卡在哪一侧：

```
DEADLOCK after 100 cycles
  outstanding: src=0 Get 0x1000 size=3 issued@cycle 5 (95 cycles ago)
  A: valid=1 ready=0   <-- slave never accepted
  D: valid=0 ready=1
```

5. **参数化测试用 `SCOPED_TRACE` 带上参数组合**，失败时可见是 `latency_n=0, depth=4, seed=42` 这一组挂的。

---

## 附录 A：TL-UL 规则速查

| 项 | 值 / 规则 | 出处 |
|---|---|---|
| A opcode | `PutFullData=0`, `PutPartialData=1`, `Get=4` | Table 12/13 |
| D opcode | `AccessAck=0`, `AccessAckData=1` | Table 12 |
| 响应配对 | Get→AccessAckData；Put*→AccessAck（唯一） | Table 15 |
| beat 数 | TL-UL 严格单 beat，无 burst | §7："in TL-UL, every message fits within a single beat; there are no bursts" |
| `a_size` | log2(bytes)，`<= log2(w)` | §7.2.1-3 |
| 地址对齐 | `address & (2^size - 1) == 0` | Table 6 / §4.5 |
| mask | Get/PutFull 精确等于 active_mask；PutPartial 为其子集，可不连续 | §4.5 / §7.2.1-3 |
| 回声字段 | 仅 `d_source == a_source` 与 `d_size == a_size` | §6.4 / §7.2.4-5 |
| `a_param` / `d_param` | 恒 0。**`a_param` 3-bit，`d_param` 2-bit** | Table 6/9/16-20 |
| `d_sink` | TL-UL don't-care | Table 19/20 |
| `valid` 可撤回 | **是**，被拒后下周期可撤回或改 payload（与 AXI 不同） | §4.1 / §5.1 |
| `ready` 依赖 `valid` | 允许 | §4.1 |
| `valid` 依赖 `ready` | 禁止（无组合路径） | §4.1 |
| `a_ready` 依赖 `d_ready` | 允许（D 优先级更高） | §4.1 |
| `d_ready` 依赖 `a_ready` | 禁止 | §4.1 |
| 零延迟 slave | 合规 | §4.2 |
| source 复用 | 响应被接受的那一周期仍在途，下周期方可复用 | §6.4 |
| 响应顺序 | 不同 source 可任意乱序 | §6.5 |
| denied + 数据响应 | `AccessAckData` 且 `denied` ⟹ `corrupt` 必为 1 | §7.2.5 / §4.4 |
| denied + 无数据响应 | `AccessAck` 的 `corrupt` 恒 0，即使 denied | Table 19 |
| 内部超时 | 禁止 | §4.3 |

## 附录 B：spec 1.8.1 勘误（影响实现的部分）

1. Table 6（p.15）将 A 通道 opcode 信号名印为 `a_code`，正确为 `a_opcode`
2. Table 13（p.40）将 A opcode 2 称为 "ArithmeticLogic"，Table 12 与 §8.2.1 称 "ArithmeticData"
3. Table 18（p.50）拼写 "PutParialData"
4. §7.2.2（p.49）称"Table 16 shows the encodings"，应为 Table 17
5. §7.2.5（p.51）描述 `d_corrupt` 覆盖 "masked data"，但 D 通道无 mask 域
6. §7.1（p.45）在 TL-UL 章节中写作 "the **TL-UH** operations"
7. `d_param` 2-bit 而 `a_param` 3-bit 是真实的宽度不对称，非笔误，是常见 RTL bug 来源
