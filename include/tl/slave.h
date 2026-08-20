#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <unordered_map>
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
//     实现上的含义：效果必须在 accept 时生效，**不能推迟到响应发出时**。
//     本实现的落点是 apply_a_op()（见 slave.cc 该函数头注：为什么这么做、以及
//     为什么当前测试集区分不出这两种做法）。
//     这里原来举的例子是「否则两条同地址 ADD 1 会都返回旧值 0」—— 那个例子不
//     成立（响应按在途队列队首出队，推迟到 present 也仍然是 FIFO 有序的），别
//     再拿它当判据。结论保留，理由见 apply_a_op()。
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

class TlSlave {
  struct InflyReq {
    InflyReq() {}
    InflyReq(uint64_t addr, mask_t mask, uint32_t source, DataPermCtxPtr pte)
        : valid(true), addr(addr), mask(mask), source(source), pte(pte) {}
    bool is_valid() { return valid; }

    // ---- Probe 轮次的三个判据（§9.2 序列化点，义务 13）----
    //
    // 两个集合缺一不可，它们回答的是不同的问题：
    //   probe_masters —— 已经 present 过 Probe 的 holder。**选目标**要减掉它。
    //   probe_acked   —— 已经收到 ProbeAck 的 holder。**判完成**要看它。
    //
    // 原来只有 probe_masters，而且只参与判完成、不参与选目标：选目标取的是
    // `clr_bit(directory, m_link)` 的最低位，而 directory 位要等 ProbeAck 才
    // 清，于是同一个 link 会被反复探 —— monitor 报 B_SOURCE_UNIQUE（两条未答
    // 复的 Probe 撞了同一个 b_source + b_address），coh checker 报
    // COH_PROBE_SERIAL。
    uint8_t probe_todo() const {
      auto need_probe =
          probe_self ? pte->directory : clr_bit(pte->directory, m_link);
      return static_cast<uint8_t>(need_probe &
                                  static_cast<uint8_t>(~probe_masters));
    }
    // 有 Probe 发出去还没收到 ProbeAck。每次只发一条，所以两个集合不等就说明
    // 差的那条还在路上（§9.2：同一 line 的第二条 Probe 必须等第一条的 ack）。
    bool probe_outstanding() const { return probe_masters != probe_acked; }
    bool is_probe_comp() const {
      return probe_todo() == 0 && !probe_outstanding();
    }

