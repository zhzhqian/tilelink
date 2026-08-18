#pragma once

#include <cstddef>
#include <cstdint>
#include <queue>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"
#include <unordered_map>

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
//
// ---- TL-C 追加：本类升级为 coherence manager（设计文档 §6.2）----
// 12. directory：per-line { per-master Perm(N/B/T), dirty, backing data }。
//     Probe 单播的 b_source 取自 directory 中该 holder 的 Acquire source
//     （重映射后值，设计文档 §4.1）。
// 13. §9.2 序列化四条：有 pending ProbeAck 不发 Grant；Grant 后未收 GrantAck
//     不发 Probe；有 pending GrantAck 不发 Probe；Probe 未收 ProbeAck 不再发
//     同 line Probe。per-line 状态机：Idle → ProbeSent → 收齐 ack → GrantSent
//     → 收 GrantAck → Idle。
// 14. 撞车收纳（§9.2 Figure 30，设计文档 §5.3）：不得因同 line 有在途 Acquire
//     事务而无限期拒收自愿 Release；必须接受被 Release 超越的 ProbeAck；
//     ReleaseData 的脏数据可用于回应原始 Acquire，但 Grant 仍须等齐 ProbeAck。
// 15. AcquirePerm 恒回 Grant（不得 GrantData）；ProbePerm 只应收 ProbeAck
//     （收到 ProbeAckData 是 master 违规，报违规归 monitor/checker，manager
//     不得崩）；denied 的 Grant：d_param 忽略、权限不变（§9.3.7）。
// 16. §9.4 隐式 cap：C 链路上的 Get/Put*/Atomic/Hint 先 Probe 再服务——Get 前
//     把脏持有者探到 B（脏数据回写后服务）；Put*/Atomic 前探到 N（设计文档
//     §2.3 的采纳项）。
// 17. C 通道按 opcode 分流 source（设计文档 §4.2）：ProbeAck{,Data} 的 source
//     echo 自 B，用于匹配在途 Probe；Release{,Data} 的 source 是 master 本地
//     新分配的，按新请求处理。两者数值可相撞（§6.4 允许），必须先按 opcode
//     分流再各自匹配。
// 18. **绝不能因非法 B/C/E 消息 assert**（取向同义务 11：接收侧不做过度防御，
//     交 monitor / checker 报违规）。

struct BChanReqList {
  uint64_t timeout;
  ChanB req;
};

struct DChanReqList {
  uint64_t timeout;
  ChanD req;
};

class TlSlave {
  struct InflyReq {
    InflyReq() {}
    bool valid;
    bool denied;
    uint32_t m_id;
    // uint64_t data;
    uint64_t addr;
    uint8_t size;
    mask_t mask;
    uint32_t source;
    uint8_t probe_masters;
    DataPermCtxPtr pte;
    Perm req_perm, next_perm;
    Cap probe_cap;

    OpB b_op;
    OpD d_op;
    CohProc state;
  };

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
  // TL-C 端口（level < C 时保持未 bind）。B：发送 Probe（寄存化生成，最早
  // 触发事件下一拍）；C：接收 ProbeAck{,Data} / Release{,Data}（组合侧接收，
  // 同 A）；E：接收 GrantAck（同 C）。
  OutPort<ChanB> B;
  InPort<ChanC> C;
  InPort<ChanE> E;
  InflyReq fly_req_;
  // 绕过协议直接读写内存，用于预置初值与结果核对。
  void poke(uint64_t addr, const uint8_t *src, size_t n);
  void peek(uint64_t addr, uint8_t *dst, size_t n) const;
  void a_chan_tick();
  void b_chan_tick();
  void c_chan_tick();
  void d_chan_tick();
  void e_chan_tick();

  void handle_a_chan_cmd(const ChanA &pkt);
  void handle_c_chan_cmd(const ChanC &pkt);
  void handle_e_chan_cmd(ChanE &pkt);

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

  bool handle_log_op(uint64_t op_a, uint64_t op_b, uint64_t &res, uint8_t mask,
                     uint32_t size, LogOp subop);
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
    switch (static_cast<AriOp>(op)) {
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
    switch (static_cast<LogOp>(op)) {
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
      return static_cast<T>(static_cast<UT>(op1) < static_cast<UT>(op2) ? op1
                                                                        : op2);
    case (AriOp::MAXU):
      return static_cast<T>(static_cast<UT>(op1) > static_cast<UT>(op2) ? op1
                                                                        : op2);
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
  std::queue<BChanReqList> b_req_q;
  std::queue<DChanReqList> d_req_q;
  uint32_t b_chan_source;
  std::unordered_map<uint64_t, DataPermCtxPtr> pt;
  source_ctr sc;

  std::unordered_map<uint64_t, uint8_t> directory;

  // 重映射公式（义务 9）。私有：testbench 侧的 checker 必须自己实现一份，
  // 不得调用这里——参考模型与 DUT 共用实现等于让被测者自己出考卷（设计文档
  // §6.1）。
  uint32_t map_source(uint32_t link_id, uint32_t up_source) const {
    return (link_id << p_.o) | up_source;
  }
  uint32_t unmap_link(uint32_t down_source) const {
    return down_source >> p_.o;
  }
  uint32_t unmap_source(uint32_t down_source) const {
    return down_source & ((1u << p_.o) - 1u);
  }
  bool satisfy_req_perm(Grow req, Perm cur, Perm &next, Cap &send);
  void make_probe_packets(DataPermContext &pte, Perm target,
                          std::vector<ChanB> &pkt_arr);

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 在途队列（FIFO）：{ChanD 预构造响应, ready_cycle}
  //   * 当前正在 present 的 D beat（被拒后需保持/重新 present）
  //   * TL-C：directory（义务 12）、per-line 事务状态机（义务 13）、
  //     在途 Probe 表 {sink-less：(重映射 source, address) -> 期望 ack 数}、
  //     在途 Grant 表 {d_sink -> line}（义务 13 的 GrantAck 等待）、
  //     sink 空闲池（值域 [0, 2^i)）、B 输出寄存（寄存化生成）、
  //     撞车收纳的 Release/ProbeAck 交错缓冲（义务 14）
};

} // namespace tl
