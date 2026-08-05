#pragma once

#include <cassert>

namespace tl {

// 发送侧。sig 与 valid 由 owner 驱动；ready 由 peer 驱动，对本侧只读。
template <class SIG>
struct OutPort {
  SIG         sig{};
  bool        valid = false;
  bool        fired = false;
  const bool* ready = nullptr;

  // §4："Only when both ready and valid are raised concurrently is the
  // content of the beat considered exchanged."
  //
  // assert 把"忘了 bind()"从一次无信息的段错误变成一条具名诊断。
  // 注意这里不能靠 && 短路侥幸躲过：valid 为真时就会解引用 ready。
  bool has_fired() const {
    return fired;
  }
  void clear_fire() {
    fired = false;
    valid = false;
  }
};

// 接收侧。ready 由 owner 驱动；sig 与 valid 由 peer 驱动，对本侧只读
// （const 指针使接收方无法改写发送方 payload）。
template <class SIG>
struct InPort {
  SIG*  sig   = nullptr;
  const bool* valid = nullptr;
  bool        ready = false;
  bool       *fired = nullptr;
  bool has_fired() const {
    return *fired;
  }

  // valid 是第一个操作数，未 bind 时必然被解引用——比 OutPort 更容易踩。
  bool fire() const {
    assert(valid != nullptr && "InPort::fire() on an unbound port; call bind() first");
    bool can_fire =*valid && ready;
    if(can_fire) *fired = true;
    return can_fire;
  }
};

template <class SIG>
void bind(OutPort<SIG>& out, InPort<SIG>& in) {
  in.sig    = &out.sig;
  in.valid  = &out.valid;
  out.ready = &in.ready;
  in.fired  = &out.fired;
}

}  // namespace tl