    // 下一个待 Probe 的 holder：probe_todo() 的最低位。
    //
    // 注意返回的是**位号**（可直接喂 map_source / set_bit），不是掩码。原来
    // 返回的是 `wait_master & ~(wait_master - 1)`，即掩码，却被 b_chan_tick()
    // 当 link_id 传给 map_source() —— link 2 会被算成 link 4。
    uint32_t probe_master() {
      const uint8_t todo = probe_todo();
      assert(todo != 0 && "probe_master() called with no holder left");
      const uint32_t probe_id = lowest_bit_index(todo);
      probe_masters = set_bit(probe_masters, probe_id);
      return probe_id;
    }
    // ProbeAck 到达：记 ack，并按**master 报告的权限**决定要不要清 directory。
    // 报 TtoB / BtoB 说明它还留着一份共享副本，位必须留着，否则下一个要 T 的
    // 请求不会去探它（INV-P1）。原来这里无条件 clr_bit，等于把 c_param 算出来
    // 的 new_p 丢掉。
    void probe_ack(uint32_t link, Perm reported) {
      probe_acked = set_bit(probe_acked, link);
      if (reported == Perm::N)
        pte->directory = clr_bit(pte->directory, link);
    }
    // 类内默认初值，理由同 master.h 的两个 InFlight 结构：TlSlave 一构造就有
    // 默认构造的 fly_release_，而 d_chan_tick() 第一行就读它的 .state；A 侧的
    // 条目现在是 emplace_back() 出来的，这些初值同时也是它的复位值，
    // handle_a_chan_cmd() 因此不必逐字段清零（漏清正是 probe_masters 那个
    // bug）。 UBSan 原话：
    //   slave.cc: runtime error: load of value 190, which is not a valid
    //   value for type 'bool'
    bool valid = false;
    bool probe_self = false;
    // 这里原来还有一个 `bool denied`：handle_a_chan_cmd() 每条事务把它置
    // false，然后没有任何一处读它。denied 的真正载体是 d_sig.denied，由
    // do_a_chan_op() 当场算（range_valid / atomic 合法性），不经过在途表。
    // 留着一个只写不读的同名字段，下一个人会以为它是权威副本。
    uint64_t ready_cycle = 0; // 这个字段也要初值：d_chan_tick() 会直接比它
    uint32_t m_link = 0;
    uint64_t data = 0;
    uint8_t param = 0;
    uint64_t addr = 0;
    uint8_t size = 0;
    mask_t mask = 0;
    uint32_t source = 0;
    // 与 DataPermContext::directory 同宽（uint8_t，本模型最多 8 个 master）：
    // 三个位图要能直接互相与/非，宽度不一致时 `~probe_masters` 会在 uint32_t
    // 上取反，高 24 位的 1 全是假的 holder。
    uint8_t probe_masters = 0;
    uint8_t probe_acked = 0;
    // 已算好的响应。义务 10 要求效果在 **accept** 时生效（否则两条同地址 ADD 1
    // 会都返回旧值），所以 payload 与内存副作用都在 accept 那拍一次做完，
    // 存在这里等 ready_cycle 到点再上线。需要 Probe 的事务推迟到探完再算。
    ChanD rsp;
    bool rsp_ready = false;
    DataPermCtxPtr pte;
    Perm req_perm = Perm::N, next_perm = Perm::N;
    Cap probe_cap = Cap::toN;
    OpA opa = OpA::Get;
    OpB opb = OpB::ProbeBlock;
    OpC opc = OpC::ProbeAck;
    OpD opd = OpD::AccessAck;
    ReqState state = ReqState::InChanA;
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
  //
  // `up_o` —— **上游**链路的 source 位宽，即义务 9 的重映射拆分点
  // （`down_source = (link_id << up.o) | up_source`）。0 = 与 `p.o` 同值。
  //
  // 为什么非得单独传：这里的 `p` 是**下游**参数，`p.o` 已经被加宽到
  // `up.o + ceil_log2(n_masters)`（下游 source 域必须装得下拼接结果，否则
  // 溢出），slave 无法从 `p.o` 单独推出拆分点。
  //
  // 传 `up.o` 而不传 `n_masters` 再去减：`down.o` 只要求 `>=` 那个下界
  // （见 xbar.h 义务 9 与 `TlXbar` 构造断言），fixture 允许显式配一个更宽的
  // 下游 source 域（`test/test_multi_master.cc:311` 就在配它）。用
  // `p.o - ceil_log2(n_masters)` 反推在那种配置下会算出错误的拆分点，而错法
  // 很隐蔽：位宽恰好时一切正常，加宽一位才开始错。
  //
  // 这不是「测试专用旋钮」：义务 12 的 per-master directory 与义务 17 的
  // Release/ProbeAck 分流都要求 manager 能判定两个不同 source 是否来自同一个
  // master，而那只能靠 source 高位——拆分点是 directory 位号的定义前提。
  //
  // 默认 0 让单 link 拓扑（`TlTb` / `StubTb` / 两个混合 fixture）保持原样：
  // 那里没有 xbar，上下游同一条链路，重映射退化成恒等。
  TlSlave(const LinkParams &p, uint64_t base, uint64_t bytes,
          uint32_t latency_n, uint32_t depth = 1, uint32_t up_o = 0);

  InPort<ChanA> A;
  OutPort<ChanD> D;
  // TL-C 端口（level < C 时保持未 bind）。B：发送 Probe（寄存化生成，最早
  // 触发事件下一拍）；C：接收 ProbeAck{,Data} / Release{,Data}（组合侧接收，
  // 同 A）；E：接收 GrantAck（同 C）。
  OutPort<ChanB> B;
  InPort<ChanC> C;
  InPort<ChanE> E;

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

