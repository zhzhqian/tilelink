#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace tl {

// Table 12 / 13：A、D 通道 opcode 命名空间独立。
// TL-UL 仅使用下列取值；A 的 2,3,5 属 TL-UH，6,7 属 TL-C。
enum class OpA : uint8_t { PutFullData = 0, PutPartialData = 1, Get = 4 };
enum class OpD : uint8_t { AccessAck = 0, AccessAckData = 1 };

// TL-UL 严格单 beat（§7："every message fits within a single beat; there are
// no bursts"），故 data 恰好一拍。先按 w <= 8 定（YAGNI）。
//
// 上限是 w = 8 而非 32：mask_t 是 uint8_t，w = 16 时 active_mask 的结果就会从
// 0xFFFF 被截断成 0xFF。要支持更宽的总线（如整条 cache line），必须同时把
// data 换成 std::array<uint8_t, W>、mask 换成 std::bitset<W>，只改中间量宽度不够。
using mask_t = uint8_t;
using data_t = uint64_t;  // little-endian naturally aligned（§4.5）

struct LinkParams {
  uint32_t w = 8;  // 数据总线字节宽，须为 2 的幂
  uint32_t o = 4;  // source 位宽 -> 16 个 ID

  // a_size 上限（§7.2.1-3："in TL-UL, a_size cannot be larger than the width
  // of the physical data bus"）。
  uint8_t max_size() const {
    uint8_t s = 0;
    for (uint32_t v = w; v > 1; v >>= 1) ++s;
    return s;
  }
};

struct Txn {
  OpA      opcode  = OpA::Get;
  uint32_t source  = 0;
  uint64_t address = 0;
  uint8_t  size    = 0;      // log2(bytes)，须 <= LinkParams::max_size()
  mask_t   mask    = 0;      // 仅 PutPartialData 有意义；Get / PutFullData 时
                             // 被忽略——master 自行按 size + address 计算（§4.5）
  data_t   data    = 0;      // Get 时忽略
  bool     corrupt = false;
  /* TODO: move to another struct? */
  uint64_t    a_cycle      = 0;  // A 握手成立的周期
  uint64_t    d_cycle      = 0;  // D 握手成立的周期（线上事件，= a_cycle + N）
  uint64_t    retire_cycle = 0;  // master 放入 done() 的周期（恒 = d_cycle + 1）
};

// 注意：a_cycle / d_cycle / retire_cycle 三个字段类型相同且相邻，编译器无法区分。
// 请逐字段按名赋值，不要用位置聚合初始化——把 d_cycle 和 retire_cycle 写反不会
// 产生任何编译期诊断，而三者语义完全不同（见各行注释）。
struct Rsp {
  uint32_t    source       = 0;
  OpD         opcode       = OpD::AccessAck;
  uint8_t     size         = 0;
  data_t      data         = 0;
  bool        denied       = false;
  bool        corrupt      = false;
  uint64_t    a_cycle      = 0;  // A 握手成立的周期
  uint64_t    d_cycle      = 0;  // D 握手成立的周期（线上事件，= a_cycle + N）
  uint64_t    retire_cycle = 0;  // master 放入 done() 的周期（恒 = d_cycle + 1）
  std::size_t txn_index    = 0;  // 对应 push 的第几个事务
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
  Txn to_txn() {
    Txn pkt;
    pkt.address = address;
    pkt.source = source;
    pkt.data = data;
    pkt.mask = mask;
    pkt.opcode = opcode;
    pkt.size = size;
    pkt.corrupt = corrupt;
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
  }
};

struct ChanD {
  OpD      opcode  = OpD::AccessAck;
  uint8_t  param   = 0;      // TL-UL 恒 0。注意这是 2-bit 域（a_param 为 3-bit）
  uint8_t  size    = 0;
  uint32_t source  = 0;
  uint32_t sink    = 0;      // TL-UL don't-care（Table 19/20）
  bool     denied  = false;
  data_t   data    = 0;      // AccessAck 时 don't-care
  bool     corrupt = false;  // AccessAck 时恒 0，即使 denied（Table 19）
  void from_rsp(Rsp &rsp) {
    opcode = rsp.opcode;
    size = rsp.size;
    source = rsp.source;
    denied = rsp.denied;
    data   = rsp.data;
    corrupt = rsp.corrupt;
  }
  Rsp to_rsp() {
    Rsp rsp;
    rsp.opcode = opcode;
    rsp.size = size;
    rsp.source = source;
    rsp.denied = denied;
    rsp.data   = data;
    rsp.corrupt = corrupt;
    return rsp;
  }
};

// active byte lanes（§4.5）。
//
// 前提条件由 assert 强制，不是注释约定：
//   * p.w 为 2 的幂且非 0
//   * size <= p.max_size()   —— 否则 1u << bytes 移位越界，是 UB
//   * address 按 size 对齐    —— §4.5 的硬性要求
//
// 用 assert 而非静默钳位，是因为钳位会把越界 size 算成 mask == 0，而 scoreboard
// 正是用 mask 决定比对哪些 byte lane：mask == 0 意味着"一个字节都没比"却报通过。
// 最容易触发的写法是把 size 当字节数填（size = 8 而非 3）。testbench 里最坏的
// 失败模式是静默假绿，所以这里选择响亮地崩掉。
inline mask_t active_mask(const LinkParams& p, uint64_t address, uint8_t size) {
  assert(p.w != 0 && (p.w & (p.w - 1)) == 0 && "bus width must be a power of two");
  // 这一条是上面那段注释所依赖的前提，必须显式断言。少了它，w = 16 时
  // active_mask(0x1008, size=3) 会算出 0xFF00 再被截成 mask_t 的 0x00 —— 于是
  // 一个 a_mask=0x00、什么都不写的 PutFullData 能零违规通过 A_MASK_EXACT。
  // 那正是本函数选择 assert 而非静默钳位所要消灭的静默假绿，只是发生在 config
  // 维度而非 wire 维度。
  assert(p.w <= 8 * sizeof(mask_t) &&
         "bus width exceeds mask_t; widen mask_t/data_t before raising w");
  assert(size <= p.max_size() &&
         "a_size exceeds bus width; validate a_size before calling active_mask");
  assert((address & ((1ull << size) - 1)) == 0 &&
         "address must be aligned to a_size (spec 4.5)");
  const uint32_t bytes = 1u << size;  // <= p.w <= 8，故 1u << bytes 安全
  const uint32_t off   = static_cast<uint32_t>(address & (p.w - 1));
  return static_cast<mask_t>(((1u << bytes) - 1u) << off);
}

}  // namespace tl
