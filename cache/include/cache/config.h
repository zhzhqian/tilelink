#pragma once

#include <cassert>
#include <cstdint>

#include "tl/types.h"

namespace cache {

using tl::Beat;
using tl::LinkParams;
using tl::mask_t;

// ============================================================
// 几何与时序参数。
//
// **默认值就是规格**（决定 D8）：DUT 在这些维度上没有自由度，参考模型按同一组参数
// **独立**计算预期（两边不共用一行代码 —— tb/DUT 分离禁令）。撤销的是
// `include/tl/master.h:248`「替换策略是 DUT 的设计参数而非测试旋钮」那条裁定，理由见
// spec 附录 B.3：cache 用例的核心判据就是"谁被换出"。
//
// 用例可以覆写成更小的几何来缩短波形，覆写的那条自己说明理由。
// ============================================================

// line 大小恒等于总线宽（D1：line == beat == 一拍，不做 burst）。
// 写成常量而不是参数：它同时是 `LinkParams::w`、`Beat::kBytes` 的上限、以及
// address 切分的 offset 位数 —— 三处必须一致，给它一个可以单独设置的旋钮等于
// 邀请它们分叉。
inline constexpr uint32_t kLineBytes = 64;
static_assert(kLineBytes == Beat::kBytes,
              "line 必须恰好一拍：D1 明令不做 burst，两者分叉会让一次 refill "
              "需要多个 beat 而本模型没有多 beat 消息");

// cache 的一层几何。sets / ways 都必须是 2 的幂（index 用位切分）。
struct CacheGeometry {
  uint32_t sets = 16;
  uint32_t ways = 4;

  uint32_t line_bytes() const { return kLineBytes; }
  uint32_t lines() const { return sets * ways; }
  uint64_t bytes() const {
    return static_cast<uint64_t>(sets) * ways * kLineBytes;
  }

  // line 起点（丢掉 offset 位）。与 tl::address_align(p, addr) 同值，但这里
  // 不依赖 LinkParams —— 参考模型手上不一定有链路参数。
  uint64_t line_of(uint64_t addr) const {
    return addr & ~static_cast<uint64_t>(kLineBytes - 1);
  }

  // set 索引 = addr[log2(line)+log2(sets)-1 : log2(line)]。
  uint32_t index_of(uint64_t addr) const {
    check();
    return static_cast<uint32_t>((addr / kLineBytes) & (sets - 1));
  }

  // tag = 更高位。**注意 tag 不含 index 位**：两条 line 的 (tag, index) 相同即同
  // 一条 line。把 index 算进 tag 里不会产生任何编译期诊断，而后果是"永远命中"
  // （每条 line 的 tag 都不同 ⟹ 每次都 miss；反过来若 tag 漏掉高位则不同 line
  // 会互相别名成命中，读到别人的数据）。
  uint64_t tag_of(uint64_t addr) const {
    check();
    return addr / kLineBytes / sets;
  }

  // 同一 set 内相邻两条 line 的地址步长。用例造冲突驱逐要用它 —— 写死一个 1KB
  // 会在 sets 被覆写时静默失效（那条用例还是绿的，只是不再测冲突了）。
  uint64_t set_stride() const { return static_cast<uint64_t>(sets) * kLineBytes; }

  // (tag, set) 还原 line 起点，即 line_of / index_of / tag_of 的逆。
  //
  // 存在的理由是**参考模型必须能报出"被换出的是哪条 line"**：tag 阵列里存的是 tag，
  // 而 checker 要拿它和线上的 Release / PutFullData 地址逐位比。手写
  // `tag * sets * kLineBytes + set * kLineBytes` 的地方原来有两处，两个乘法项写反
  // 不产生任何诊断，而算出来的地址仍然是一个"看着合理"的 line 起点。
  uint64_t addr_of(uint64_t tag, uint32_t set) const {
    check();
    assert(set < sets && "set index out of range");
    return (tag * sets + set) * kLineBytes;
  }

