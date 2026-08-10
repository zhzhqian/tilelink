#pragma once

#include <cstddef>
#include <cstdint>
#include <queue>
#include <vector>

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
//
// 7. ArithmeticData / LogicalData（in-range 且 size >= kMinAtomicSize）：
//      响应 AccessAckData{data = **旧值**, denied = 0, corrupt = 0}
//      内存写回运算结果，**只影响 active byte lane**
//      d_size = a_size、d_source = a_source、d_param = 0
//    运算宽度是 2^a_size 字节：1 字节 ADD 要模 256 回绕，MIN 要按 int8 比较。
//    拿 64 位比较代替窄宽比较是本轮最容易踩的 bug。
//
// 8. Atomic 的 denied 情形（size < kMinAtomicSize、或范围外地址）：
//      AccessAckData{denied = 1, corrupt = 1}（§7.2.5 + §4.4）
//      内存**逐字节不变**（§4.4："nor change its contents"）
//      **仍必须回声 d_size，不得降级成 AccessAck**（Table 15 的强制配对无
//      denied 例外）
//
// 9. Intent：
//      in-range  -> HintAck{denied = 0, corrupt = 0}，**什么都不做**
//                   （§8：hint "may always be safely ignored ... though the
//                   recipient must still send an acknowledgement message"）
//      范围外    -> HintAck{denied = 1, corrupt = 0}
//      两种情况下 d_corrupt 都必须为 0，**即使 denied = 1**（Table 28 无条件）
//      d_size = a_size（Table 28："2^n bytes were hinted about"）
//      内存**逐字节不变**（§8："they never modify the value of data"）
//
// 10. 同地址多在途操作必须串行化（§6.5："there are only three visible
// states"）。
//     实现上的含义：效果必须在 accept
//     时生效，**不能推迟到响应发出时**。否则两条 同地址 ADD 1 会都返回旧值
//     0、内存终值 1 而非 2。
//
// 11. **绝不能因「level == UL 却收到 UH opcode」而 assert。**
//     这个防御性断言会打死 StubMasterRealSlaveTb：该 fixture 的唯一用途就是让
//     stub master 往真 slave 上注入任意信号，包括 UL 链路上的 ArithmeticData ——
//     那种情况应当由 monitor 报 A_OPCODE，而不是让 slave 崩掉。assert 只加在
//     TlMaster::push()（主动发起侧），不加在接收侧。
//     这与「stub_master 手写 valid && ready 导致真 slave 被误判违反 §5 rule 2」
//     是同一类事故：接收侧的过度防御会把测试基础设施本身变成故障源。

struct ReqList {
  uint64_t timeout;
  Txn req;
};
class TlSlave {
public:
  // 低于此宽度的 atomic 一律 denied。
  //
  // 暴露成公开常量而非让测试写死 2：写死会让「调整这个门槛」变成一次跨文件的
  // 散弹式修改。注意这是**本 slave 实现**的能力边界，不是协议约束——spec 对
  // atomic 的 a_size 没有下限，故 monitor **绝不能**把 size < 2 的 atomic
  // 判成违规（详见 spec 文档 §6.3）。
  static constexpr uint8_t kMinAtomicSize = 2;

  // [base, base + bytes) 之外的地址一律 denied。base 与 bytes 须按 p.w 对齐。
  TlSlave(const LinkParams &p, uint64_t base, uint64_t bytes,
          uint32_t latency_n, uint32_t depth = 1);

  InPort<ChanA> A;
  OutPort<ChanD> D;

  // 绕过协议直接读写内存，用于预置初值与结果核对。
  void poke(uint64_t addr, const uint8_t *src, size_t n);
  void peek(uint64_t addr, uint8_t *dst, size_t n) const;

  // 调试辅助：把 [addr, addr + n) 覆盖到的 beat 按行打印到 stderr。
  // const 且无副作用，不改变任何协议行为，所以不算「测试专用旋钮」——
  // 但**调用它的语句不要提交**，理由同被它取代的那 8 处 printf：
  // 本项目的失败报告（波形、按字节 diff）是刻意设计的，裸输出会把它们埋掉。
  //
  // 两个设计取向，与本仓库别处刻意相反：
  //   * 区间外的字节印成 "--" 而**不 assert**。别处选择响亮崩掉是为了消灭静默
  //     假绿，而这里是 debug 工具——你恰恰在东西已经不对时才会调它，且很可能
  //     就是想看一个怀疑越界的地址。崩掉等于没有工具，印 "--" 则既不编造数值
  //     也不阻断调试。
  //   * 每行末尾附 little-endian 组装出的 data_t，可直接与波形里的 a_data /
  //     d_data 逐位对比；含区间外字节的行不给这个数值，不拿 0 冒充真实内容。
  void dump_mem(uint64_t addr, size_t n, const char *tag = nullptr) const;

