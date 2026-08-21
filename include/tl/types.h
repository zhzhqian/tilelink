#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits> // std::make_unsigned（位操作助手）

namespace tl {

// conformance level。两个用途：
//   1. LinkParams::level 声明本链路的级别
//   2. OpInfo 表标注「该 opcode 由哪一级引入」
//
// Level::None 必须是最大的枚举子。合法性判据是
//   op_level != None && op_level <= link_level
// 若 None 排在中间，一个「该编码不存在」的 opcode 会在更高级别下被误判为合法。
// tb/op_info.h 里有 static_assert 钉住这个序，test_types.cc 有运行时镜像。
enum class Level : uint8_t { UL = 0, UH = 1, C = 2, None = 3 };

// Table 12 / 13：A、D 通道 opcode 命名空间独立。
enum class OpA : uint8_t {
  PutFullData = 0,
  PutPartialData = 1,
  ArithmeticData = 2, // TL-UH。注意 Table 13 印作 "ArithmeticLogic"，
                      // 而 Table 12 / Table 21 / §8.2.1 一律作 ArithmeticData
  LogicalData = 3, // TL-UH
  Get = 4,
  Intent = 5,       // TL-UH
  AcquireBlock = 6, // TL-C
  AcquirePerm = 7,  // TL-C
};
enum class OpD : uint8_t {
  AccessAck = 0,
  AccessAckData = 1,
  HintAck = 2, // TL-UH
  // 3 不存在（Table 13）
  Grant = 4,      // TL-C
  GrantData = 5,  // TL-C
  ReleaseAck = 6, // TL-C
  // 7 不存在（Table 13）
};

// B / C 通道（TL-C only，Table 12）。E 通道没有 opcode 域（Table 10：
// 只有 e_sink），故无 OpE。
enum class OpB : uint8_t {
  // 0..5 不存在；§9.5 的转发用法本项目不覆盖（设计文档 §2.2）
  ProbeBlock = 6,
  ProbePerm = 7,
};
enum class OpC : uint8_t {
  ProbeAck = 4,
  ProbeAckData = 5,
  Release = 6,
  ReleaseData = 7,
};

// 权限等级。**枚举子的序是 load-bearing 的**：N < B < T，多处直接拿 < / >
// 比较权限强弱，而不是逐个枚举子判等 ——
//   master.cc  start_release()  assert(target < pte->p)     "Release 必须真的收缩"
//   master.cc  a_chan_tick()    if (cur > need)             "手里比 Grow 声明的多"
//   master.cc  c_chan_tick()    want_perm < cur_perm        "这条 Probe 是否收缩"
// 相邻的 Level 为同样的理由写了 6 行注释 + static_assert + 运行时镜像测试
// （tb/op_info.h、test_types.cc），这个枚举以前什么都没有。重排枚举子不会产生
// 任何编译期诊断，而后果是"权限比较全部反向"这种最难查的错。
enum class Perm : uint8_t { N = 0, B = 1, T = 2 };
static_assert(Perm::N < Perm::B && Perm::B < Perm::T,
              "Perm 的序被用来比较权限强弱，不可重排");

// a/b/c/d_param 的权限迁移命名空间（Table 31）。四个互不相干的 enum，
// 理由同 AriOp / LogOp / HintOp 的三 enum 先例：Cap 的 toT(0) 与 Grow 的
// NtoB(0) 数值相同语义不同，混用不产生任何编译期诊断。
// Prune 即 Table 31 的 "Shrink"；ProbeAck/Release 的 param 从 Prune ∪ Report
// 取。
enum class Grow : uint8_t { NtoB = 0, NtoT = 1, BtoT = 2 }; // AcquireBlock/Perm
enum class Cap : uint8_t {
  toT = 0,
  toB = 1,
  toN = 2
}; // ProbeBlock/Perm、Grant/GrantData
enum class Prune : uint8_t {
  TtoB = 0,
  TtoN = 1,
  BtoN = 2
}; // ProbeAck{,Data}、Release{,Data}
enum class Report : uint8_t {
  TtoT = 3,
  BtoB = 4,
  NtoN = 5
}; // ProbeAck{,Data}、Release{,Data}

enum class ReqState : uint8_t { InChanA, InChanB, InChanC, InChanD, InChanE };

// a_param 的三个**互不相干**的命名空间（Table 23 / 25 / 27）。
//
// 做成三个 enum 而非一个，是因为 param = 2 在 ArithmeticData 下是 MINU、在
// LogicalData 下是 AND、在 Intent 下越界。混用不产生任何编译期诊断，而
// 「MINU 当成 AND 执行」在数值上很容易巧合通过一部分用例。
enum class AriOp : uint8_t { MIN = 0, MAX = 1, MINU = 2, MAXU = 3, ADD = 4 };
enum class LogOp : uint8_t { XOR = 0, OR = 1, AND = 2, SWAP = 3 };
enum class HintOp : uint8_t { PrefetchRead = 0, PrefetchWrite = 1 };

// TL-UL 严格单 beat（§7："every message fits within a single beat; there are
// no bursts"），故 data 恰好一拍。先按 w <= 8 定（YAGNI）。
//
// 上限是 w = 8 而非 32：mask_t 是 uint8_t，w = 16 时 active_mask 的结果就会从
// 0xFFFF 被截断成 0xFF。要支持更宽的总线（如整条 cache line），必须同时把
// data 换成 std::array<uint8_t, W>、mask 换成
// std::bitset<W>，只改中间量宽度不够。
using mask_t = uint8_t;
using data_t = uint64_t; // little-endian naturally aligned（§4.5）

struct LinkParams {
  uint32_t w = 8;          // 数据总线字节宽，须为 2 的幂
  uint32_t o = 4;          // source 位宽 -> 16 个 ID
  Level level = Level::UL; // 追加到末尾；默认 UL 使现有用例语义不变

