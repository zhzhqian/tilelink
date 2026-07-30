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
  // 此刻 A.valid / D.ready 还是自己上周期驱动的值，*A.ready / *D.valid 还是
  // slave 上周期算出的值（slave 在我们之后 tick，本周期尚未运行）。
  // 两两相与，得到的正是上周期的握手结果——这就是寄存侧的语义。
  a_fired_ = A.valid && *A.ready;
  if (D.ready && *D.valid) captured_.push_back(*D.sig);

  // ---- 再驱动本周期的输出 ----
  A.sig   = next_sig_;
  A.valid = next_valid_;
  // d_ready 只由 pattern 决定：绝不能因 A.valid 为高而拉低，§4.2 (p.21) 点名
  // 那是死锁源。
  D.ready = d_gen_.next();

  ++cycle_;
}

}  // namespace tl
