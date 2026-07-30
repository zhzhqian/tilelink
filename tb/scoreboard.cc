#include "scoreboard.h"

#include <cassert>
#include <cstdio>

namespace tl {
namespace {

// 地址一律按十六进制打印。注意不要写成 "0x" + std::to_string(addr)：
// std::to_string 是十进制的，那样 0x1000 会打成 "0x4096"，调试时主动误导人。
std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}

}  // namespace

TlScoreboard::TlScoreboard(const LinkParams& p, uint64_t base, uint64_t bytes)
    : p_(p), base_(base), bytes_(bytes), mem_(bytes, 0) {
  // 对齐前提：保证任何合法访问的 lane0 = addr & ~(w-1) 都落在 [base, base+bytes)
  assert(base % p.w == 0 && "scoreboard base must be bus-width aligned");
  assert(bytes % p.w == 0 && "scoreboard size must be a multiple of bus width");
}

bool TlScoreboard::in_range(uint64_t addr, uint64_t nbytes) const {
  return addr >= base_ && addr + nbytes <= base_ + bytes_;
}

void TlScoreboard::poke(uint64_t addr, const uint8_t* src, size_t n) {
  assert(in_range(addr, n) && "poke out of range");
  for (size_t i = 0; i < n; ++i) mem_[addr + i - base_] = src[i];
}

void TlScoreboard::peek(uint64_t addr, uint8_t* dst, size_t n) const {
  assert(in_range(addr, n) && "peek out of range");
  for (size_t i = 0; i < n; ++i) dst[i] = mem_[addr + i - base_];
}

void TlScoreboard::expect(size_t txn_index, const Txn& t) {
  pend_[txn_index] = t;
}

std::string TlScoreboard::format_diff(const Txn& t, data_t exp, data_t act,
                                      mask_t am) const {
  char hdr[192];
  std::snprintf(hdr, sizeof hdr,
                "Get data mismatch: addr=0x%llx size=%u (%lluB) "
                "active_mask=0x%02x\n",
                static_cast<unsigned long long>(t.address),
                static_cast<unsigned>(t.size),
                static_cast<unsigned long long>(1ull << t.size),
                static_cast<unsigned>(am));
  std::string s = hdr;
  for (int pass = 0; pass < 2; ++pass) {
    s += (pass == 0) ? "  expect:" : "\n  actual:";
    const data_t v = (pass == 0) ? exp : act;
    for (uint32_t i = 0; i < p_.w; ++i) {
      char b[8];
      if (am & (1u << i)) {
        std::snprintf(b, sizeof b, " %02llX",
                      static_cast<unsigned long long>((v >> (8 * i)) & 0xFF));
      } else {
        std::snprintf(b, sizeof b, " --");
      }
      s += b;
    }
  }
  s += "\n  (byte lanes low->high; -- = inactive lane, don't-care, ignored)";
  return s;
}

// 写副作用在 check()（即响应到达）时应用，这依赖**响应按请求顺序返回**。本轮
// slave 保证 FIFO 返回，故成立（§6.5 允许任意乱序，但 spec 文档 §2 已把乱序划出
// 范围）。乱序上线后需改为按 a_cycle 排序应用。
void TlScoreboard::check(const Rsp& r) {
  auto it = pend_.find(r.txn_index);
  if (it == pend_.end()) {
    mism_.push_back("unknown txn_index " + std::to_string(r.txn_index) +
                    " (never registered via expect())");
    return;
  }
  const Txn t = it->second;
  pend_.erase(it);

  const uint64_t nbytes = 1ull << t.size;
  const uint64_t lane0  = t.address & ~static_cast<uint64_t>(p_.w - 1);
  const bool     ranged = in_range(t.address, nbytes);

  if (r.denied) {
    if (ranged) {
      mism_.push_back("txn " + std::to_string(r.txn_index) +
                      " was denied but addr=" + hex(t.address) +
                      " is within the slave range");
    }
    return;  // §4.4：被拒操作不得改变内存内容
  }

  if (!ranged) {
    mism_.push_back("txn " + std::to_string(r.txn_index) + " addr=" +
                    hex(t.address) +
                    " is outside the slave range but d_denied was 0");
    return;
  }

  // active_mask 有 assert 过的前提条件（size <= max_size、address 对齐）。放在
  // 上面两个提前返回之后再算，这样越界或被拒的事务不必先满足这些前提——它们的
  // 合法性本就属于 monitor 与 TlTb::push() 的职责。
  const mask_t am = active_mask(p_, t.address, t.size);

  if (t.opcode == OpA::Get) {
    data_t exp = 0, lane_bits = 0;
    for (uint32_t i = 0; i < p_.w; ++i) {
      if (am & (1u << i)) {
        exp |= static_cast<data_t>(mem_[lane0 + i - base_]) << (8 * i);
        lane_bits |= static_cast<data_t>(0xFF) << (8 * i);
      }
    }
    // 仅比较 active lane：inactive lane 是 don't-care（§4.5）
    if ((r.data & lane_bits) != (exp & lane_bits)) {
      mism_.push_back(format_diff(t, exp, r.data, am));
    }
    return;
  }

  // PutFullData 写满 active lane；PutPartialData 只写 mask 与 active 的交集
  const uint32_t wm = (t.opcode == OpA::PutFullData)
                          ? am
                          : (static_cast<uint32_t>(t.mask) & am);
  for (uint32_t i = 0; i < p_.w; ++i) {
    if (wm & (1u << i)) {
      mem_[lane0 + i - base_] =
          static_cast<uint8_t>((t.data >> (8 * i)) & 0xFF);
    }
  }
}

}  // namespace tl