  // a_size 上限（§7.2.1-3："in TL-UL, a_size cannot be larger than the width
  // of the physical data bus"）。
  uint8_t max_size() const {
    uint8_t s = 0;
    for (uint32_t v = w; v > 1; v >>= 1)
      ++s;
    return s;
  }

  // 追加到末尾（同型相邻字段约定）。sink 位宽（§6.4）：d_sink 值域 [0, 2^i)，
  // 由 manager 为每个在途 Grant 分配唯一值，GrantAck 经 e_sink 回声。
  // TL-UL/UH 链路上 sink 是 don't-care（Table 19/20），默认值不影响既有用例。
  uint32_t i = 4;
};

inline OpB probe_op(Perm cur, Grow req) {
  /* cur can not be Perm::T */
  if (req == Grow::BtoT)
    return OpB::ProbePerm;
  if (cur == Perm::B && req == Grow::NtoB)
    return OpB::ProbePerm;
  return OpB::ProbeBlock;
}

inline Perm get_grow_perm(Grow acq) {
  if (acq == Grow::NtoB)
    return Perm::B;
  if (acq == Grow::NtoT || acq == Grow::BtoT)
    return Perm::T;
  assert(false);
  return Perm::T;
}

inline Perm get_prune_report_perm(uint8_t p) {
  if (p < static_cast<uint8_t>(Report::TtoT)) {
    auto pu = static_cast<Prune>(p);
    if (pu == Prune::TtoB)
      return Perm::B;
    if (pu == Prune::BtoN || pu == Prune::TtoN)
      return Perm::N;
  } else {
    auto rp = static_cast<Report>(p);
    if (rp == Report::NtoN)
      return Perm::N;
    if (rp == Report::BtoB)
      return Perm::B;
    if (rp == Report::TtoT)
      return Perm::T;
  }

  assert(false);
  return Perm::T;
}

inline Perm get_cap_perm(Cap cap) {
  if (cap == Cap::toN)
    return Perm::N;
  if (cap == Cap::toB)
    return Perm::B;
  if (cap == Cap::toT)
    return Perm::T;
  assert(false);
  return Perm::N;
}

inline Grow make_grow_perm(Perm cur, Perm want) {
  if (cur == Perm::N && want == Perm::B)
    return Grow::NtoB;
  if (cur == Perm::N && want == Perm::T)
    return Grow::NtoT;
  if (cur == Perm::B && want == Perm::T)
    return Grow::BtoT;
  assert(false);
  return Grow::NtoT;
}

inline Prune make_prune_perm(Perm cur, Perm want) {
  if (cur == Perm::T && want == Perm::B)
    return Prune::TtoB;
  if (cur == Perm::T && want == Perm::N)
    return Prune::TtoN;
  if (cur == Perm::B && want == Perm::N)
    return Prune::BtoN;
  assert(false);
  return Prune::TtoB;
}

inline Report make_report_perm(Perm cur) {
  if (cur == Perm::T)
    return Report::TtoT;
  if (cur == Perm::B)
    return Report::BtoB;
  if (cur == Perm::N)
    return Report::NtoN;
  assert(false);
  return Report::NtoN;
}

inline Cap make_cap_perm(Perm want) {
  if (want == Perm::T)
    return Cap::toT;
  if (want == Perm::B)
    return Cap::toB;
  if (want == Perm::N)
    return Cap::toN;
  assert(false);
  return Cap::toN;
}
struct Txn {
  OpA opcode = OpA::Get;
  uint32_t source = 0;
  uint64_t address = 0;
  uint8_t size = 0; // log2(bytes)，须 <= LinkParams::max_size()
  mask_t mask = 0;  // 仅 PutPartialData 有意义；Get / PutFullData 时
                   // 被忽略——master 自行按 size + address 计算（§4.5）
  data_t data = 0; // Get 时忽略
  bool corrupt = false;
  // 这里原来有 a_cycle / d_cycle / retire_cycle 三个字段（挂着一句
  // `TODO: move to another struct?`），零读零写 —— 它们是 Rsp 那三个的影子拷贝。
  // 删掉而不是"搬到别的 struct"：Txn 是**请求**描述符，请求方在 push() 的时刻
  // 不可能知道 d_cycle 和 retire_cycle，那两个字段在这里没有可填的值。
  //
  // 留着的代价不是浪费 24 字节，而是正下方 Rsp 的那段警告（"三个字段类型相同
  // 且相邻，请逐字段按名赋值"）在 Txn 上完全没有对应的守卫：一份同型相邻的
  // 三元组，无人看守，且和真正在用的那份同名。

