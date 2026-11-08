#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include "cache/config.h"
#include "cache_checker.h"
#include "ref_model.h"
#include "tl/port.h"
#include "tl/types.h"

namespace cache {

// `CacheChecker` 的负向自检载体。**不依赖任何 cache DUT**，必须全绿。
//
// ---- 为什么是裸端口，而不是 stub_l1 / stub_l2 两个类 ----
// plan part1 的 T7 原本要写两个可脚本化的 stub（形状同 `tb/stub_xbar.{h,cc}`）。
// 但 checker 只从**七个出口**采样，它不关心对面是谁；而"注入一条非法 beat"这件事，
// 裸端口一行就能做到，stub 类反而多一层要维护的转发逻辑。
//
// 这与 `test_stubs.cc` 的 `StubMasterTest` 是同一个取向：手工扮演对端。既有的
// stub_l1 / stub_l2 仍然要写 —— 但它们的用途是**给真 L2 施加背压**
// （`RealL2StubTb`），那需要真的转发行为，不是本文件的职责。
//
// ---- 手工扮演对端必须履行对端义务（CLAUDE.md）----
// 每条通道都是 OutPort + InPort 一对、bind 好、ready 恒高。`step()` 里在 sample 之后
// 完成 `fire()` / `has_fired()` / `clear_fire()` 三步。只设 valid 不退休 beat 的话，
// 同一个 beat 会在下一拍再被采样一次 —— 于是一条 Acquire 变成两条，MSHR_NO_DUP 无端
// 报红，而现象看起来像 checker 有 bug。
class StubCacheTb : public ::testing::Test {
protected:
  void build(const CacheParams &cfg = default_cfg());

  // 默认用一个**极小**几何：L1 2 set × 2 way、L2 data 2 set × 1 way。
  // 这样同 set 的第二条 line 会只换掉 L2 data，而 L1 仍可保留两条；正好验证
  // data non-inclusive 与 metadata-inclusive directory 的生命周期分离。
  static CacheParams default_cfg();

  // ---- 驱动（谁驱动谁的出口，与 CacheChecker::attach_* 一致）----
  void drive_up_a(const tl::ChanA &s); // L1 -> L2：Acquire
  void drive_up_d(const tl::ChanD &s); // L2 -> L1：Grant / ReleaseAck
  void drive_up_b(const tl::ChanB &s); // L2 -> L1：Probe
  void drive_up_c(const tl::ChanC &s); // L1 -> L2：ProbeAck / Release
  void drive_up_e(const tl::ChanE &s); // L1 -> L2：GrantAck
  void drive_dn_a(const tl::ChanA &s); // L2 -> DRAM：Get / PutFullData
  void drive_dn_d(const tl::ChanD &s); // DRAM -> L2：AccessAck{,Data}

  // 推进一拍：checker 采样 -> 完成握手 -> cycle_++。
  void step(uint64_t n = 1);

  uint64_t cycle() const { return cycle_; }

  // ---- 合法 beat helper（先建合法再覆写目标字段，同 StubTb 的约定）----
  tl::ChanA acquire(uint64_t line, tl::Grow g, uint32_t src) const;
  tl::ChanD grant(uint32_t src, uint32_t sink, tl::Cap cap, bool with_data) const;
  tl::ChanD release_ack(uint32_t src) const;
  tl::ChanB probe(uint64_t line, tl::Cap cap, uint32_t src) const;
  tl::ChanC probe_ack(uint64_t line, uint8_t param, uint32_t src,
                      bool with_data) const;
  tl::ChanC release(uint64_t line, uint8_t param, uint32_t src,
                    bool with_data) const;
  tl::ChanE grant_ack(uint32_t sink) const;
  tl::ChanA dn_get(uint64_t line, uint32_t src) const;
  tl::ChanA dn_put(uint64_t line, uint32_t src) const;
  tl::ChanD dn_data(uint32_t src, bool denied = false) const;

  // ---- 参考模型入口（fixture 代替 L1 的 CPU 侧）----
  // `push()` 即 accept（spec §5.4），所以这个 helper 同时喂参考模型与 checker。
  AccessPlan accept(const tl::Txn &t, size_t txn_index);
  tl::Txn read(uint64_t addr) const;
  tl::Txn write(uint64_t addr) const;

  // 把一条 line 完整搬进 L1（accept -> Acquire -> 下游 Get -> 下游数据 -> Grant ->
  // GrantAck），返回该请求的 plan。**必须走完整条链**：只驱动 Grant 会让参考模型
  // 缺少对应的下游 fill 事件，之后的 L2 data LRU 与脏回写预测都会失真。
  AccessPlan bring_in(uint64_t line, bool for_write, size_t txn_index);

  // 规则比对做**文本比较**，不靠指针相等（cache_rules.h 的第 2 条约定）。
  bool violations_contain(const char *rule) const;
  size_t violation_count() const { return chk_->violations().size(); }
  std::string violations_report() const;

  CacheParams cfg_;
  tl::LinkParams up_, down_;
  std::unique_ptr<CacheRefModel> ref_;
  std::unique_ptr<CacheChecker> chk_;
  uint64_t cycle_ = 0;
  uint32_t next_src_ = 0;
  uint32_t next_sink_ = 0;

  // 七条通道，每条一对端口。out 由本 fixture 驱动，in 只负责 ready 与 fire。
  tl::OutPort<tl::ChanA> up_a_out_;
  tl::InPort<tl::ChanA> up_a_in_;
  tl::OutPort<tl::ChanD> up_d_out_;
  tl::InPort<tl::ChanD> up_d_in_;
  tl::OutPort<tl::ChanB> up_b_out_;
  tl::InPort<tl::ChanB> up_b_in_;
  tl::OutPort<tl::ChanC> up_c_out_;
  tl::InPort<tl::ChanC> up_c_in_;
  tl::OutPort<tl::ChanE> up_e_out_;
  tl::InPort<tl::ChanE> up_e_in_;
  tl::OutPort<tl::ChanA> dn_a_out_;
  tl::InPort<tl::ChanA> dn_a_in_;
  tl::OutPort<tl::ChanD> dn_d_out_;
  tl::InPort<tl::ChanD> dn_d_in_;
};

} // namespace cache
