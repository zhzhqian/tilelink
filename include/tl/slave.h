#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <queue>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// TL-UL slave（模拟 cache）。
//
// ============================ tick 契约 ============================
// slave 处于"组合侧"，在 master.tick() 之后调用：
//   * 算 A.ready 时可组合依赖本周期的 *A.valid / *A.sig
//     （§4.1："It is acceptable for a receiver to drive ready in response to
//     valid"），也可依赖 *D.ready
//     （§4.1："A high priority ready may not combinationally depend on a low
//     priority ready" —— D 优先级高于 A，故此方向合法）
//   * 算 D.valid / D.sig 时可组合依赖本周期的 *A.valid，从而支持 latency_n == 0
//   * 检测 A 握手：本周期 *A.valid && 本周期算出的 A.ready（组合检测）
//
// ============================ 实现义务 ============================
// 1. latency_n：请求在周期 T 被接受，响应在周期 T+N 出现在 D 上。N=0 即同周期。
//
// 2. depth：可同时容纳的在途请求数，响应按 FIFO 顺序返回（本轮不做乱序）。
//    默认 1 时忙则拉低 A.ready —— §5.2 "Very slow arbiter (conforming)"：
//    因 D 优先级高于 A，slave 在有未答复 D 消息时无限期拒绝 A 请求是合规的。
//
// 3. 范围外地址返回 denied：
//      Get  -> AccessAckData{denied=1, corrupt=1}
//              §7.2.5："If d_denied is HIGH then d_corrupt must also be high."
//      Put* -> AccessAck{denied=1, corrupt=0}
//              Table 19 的 d_corrupt "Reserved, must be 0" 是无条件的
//    被拒操作不得改变内存内容（§4.4）。仍必须返回强制配对的 opcode 与 size，
//    不得以 AccessAck 替代 AccessAckData（§4.4 + Table 15）。
//
// 4. 响应必须回声 d_source = a_source 且 d_size = a_size（§6.4 / §7.2.4-5）。
//    d_param 恒 0，d_sink 为 don't-care。
//
// 5. 被拒的 D beat 必须最终重新 present
//    （§5 rule 2："Agents must eventually present all beats of a received
//    message"）。注意 §4.1 允许被拒后撤回或改 payload，但前进性要求该消息
//    最终仍要送达。
//
// 6. 响应必须在操作效果完成后才发出（§6.5："slaves only send a response
//    message once the effect of the operation is completed"）。

struct ReqList {
  uint64_t timeout;
  Txn req;
};
class TlSlave {
 public:
  // [base, base + bytes) 之外的地址一律 denied。base 与 bytes 须按 p.w 对齐。
  TlSlave(const LinkParams& p, uint64_t base, uint64_t bytes,
          uint32_t latency_n, uint32_t depth = 1);

  InPort<ChanA>  A;
  OutPort<ChanD> D;

  // 绕过协议直接读写内存，用于预置初值与结果核对。
  void poke(uint64_t addr, const uint8_t* src, size_t n);
  void peek(uint64_t addr, uint8_t* dst, size_t n) const;

  void tick();
  void handle_simple(Txn &req, Rsp &rsp);
  void read(uint64_t addr, uint64_t &data, uint8_t mask);
  void write(uint64_t addr, uint64_t data, uint8_t mask);

 private:
  LinkParams p_;
  uint64_t   base_;
  uint64_t   bytes_;
  uint32_t   latency_n_;
  uint32_t   depth_;
  uint64_t   cycle_ = 0;
  std::vector<uint8_t> mem_;
  std::queue<ReqList> a_req_q;
  

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 在途队列（FIFO）：{ChanD 预构造响应, ready_cycle}
  //   * 当前正在 present 的 D beat（被拒后需保持/重新 present）
};

}  // namespace tl