  // a_param。Get / PutFullData / PutPartialData 恒 0（Table 16-18）；
  // ArithmeticData / LogicalData 存 ALU 操作码（Table 23/25）；
  // Intent 存意图编码（Table 27）。
  //
  // 位置：**追加到末尾**，而非按 ChanA 的字段序插在 opcode
  // 之后。后者可读性更好，
  // 但违反本仓库「新增字段一律追加到末尾」的约定。虽然目前没有任何一处对 Txn 做
  // 位置聚合初始化，安全性不该建立在「现在恰好没人这么写」上。
  uint8_t param = 0;
};

// 注意：a_cycle / d_cycle / retire_cycle
// 三个字段类型相同且相邻，编译器无法区分。
// 请逐字段按名赋值，不要用位置聚合初始化——把 d_cycle 和 retire_cycle 写反不会
// 产生任何编译期诊断，而三者语义完全不同（见各行注释）。
struct Rsp {
  uint32_t source = 0;
  OpD opcode = OpD::AccessAck;
  uint8_t size = 0;
  data_t data = 0;
  bool denied = false;
  bool corrupt = false;
  uint64_t a_cycle = 0; // A 握手成立的周期
  uint64_t d_cycle = 0; // D 握手成立的周期（线上事件，= a_cycle + N）
  uint64_t retire_cycle = 0; // master 放入 done() 的周期（恒 = d_cycle + 1）
  std::size_t txn_index = 0; // 对应 push 的第几个事务
};

struct ChanA {
  OpA opcode = OpA::Get;
  uint8_t param = 0; // TL-UL 恒 0（Table 16-18 "Reserved; must be 0"）
  uint8_t size = 0;  // log2(bytes)
  uint32_t source = 0;
  uint64_t address = 0; // 必须按 size 对齐
  mask_t mask = 0;
  data_t data = 0;      // Get 时 don't-care（Table 16）
  bool corrupt = false; // Get 时恒 0（Table 16）
  Txn to_txn() {
    Txn pkt;
    pkt.address = address;
    pkt.source = source;
    pkt.data = data;
    pkt.mask = mask;
    pkt.opcode = opcode;
    pkt.size = size;
    pkt.corrupt = corrupt;
    pkt.param = param; // Part 1 加了字段却漏了这一行；见 test_types.cc 的说明
    return pkt;
  }
  void from_txn(Txn &tx) {
    address = tx.address;
    source = tx.source;
    data = tx.data;
    mask = tx.mask;
    opcode = tx.opcode;
    size = tx.size;
    corrupt = tx.corrupt;
    param = tx.param; // 同上。漏了它每条 atomic 都会以 a_param = 0 上线
  }
};

struct ChanD {
  OpD opcode = OpD::AccessAck;
  uint8_t param = 0; // TL-UL 恒 0。注意这是 2-bit 域（a_param 为 3-bit）
  uint8_t size = 0;
  uint32_t source = 0;
  uint32_t sink = 0; // TL-UL don't-care（Table 19/20）
  bool denied = false;
  data_t data = 0;      // AccessAck 时 don't-care
  bool corrupt = false; // AccessAck 时恒 0，即使 denied（Table 19）
  void from_rsp(Rsp &rsp) {
    opcode = rsp.opcode;
    size = rsp.size;
    source = rsp.source;
    denied = rsp.denied;
    data = rsp.data;
    corrupt = rsp.corrupt;
  }
  Rsp to_rsp() {
    Rsp rsp;
    rsp.opcode = opcode;
    rsp.size = size;
    rsp.source = source;
    rsp.denied = denied;
    rsp.data = data;
    rsp.corrupt = corrupt;
    return rsp;
  }
};

// 把地址向下对齐到 beat 起点。
//
// 括号位置是 load-bearing：`~sizeof(T) - 1` 与 `~(sizeof(T) - 1)` 都能编译，
// 前者算出 0xFF..F6 这种垃圾掩码。这个函数的返回值会直接喂给 TlSlave::read()
// 当地址用，掩码错一位就是 mem_ 越界（ASan 报 heap-use-after-free）。
inline uint64_t address_align(uint64_t addr) {
  return addr & ~(sizeof(ChanA::data) - 1);
}

// ---- 位操作助手 ----
//
// 存在的理由是「写反方向不产生任何编译期诊断」：`&= (1 << i)` 与
// `&= ~(1 << i)` 只差一个字符，前者的语义是「只保留这一位」而不是「清掉这一
// 位」，而 directory 这种位图上两者都会算出一个看着合理的值。手写掩码的地方
// 一律改调这两个函数，方向就写在函数名里。
//
// 三个实现细节：
//   * 全程按 T 的无符号对应类型运算再显式收窄。uint8_t 上 `~mask` 会先整型
//     提升成 int（高 24 位全 1），直接 return 会踩 -Wconversion —— 本项目
//     刻意开了这条警告，不能靠它沉默。
//   * 移位常量写 `UT{1}` 而不是 `1UL`：后者在 Windows 上是 32 位，对
//     uint64_t 位图移位 >= 32 就是 UB。
//   * 越界位号 assert 而非静默截断。uint8_t 位图上 bit >= 8 意味着 master
//     数超出了 DataPermContext::directory 的容量，静默截断会让 directory
//     少记一个 holder，进而漏 Probe —— 正是本仓库要消灭的静默假绿。
template <typename T> inline T set_bit(T ori, uint32_t bit) {
  using UT = typename std::make_unsigned<T>::type;
  assert(bit < 8 * sizeof(T) && "bit index exceeds width of T");
  return static_cast<T>(static_cast<UT>(ori) | static_cast<UT>(UT{1} << bit));
}

template <typename T> inline T clr_bit(T ori, uint32_t bit) {
  using UT = typename std::make_unsigned<T>::type;
  assert(bit < 8 * sizeof(T) && "bit index exceeds width of T");
  return static_cast<T>(static_cast<UT>(ori) &
                        static_cast<UT>(~(UT{1} << bit)));
}

template <typename T> inline bool test_bit(T ori, uint32_t bit) {
  using UT = typename std::make_unsigned<T>::type;
  assert(bit < 8 * sizeof(T) && "bit index exceeds width of T");
  return (static_cast<UT>(ori) & static_cast<UT>(UT{1} << bit)) != 0;
}

// 最低置位位的位号。
//
// 这里原来还有一个 `lowest_bit()`（返回该位本身，即掩码）和一个
// `id_to_mask()`，两个都是全仓零调用。删掉的理由不是"省几行"：
// `lowest_bit` 与 `lowest_bit_index` 差 6 个字符，一个返回掩码一个返回位号，
// 而 slave.h 的 probe_master() 头注里记着一次真实事故——返回掩码却被当 link_id
// 喂给 map_source()，link 2 被算成 link 4。调用点修好了，把犯罪工具留在工具箱
// 里没有意义。要掩码的地方写 set_bit(0U, i)，方向写在名字里。
//
// 不用 std::countr_zero：那是 C++20，本项目是 C++17（CMakeLists.txt:10），
// <bit> 在 C++17 下基本是空的。也不用 std::__countr_zero —— 双下划线是实现
// 保留名，换个编译器就没有，而这里并不在热路径上，值不上那个赌。
inline uint32_t lowest_bit_index(uint64_t v) {
  assert(v != 0 && "lowest_bit_index(0) is undefined");
  uint32_t i = 0;
  while ((v & 1u) == 0) {
    v >>= 1;
    ++i;
  }
  return i;
}

// ---- TL-C 通道（Table 7 / 8 / 10）----
// 三个结构都刻意不做 to/from 转换助手：B/C/E 没有贯穿 DUT 与 tb 的「事务
// 描述符」等价物（Txn/Rsp 是 A/D 的概念），权限语义由 coh checker 独立折算，
// 提前抽象只会把两个尚未稳定的用法焊死在一起。
//
// D3（设计文档 §3.4）：line = 8B = w，全部单拍，故 size 恒 max_size()、
// address 恒 8B 对齐、mask 恒 0xFF；monitor 按此判。
struct ChanB {
  OpB opcode = OpB::ProbeBlock;
  uint8_t param = 0; // Cap（Table 34/35）
  uint8_t size = 0;
  uint32_t source = 0; // 目标 master 的 source（§9.3.3；单播路由依据）
  uint64_t address = 0;
  mask_t mask = 0;
  // b_data / b_corrupt：Table 7 的 D 类字段，本项目恒 0（"Ignored / must be
  // 0"）， 不建模——给个永远为 0 的字段只会养出「设置了却没效果」的假旋钮。
};

struct ChanC {
  OpC opcode = OpC::ProbeAck;
  uint8_t param = 0; // Prune ∪ Report（Table 36/37/41/42）
  uint8_t size = 0;
  uint32_t source =
      0; // ProbeAck echo b_source；Release 为本地新分配（§6.4 双命名空间）
  uint64_t address = 0;
  data_t data = 0;      // 仅 ProbeAckData / ReleaseData 有意义
  bool corrupt = false; // 无数据消息恒 0
  // C 通道没有 mask 域（Table 8）。
};

struct ChanE {
  uint32_t sink = 0; // echo d_sink（Table 40），唯一字段
};

struct DataPermContext {
  bool valid = false;
  bool dirty = false;
  uint64_t data = 0;
  uint64_t addr = 0;
  Perm p = Perm::N;
  DataPermContext(uint64_t addr, uint64_t data, Perm init_p)
      : valid(true), dirty(false), data(data), addr(addr), p(init_p) {}
  // TODO: not used now;
  uint64_t used_cycle = 0;
  // TODO: only used in l2 cache
  //
  // directory 必须有初值：构造函数的 mem-init 列表没有它，而 slave 一拿到
  // pte 就 set_bit/clr_bit 读改写这个字段 —— 少了初值，第一个 holder 是
  // 谁取决于堆上的残留字节。
  //
  // 类型是 uint8_t，所以**本模型最多 8 个 master**。超过 8 会被 set_bit 的
  // 位宽 assert 拦住（响亮崩掉，不是静默漏记一个 holder）。
  uint8_t directory = 0;
};
using DataPermCtxPtr = std::shared_ptr<DataPermContext>;

// [0, n_ids) 的 ID 空闲池。n_ids 由调用方按位宽算出（source 用 2^o、sink 用
// 2^i），池子自己不再假设「反正 64 个够用」—— 那样 LinkParams::o 就成了没人
// 读的摆设，而超出 o 位的 source 一上线就是 monitor 的 A_SOURCE 违规。
//
// 名字原来叫 `source_ctr`，两处不对：
//   * 它分配的不只是 source。TlSlave 拿它分配 **d_sink**（slave.cc 的构造函数
//     里专门留了一句"别拿 p.o 填"来提醒这件事）—— 一个名字说 source 的类型，
//     其两个使用者一个用它管 source 一个用它管 sink，名字在说谎。
//   * snake_case 在这个代码库里是**函数**的形状（a_chan_tick / active_mask /
//     set_bit），类型一律 PascalCase（TlMaster / LinkParams / DataPermContext /
//     ChanA）。混进来一个 snake_case 类型，读代码时 `source_ctr sc;` 会先被
//     当成一次函数调用。
//
// 封装也是反的：`ctr_bit_` 原来是 **public** 却带着私有风格的尾下划线，而
// `mask_of()` —— 一个纯函数 —— 反倒是 private。于是任何人都能
// `sc.ctr_bit_ = 0` 把池子清空（alloc() 会 assert 崩在"池子耗尽"上，而真正的
// 原因在别的文件里），它想藏的却是唯一无害的东西。现在位图私有，接口只剩
// alloc / free / has_free 三个。
struct IdPool {
  explicit IdPool(uint32_t n_ids) : ctr_bit_(mask_of(n_ids)) {}

