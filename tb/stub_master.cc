#include "stub_master.h"

namespace tl {

TlStubMaster::TlStubMaster(const LinkParams& p) : p_(p), d_gen_(ReadyPattern{}) {}

void TlStubMaster::drive_a(const ChanA& sig, bool valid) {
  next_sig_   = sig;
  next_valid_ = valid;
}

void TlStubMaster::set_d_ready_pattern(ReadyPattern p) { d_gen_.reset(p); }

void TlStubMaster::tick() {
  // ---- 先检测上周期的握手 ----
  // 我们处于寄存侧、先 tick：此刻 slave 本周期还没跑，端口上留的都是上周期的值。
  // 两条通道都必须走 port.h 的锁存式握手，不能手写 `valid && ready`——那只是
  // "自己知道"，对侧收不到通知。
  //
  // A 侧本方是发送侧：slave 在它的 tick 里调 A.fire() 落锁，我们下一拍轮询
  // has_fired() 并 clear_fire() 退休该 beat。clear_fire() 顺带撤下的 A.valid
  // 会在下面被 next_valid_ 立刻重新驱动，手工注入的 present 语义不受影响。
  a_fired_ = A.has_fired();
  if (a_fired_) A.clear_fire();

  // D 侧本方是接收侧：fire() 除了返回 *valid && ready，还把对侧 OutPort 的
  // fired 置位。真 slave 正是靠轮询 has_fired() 才知道 beat 已被接受、可以
  // clear_fire() 退休它；漏掉这一步它会永远重复 present 同一个 beat。
  if (D.fire()) captured_.push_back(*D.sig);

  // ---- 再驱动本周期的输出 ----
  A.sig   = next_sig_;
  A.valid = next_valid_;
  // d_ready 只由 pattern 决定：绝不能因 A.valid 为高而拉低，§4.2 (p.21) 点名
  // 那是死锁源。
  D.ready = d_gen_.next();

  ++cycle_;
}

}  // namespace tl
