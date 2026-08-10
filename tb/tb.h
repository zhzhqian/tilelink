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

// Txn 合法性谓词（size 不超过总线宽、address 按 size 对齐、PutPartialData 的
// mask 在 active 区间内、opcode/param 的 level 门控）。原为 TlTb 成员，提取成
// 自由函数供 MultiMasterTb 共享（设计文档 §8.2）——这属于 tb 内部共享，与
// 「tb/ 和 src/ 的重复是刻意的」不冲突：那条规则约束的是参考模型与 DUT 之间。
bool validate_txn(const LinkParams& p, const Txn& t, std::string* why);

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

  // 推进直到 master 空闲。超预算返回 false。
  //
  // expect_timeout=true 时**不**记 ADD_FAILURE，只打印诊断——供故意验证
  // "在这种条件下不可能完成" 的负向用例使用。
  //
  // 默认 false 是因为绝大多数调用点写的是 ASSERT_TRUE(run_until_idle(...))，
  // 超时就是真失败，内部的 ADD_FAILURE 负责把死锁报告（在途事务、两侧
  // valid/ready）带出来。但两者不能兼得：不加这个开关的话，一条
  // EXPECT_FALSE(run_until_idle(...)) 的负向用例会因内部断言而永远失败。
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);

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

  // 最近 kWaveDepth 个周期的信号轨迹。
  //
  // 一般不需要手动调用：TearDown 会在本用例失败时自动补一份。仅当你想把轨迹
  // 附在某条**特定**断言旁边（而不是等到用例结束）时才用它。
  std::string waveform() const;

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
