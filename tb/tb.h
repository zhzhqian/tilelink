#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "monitor.h"
#include "scoreboard.h"
#include "tl/master.h"
#include "tl/port.h"
#include "tl/slave.h"

namespace tl {

class TlTb : public ::testing::Test {
 protected:
  static constexpr uint64_t kBase  = 0x1000;
  static constexpr uint64_t kBytes = 0x1000;

  void build(const LinkParams& p, uint32_t latency_n, uint32_t depth,
             uint64_t base = kBase, uint64_t bytes = kBytes,
             uint32_t d_buf_depth = 1, WatchdogLimits w = {});

  // 推进 n 个周期：master.tick() -> slave.tick() -> monitor.sample()，
  // 然后把新完成的响应喂给 scoreboard。
  void run(uint64_t cycles);

  // 推进直到 master 空闲。超预算返回 false 并 ADD_FAILURE，把死锁/活锁变成一次
  // 明确失败而非让进程挂死（§4.3 禁止 TileLink 内部超时，但 testbench 必须有）。
  // 返回 bool 而非内部断言，以便负向用例故意期待 false。
  bool run_until_idle(uint64_t budget);

  uint64_t cycle() const { return cycle_; }

  // 检查 Txn 参数是否合法（size 不超过总线宽、address 按 size 对齐、
  // PutPartialData 的 mask 在 active 区间内）。不合法时返回 false 并把原因
  // 写入 *why。单独暴露这个谓词是为了能被直接测到——见 tb.cc 中的说明。
  bool validate_txn(const Txn& t, std::string* why) const;

  // push 拒绝该事务时的返回值。被拒事务不会消耗 txn_index，故用一个不可能的值
  // 表示"没有分配"，而不是返回一个会与后续事务混淆的真实 index。
  static constexpr size_t kRejectedTxn = static_cast<size_t>(-1);

  // 登记到 scoreboard 并推给 master。返回 txn_index（与 master 的分配一致）。
  // 若 validate_txn 不通过，记一条 ADD_FAILURE、返回 kRejectedTxn，
  // 并且**不**下发给 DUT 与 scoreboard、**不**消耗 txn_index。
  size_t push(const Txn& t);

  // 同步预置 slave 与 scoreboard 的内存。
  void poke(uint64_t addr, const uint8_t* src, size_t n);

  std::string deadlock_report() const;
  std::string violations_report() const;
  std::string mismatches_report() const;

  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlMaster>     master_;
  std::unique_ptr<TlSlave>      slave_;
  std::unique_ptr<TlMonitor>    mon_;
  std::unique_ptr<TlScoreboard> sb_;

  bool     expect_violations_ = false;  // 负向用例置 true 以关闭 TearDown 断言
  uint64_t cycle_    = 0;
  size_t   next_idx_ = 0;
  size_t   checked_  = 0;
};

}  // namespace tl
