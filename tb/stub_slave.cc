#include "stub_slave.h"

#include "op_info.h"

namespace tl {

TlStubSlave::TlStubSlave(const LinkParams& p)
    : p_(p), a_gen_(ReadyPattern{}), c_gen_(ReadyPattern{}),
      e_gen_(ReadyPattern{}) {}

void TlStubSlave::set_a_ready_pattern(ReadyPattern p) { a_gen_.reset(p); }
void TlStubSlave::set_c_ready_pattern(ReadyPattern p) { c_gen_.reset(p); }
void TlStubSlave::set_e_ready_pattern(ReadyPattern p) { e_gen_.reset(p); }

void TlStubSlave::set_a_ready_only_when_valid(bool on) {
  ready_only_when_valid_ = on;
}

void TlStubSlave::set_auto_respond(uint32_t latency_n) {
  auto_respond_ = true;
  manual_       = false;
  latency_n_    = latency_n;
  queue_.clear();   // 切换模式时清空：否则旧模式遗留的 beat 会在之后忽然冒出来
}

void TlStubSlave::drive_d(const ChanD& sig, bool valid) {
  manual_       = true;
  auto_respond_ = false;
  manual_sig_   = sig;
  manual_valid_ = valid;
  queue_.clear();
}

void TlStubSlave::drive_b(const ChanB& sig, bool valid) {
  b_sig_   = sig;
  b_valid_ = valid;
}

void TlStubSlave::tick() {
  // ---- A 侧：算 ready，检测握手 ----
  // 组合侧：可以读本周期的 *A.valid（§4.1 允许 ready 依赖 valid）。
  bool ready = a_gen_.next();
  if (ready_only_when_valid_ && !A.is_valid()) ready = false;
  A.set_ready(ready);

  // 用 A.fire() 而非手写 *A.valid && A.ready：前者带"端口未 bind"的具名断言，
  // 手写版在未 bind 时只会是一次无信息的段错误。
  const bool a_fire = A.fire();
  if (a_fire) {
    accepted_.push_back(A.get_signal());
    if (auto_respond_) {
      ChanD r;
      // Table 15/21：配对是唯一的，从 op_info 表取。
      // 硬编码 `Get ? AccessAckData : AccessAck` 会把 Intent 应答成 AccessAck，
      // 于是真 master 被 monitor 判成违反 kDPairing —— 错在 stub，不在被测者。
      const uint8_t aop = static_cast<uint8_t>(A.get_signal().opcode);
      r.opcode = (aop <= 7) ? kAInfo[aop].response : OpD::AccessAck;
      r.size   = A.get_signal().size;    // §7.2.4/5 回声
      r.source = A.get_signal().source;  // §6.4 回声
      r.param  = 0;                      // Table 19/20/28 恒 0
      queue_.push_back(Pending{r, cycle_ + latency_n_});
    }
  }

  // ---- D 侧 ----
  if (manual_) {
    D.set_signal(manual_sig_);
    D.set_valid(manual_valid_);
  } else {
    // 顺序是 load-bearing：**先 present，再判握手**。
    //
    // 反过来写（先拿上一拍的 D.valid 去和本拍的 *D.ready 比、再重算 D.valid）会
    // 让 d_ready 拉高的那一拍同时 pop 掉 beat 并落下 d_valid。而 monitor 在
    // slave.tick() 之后采样、以 `d_valid && *d_ready` 判握手，于是它看到的永远是
    // "停滞时 valid=1/ready=0，接受时 valid=0/ready=1"——一次握手都观测不到，
    // 在途条目永不退休，跑久了还会误报 NO_PROGRESS / D_STALL。
    // 只有 d_ready 一开始就为高时才碰巧正确，所以这个 bug 在无背压时是隐形的。
    //
    // §5 rule 2：被拒的 beat 必须继续 present 且内容不变，故 present 分支不看
    // ready，只看队首是否到期。
    if (!queue_.empty() && queue_.front().ready_cycle <= cycle_) {
      D.set_signal(queue_.front().rsp);
      D.set_valid();
    } else {
      D.unset_valid();
    }

    // 此刻 D.valid 是本拍新写的值，*D.ready 是本拍 master 写的值——两者相与
    // 正是**本拍**的握手，与 monitor 采样到的完全一致。
    // 注意 pop 之后 D.valid 仍保持为真：d_valid 必须贯穿被接受的那一拍，
    // 下一拍才落下。
    if (D.is_valid() && D.is_ready()) queue_.pop_front();
  }

  // ---- C/E 侧：组合侧接收（同 A）----
  // 未 bind 守卫：level < C 的 fixture 从不 bind B/C/E，InPort::fire() 的
  // 未 bind 断言会在那种用例里误炸。
  if (C.is_bound()) {
    C.set_ready(c_gen_.next());
    if (C.fire()) accepted_c_.push_back(C.get_signal());
  }
  if (E.is_bound()) {
    E.set_ready(e_gen_.next());
    if (E.fire()) accepted_e_.push_back(E.get_signal());
  }

  // ---- B 侧：组合侧发送（manual present + 轮询退休）----
  // master 在本周期早些时候的 tick 里 fire() 落锁，此刻轮询即可见——与 D 侧
  // "先 present 再判握手"同一拍。manual 语义：保持 present 直到 drive_b 改口；
  // clear_fire 只退休锁存位，不撤 valid（与 manual D 的重复握手行为一致，
  // 撤回靠 drive_b(sig, false)）。
  b_fired_ = false;
  if (B.is_bound()) {
    B.set_signal(b_sig_);
    B.set_valid(b_valid_);
    if (B.has_fired()) {
      b_fired_ = true;
      B.clear_fire();   // 顺带撤下 B.valid，但下面一行立即按 b_valid_ 重驱动
      B.set_valid(b_valid_);
    }
  }

  ++cycle_;
}

}  // namespace tl
