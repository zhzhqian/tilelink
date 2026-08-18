#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 注入开关（设计文档 §6.2）。每个开关对应至少一条 TlXbarChecker 规则；
// 全 false 时是合法透传，checker 与全部 monitor 零违规。
struct XbarInjections {
  bool corrupt_route    = false;  // D beat 发给错误的上游 link   -> XBAR_D_ROUTE
  bool tamper_a_payload = false;  // 改写下游 A 的 data/address    -> XBAR_A_PAYLOAD
  bool tamper_d_payload = false;  // 改写上游 D 的 denied/size     -> XBAR_D_PAYLOAD
  bool bad_source_map   = false;  // 错误公式映射下游 a_source     -> XBAR_A_SOURCE_MAP
  bool bad_source_unmap = false;  // 上游 d_source 未正确还原      -> XBAR_D_SOURCE_UNMAP
  bool drop_a           = false;  // 吞掉上游 A beat               -> XBAR_A_NO_DROP
  bool drop_d           = false;  // 吞掉下游 D beat               -> XBAR_D_NO_DROP
  bool duplicate_a      = false;  // 上游 A beat 转发两次          -> XBAR_A_NO_INVENT
  bool invent_d         = false;  // 凭空造上游 D 响应（延 2 拍）  -> XBAR_D_NO_INVENT
  bool stall_a_forever  = false;  // 下游空闲也持续拒 A            -> XBAR_A_STALL
  bool fast_forward_d   = false;  // 同周期伪造上游 D 响应         -> XBAR_LATENCY_MIN
  // ---- TL-C（追加到末尾；设计文档 2026-08-11 §7.3）----
  bool corrupt_b_route  = false;  // B beat 发给错误的上游 link   -> XBAR_B_ROUTE
  bool tamper_b_payload = false;  // 改写上游 B 的 param/address  -> XBAR_B_PAYLOAD
  bool drop_b           = false;  // 吞掉下游 B beat               -> XBAR_B_NO_DROP
  bool duplicate_b      = false;  // 上游 B beat 转发两次          -> XBAR_B_NO_INVENT
  bool bad_c_source_map = false;  // 错误公式映射下游 c_source     -> XBAR_C_SOURCE_MAP
  bool tamper_c_payload = false;  // 改写下游 C 的 data/address    -> XBAR_C_PAYLOAD
  bool drop_c           = false;  // 吞掉上游 C beat               -> XBAR_C_NO_DROP
  bool duplicate_c      = false;  // 上游 C beat 转发两次          -> XBAR_C_NO_INVENT
  bool drop_e           = false;  // 吞掉上游 E beat               -> XBAR_E_NO_DROP
  bool duplicate_e      = false;  // 上游 E beat 转发两次          -> XBAR_E_NO_INVENT
  bool tamper_e_sink    = false;  // 改写下游 e_sink               -> XBAR_E_PASSTHROUGH
};

// 信号级假 xbar。**不是** DUT，只用于 TlXbarChecker 的负向自检（StubXbarTb）。
//
// tick 契约：与真 xbar 相同的位置——master 之后、slave 之前。于是：
//   * 上游 A 是组合侧：master 已 tick，*a_valid 是本周期值，可当拍 fire()
//   * 下游 D 是寄存侧：slave 还没 tick，D.fire() 读到的是上周期值，
//     且 fire() 必须在改写 D.ready 之前调用（端口层约定，同 stub_master）
//   * 下游 A / 上游 D 是发送侧：tick 开头轮询 has_fired() + clear_fire()
//
// 默认（无注入）行为：寄存转发 A（T 接受、T+1 present 下游）、正确的
// 映射/反映射、被拒的 beat 保持 present 直到 fire——与真 xbar 的义务同构，
// 延迟形状也相同（上游 d_cycle == 上游 a_cycle + latency_n + 2）。
class TlStubXbar {
 public:
  TlStubXbar(const LinkParams& up, const LinkParams& down, uint32_t n_masters);

  InPort<ChanA>&  up_a(uint32_t i);
  OutPort<ChanD>& up_d(uint32_t i);
  OutPort<ChanB>& up_b(uint32_t i);
  InPort<ChanC>&  up_c(uint32_t i);
  InPort<ChanE>&  up_e(uint32_t i);

  OutPort<ChanA> A;  // 下游发 A
  InPort<ChanD>  D;  // 下游收 D
  InPort<ChanB>  B;  // 下游收 B（寄存侧，同 D）
  OutPort<ChanC> C;  // 下游发 C
  OutPort<ChanE> E;  // 下游发 E

  XbarInjections inj;  // 测试直接拨

  uint32_t n_masters() const { return n_; }
  void tick();

 private:
  uint32_t map_source(uint32_t link, uint32_t src) const {
    return (link << up_.o) | src;
  }
  uint32_t unmap_link(uint32_t down_source) const {
    return down_source >> up_.o;
  }
  uint32_t unmap_source(uint32_t down_source) const {
    return down_source & ((1u << up_.o) - 1u);
  }

  LinkParams up_, down_;
  uint32_t n_;
  // 构造时一次性定尺寸，绝不 resize（设计文档 §4.1 的悬空陷阱）。
  std::vector<InPort<ChanA>>  up_a_;
  std::vector<OutPort<ChanD>> up_d_;
  std::vector<OutPort<ChanB>> up_b_;
  std::vector<InPort<ChanC>>  up_c_;
  std::vector<InPort<ChanE>>  up_e_;

  struct UpBeat {
    uint32_t link;
    ChanA    sig;
  };
  static constexpr size_t kMaxQueue = 16;
  std::deque<UpBeat> a_q_;     // 已接受、待转发下游的上游 A
  bool a_presenting_ = false;  // A.valid 当前挂着 beat（等 has_fired）

  std::deque<ChanD> d_q_;      // 已从下游收下、待送上上游的 D
  std::vector<bool>  d_presenting_;
  std::vector<ChanD> d_sig_;

  // ---- TL-C ----
  std::deque<ChanB> b_q_;      // 已从下游收下、待送上上游的 B
  std::vector<bool>  b_presenting_;
  std::vector<ChanB> b_sig_;

  struct UpCBeat {
    uint32_t link;
    ChanC    sig;
  };
  std::deque<UpCBeat> c_q_;    // 已接受、待转发下游的上游 C
  bool c_presenting_ = false;

  struct UpEBeat {
    uint32_t link;
    ChanE    sig;
  };
  std::deque<UpEBeat> e_q_;    // 已接受、待转发下游的上游 E
  bool e_presenting_ = false;

  struct Fabricated {
    uint32_t link;
    ChanD    sig;
    uint64_t ready_cycle;
  };
  std::deque<Fabricated> fab_q_;  // invent_d 的延时伪造响应

  uint64_t cycle_ = 0;
};

}  // namespace tl