  void check() const {
    assert(sets != 0 && (sets & (sets - 1)) == 0 && "sets must be a power of two");
    assert(ways != 0 && "ways must be >= 1");
  }
};

// L1（每 CPU 一个，R1 只有一个，R2 最多 4 个）。
struct L1Config {
  CacheGeometry geom = {16, 4};  // 4KB，同 set 步长 1KB（D9）
  // 同时在途的 miss 上限（D11）。满时 L1 不再 accept 新的 CPU 请求。
  uint32_t mshr_n = 4;
  // accept -> 数据阵列访问完成。**hit 时这一拍就产出 CPU 结果**，miss 时这一拍
  // 知道 miss（spec §4.1）。
  uint32_t hit_latency = 1;
};

// L2（唯一，data non-inclusive；directory 独立覆盖上游 L1）。
struct L2Config {
  CacheGeometry geom = {64, 8};  // 32KB，同 set 步长 4KB（D10）
  // accept -> 知道 hit/miss。下游请求最早在这一拍的下一拍 present（spec §3.3）。
  uint32_t tag_latency = 1;
  // accept -> 上游 D present（hit 路径）。必须 >= tag_latency。
  uint32_t hit_latency = 4;
  // 同时在途的上游事务数（不同 line）。同一 line 严格串行（D13）。
  uint32_t txn_slots = 4;
};

// 整个层次的参数。参考模型、fixture、DUT 三方共用同一个结构体 —— 它是**配置**，
// 不是实现，共用它不违反分离禁令（禁的是共用算法：谁被换出、第几拍退休）。
struct CacheParams {
  L1Config l1 = {};
  L2Config l2 = {};
  // TlSlave::latency_n。accept -> D present。
  uint32_t dram_latency = 20;
  // DRAM 区间。默认 256KB：L2 的一条冲突驱逐用例要跨 9 * set_stride = 36KB，
  // 既有 fixture 那个 4KB 区间造不出来（spec §3.4）。
  uint64_t dram_base = 0x10000;
  uint64_t dram_bytes = 0x40000;
  // L1 个数。R1 恒为 1；R2 最多 4（directory 位图是 uint8_t，上限 8）。
  uint32_t n_l1 = 1;

  // 集中式 inclusive directory 的几何。set 索引沿用 L1，way 数覆盖所有 L1 在
  // 同一 set 中可能同时驻留的 tag：n_l1 × l1.ways。它与 L2 data array 的
  // 64×8 几何无关。
  CacheGeometry directory_geometry() const {
    const uint64_t ways = static_cast<uint64_t>(l1.geom.ways) * n_l1;
    assert(ways <= UINT32_MAX &&
           "directory associativity overflows uint32_t");
    return CacheGeometry{l1.geom.sets, static_cast<uint32_t>(ways)};
  }

  void check() const {
    l1.geom.check();
    l2.geom.check();
    assert(l1.mshr_n >= 1 && "MSHR count must be >= 1");
    assert(l2.hit_latency >= l2.tag_latency &&
           "L2 hit latency must not precede its own tag decision");
    assert(dram_base % kLineBytes == 0 && dram_bytes % kLineBytes == 0 &&
           "DRAM range must be line aligned");
    assert(n_l1 >= 1 && n_l1 <= 8 && "directory bitmap is uint8_t");
    // data non-inclusive 后，L2 data 容量与聚合 L1 容量不再存在包含关系。
    // 一致性 coverage 由独立 directory 保证：按 L1 set 建集中式 shadow directory，
    // 每 set 的 way 数 = 每个 L1 的 ways × L1 数量。这样任一 L1 能驻留的 tag 都有
    // directory 位置，不会仅因 L2 data way 被替换而丢失 holder 信息。
    (void)directory_geometry();
  }
};

// 本层次两条链路的参数。w 恒 64（D1），level 由拓扑决定：
// 上游（L1<->L2）是 TL-C，下游（L2<->DRAM）是 TL-UL。
inline LinkParams up_link_params(uint32_t o = 4, uint32_t i = 4) {
  LinkParams p;
  p.w = kLineBytes;
  p.o = o;
  p.i = i;
  p.level = tl::Level::C;
  return p;
}

inline LinkParams down_link_params(uint32_t o = 4) {
  LinkParams p;
  p.w = kLineBytes;
  p.o = o;
  p.level = tl::Level::UL;
  return p;
}

}  // namespace cache
