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
    // 只有默认构造。原来还有一个 `(addr, mask, source, pte)` 的四参构造函数，
    // 全仓零调用（建条目的唯一路径是 handle_a_chan_cmd() 的无参
    // emplace_back()），而它的参数顺序与 master 侧同族结构**恰好相反**
    // （那边是 addr, source, mask）—— 两个纯整数位置互换，写反不产生任何诊断。
    // 留一个死的、顺序还相反的构造函数，等于给下一个人埋一颗雷。
    InflyReq() {}
    // const：少了它，任何想 const 的 TlSlave 成员函数都读不到在途表 ——
    // can_accept() const 只能绕开这个访问器去直接查 r.state。master 侧两个同名
    // 函数一直是 const。
    bool is_valid() const { return valid; }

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
    // 这里原来还有一个 `OpC opc`：handle_c_chan_cmd() 曾经给它赋值，而 A 事务
    // 这份从来没有任何一处读（读点只有 do_release()，它拿的是 fly_release_
    // 那份）。赋值先被删掉，字段随这次拆分一起删——A 事务不发 C 通道消息，
    // 它没有 c_opcode 可言。
    OpD opd = OpD::AccessAck;
    ReqState state = ReqState::InChanA;
  };

  // 在途自愿 Release（义务 14 / 17）。
  //
  // 从 InflyReq 里拆出来的：那个结构同时扛着 A 事务与 Release 两个角色，而
  // Release 用不到它二十多个字段里的十三个（probe_masters / probe_acked /
  // probe_self / probe_cap / req_perm / next_perm / rsp / rsp_ready / opa /
  // opb / mask / data / param）。代价不只是浪费：probe_todo() / probe_ack() /
  // is_probe_comp() 三个成员函数会解引用 pte，而自愿 Release 可以在完全没有
  // 在途 A 事务时到来 —— 对 fly_release_ 调用它们是空指针解引用，唯一挡住这
  // 件事的是「今天没人这么调」。拆开之后类型系统挡住它。
  //
  // 没有 state 字段：Release 只有「在途」与「退休」两态，`valid` 已经表达完。
  // 原来同时维护 valid 与 state == InChanD 两个位，两处读写永远成对出现
  // （handle_c_chan_cmd 置、d_chan_tick 清），是同一个真相的两份拷贝。
  //
  // 没有 opd 字段：Release{,Data} 的强制响应只有 ReleaseAck 一种（Table 43），
  // do_release() 直接写常量，不留一个只能取一个值的字段。
  struct InflyRelease {
    bool is_valid() const { return valid; }
    void invalidate() { valid = false; }
    bool valid = false;
    // 最早可发的周期（accept + latency_n）。语义同 InflyReq::ready_cycle。
    uint64_t ready_cycle = 0;
    // 发起方 link 与它的**上游** source（拆分后的两半）：d_source 要用
    // map_source() 拼回去，directory 位号用 link。
    uint32_t m_link = 0;
    uint32_t source = 0;
    uint8_t size = 0;
    // 对齐后的 line 起点（回写地址）。
    uint64_t addr = 0;
    // Release 还是 ReleaseData —— do_release() 靠它决定要不要落脏数据。
    OpC opc = OpC::Release;
    DataPermCtxPtr pte;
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
  // 曾经这条线在 `public:` 之后就没有了，于是内部状态机（fly_reqs_ /
  // fly_release_）、内存后门（read/write）和五个 *_chan_tick 全部敞开。
  //
  // 为什么这值得管：同一个仓库的 TlXbar 是反例——channel 模板私有 +
  // friend TlXbar，只暴露端口访问器。两个 DUT 的边界不一致，读代码的人得
  // 分别记住哪个能碰哪个不能。而一旦 tb 里出现一句 slave_->fly_reqs_.front()，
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
  // 注意两个 do_* 的 d_sig 别名契约相反，签名看不出来：本函数拿的是 D 端口的
  // 常驻信号（D.signal()），所以「每个字段都要驱动」对它是必需的；
  // do_a_chan_op() 拿的是 req.rsp，那是 emplace_back() 新建的、字段全有默认初值。
  void do_release(InflyRelease &req, ChanD &d_sig);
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
    // 先查回绕。`start + bytes` 在 start 接近 2^64 时绕回一个小值，于是一个
    // 明显在区间外的地址会被判成**合法**，然后 read() / write() 拿着它去索引
    // mem_ —— 那两个函数自己的 assert 会拦住（本仓库刻意的响亮失败），但诊断
    // 指向的是 read()，真正的错在这里。a_address 来自线上、tb 可以注入任意值，
    // 所以这不是"理论上的"输入。
    if (start + bytes < start)
      return false;
    return start >= base_ && (start + bytes) <= (base_ + bytes_);
  }

  // atomic 的两个运算宽度。取了别名而不是在下面两个 wrapper 里写死 int32_t /
  // int64_t，是为了让 kMinAtomicSize 能和它们钉在一起（见紧接着的
  // static_assert）—— 那个公开常量是 scoreboard 的判据，而 DUT 真正执行的门槛
  // 是 sizeof(Narrow)。两个数字分开写，改一个忘了另一个就是**参考模型比 DUT
  // 宽松**，最坏方向的静默假绿：scoreboard 期望成功，slave 回 denied。
  //
  // 有符号/无符号的差别是本质的：MIN/MAX 要按 int32 比较，XOR/AND 不在乎。
  using ArithNarrow = int32_t;
  using ArithWide = int64_t;
  using LogicNarrow = uint32_t;
  using LogicWide = uint64_t;
  static_assert(sizeof(ArithNarrow) == sizeof(LogicNarrow),
                "两族 atomic 的窄宽必须一致，否则 kMinAtomicSize 说不清是哪个");
  static_assert((1u << kMinAtomicSize) == sizeof(ArithNarrow),
                "kMinAtomicSize 必须等于 log2(窄宽字节数)：它是 scoreboard 的"
                "判据，而 atomic_apply() 的实际门槛是 sizeof(Narrow)");

  // ArithmeticData / LogicalData 的唯一实现是 atomic_apply()（见下）。这两个
  // 只是把「窄宽按有符号还是无符号算」这一个差异定下来的一行 wrapper。
  //
  // 参数名是 bytes 而不是 size：传进来的是 `1u << a_size`（字节数），不是
  // a_size 本身（log2）。这个代码库里 size 一词两义，凡是字节数的地方一律
  // 改叫 bytes —— 单位混用不产生任何编译期诊断。
  bool handle_arith_op(uint64_t op_a, uint64_t op_b, uint64_t &res, mask_t mask,
                       uint32_t bytes, AriOp subop) {
    return atomic_apply<ArithNarrow, ArithWide>(op_a, op_b, res, mask, bytes,
                                                subop);
  }

  bool handle_log_op(uint64_t op_a, uint64_t op_b, uint64_t &res, mask_t mask,
                     uint32_t bytes, LogOp subop) {
    return atomic_apply<LogicNarrow, LogicWide>(op_a, op_b, res, mask, bytes,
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
    // 比 Narrow 还窄的操作数一律 denied。**这一条不是冗余**：上面那个判据在
    // `bytes == p_.w` 这一支上会放过任何等于总线宽的宽度，于是 p_.w <= 2 时
    // 一条 2 字节的 ADD 能通过，然后落到下面的窄路径上用 int32_t 去算 ——
    // 把邻居两个字节一起算进 MIN/MAX 的比较里，结果错得毫无诊断。
    //
    // 选 return false（→ 调用方翻成 d_denied）而不是 assert(p_.w >= 4)：
    // denied 是一个**合法的协议响应**，而 w == 2 的链路跑 UL 流量完全正常，
    // 没有理由让 TlSlave 的构造函数拒绝一个只是不支持 atomic 的配置。这与
    // 本函数返回值的既有语义一致 —— 返回 false 表示"本 slave 不支持该组合"，
    // 是实现能力边界而非协议约束。
    if (bytes < sizeof(Narrow))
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
  // 已经 present 过一条 Probe、还在等它的 ProbeAck ⟹ 本拍不得再探下一个 holder
  // （§9.2 序列化点）。名字与 MasterRelease::awaiting_ack 同构：那个字段编码的
  // 是同一件事（已上线、在等 ack）。
  //
  // 和 InflyReq::probe_outstanding() 有一处不重合，这是它存在的理由：本标志在
  // handle_c_chan_cmd() 里清在 `fly_reqs_.empty()` 守卫**之前**，所以一条没有
  // 对应 Probe 的无主 ProbeAck（对侧违规，由 monitor 的 C_ECHO_PROBE 报，接收侧
  // 不崩）也能把它解开，不会把 B 通道永久卡死。
  //
  // 默认成员初值而不是构造函数初始化列表：写在列表里必须排在 mem_ 之后（成员按
  // **声明**顺序初始化，与列表顺序无关），否则 -Wreorder。跟 cycle_ 同一形状。
  bool awaiting_probe_ack_ = false;

  // 在途请求（A 通道事务，按 accept 顺序）与在途自愿 Release。两者独立，因为
  // Release 是 master 主动发起的、可以和一条 Acquire 事务撞车（义务 14）。
  //
  // 原来 A 侧是**单个** InflyReq：答完一条才收下一条，于是构造函数存下来的
  // depth_ 没有任何一处读它（义务 2 整条是死的），链路被串行成每条
  // ~latency_n + 3 拍。响应按 FIFO 出队（义务 2 明示本轮不做乱序）。
  std::deque<InflyReq> fly_reqs_;
  InflyRelease fly_release_;
  // 上一拍 D 上 present 的是 ReleaseAck 而不是 A 事务的响应。can_accept() 要用
  // 它区分「head 这一拍腾出位置」与「腾出位置的是 Release」；OutPort 没有读自身
  // signal 的访问器（那是 InPort 的 get_signal），所以记一个位。
  bool d_presenting_release_ = false;

  // per-line 权限 + 数据 + directory 位图。
  //
  // key 是 address_align() 之后的 beat 起点。**插入与查找必须用同一把钥匙** ——
  // 一处用对齐地址、一处用原始地址会让每次访问都 miss，于是每条请求新建一个
  // entry，directory 永远只记得最后一个 holder。
  std::unordered_map<uint64_t, DataPermCtxPtr> pt_;

  // d_sink 空闲池，值域 [0, 2^i)（§6.4）。
  IdPool sink_pool_;

  // 删掉的死成员，留一行说明避免再被加回来：
  //   * b_req_q / d_req_q（std::queue<BChanReqList/DChanReqList>）—— 零引用；
  //     配套的 BChanReqList / DChanReqList 两个结构一并删掉（名字叫 List 却
  //     只装一个元素 + 一个 timeout，而 timeout 现在是
  //     InflyReq::ready_cycle）。
  //   * b_chan_source —— 零引用。
  //   * std::unordered_map<uint64_t, uint8_t> directory —— 零引用，而且和真正
  //     在用的 DataPermContext::directory 撞名：grep "directory" 会同时命中
  //     一个死成员和一个活字段，是最难查的那种同名。
  //   * InflyReq::opc —— A 事务这份零读，随 InflyRelease 的拆分一起删（见该
  //     结构头注）。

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
  // 一条 Acquire/隐式请求要怎么服务：要不要先 Probe、探到什么权限、manager
  // 自己那份权限服务后取什么值。
  //
  // 三个字段一次返回，而不是「bool 返回值 + 两个出参」。原来的签名是
  //   bool satisfy_req_perm(Grow req, Perm cur, Perm &next, Cap &send);
  // 调用点必须写 `auto need_probe = !satisfy_req_perm(...)` —— 一个名为"满足
  // 请求权限"的函数，返回值要取反才有意义，另外两个结果藏在参数里，读的人得
  // 先进函数体才知道哪个是输入哪个是输出。
  //
  // 三个字段类型互不相同（bool / Perm / Cap），所以位置聚合初始化写反会**编译
  // 不过**，不是本仓库最怕的静默出错——这也是这里敢用聚合初始化的前提。
  struct PermPlan {
    bool need_probe;
    Perm next; // manager 自己对这条 line 的权限（T = 无人持有 / B = 有共享者）
    Cap cap;   // 要把 holder 探到什么权限
  };
  static PermPlan plan_perm(Grow req, Perm cur);

  // a_opcode 决定的四个固定属性 —— 「这条请求要回什么 opcode、要用哪种 Probe、
  // 折算成哪个 Grow、要不要连请求方自己一起探」。
  //
  // 抽成纯函数（形状同 plan_perm）的两个收益：
  //   * handle_a_chan_cmd() 里那个 20 行的 switch 原来同时在做三件事——查这张
  //     表、往在途条目里写字段、算权限计划。分开之后每件事各有一个名字。
  //   * 这张表现在**可以被单测直接打**。它此前只能靠整条链路间接验证，而
  //     AcquireBlock 那一支的 Grant / GrantData 三目曾经是反的，只有断言
  //     opcode 的那几条用例报红（断言 data 的照样绿）。
  //
  // 四个字段都有默认初值，而且默认值必须**恰好等于** switch 一支都不走时的取值
  // ——a_opcode 来自线上，tb 可以注入任意值（义务 11 明令接收侧不得为此
  // assert），那时这些默认值就是实际生效的配置。
  struct OpPlan {
    OpD opd = OpD::AccessAck;
    OpB opb = OpB::ProbeBlock; // 拿回数据总是合规的（Table 36/37）
    Grow grow = Grow::NtoB;
    bool probe_self = false; // 隐式 cap：连请求方自己也要探（义务 16）
  };
  static OpPlan plan_op(OpA opcode, uint8_t param);

  // 重映射后的 down_source 拆成两半。
  //
  // unmap_link() 与 unmap_source() 永远成对调用（原来两个调用点都是紧挨着的
  // 两行），而 `link` 与 `source` 同为 uint32_t —— 两行写反不产生任何诊断，
  // 后果是 directory 位号与 Probe 的 b_source 全错。合成一个函数并不消灭这个
  // 危险，而是把它**收进这三行**：全仓只剩一处需要盯"哪一半是哪一半"，而且
  // 那一处是按名赋值的。顺带把 up_o_ 的使用点从 3 处降到 1 处。
  struct SourceHalves {
    uint32_t link = 0;
    uint32_t source = 0; // 上游 source（拆分点是 up_o_，不是 p_.o）
  };
  SourceHalves split_source(uint32_t down_source) const;

  // 建一条在途 A 事务。**只做构造**：单一出口、不碰任何成员状态（除了读
  // cycle_ / latency_n_ / up_o_），所有决策都由调用方以 OpPlan / PermPlan 的
  // 形式传进来。
  //
  // 逐字段赋值本身没有消失，但被关进了一个名字就叫"建条目"的函数里，于是
  // handle_a_chan_cmd() 的主体塌成四步：定 pte → 查表 → 定权限计划 → 建条目。
  // 「某个字段忘了写」这类 bug 也从"读整个 accept 路径"变成"读这一个函数"。
  //
  // 返回值而非出参：出参版本没法保证"每条路径都给了值"，而这正是 probe_cap 与
  // probe_masters 两个 bug 的形状。
  InflyReq make_req(const ChanA &pkt, const DataPermCtxPtr &pte,
                    const OpPlan &op, const PermPlan &perm) const;
};

} // namespace tl
