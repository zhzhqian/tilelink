#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "ready_pattern.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 信号级 slave。**不是** DUT，不建模内存，只按指令拨信号。
//
// tick 契约：处于组合侧，在 master 之后 tick，可组合依赖本周期的 *A.valid。
//
// 三种用途：
//   1. set_a_ready_pattern()  给真 master 施加任意 A 侧背压
//   2. set_auto_respond(n)    按 Table 15 自动应答，延迟 n（含 0）
//   3. drive_d()              手工注入任意 D beat（含非法值）——checker D 侧
//                             负向自检的唯一手段
// 2 和 3 互斥：调用 drive_d() 会关掉自动应答。
//
// TL-C 扩展（设计文档 §7.4）：drive_b() 手工注入任意 Probe（含非法管理器
// 行为：探无权限的 master、错 param、错 source——负向自检的前提）；
// C/E 接收带背压 pattern 与捕获。管理器的正常事务流（收 Acquire → Probe →
// Grant）不做 auto 模式：确定性撞车需要逐拍脚本，auto 反而把时序藏起来。
class TlStubSlave {
 public:
  explicit TlStubSlave(const LinkParams& p);

  InPort<ChanA>  A;
  OutPort<ChanD> D;
  OutPort<ChanB> B;
  InPort<ChanC>  C;
  InPort<ChanE>  E;

  void set_a_ready_pattern(ReadyPattern p);
  void set_c_ready_pattern(ReadyPattern p);
  void set_e_ready_pattern(ReadyPattern p);

  // ready 是否只在 *A.valid 为真时才拉高。§4.1 允许 ready 组合依赖 valid。
  void set_a_ready_only_when_valid(bool on);

  // 开启自动应答（关闭手工注入）。响应在请求被接受后第 n 个周期出现在 D 上。
  void set_auto_respond(uint32_t latency_n);

  // 手工注入（关闭自动应答）。下一次 tick() 起生效；valid=false 表示撤回。
  void drive_d(const ChanD& sig, bool valid);

  // 手工驱动 Probe。语义同 drive_d 的 manual 模式：保持 present 直到再次调用；
  // 与 D 不同，B 没有 auto 模式，不互斥任何东西。
  void drive_b(const ChanB& sig, bool valid);

  // 本周期 B 是否被接受（master 在本周期早些时候的 tick 里 fire 了它——
  // 组合侧可见性，与 D 的"先 present 再判握手"同一拍）。
  bool b_fired_this_cycle() const { return b_fired_; }

  const std::vector<ChanA>& accepted() const { return accepted_; }
  const std::vector<ChanC>& accepted_c() const { return accepted_c_; }
  const std::vector<ChanE>& accepted_e() const { return accepted_e_; }

  void tick();

 private:
  struct Pending {
    ChanD    rsp;
    uint64_t ready_cycle;
  };

  LinkParams p_;
  ReadyGen   a_gen_;
  ReadyGen   c_gen_;
  ReadyGen   e_gen_;
  bool       ready_only_when_valid_ = false;

  bool     auto_respond_ = false;
  uint32_t latency_n_    = 0;
  std::deque<Pending> queue_;

  bool  manual_        = false;
  ChanD manual_sig_{};
  bool  manual_valid_  = false;

  ChanB b_sig_{};
  bool  b_valid_  = false;
  bool  b_fired_  = false;

  std::vector<ChanA> accepted_;
  std::vector<ChanC> accepted_c_;
  std::vector<ChanE> accepted_e_;
  uint64_t cycle_ = 0;
};

}  // namespace tl
