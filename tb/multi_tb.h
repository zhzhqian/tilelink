#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "monitor.h"
#include "scoreboard.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "stub_tb.h"   // violations_contain
#include "stub_xbar.h"
#include "tb.h"
#include "tl/master.h"
#include "tl/port.h"
#include "tl/slave.h"
#include "tl/types.h"
#include "tl/xbar.h"
#include "xbar_checker.h"

namespace tl {

// MultiMasterTb 的配置。用 struct 而不是位置参数——TlTb::build 已经 7 个参数，
// 再加 n_masters / up / down / 缓冲深度会让位置聚合初始化变成雷区（设计文档 §8.2）。
struct MultiTbConfig {
  uint32_t       n_masters   = 2;
  LinkParams     up          = {};  // down.o 默认自动推导 = up.o + ceil_log2(N)，可覆写
  uint32_t       latency_n   = 1;
  uint32_t       depth       = 1;
  uint64_t       base        = 0x1000;
  uint64_t       bytes       = 0x1000;
  uint32_t       d_buf_depth = 1;   // master 侧 D 输入缓冲
  WatchdogLimits w           = {};
  // 新增字段一律追加到末尾（同型相邻字段的既有约定）
  uint32_t       xbar_a_buf_depth = 1;
  uint32_t       xbar_d_buf_depth = 1;
  uint32_t       down_o            = 0;  // 0 = 自动推导
};

// N 真 master + 真 xbar + 真 slave + (N+1) monitor + checker + scoreboard。
// 功能、并发、背压、时序、quiescent 前进性用例的载体；依赖 xbar DUT。
class MultiMasterTb : public ::testing::Test {
 protected:
  void build(const MultiTbConfig& cfg = {});

  // 登记到 master 与 fixture 的归档表。返回该 master 下的 txn_index
  // （与 master 的分配一致）。validate_txn 不通过时记 ADD_FAILURE、返回
  // kRejectedTxn，不下发、不消耗 index（与 TlTb::push 同构）。
  size_t push(uint32_t master_id, const Txn& t);

  void run(uint64_t cycles);
  // idle 判据 = 所有 master idle() 且 xbar idle()。
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);

  uint64_t cycle() const { return cycle_; }
  void poke(uint64_t addr, const uint8_t* src, size_t n);

  // 跨 link 紧凑图（每周期一行）。单条 link 的完整信号图用 waveform(link_id)，
  // link_id == n_masters 时给下游 link。
  std::string waveform() const;
  std::string waveform(uint32_t link_id) const;

  std::string deadlock_report() const;
  std::string violations_report() const;
  std::string mismatches_report() const;

  void TearDown() override;

  static constexpr size_t kRejectedTxn = static_cast<size_t>(-1);

  MultiTbConfig cfg_;
  LinkParams    up_, down_;
  std::vector<std::unique_ptr<TlMaster>> masters_;
  std::unique_ptr<TlXbar>    xbar_;
  std::unique_ptr<TlSlave>   slave_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;
  std::unique_ptr<TlScoreboard>  sb_;

  // push 顺序 FIFO：上游第 k 次 A 握手 == 该 master 第 k 条 push（设计文档 §7.3）
  std::vector<std::deque<size_t>>                 push_fifo_;
  std::vector<std::unordered_map<uint32_t, size_t>> src_to_idx_;  // per link
  std::vector<std::unordered_map<size_t, Txn>>      txn_by_idx_;  // per master
  std::vector<size_t> next_idx_;
  std::vector<size_t> checked_;

  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;

  std::deque<std::string> wave_lines_;  // 紧凑图环形缓冲（<= kWaveDepth 行）
  void snap_wave();
};

// N stub master + stub xbar + stub slave + (N+1) monitor + checker。
// checker 负向自检的载体：可注入任意非法 xbar 行为。**不依赖 DUT，全部跑绿。**
class StubXbarTb : public ::testing::Test {
 protected:
  void build(uint32_t n_masters = 2, const LinkParams& up = {},
             uint32_t slave_latency = 1, WatchdogLimits w = {});
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }

  void drive_a(uint32_t link, const ChanA& sig, bool valid = true);
  // 合法 beat helper。source 是**上游** source（< 2^up.o）；想构造非法值，
  // 先建合法的再手工覆写（同 StubTb 的约定）。
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src) const;
  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
                       uint32_t src) const;

  bool xbar_has_rule(const char* r) const;
  size_t nxviol() const { return chk_->violations().size(); }
  std::string report() const;

  // 与 MultiMasterTb 同构：跨 link 紧凑图（每周期一行），单条 link 的完整信号图
  // 用 waveform(link_id)，link_id == m_.size() 时给下游 link。
  std::string waveform() const;
  std::string waveform(uint32_t link_id) const;

  void TearDown() override;

  LinkParams up_, down_;
  std::vector<std::unique_ptr<TlStubMaster>> m_;
  std::unique_ptr<TlStubXbar> xbar_;
  std::unique_ptr<TlStubSlave> s_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;

  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;

  std::deque<std::string> wave_lines_;
  void snap_wave();
};

// N stub master + 真 xbar + stub slave + (N+1) monitor + checker。
// 给真 xbar 施加任意上/下游背压；唯一能触发 xbar「D beat 被拒后重新 present」
// （§5 rule 2）的手段。依赖 xbar DUT。
class RealXbarStubTb : public ::testing::Test {
 protected:
  void build(uint32_t n_masters = 2, const LinkParams& up = {},
             uint32_t slave_latency = 1, WatchdogLimits w = {},
             uint32_t xbar_a_buf_depth = 1, uint32_t xbar_d_buf_depth = 1);
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }

  void drive_a(uint32_t link, const ChanA& sig, bool valid = true);
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src) const;
  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
                       uint32_t src) const;

  bool xbar_has_rule(const char* r) const;
  size_t nxviol() const { return chk_->violations().size(); }
  std::string report() const;

  // 同 StubXbarTb：link_id == m_.size() 时给下游 link。
  std::string waveform() const;
  std::string waveform(uint32_t link_id) const;

  void TearDown() override;

  LinkParams up_, down_;
  std::vector<std::unique_ptr<TlStubMaster>> m_;
  std::unique_ptr<TlXbar> xbar_;
  std::unique_ptr<TlStubSlave> s_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;

  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;

  std::deque<std::string> wave_lines_;
  void snap_wave();
};

}  // namespace tl
