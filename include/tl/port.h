#pragma once

#include <cassert>

namespace tl {

// 发送侧。sig 与 valid 由 owner 驱动；ready 由 peer 驱动，对本侧只读。
//
// 成员保持 public 只为两件事：bind() 接线，以及 test_port.cc 对接线本身的自检
// （`EXPECT_EQ(in.valid, &out.valid)` 这类）。**其余代码一律走下面的访问器**，
// 直接读写成员是 bug —— 尤其是握手，见 has_fired() / clear_fire() 的注释。
template <class SIG> struct OutPort {
  SIG sig{};
  bool valid = false;
  bool fired = false;
  const bool *ready = nullptr;

  // ---- valid：owner 驱动 ----
  void set_valid() { valid = true; }
  void unset_valid() { valid = false; }
  void set_valid(bool v) { valid = v; }
  // 读**自己**驱动的 valid（"上一拍发出的 beat 还没被收走"）。const：monitor /
  // checker 手里是 const OutPort&。
  bool is_valid() const { return valid; }

  // ---- sig：owner 驱动 ----
  // 取 const& 而非 SIG&：调用点大量是 set_signal(legal_get(0x1000, 3)) 这样的
  // 临时量，非 const 引用绑不上，会在整个 tb 上编译失败。
  void set_signal(const SIG &s) { sig = s; }
  // 逐字段改写用它（B.signal().address = ...）。整包赋值请用 set_signal()。
  SIG &signal() { return sig; }
  // 读 payload。const：monitor / checker 手里是 const OutPort&。
  // 只有这一个读访问器（没有 signal() const 重载）：读写两条路径分开命名，
  // 出现在 diff 里的 signal() 一眼就是写。
  const SIG &get_signal() const { return sig; }

  // ---- ready：peer 驱动，对本侧只读 ----
  // assert 把"忘了 bind()"从一次无信息的段错误变成一条具名诊断。
  // 注意这里不能靠 && 短路侥幸躲过：读 ready 就一定会解引用。
  bool is_ready() const {
    assert(ready != nullptr &&
           "OutPort::is_ready() on an unbound port; call bind() first");
    return *ready;
  }
  // 端口是否已 bind。tb 里有意存在"只接了一半"的端口（如未挂 C 通道的 stub），
  // 那些地方必须先问这个再读 ready，否则撞上上面的 assert。
  bool is_bound() const { return ready != nullptr; }

  // §4："Only when both ready and valid are raised concurrently is the
  // content of the beat considered exchanged."
  //
  // fired 是**锁存**而非组合：由接收侧 InPort::fire() 置位，保持到本侧
  // clear_fire() 退休该 beat——即使 valid/ready 早已落下。这正是为单相 tick
  // 服务的（slave 在组合侧当拍 fire()，master 在寄存侧下一拍才 has_fired()）。
  bool has_fired() const { return fired; }
  void clear_fire() {
    fired = false;
    valid = false;
  }
};

// 接收侧。ready 由 owner 驱动；sig 与 valid 由 peer 驱动，对本侧只读
// （const 指针使接收方无法改写发送方 payload）。
template <class SIG> struct InPort {
  SIG *sig = nullptr;
  const bool *valid = nullptr;
  bool ready = false;
  bool *fired = nullptr;

  // ---- ready：owner 驱动 ----
  void set_ready() { ready = true; }
  void unset_ready() { ready = false; }
  void set_ready(bool r) { ready = r; }
  bool is_ready() const { return ready; }

  // ---- sig / valid：peer 驱动，对本侧只读 ----
  bool is_valid() const {
    assert(valid != nullptr &&
           "InPort::is_valid() on an unbound port; call bind() first");
    return *valid;
  }
  // 返回 const& 而非拷贝：调用点想要拷贝时写 `auto s = p.get_signal();` 即可，
  // 想只读一个字段时则省掉一次整包拷贝。
  const SIG &get_signal() const {
    assert(sig != nullptr &&
           "InPort::get_signal() on an unbound port; call bind() first");
    return *sig;
  }
  bool is_bound() const { return valid != nullptr; }

  // valid 是第一个操作数，未 bind 时必然被解引用——比 OutPort 更容易踩。
  bool fire() const {
    assert(valid != nullptr &&
           "InPort::fire() on an unbound port; call bind() first");
    bool can_fire = *valid && ready;
    if (can_fire)
      *fired = true;
    return can_fire;
  }
  // 两侧读的是同一个标志位。注意**清除是发送侧的义务**，接收侧没有
  // clear_fire()：谁 present 谁退休，否则同一个 beat 会被两侧各自"退休"一次。
  bool has_fired() const {
    assert(fired != nullptr &&
           "InPort::has_fired() on an unbound port; call bind() first");
    return *fired;
  }
};

template <class SIG> void bind(OutPort<SIG> &out, InPort<SIG> &in) {
  in.sig = &out.sig;
  in.valid = &out.valid;
  out.ready = &in.ready;
  in.fired = &out.fired;
}

} // namespace tl
