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

  const std::vector<std::string>& mismatches() const { return mism_; }

  // 已 expect 但尚未 check 的事务数。fixture 用它给出"登记了 N 条、只完成 M 条"
  // 这种最直白的失败信息。
  size_t pending() const { return pend_.size(); }

 private:
  bool in_range(uint64_t addr, uint64_t nbytes) const;
  std::string format_diff(const Txn& t, data_t exp, data_t act,
                          mask_t am) const;

  LinkParams p_;
  uint64_t   base_;
  uint64_t   bytes_;
  std::vector<uint8_t> mem_;
  std::unordered_map<size_t, Txn> pend_;
  std::vector<std::string> mism_;
};

}  // namespace tl