  // ------------------------------------------------------------------
  // 以下全部是实现细节。
  //
  // 这条 private 线是刻意的：上面公开的东西恰好是 tb 真正用到的全部——五个
  // 端口、poke/peek、dump_mem、tick、kMinAtomicSize（scoreboard 读它当门槛）。
  // 曾经这条线在 `public:` 之后就没有了，于是内部状态机（fly_req_ /
  // fly_release_）、内存后门（read/write）和五个 *_chan_tick 全部敞开。
  //
  // 为什么这值得管：同一个仓库的 TlXbar 是反例——channel 模板私有 +
  // friend TlXbar，只暴露端口访问器。两个 DUT 的边界不一致，读代码的人得
  // 分别记住哪个能碰哪个不能。而一旦 tb 里出现一句 slave_->fly_req_.xxx，
  // 参考模型就和 DUT 内部状态耦上了，那正是本项目 tb/DUT 分工要禁止的事
  // （CLAUDE.md「参考模型与 DUT 共用实现等于让被测者自己出考卷」）。
  // ------------------------------------------------------------------
private:
  void a_chan_tick();
  void b_chan_tick();
  void c_chan_tick();
  void d_chan_tick();
  void e_chan_tick();

  void handle_a_chan_cmd(const ChanA &pkt);
  void handle_c_chan_cmd(const ChanC &pkt);

  void do_a_chan_op(InflyReq &req, ChanD &d_sig);
  void do_release(InflyReq &req, ChanD &d_sig);
  // 在 accept（或探完）那一拍一次算完响应 + 落内存副作用，见 InflyReq::rsp。
  void apply_a_op(InflyReq &req);
  // 本拍能不能再收一条 A 请求。
  bool can_accept() const;

  // 一对镜像：同一 (addr, mask) 下 write 之后 read 必须还原。addr 须为 beat
  // 起点，mask 是 byte lane 掩码（active_mask 的产物）。read 不改内存，标
  // const。
  void read(uint64_t addr, uint64_t &data, mask_t mask) const;
  void write(uint64_t addr, uint64_t data, mask_t mask);

  // denied 响应的 d_corrupt。判据是「这条响应带不带数据」，不是「请求是不是
  // Intent」：
  //   AccessAckData（Get / Atomic）—— §7.2.5 "If d_denied is HIGH then
  //     d_corrupt must also be high"，故 denied 时必须 1（义务 3 / 8）
  //   AccessAck（Put*）—— Table 19 的 d_corrupt "Reserved, must be 0" 是
  //     **无条件**的，denied 不是例外（义务 3）
  //   HintAck（Intent）—— Table 28 同样无条件为 0（义务 9）
  //   Grant / ReleaseAck —— 不带数据，同样 0
  //
  // 原来写的是 `req.opa != OpA::Intent`，于是 denied 的 PutFullData 也发
  // corrupt=1，被 monitor 报 D_CORRUPT_ACCESSACK。两种写法只在 Put 上分歧，
  // 而 Intent 恰好是唯一被单独想到的例外 —— 少想了一个。
  static bool denied_corrupt(OpD opcode) {
    return opcode == OpD::AccessAckData || opcode == OpD::GrantData;
  }

  // 参数是**字节数**，不是 a_size（log2）。原来这个参数叫 size，而它的两个
  // 调用点一个传 `1U << req.size`、一个传 `p_.w`，都是字节数——名字是唯一
  // 说错了的东西。本文件凡字节数一律叫 bytes。
  bool range_valid(uint64_t start, uint64_t bytes) const {
    return start >= base_ && (start + bytes) <= (base_ + bytes_);
  }

