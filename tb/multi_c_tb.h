#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "coh_checker.h"
#include "monitor.h"
#include "scoreboard.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "stub_tb.h"   // violations_contain
#include "stub_xbar.h"
#include "tb.h"        // validate_txn
#include "tl/master.h"
#include "tl/port.h"
#include "tl/slave.h"
#include "tl/types.h"
#include "tl/xbar.h"
#include "wave_log.h"
#include "xbar_checker.h"

namespace tl {

// MultiCTb 的配置。同型相邻字段一律追加到末尾（既有约定）。
struct MultiCTbConfig {
  uint32_t       n_masters   = 2;
  LinkParams     up          = {};  // build 强制 level = C
  uint32_t       latency_n   = 1;
  uint32_t       depth       = 1;
  uint64_t       base        = 0x1000;
  uint64_t       bytes       = 0x1000;
  uint32_t       d_buf_depth = 1;   // master 侧 D 输入缓冲
  WatchdogLimits w           = {};
  uint32_t       xbar_a_buf_depth = 1;
  uint32_t       xbar_d_buf_depth = 1;
  uint32_t       down_o            = 0;   // 0 = 自动推导
  uint32_t       cap_lines         = 4;   // master 缓存容量（义务 10）
  uint32_t       xbar_b_buf_depth = 1;    // 义务 14
};

// N 真 caching master + 真 xbar + 真 manager slave + (N+1) monitor +
// xbar checker + coh checker + scoreboard。
// 功能、权限迁移、竞争、撞车、背压、时序、quiescent 用例的载体。依赖 C DUT。
class MultiCTb : public ::testing::Test {
 protected:
  void build(const MultiCTbConfig& cfg = {});

  // 与 MultiMasterTb::push 同构。Acquire 事务也走这里（opcode = AcquireBlock/
  // AcquirePerm，param = Grow）：scoreboard 不为它们登记——GrantData 的数据
  // 新鲜度由 coh checker 的 COH_GRANT_FRESH 判定（设计文档 §7.1/§7.5）。
  size_t push(uint32_t master_id, const Txn& t);

  void run(uint64_t cycles);
  // idle 判据 = 所有 master idle() 且 xbar idle()。
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);

  uint64_t cycle() const { return cycle_; }
  void poke(uint64_t addr, const uint8_t* src, size_t n);
  // coh checker 的 GrantData 新鲜度基准（8B line 粒度）。
  void poke_line(uint64_t line_addr, data_t data);

  std::string waveform() const;
  std::string waveform(uint32_t link_id) const;
  std::string deadlock_report() const;
  std::string violations_report() const;
  std::string mismatches_report() const;

  void TearDown() override;

  static constexpr size_t kRejectedTxn = static_cast<size_t>(-1);

  MultiCTbConfig cfg_;
  LinkParams    up_, down_;
  std::vector<std::unique_ptr<TlMaster>> masters_;
  std::unique_ptr<TlXbar>    xbar_;
  std::unique_ptr<TlSlave>   slave_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;
  std::unique_ptr<TlCohChecker>  coh_;
  std::unique_ptr<TlScoreboard>  sb_;

  std::vector<std::deque<size_t>>                 push_fifo_;
  std::vector<std::unordered_map<uint32_t, size_t>> src_to_idx_;
  std::vector<std::unordered_map<size_t, Txn>>      txn_by_idx_;
  std::vector<size_t> next_idx_;
  std::vector<size_t> checked_;

  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;

  WaveLog wave_;
  void snap_wave();
};

