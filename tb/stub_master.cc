#include "stub_master.h"

namespace tl {

TlStubMaster::TlStubMaster(const LinkParams& p)
    : p_(p), d_gen_(ReadyPattern{}), b_gen_(ReadyPattern{}) {}

void TlStubMaster::drive_a(const ChanA& sig, bool valid) {
  next_sig_   = sig;
  next_valid_ = valid;
}

void TlStubMaster::drive_c(const ChanC& sig, bool valid) {
  next_c_sig_   = sig;
  next_c_valid_ = valid;
}

void TlStubMaster::drive_e(const ChanE& sig, bool valid) {
  next_e_sig_   = sig;
  next_e_valid_ = valid;
}

void TlStubMaster::set_d_ready_pattern(ReadyPattern p) { d_gen_.reset(p); }
void TlStubMaster::set_b_ready_pattern(ReadyPattern p) { b_gen_.reset(p); }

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

  // C/E 与 A 同构（本方发送侧）：对端（slave/xbar）在它的 tick 里 fire()，
  // 本方下一拍轮询并退休。
  c_fired_ = C.has_fired();
  if (c_fired_) C.clear_fire();
  e_fired_ = E.has_fired();
  if (e_fired_) E.clear_fire();

  // D 侧本方是接收侧：fire() 除了返回 *valid && ready，还把对侧 OutPort 的
  // fired 置位。真 slave 正是靠轮询 has_fired() 才知道 beat 已被接受、可以
  // clear_fire() 退休它；漏掉这一步它会永远重复 present 同一个 beat。
  if (D.fire()) captured_.push_back(D.get_signal());

  // B 侧本方是接收侧（寄存侧输入，与 D 同构）：此刻读到的是上周期 driven 的
  // b_valid/b_sig，B.ready 是上一拍本 stub 驱动的值——两者都在这拍 fire() 里
  // 组合成**上周期**的握手，与 monitor 的采样一致。
  //
  // 未 bind 守卫：level < C 的 fixture 从不 bind B/C/E，InPort::fire() 的
  // 未 bind 断言会在那种用例里误炸。发送侧（C/E）的 has_fired() 读的是本方
  // 成员，无此问题。
  if (B.is_bound() && B.fire()) captured_b_.push_back(B.get_signal());

  // ---- 再驱动本周期的输出 ----
  A.set_signal(next_sig_);
  A.set_valid(next_valid_);
  C.set_signal(next_c_sig_);
  C.set_valid(next_c_valid_);
  E.set_signal(next_e_sig_);
  E.set_valid(next_e_valid_);
  // d_ready 只由 pattern 决定：绝不能因 A.valid 为高而拉低，§4.2 (p.21) 点名
  // 那是死锁源。b_ready 同理（§5 rule 3ii 的豁免不覆盖拒绝接受 Probe 本身）。
  D.set_ready(d_gen_.next());
  B.set_ready(b_gen_.next());

  ++cycle_;
}

}  // namespace tl
