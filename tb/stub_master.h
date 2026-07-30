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
class TlStubMaster {
 public:
  explicit TlStubMaster(const LinkParams& p);

  OutPort<ChanA> A;
  InPort<ChanD>  D;

  // 自**下一次** tick() 起驱动该 beat；不再调用则保持。valid=false 表示撤回
  // （§4.1 允许：TileLink 的 valid 不是 irrevocable）。
  void drive_a(const ChanA& sig, bool valid);

  void set_d_ready_pattern(ReadyPattern p);

  // 上一周期 A 是否完成握手。
  bool a_fired_last_cycle() const { return a_fired_; }

  // 已接受的 D beat，按接受顺序。
  const std::vector<ChanD>& captured() const { return captured_; }

  void tick();

 private:
  LinkParams p_;
  ReadyGen   d_gen_;

  ChanA next_sig_{};
  bool  next_valid_ = false;
  bool  a_fired_    = false;

  std::vector<ChanD> captured_;
  uint64_t cycle_ = 0;
};

}  // namespace tl
