#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "cache/config.h"
#include "cache/l2.h"
#include "monitor.h"
#include "ready_pattern.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "tl/port.h"
#include "tl/types.h"
#include "wave_log.h"

namespace cache {

struct RealL2StubTbConfig {
  CacheParams cache = {};
  uint32_t o = 4;
  uint32_t i = 4;
  tl::WatchdogLimits w = {};
  // 上游背压：stub L1 的 D.ready / B.ready。
  //
  // **`up_d_ready` 是这个 fixture 存在的全部理由**：它是唯一能触发 L2
  // 「D beat 被拒后必须重新 present」（§5 rule 2）的手段。真 L1 的 D.ready 只由
  // 自己的缓冲余量决定，逼不出这条路径。
  tl::ReadyPattern up_d_ready = {};
  tl::ReadyPattern up_b_ready = {};
  // 下游背压：stub DRAM 的 A.ready，以及它的自动应答延迟。
  tl::ReadyPattern dn_a_ready = {};
  uint32_t dn_latency = 2;
  // 同型相邻字段一律追加到末尾（仓库既有约定）。
};

// stub L1 + **真 L2** + stub DRAM。
//
// ---- 它的职责与 `L1L2Tb` 严格互补 ----
// `L1L2Tb` 三个部件都是真的，于是背压只有"有机"的那一种（DRAM 延迟 + 容量），
// 逼不出协议要求的几条前进性义务。本 fixture 把 L2 的两侧都换成可脚本化的 stub：
//   * 上游 D.ready 可以任意拉低 -> §5 rule 2 的「重新 present」
//   * 下游 A.ready 可以任意拉低 -> L2 的下游 present 必须能等
//   * 下游可以零延迟应答       -> L2 的 dn_d 输入缓冲（义务 6）
//
// ---- 刻意**不挂** ref model / cache checker / scoreboard ----
// 这里没有 CPU 侧：stub L1 直接发 Acquire，没有 `push()` 也就没有 accept 拍，而参考
// 模型的全部预测都以它为原点。硬挂上去只会得到一堆无意义的 PLAN_MISMATCH。
// 先例是 TL-C 轮的 `RealXbarStubCTb`（「脚本化片段流会让权限参考表误报」）。
//
// 判据因此只有三样：两个 monitor 的线级规则与看门狗、用例自己的显式断言、
// 以及"能收敛"。cache 层语义归 `L1L2Tb`。
//
// ---- 为什么不写 stub_l1 / stub_l2 两个新类 ----
// `tb/stub_master.h` 与 `tb/stub_slave.h` 已经是"信号级 master / slave + 背压
// pattern + 捕获"，恰好是这里要的两端。新写一遍等于把同一段转发逻辑再维护一份，
// 而那一份没有测试（plan part1 的 T7 第三次收窄，理由同前两次）。
class RealL2StubTb : public ::testing::Test {
protected:
  void build(const RealL2StubTbConfig &cfg = {});

  // 推进 n 拍：stub L1 -> 真 L2 -> stub DRAM -> 两个 monitor -> 自动应答脚本。
  void run(uint64_t cycles);
  // 推进到 L2 静止。超预算返回 false（expect_timeout=true 时不记 ADD_FAILURE）。
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);

  // ---- 上游脚本（stub L1 扮演 caching master）----
  // 发一条 Acquire 并保持 present 到被接受。source 自增，返回它。
  uint32_t issue_acquire(uint64_t line, tl::Grow g);
  // 发一条非 Acquire 的 A beat（§9.4 的隐式 cap 路径）。它会逼 L2 先 Probe 回收
  // 再服务 —— 这是**用 stub 确定性造出 Probe 的唯一手段**（真 L1 只在 back-
  // invalidate 时才被探，而那要先把 L2 填满）。
  uint32_t issue_get(uint64_t line);
  // 停止驱动 A（撤回 valid）。§4.1 允许撤回。
  void stop_a();

  // 自动应答开关（默认都开）。关掉它们是为了写"故意不回 ProbeAck/GrantAck"的
  // 负向用例——那种用例必须配 expect_timeout=true。
  void set_auto_grant_ack(bool on) { auto_grant_ack_ = on; }
  void set_auto_probe_ack(bool on) { auto_probe_ack_ = on; }

  // 已被 stub L1 收下的 D beat / Probe。
  const std::vector<tl::ChanD> &captured_d() const { return l1_->captured(); }
  const std::vector<tl::ChanB> &captured_b() const { return l1_->captured_b(); }
  // 已被 stub DRAM 收下的下游请求。
  const std::vector<tl::ChanA> &dn_accepted() const { return dram_->accepted(); }

  // 上游 D 通道上"同一个 beat 被 present 了多少拍"的最大值。
  //
  // §5 rule 2 的可观测面：被拒之后必须重新 present。**只数握手次数不够** ——
  // 一个把 beat 丢掉的实现同样只有 0 次握手，与"还在等"分不开。这个计数把
  // "它一直在坚持"变成一个正数。
  uint32_t max_d_present_streak() const { return max_d_streak_; }

  uint64_t cycle() const { return cycle_; }
  std::string waveform() const;
  std::string violations_report() const;
  std::string deadlock_report() const;

  void TearDown() override;

  RealL2StubTbConfig cfg_;
  tl::LinkParams up_, down_;
  std::unique_ptr<tl::TlStubMaster> l1_;
  std::unique_ptr<L2Cache> l2_;
  std::unique_ptr<tl::TlStubSlave> dram_;
  std::unique_ptr<tl::TlMonitor> mon_up_, mon_dn_;

  bool expect_violations_ = false;
  uint64_t cycle_ = 0;
  uint32_t next_src_ = 0;

private:
  void tick_scripts();
  void track_d_streak();

  bool auto_grant_ack_ = true;
  bool auto_probe_ack_ = true;
  size_t d_seen_ = 0; // captured_d() 的游标
  size_t b_seen_ = 0; // captured_b() 的游标
  // 上游 D 上当前这个 beat 已经 present 了几拍（valid 保持、未握手）。
  uint32_t d_streak_ = 0;
  uint32_t max_d_streak_ = 0;
  tl::WaveLog wave_;
};

} // namespace cache
