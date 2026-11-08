#include "scoreboard.h"

#include <cassert>
#include <cstdio>

#include "atomic_model.h"
#include "tl/slave.h"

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

void TlScoreboard::apply_writeback(uint64_t addr, const Beat& data) {
  // 整 line 写回（D3：line == w），无需 mask。
  assert(in_range(addr, p_.w) && "writeback out of range");
  for (uint32_t i = 0; i < p_.w; ++i) {
    mem_[addr + i - base_] = data[i];
  }
}

void TlScoreboard::expect(size_t txn_index, const Txn& t) {
  assert(path_ != Path::kAcceptOrder &&
         "mixing legacy expect()/check() with the accept-order path is forbidden"
         " (design doc §7.2)");
  path_ = Path::kLegacy;
  pend_[txn_index] = t;
}

std::string TlScoreboard::format_diff(const Txn& t, const Beat& exp,
                                      const Beat& act, mask_t am) const {
  char hdr[192];
  // 标题按 opcode 派生：一条 atomic 的失配打成 "Get data mismatch" 会把人
  // 引到完全错误的方向上。
  const char* what = (t.opcode == OpA::Get) ? "Get" : "Atomic old-value";
  // mask 的十六进制位数跟着 w 走（w=8 → 2 位，与加宽前逐字符一致；w=64 → 16
  // 位）。写死 %02x 会把一条 64 lane 的掩码打成低 8 位，于是诊断里的
  // active_mask 与下面逐 lane 的 "--" 对不上。
  const int mask_digits = static_cast<int>((p_.w + 3) / 4);
  std::snprintf(hdr, sizeof hdr,
                "%s data mismatch: addr=0x%llx size=%u (%lluB) "
                "active_mask=0x%0*llx\n",
                what,
                static_cast<unsigned long long>(t.address),
                static_cast<unsigned>(t.size),
                static_cast<unsigned long long>(1ull << t.size),
                mask_digits, static_cast<unsigned long long>(am));
  std::string s = hdr;
  for (int pass = 0; pass < 2; ++pass) {
    s += (pass == 0) ? "  expect:" : "\n  actual:";
    const Beat& v = (pass == 0) ? exp : act;
    for (uint32_t i = 0; i < p_.w; ++i) {
      char b[8];
      if (test_bit(am, i)) {
        std::snprintf(b, sizeof b, " %02X", static_cast<unsigned>(v[i]));
      } else {
        std::snprintf(b, sizeof b, " --");
      }
      s += b;
    }
  }
  s += "\n  (byte lanes low->high; -- = inactive lane, don't-care, ignored)";
  return s;
}

Beat TlScoreboard::eval_and_apply(const Txn& t) {
  const uint64_t lane0 = t.address & ~static_cast<uint64_t>(p_.w - 1);
  // active_mask 有 assert 过的前提条件（size <= max_size、address 对齐）。调用方
  // （两族的 check/apply）都在越界/被拒事务提前返回之后才走到这里。
  const mask_t am = active_mask(p_, t.address, t.size);

  if (t.opcode == OpA::ArithmeticData || t.opcode == OpA::LogicalData) {
    // byte lane 搬运（§4.5）。ALU 的契约是操作数右对齐到 lane 0，故先把 t.data
    // 与参考内存的 active lane 都收到 lane 0，算完再放回线上位置比对。
    //
    // 加宽之后这段不再需要 width_mask：beat_get_u64(x, off, nbytes) 只取
    // nbytes 个字节，"高于 2^size 的位为 0" 由取字节这件事本身保证，原来那个
    // `1 << bits` 的 UB 特判连带消失。
    const uint32_t off    = static_cast<uint32_t>(t.address & (p_.w - 1));
    const uint32_t nbytes = 1u << t.size;

    const uint64_t operand = beat_get_u64(t.data, off, nbytes);
    uint64_t old_aligned = 0;
    for (uint32_t i = 0; i < nbytes; ++i) {
      old_aligned |= static_cast<uint64_t>(mem_[t.address + i - base_])
                     << (8u * i);
    }

    // 响应携带的必须是**旧值**（§8.2.1），放回线上位置。
    Beat exp;
    beat_set_u64(exp, off, nbytes, old_aligned);

    // 写回运算结果，**只改 active lane**。注意 atomic_apply 返回的是写回值，
    // 不是上面那个 exp。
    const uint64_t nv =
        atomic_apply(t.opcode, t.param, t.size, old_aligned, operand);
    for (uint32_t i = 0; i < nbytes; ++i) {
      mem_[t.address + i - base_] = static_cast<uint8_t>(nv >> (8u * i));
    }
    return exp;
  }

  if (t.opcode == OpA::Get) {
    Beat exp;
    for (uint32_t i = 0; i < p_.w; ++i) {
      if (test_bit(am, i)) exp[i] = mem_[lane0 + i - base_];
    }
    return exp;
  }

  // PutFullData 写满 active lane；PutPartialData 只写 mask 与 active 的交集。
  // 掩码用 mask_t 而不是 uint32_t：加宽之后 t.mask 有 64 条 lane，截成 32 位会
  // 让高 32 条 lane 的写**静默丢失**。
  const mask_t wm = (t.opcode == OpA::PutFullData) ? am : (t.mask & am);
  for (uint32_t i = 0; i < p_.w; ++i) {
    if (test_bit(wm, i)) mem_[lane0 + i - base_] = t.data[i];
  }
  return Beat{};
}

