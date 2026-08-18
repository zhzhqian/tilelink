#pragma once

#include <cstdint>
#include <vector>

#include "ready_pattern.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 信号级 master。**不是** DUT，没有事务层、不管 source 分配、不算 mask。
//
// tick 契约：处于寄存侧，先 tick。算 A.valid / A.sig / D.ready 时只读自身状态
// （§4.1 禁止 ready -> valid 的组合路径），在 tick() 开头检测**上周期**的握手。
//
// 两种用途：
//   1. set_d_ready_pattern()  给真 slave 施加 D 侧背压。这是唯一能触发 slave
//      "被拒后必须重新 present"（§5 rule 2）义务的手段
//   2. drive_a()              注入任意 A beat（含非法值）——checker A 侧负向
//      自检的唯一手段
//
// TL-C 扩展（设计文档 §7.4）：B 接收（fire 对端义务 + 背压 pattern）、
// C/E 发送（drive_c / drive_e，可注入任意非法值：错 param、错 echo、
// 越权 Acquire 后的畸形 ProbeAck——coh checker 负向自检的前提）。
class TlStubMaster {
 public:
  explicit TlStubMaster(const LinkParams& p);

  OutPort<ChanA> A;
  InPort<ChanD>  D;
  InPort<ChanB>  B;
  OutPort<ChanC> C;
  OutPort<ChanE> E;

  // 自**下一次** tick() 起驱动该 beat；不再调用则保持。valid=false 表示撤回
  // （§4.1 允许：TileLink 的 valid 不是 irrevocable）。
  void drive_a(const ChanA& sig, bool valid);
  void drive_c(const ChanC& sig, bool valid);
  void drive_e(const ChanE& sig, bool valid);

  void set_d_ready_pattern(ReadyPattern p);
  void set_b_ready_pattern(ReadyPattern p);

  // 上一周期 A / C / E 是否完成握手。
  bool a_fired_last_cycle() const { return a_fired_; }
  bool c_fired_last_cycle() const { return c_fired_; }
  bool e_fired_last_cycle() const { return e_fired_; }

  // 已接受的 D beat，按接受顺序。
  const std::vector<ChanD>& captured() const { return captured_; }
  // 已接受的 Probe（B beat），按接受顺序。
  const std::vector<ChanB>& captured_b() const { return captured_b_; }

  void tick();

 private:
  LinkParams p_;
  ReadyGen   d_gen_;
  ReadyGen   b_gen_;

  ChanA next_sig_{};
  bool  next_valid_ = false;
  bool  a_fired_    = false;

  ChanC next_c_sig_{};
  bool  next_c_valid_ = false;
  bool  c_fired_      = false;

  ChanE next_e_sig_{};
  bool  next_e_valid_ = false;
  bool  e_fired_      = false;

  std::vector<ChanD> captured_;
  std::vector<ChanB> captured_b_;
  uint64_t cycle_ = 0;
};

}  // namespace tl