  uint32_t alloc() {
    assert(ctr_bit_ != 0 && "source/sink pool exhausted");
    const uint32_t avail = lowest_bit_index(ctr_bit_);
    ctr_bit_ = clr_bit(ctr_bit_, avail);
    return avail;
  }

  void free(uint32_t idx) { ctr_bit_ = set_bit(ctr_bit_, idx); }

  // 还有空闲 ID 吗。发起侧要靠它决定「能不能再多一条在途」——alloc() 在池空时
  // 是 assert 崩掉（刻意的响亮失败），所以调用方必须先问，不能拿崩溃当流控。
  bool has_free() const { return ctr_bit_ != 0; }

private:
  // n_ids == 64 时 `1ULL << 64` 是 UB，必须单独走一支。
  static uint64_t mask_of(uint32_t n_ids) {
    assert(n_ids >= 1 && n_ids <= 64 && "id pool must fit in uint64_t");
    return n_ids == 64 ? ~0ull : ((1ull << n_ids) - 1ull);
  }

  uint64_t ctr_bit_;
};

// active byte lanes（§4.5）。
//
// 前提条件由 assert 强制，不是注释约定：
//   * p.w 为 2 的幂且非 0
//   * size <= p.max_size()   —— 否则 1u << bytes 移位越界，是 UB
//   * address 按 size 对齐    —— §4.5 的硬性要求
//
// 用 assert 而非静默钳位，是因为钳位会把越界 size 算成 mask == 0，而 scoreboard
// 正是用 mask 决定比对哪些 byte lane：mask == 0
// 意味着"一个字节都没比"却报通过。 最容易触发的写法是把 size 当字节数填（size =
// 8 而非 3）。testbench 里最坏的 失败模式是静默假绿，所以这里选择响亮地崩掉。
inline mask_t active_mask(const LinkParams &p, uint64_t address, uint8_t size) {
  assert(p.w != 0 && (p.w & (p.w - 1)) == 0 &&
         "bus width must be a power of two");
  // 这一条是上面那段注释所依赖的前提，必须显式断言。少了它，w = 16 时
  // active_mask(0x1008, size=3) 会算出 0xFF00 再被截成 mask_t 的 0x00 —— 于是
  // 一个 a_mask=0x00、什么都不写的 PutFullData 能零违规通过 A_MASK_EXACT。
  // 那正是本函数选择 assert 而非静默钳位所要消灭的静默假绿，只是发生在 config
  // 维度而非 wire 维度。
  assert(p.w <= 8 * sizeof(mask_t) &&
         "bus width exceeds mask_t; widen mask_t/data_t before raising w");
  assert(
      size <= p.max_size() &&
      "a_size exceeds bus width; validate a_size before calling active_mask");
  assert((address & ((1ull << size) - 1)) == 0 &&
         "address must be aligned to a_size (spec 4.5)");
  const uint32_t bytes = 1u << size; // <= p.w <= 8，故 1u << bytes 安全
  const uint32_t off = static_cast<uint32_t>(address & (p.w - 1));
  return static_cast<mask_t>(((1u << bytes) - 1u) << off);
}

} // namespace tl