  void tick();
  void handle_a_chan_req(Txn &req, Rsp &rsp);
  void read(uint64_t addr, uint64_t &data, uint8_t mask);
  void write(uint64_t addr, uint64_t data, uint8_t mask);
  void arithmetic_data(uint64_t data, uint32_t size, uint32_t op);
  void arithmetic_data32(uint32_t data, uint32_t op);
  void do_a_chan_req(Txn &req, Rsp &rsp);
  bool range_valid(uint64_t start, uint64_t size) {
    return start >= base_ && (start + size) <= (base_ + bytes_);
  }
  bool handle_arith_op(uint64_t op_a, uint64_t op_b, uint64_t &res,
                       uint8_t mask, uint32_t size, AriOp subop);

  bool handle_log_op(uint64_t op_a, uint64_t op_b, uint64_t &res,
                     uint8_t mask, uint32_t size,  LogOp subop);
  void fill_rsp_ack(Rsp &rsp, OpA op) {
    switch (op) {
    case OpA::Get:
    case OpA::ArithmeticData:
    case OpA::LogicalData:
      rsp.opcode = OpD::AccessAckData;
      rsp.corrupt = rsp.denied;
      break;
    case OpA::PutFullData:
    case OpA::PutPartialData:
      rsp.opcode = OpD::AccessAck;
      break;
    case OpA::Intent:
      rsp.opcode = OpD::HintAck;
      break;
    default:
      rsp.opcode = OpD::AccessAck;
    }
  }
  bool is_arith_op_valid(uint8_t op) {
    switch(static_cast<AriOp>(op)) {
      case AriOp::MIN:
      case AriOp::MAX:
      case AriOp::MINU:
      case AriOp::MAXU:
      case AriOp::ADD:
        return true;
      default:
        return false;
    }
  }

  bool is_logic_op_valid(uint8_t op) {
    switch(static_cast<LogOp>(op)) {
      case LogOp::XOR:
      case LogOp::OR:
      case LogOp::AND:
      case LogOp::SWAP:
        return true;
      default:
        return false;
    }
  }

  template <class T> T ari_evaluate(T op1, T op2, AriOp op) {
    using UT = typename std::make_unsigned<T>::type;
    switch (op) {
    case (AriOp::MIN):
      return static_cast<T>(op1 < op2 ? op1 : op2);
    case (AriOp::MAX):
      return static_cast<T>(op1 > op2 ? op1 : op2);
    case (AriOp::MINU):
      return static_cast<T>(static_cast<UT>(op1) < static_cast<UT>(op2) ? op1 : op2);
    case (AriOp::MAXU):
      return static_cast<T>(static_cast<UT>(op1) > static_cast<UT>(op2) ? op1 : op2);
    case (AriOp::ADD):
      return static_cast<T>(op1 + op2);
    default:
      return 0;
    }
  }

  template <class T> T log_evaluate(T op1, T op2, LogOp op) {
    switch (op) {
    case (LogOp::XOR):
      return static_cast<T>(op1 ^ op2);
    case (LogOp::OR):
      return static_cast<T>(op1 | op2);
    case (LogOp::AND):
      return static_cast<T>(op1 & op2);
    case (LogOp::SWAP):
      return static_cast<T>(op2);
    default:
      return 0;
    }
  }

private:
  LinkParams p_;
  uint64_t base_;
  uint64_t bytes_;
  uint32_t latency_n_;
  uint32_t depth_;
  uint64_t cycle_ = 0;
  std::vector<uint8_t> mem_;
  std::queue<ReqList> a_req_q;

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 在途队列（FIFO）：{ChanD 预构造响应, ready_cycle}
  //   * 当前正在 present 的 D beat（被拒后需保持/重新 present）
};

} // namespace tl
