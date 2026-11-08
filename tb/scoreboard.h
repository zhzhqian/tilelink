#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "tl/types.h"

namespace tl {

// 参考内存模型。只负责数据正确性；协议合法性归 TlMonitor。
//
// 不在内部调用 ADD_FAILURE()：失配只记录进 mismatches()，由 TlTb fixture 断言。
// 否则本类的负向单测会把自身标成失败，无法验证它真的能发现失配。
class TlScoreboard {
 public:
  // base 与 bytes 必须按 p.w 对齐（构造时断言）。
  TlScoreboard(const LinkParams& p, uint64_t base, uint64_t bytes);

  // 绕过协议直接读写参考内存，用于与 slave 同步预置初值。
  void poke(uint64_t addr, const uint8_t* src, size_t n);
  void peek(uint64_t addr, uint8_t* dst, size_t n) const;

  // master.push() 时登记；check() 时按 txn_index 取回。
  void expect(size_t txn_index, const Txn& t);

  // 每条完成的响应喂一次。Put 的副作用在此刻应用。
  void check(const Rsp& r);

  // ---- 多 master 路径（设计文档 §7）：串行化点是下游 A 握手，不是 retire ----
  //
  // 多 master 下上游 retire 顺序可以与下游 accept 顺序相反（响应经 xbar 回到
  // 不同 master，某个 master 合法地慢一拍接受 D），若仍在 retire 时求值，参考
  // 内存的写入顺序就与 slave 相反（§6.5：序列化点在 response-issuing agent
  // 接受请求处，即下游 A 握手）。因此：
  //   apply(master_id, txn_index, t) —— 下游 A 握手成立那一周期调用：按参考内存
  //     求值、应用写副作用、存下期望响应。
  //   check(master_id, r)            —— retire 时调用：只比对实际响应与已存期望。
  //
  // 与旧族（expect/check）**互斥**：构造后首次调用哪一族就锁定，另一族 assert。
  // 保留旧路径而非全量迁移的理由见设计文档 §7.2（TlTb 观察不到下游 A 握手，
  // 单 master 顺序响应下两者可证等价）。
  void apply(uint32_t master_id, size_t txn_index, const Txn& t);
  void check(uint32_t master_id, const Rsp& r);

  // ---- TL-C 路径（设计文档 §7.5）----
  // ProbeAckData / ReleaseData 在下游握手那一周期由 fixture 调用：脏 line 回写
  // 参考内存。之后 Get/atomic 的 apply 自然取到折算后的最新值——manager 必须先
  // Probe 再服务（§9.4），时序上写回恒早于后续访问的 apply。与两族 check 路径
  // 正交（不锁 path_：它只写内存，不登记事务）。
  void apply_writeback(uint64_t addr, const Beat& data);

  const std::vector<std::string>& mismatches() const { return mism_; }

  // 已登记但尚未 check 的事务数（legacy 与 accept-order 两族合计）。fixture
  // 用它给出"登记了 N 条、只完成 M 条"这种最直白的失败信息。
  size_t pending() const { return pend_.size() + applied_.size(); }

 private:
  bool in_range(uint64_t addr, uint64_t nbytes) const;
  std::string format_diff(const Txn& t, const Beat& exp, const Beat& act,
                          mask_t am) const;

  // 按参考内存求值并应用写副作用（两族共用同一份语义）。返回 active lane 就位
  // 的期望响应数据：Get = 读值，atomic = 旧值；Put 的返回值无意义。
  Beat eval_and_apply(const Txn& t);

  // active lane 比对，失配记 format_diff。
  void compare_data(const Txn& t, const Beat& exp, const Beat& act);

  static uint64_t mm_key(uint32_t master_id, size_t txn_index) {
    return (static_cast<uint64_t>(master_id) << 32) |
           static_cast<uint64_t>(txn_index);
  }

  LinkParams p_;
  uint64_t   base_;
  uint64_t   bytes_;
  std::vector<uint8_t> mem_;
  std::unordered_map<size_t, Txn> pend_;
  std::vector<std::string> mism_;

  // ---- 多 master 路径状态 ----
  struct Applied {
    Txn    t;
    Beat   exp_data;           // apply 时刻冻结的期望数据（Get/atomic）
    bool   expect_denied = false;
    bool   data_meaningful = false;
  };
  std::unordered_map<uint64_t, Applied> applied_;
  enum class Path { kUnset, kLegacy, kAcceptOrder } path_ = Path::kUnset;
};

}  // namespace tl