  // ArithmeticData / LogicalData 的唯一实现是 atomic_apply()（见下）。这两个
  // 只是把「窄宽按有符号还是无符号算」这一个差异定下来的一行 wrapper。
  //
  // 参数名是 bytes 而不是 size：传进来的是 `1u << a_size`（字节数），不是
  // a_size 本身（log2）。这个代码库里 size 一词两义，凡是字节数的地方一律
  // 改叫 bytes —— 单位混用不产生任何编译期诊断。
  bool handle_arith_op(uint64_t op_a, uint64_t op_b, uint64_t &res, mask_t mask,
                       uint32_t bytes, AriOp subop) {
    return atomic_apply<int32_t, int64_t>(op_a, op_b, res, mask, bytes, subop);
  }

  bool handle_log_op(uint64_t op_a, uint64_t op_b, uint64_t &res, mask_t mask,
                     uint32_t bytes, LogOp subop) {
    return atomic_apply<uint32_t, uint64_t>(op_a, op_b, res, mask, bytes,
                                            subop);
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

  // 两个 evaluate 是**重载**而非 ari_/log_ 两个名字：这样 atomic_apply() 里
  // 那一句 evaluate<Narrow>(a, b, subop) 由 subop 的类型自己分派到对应的操作
  // 码表，主体不必再传一个成员函数指针或多一个模板参数。
  template <class T> T evaluate(T op1, T op2, AriOp op) {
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

  template <class T> T evaluate(T op1, T op2, LogOp op) {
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

  // ArithmeticData 与 LogicalData 的共同主体。原本是两份逐行 90% 相同的
  // handle_arith_op / handle_log_op，差异只有两处：窄宽运算按有符号还是无符号
  // 做（MIN/MAX 要按 int32 比较，XOR/AND 不在乎），以及查哪张操作码表。前者
  // 由 Narrow/Wide 给出，后者由 evaluate() 的重载分派，于是主体只需一份。
  //
  // lane 约定（§4.5 + Table 22/24）：a_data 与 d_data 都按 active lane **就位**
  // 摆放，而运算在 2^a_size 字节的宽度上做。所以两个操作数都要先右移到 bit 0
  // 再算，算完移回原位。被它取代的 split_64 / merge_64 + 三重三元只对低半字
  // 正确 —— mask == 0xf0 时 op_a 取了高 32 位，op_b 却仍取低 32 位。
  //
  // 返回 false = 本 slave 不支持该组合（→ 调用方翻成 d_denied）。这是**实现
  // 能力边界**，不是协议约束：spec 对 atomic 的 a_size 没有下限，monitor 绝不
  // 能把窄 atomic 判成违规（同 kMinAtomicSize 的说明）。
  template <class Narrow, class Wide, class Op>
  bool atomic_apply(uint64_t op_a, uint64_t op_b, uint64_t &res, mask_t mask,
                    uint32_t bytes, Op subop) {
    // 支持的宽度：窄宽（Narrow）与整条总线。原来写死 `size != 4 && size != 8`，
    // 现在从 sizeof 与 p_.w 推出来，w 改了不用回来改这一行。
    if (bytes != sizeof(Narrow) && bytes != p_.w)
      return false;
    if (mask == 0)
      return false;
    // mask 必须恰好是 bytes 个连续位、按 bytes 自然对齐。原来写死
    // {0x0f, 0xf0, 0xff} 三个字面量，那正是 w == 8 时本条件的全部解。
    const uint32_t lane_off = lowest_bit_index(mask);
    if (lane_off % bytes != 0)
      return false;
    if (mask != static_cast<mask_t>(((1u << bytes) - 1u) << lane_off))
      return false;

    if (bytes == sizeof(Wide)) {
      res = static_cast<uint64_t>(evaluate<Wide>(
          static_cast<Wide>(op_a), static_cast<Wide>(op_b), subop));
      return true;
    }

    using UN = typename std::make_unsigned<Narrow>::type;
    const uint32_t shift = 8u * lane_off;
    const Narrow a = static_cast<Narrow>(op_a >> shift);
    const Narrow b = static_cast<Narrow>(op_b >> shift);
    const uint64_t r =
        static_cast<uint64_t>(static_cast<UN>(evaluate<Narrow>(a, b, subop)));
    const uint64_t lane = ((1ull << (8u * bytes)) - 1ull) << shift;
    res = (op_a & ~lane) | ((r << shift) & lane);
    return true;
  }

  LinkParams p_;
  uint64_t base_;
  uint64_t bytes_;
  uint32_t latency_n_;
  uint32_t depth_;
  // 上游 source 位宽 = p_.o - ceil_log2(n_masters)，即义务 9 的拆分点。
  // 构造时一次算好：三个 remap 函数在每条消息上都要用它。
  uint32_t up_o_;
  uint64_t cycle_ = 0;
  std::vector<uint8_t> mem_;
  // 默认成员初值而不是构造函数初始化列表：写在列表里必须排在 mem_ 之后（成员按
  // **声明**顺序初始化，与列表顺序无关），否则 -Wreorder。跟 cycle_ 同一形状。
  bool is_probing = false;

  // 在途请求（A 通道事务，按 accept 顺序）与在途自愿 Release。两者独立，因为
  // Release 是 master 主动发起的、可以和一条 Acquire 事务撞车（义务 14）。
  //
  // 原来 A 侧是**单个** InflyReq：答完一条才收下一条，于是构造函数存下来的
  // depth_ 没有任何一处读它（义务 2 整条是死的），链路被串行成每条
  // ~latency_n + 3 拍。响应按 FIFO 出队（义务 2 明示本轮不做乱序）。
  std::deque<InflyReq> fly_reqs_;
  InflyReq fly_release_;
  // 上一拍 D 上 present 的是 ReleaseAck 而不是 A 事务的响应。can_accept() 要用
  // 它区分「head 这一拍腾出位置」与「腾出位置的是 Release」；OutPort 没有读自身
  // signal 的访问器（那是 InPort 的 get_signal），所以记一个位。
  bool d_presenting_release_ = false;

  // per-line 权限 + 数据 + directory 位图。
  //
  // key 是 address_align() 之后的 beat 起点。**插入与查找必须用同一把钥匙** ——
  // 一处用对齐地址、一处用原始地址会让每次访问都 miss，于是每条请求新建一个
  // entry，directory 永远只记得最后一个 holder。
  std::unordered_map<uint64_t, DataPermCtxPtr> pt;

  // d_sink 空闲池，值域 [0, 2^i)（§6.4）。
  source_ctr sc;

  // 删掉的死成员，留一行说明避免再被加回来：
  //   * b_req_q / d_req_q（std::queue<BChanReqList/DChanReqList>）—— 零引用；
  //     配套的 BChanReqList / DChanReqList 两个结构一并删掉（名字叫 List 却
  //     只装一个元素 + 一个 timeout，而 timeout 现在是
  //     InflyReq::ready_cycle）。
  //   * b_chan_source —— 零引用。
  //   * std::unordered_map<uint64_t, uint8_t> directory —— 零引用，而且和真正
  //     在用的 DataPermContext::directory 撞名：grep "directory" 会同时命中
  //     一个死成员和一个活字段，是最难查的那种同名。

  // 重映射公式（义务 9）。私有：testbench 侧的 checker 必须自己实现一份，
  // 不得调用这里——参考模型与 DUT 共用实现等于让被测者自己出考卷（设计文档
  // §6.1）。
  //
  // 移位量是 `up_o_`（上游 source 位宽），**不是** `p_.o`。`p_` 是下游参数，
  // 它的 `o` 已经被加宽了 `ceil_log2(n_masters)` 位；拿它当拆分点会让 link 1
  // 被算成 link 0（N=2 时 `>> 5` 恒为 0），directory 位号与 Probe 的 b_source
  // 全错。单 link 下两者相等，所以这个 bug 只在 N >= 2 时暴露。
  uint32_t map_source(uint32_t link_id, uint32_t up_source) const {
    return (link_id << up_o_) | up_source;
  }
  uint32_t unmap_link(uint32_t down_source) const {
    return down_source >> up_o_;
  }
  uint32_t unmap_source(uint32_t down_source) const {
    return down_source & ((1u << up_o_) - 1u);
  }
  bool satisfy_req_perm(Grow req, Perm cur, Perm &next, Cap &send);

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