void TlScoreboard::compare_data(const Txn& t, const Beat& exp, const Beat& act) {
  const mask_t am = active_mask(p_, t.address, t.size);
  // 仅比较 active lane：inactive lane 是 don't-care（§4.5）。原来的写法是先按
  // mask 造一个 64 位的 lane_bits 再 `(act & lane_bits) != (exp & lane_bits)`，
  // 加宽之后既没有 operator& 也造不出 512 位的 lane_bits —— 逐 lane 比反而是
  // 这件事的直接表达。
  for (uint32_t i = 0; i < p_.w; ++i) {
    if (test_bit(am, i) && act[i] != exp[i]) {
      mism_.push_back(format_diff(t, exp, act, am));
      return;
    }
  }
}

// 写副作用在 check()（即响应到达）时应用，这依赖**响应按请求顺序返回**。本轮
// slave 保证 FIFO 返回，故成立（§6.5 允许任意乱序，但 spec 文档 §2 已把乱序划出
// 范围）。乱序上线后需改为按 a_cycle 排序应用——或多 master 拓扑下直接用
// accept-order 路径（apply/check(master_id, ...)），它的串行化点是下游 A 握手。
void TlScoreboard::check(const Rsp& r) {
  assert(path_ != Path::kAcceptOrder &&
         "mixing legacy expect()/check() with the accept-order path is forbidden"
         " (design doc §7.2)");
  path_ = Path::kLegacy;

  auto it = pend_.find(r.txn_index);
  if (it == pend_.end()) {
    mism_.push_back("unknown txn_index " + std::to_string(r.txn_index) +
                    " (never registered via expect())");
    return;
  }
  const Txn t = it->second;
  pend_.erase(it);

  const uint64_t nbytes = 1ull << t.size;
  const bool     ranged = in_range(t.address, nbytes);

  if (r.denied) {
    // in-range 却被拒通常是 slave 的 bug —— 但有一个合法例外：本 slave 对窄
    // atomic 力不能及，用 denied 表达"我没处理"（§4.4："denied indicates
    // whether an attempted access was processed by the recipient or not"）。
    //
    // spec 对 atomic 的 a_size 既没有下限也没有上限，kMinAtomicSize 与
    // kMaxAtomicSize 都是**实现**的能力边界，不是协议约束。少了这个例外，
    // SizeBelowMinIsDenied 这条**正向**用例会被 TearDown 判红，而失败信息指向
    // slave —— 与 spec 文档 §6.3 要求 monitor 别报它，是同一件事的两半。
    //
    // 上界（kMaxAtomicSize）是 R0 加宽引入的：w = 64 的链路上 a_size 可以合法
    // 取到 6，而两边的 ALU 都在 uint64_t 上算。这条镜像**必须**跟着 DUT 一起
    // 加，否则参考模型期望成功、DUT 回 denied —— 参考模型比 DUT 宽松是最坏
    // 方向的不一致（slave.h kMaxAtomicSize 的头注记着这件事）。
    //
    // 例外严格限定在 atomic：in-range 的 Get 被拒仍照报，
    // InRangeNarrowAtomicMayBeDenied 末尾有对照断言钉着。
    const bool unsupported_atomic =
        (t.opcode == OpA::ArithmeticData || t.opcode == OpA::LogicalData) &&
        (t.size < kMinAtomicSize || t.size > kMaxAtomicSize);
    if (ranged && !unsupported_atomic) {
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

  // Intent 必须在这里早退，赶在任何数据比对与内存写入之前。
  //   * d_data 是 ignored（Table 28）。若让 HintAck 掉进下面比对 AccessAckData
  //     数据的分支，slave 驱动的任意值都会变成**随机假失败** —— 而假失败比假绿
  //     更难查，因为它看起来像 DUT 的锅。
  //   * 内存逐字节不变（§8："they never modify the value of data"）。
  if (t.opcode == OpA::Intent) return;

  if (t.opcode == OpA::ArithmeticData || t.opcode == OpA::LogicalData ||
      t.opcode == OpA::Get) {
    compare_data(t, eval_and_apply(t), r.data);
    return;
  }
  eval_and_apply(t);  // Put：只应用写副作用，无数据可比
}

// ---- accept-order 路径（设计文档 §7）----

void TlScoreboard::apply(uint32_t master_id, size_t txn_index, const Txn& t) {
  assert(path_ != Path::kLegacy &&
         "mixing accept-order apply()/check() with the legacy path is forbidden"
         " (design doc §7.2)");
  path_ = Path::kAcceptOrder;

  Applied a;
  a.t = t;

  const uint64_t nbytes = 1ull << t.size;
  const bool     ranged = in_range(t.address, nbytes);
  // 与 legacy check() 的 unsupported_atomic 例外同一套判据：本 slave 对窄 atomic
  // 用 denied 表达"我没处理"。注意这使新路径对「slave 破例处理了窄 atomic」
  // 报失配，而 legacy 路径会照常求值——我们的 TlSlave 永远 deny，两族在实际
  // DUT 上行为一致；差异仅存在于假想实现。
  const bool unsupported_atomic =
      (t.opcode == OpA::ArithmeticData || t.opcode == OpA::LogicalData) &&
      (t.size < kMinAtomicSize || t.size > kMaxAtomicSize);

  if (!ranged || unsupported_atomic) {
    a.expect_denied = true;  // 被拒操作不得改变内存内容（§4.4），不应用副作用
  } else if (t.opcode == OpA::Intent) {
    // hint 什么都不做（§8），也没有可比的数据（Table 28）
  } else {
    a.exp_data = eval_and_apply(t);  // 求值 + 应用写副作用，期望数据在此刻冻结
    a.data_meaningful = (t.opcode == OpA::Get ||
                         t.opcode == OpA::ArithmeticData ||
                         t.opcode == OpA::LogicalData);
  }
  applied_[mm_key(master_id, txn_index)] = a;
}

void TlScoreboard::check(uint32_t master_id, const Rsp& r) {
  assert(path_ != Path::kLegacy &&
         "mixing accept-order apply()/check() with the legacy path is forbidden"
         " (design doc §7.2)");
  path_ = Path::kAcceptOrder;

  const uint64_t k = mm_key(master_id, r.txn_index);
  auto it = applied_.find(k);
  if (it == applied_.end()) {
    mism_.push_back("unknown (master_id=" + std::to_string(master_id) +
                    ", txn_index=" + std::to_string(r.txn_index) +
                    ") (never registered via apply())");
    return;
  }
  const Applied a = it->second;
  applied_.erase(it);

  if (r.denied) {
    if (!a.expect_denied) {
      mism_.push_back("txn (master " + std::to_string(master_id) + ", index " +
                      std::to_string(r.txn_index) + ") was denied but addr=" +
                      hex(a.t.address) +
                      " was within range and processable at apply time");
    }
    return;  // §4.4：被拒操作不得改变内存内容；数据也不比对
  }
  if (a.expect_denied) {
    mism_.push_back("txn (master " + std::to_string(master_id) + ", index " +
                    std::to_string(r.txn_index) + ") addr=" + hex(a.t.address) +
                    " should have been denied (out of range or narrow atomic)"
                    " but the response claims it was processed");
    return;
  }
  if (!a.data_meaningful) return;  // Put / Intent：无数据可比
  compare_data(a.t, a.exp_data, r.data);
}

}  // namespace tl