// N stub master + stub xbar + stub slave（全 C 链路）+ (N+1) monitor +
// xbar checker + coh checker。全部 checker 的负向自检载体。**不依赖 DUT。**
class StubCTb : public ::testing::Test {
 protected:
  void build(uint32_t n_masters = 2, WatchdogLimits w = {});
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }

  // master 侧注入
  void drive_a(uint32_t link, const ChanA& sig, bool valid = true);
  void drive_c(uint32_t link, const ChanC& sig, bool valid = true);
  void drive_e(uint32_t link, const ChanE& sig, bool valid = true);
  // manager 侧注入
  void drive_b(const ChanB& sig, bool valid = true);
  void drive_d(const ChanD& sig, bool valid = true);

  // 合法 beat helper（先建合法再覆写的约定同 StubTb）。source 一律是**上游**
  // 本地值；b_source 用目标 master 的 Acquire source（directory 语义）。
  ChanA legal_acquire(uint64_t line, Grow g, uint32_t src) const;
  ChanB legal_probe(uint64_t line, Cap cap, uint32_t src) const;
  ChanC legal_probeack(uint64_t line, uint8_t shrink, uint32_t src) const;
  ChanC legal_release(uint64_t line, uint8_t shrink, uint32_t src) const;
  ChanD legal_grant(uint64_t line, Cap cap, uint32_t src, uint32_t sink) const;

  bool mon_has_rule(uint32_t link, const char* r) const;
  bool mon_dn_has_rule(const char* r) const;
  bool xbar_has_rule(const char* r) const;
  bool coh_has_rule(const char* r) const;
  std::string report() const;

  // ---- 测试只读视图与背压 ----
  const LinkParams& up() const { return up_; }
  // coh checker 的 GrantData 新鲜度基准（stub 堆栈没有真内存，只喂参考表）。
  void poke_line(uint64_t line_addr, data_t data) { coh_->poke(line_addr, data); }
  bool fired_c(uint32_t link) const { return m_[link]->c_fired_last_cycle(); }
  bool fired_e(uint32_t link) const { return m_[link]->e_fired_last_cycle(); }
  const std::vector<ChanB>& captured_b(uint32_t link) const {
    return m_[link]->captured_b();
  }
  const std::vector<ChanC>& accepted_c() const { return s_->accepted_c(); }
  const std::vector<ChanE>& accepted_e() const { return s_->accepted_e(); }
  void set_b_ready_pattern(uint32_t link, ReadyPattern p) {
    m_[link]->set_b_ready_pattern(p);
  }
  void set_c_ready_pattern(ReadyPattern p) { s_->set_c_ready_pattern(p); }
  void set_e_ready_pattern(ReadyPattern p) { s_->set_e_ready_pattern(p); }
  // 下层 stub xbar 的 B/C/E 注入开关（xbar checker 负向自检）。
  XbarInjections& xbar_inj() { return xbar_->inj; }

  void TearDown() override;

  LinkParams up_, down_;
  std::vector<std::unique_ptr<TlStubMaster>> m_;
  std::unique_ptr<TlStubXbar> xbar_;
  std::unique_ptr<TlStubSlave> s_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;
  std::unique_ptr<TlCohChecker>  coh_;

  bool     expect_violations_ = true;  // 本 fixture 几乎全部用例是负向
  uint64_t cycle_ = 0;

  WaveLog wave_;
  void snap_wave();
};

// N stub master + 真 xbar + stub slave（全 C 链路）。给真 xbar 的 B/C/E 施加
// 任意上/下游背压与激励；唯一能触发 xbar「B/C/E beat 被拒后重新 present」的
// 手段。依赖 xbar C 扩展 DUT。
class RealXbarStubCTb : public ::testing::Test {
 protected:
  void build(uint32_t n_masters = 2, WatchdogLimits w = {},
             uint32_t xbar_a_buf_depth = 1, uint32_t xbar_d_buf_depth = 1,
             uint32_t xbar_b_buf_depth = 1);
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }

  void drive_a(uint32_t link, const ChanA& sig, bool valid = true);
  void drive_c(uint32_t link, const ChanC& sig, bool valid = true);
  void drive_e(uint32_t link, const ChanE& sig, bool valid = true);
  void drive_b(const ChanB& sig, bool valid = true);
  void set_b_ready_pattern(uint32_t link, ReadyPattern p);
  void set_c_ready_pattern(ReadyPattern p);   // 下游（stub slave 收 C）
  void set_e_ready_pattern(ReadyPattern p);

  ChanA legal_acquire(uint64_t line, Grow g, uint32_t src) const;
  ChanB legal_probe(uint64_t line, Cap cap, uint32_t src) const;
  ChanC legal_probeack(uint64_t line, uint8_t shrink, uint32_t src) const;
  ChanE legal_grantack(uint32_t sink) const;

  bool mon_has_rule(uint32_t link, const char* r) const;
  bool xbar_has_rule(const char* r) const;
  std::string report() const;

  void TearDown() override;

  LinkParams up_, down_;
  std::vector<std::unique_ptr<TlStubMaster>> m_;
  std::unique_ptr<TlXbar>      xbar_;
  std::unique_ptr<TlStubSlave> s_;
  std::vector<std::unique_ptr<TlMonitor>> mon_up_;
  std::unique_ptr<TlMonitor> mon_dn_;
  std::unique_ptr<TlXbarChecker> chk_;

  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;

  WaveLog wave_;
  void snap_wave();
};

}  // namespace tl
