#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <queue>
#include <unordered_map>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

#include <memory>

namespace tl {

// TL-UL master（模拟 CPU）。
//
// ============================ tick 契约 ============================
// 顶层每周期严格按 master.tick() -> slave.tick() -> monitor.sample()
// 的顺序调用。 master 处于"寄存侧"：
//   * 算 A.valid / A.sig 时只许读自身状态，不得读 *A.ready 或 *D.valid
//     （§4.1："there must be no combinational path from ready to valid"）
//   * 算 D.ready 时只许读自身状态（D 缓冲余量）
//   * tick() 开头检测 D 握手：此时 D.ready 与 *D.valid 都还是上周期的值，
//     两者同真即上周期握手成立，应把 *D.sig 收进输入缓冲
//   * 判断上周期 A 是否被接受：读 tick() 开头的 *A.ready（此时仍为上周期值）
//
// ============================ 实现义务 ============================
// 1. source 自行分配。从 [0, 2^o) 池取空闲 ID。响应被接受的那一周期还不能放回，
//    下一周期才可复用 —— §6.4："An identifier is said to be outstanding if a
//    request using the identifier has not yet been answered, including the
//    cycle on which the response is received by the original sender."
//
// 2. Get / PutFullData 的 mask 自行计算为 active_mask(p, address, size)。
//    §4.5 中它被 size + address 完全决定，没有自由度。Txn::mask 只在
//    PutPartialData 时读取。
//
// 3. 必须有至少一级 D 输入缓冲（skid buffer）。slave 可能在与请求同一周期完成
//    D 握手（§4.2 明示零延迟 slave 合规），而 master 要到下一个 tick()
//    才看得到。 §4.2（p.22）："either proactively deal with the possibility of
//    a concurrent response, or place a buffer on the receiving input port to
//    absorb it."
//
// 4. D.ready 只能由缓冲余量决定，绝不能因 A.valid 为高而拉低。
//    §4.2（p.21）点名这是死锁源。
//
// 5. 不得无限期拉低 D.ready。§5 rule 3 的豁免要求"有更高优先级消息在途"，而
//    TL-UL 中 master 的 D 接收侧没有更高优先级通道（E 仅 TL-C 存在），
//    故必须无条件最终接受。
//
// 6. Rsp 的三个周期字段含义不同，不可混用：
//      a_cycle      = A 握手成立的周期
//      d_cycle      = D 握手成立的周期（线上事件，= a_cycle + slave 延迟 N）
//      retire_cycle = 本条被放入 done() 的周期（= d_cycle + 1，恒差 1 拍，
//                     来自 D 寄存输入，与 N 无关）
//
// 7. Atomic（ArithmeticData / LogicalData）：
//    * a_param 由 Txn::param 透传
//    * a_mask 自行计算为 active_mask(p, address, size) ——
//    **精确相等，不是子集**。
//      Table 22/24 要求 a_size / a_address / a_mask "correspond with one
//      another" 且 HIGH 位 "naturally aligned and contiguous"；a_size
//      又被定义为操作数宽度， 故在 size 与 address 给定时唯一满足的 mask 就是
//      active_mask。
//    * a_data 为操作数
//
// 8. Intent：
//    * a_mask 同样为 active_mask(p, address, size)
//    * a_corrupt **必须为 0**（Table 26 "Reserved; must be 0"）
//    * a_data 是 don't-care（Table 26 "Ignored; can be any value"），但建议驱动
//    0
//      使波形可复现
//
// 9. level == Level::UL 时 push() 一个 UH opcode（2 / 3 / 5）必须 assert 崩掉。
//    依据与 active_mask 对越界 size 的处理一致：静默发出去会被 monitor 报成
//    A_OPCODE 违规，看起来像 monitor 或 slave 的锅，而真正的错误在调用方。
//
// ---- TL-C 追加（设计文档 2026-08-11-tl-c-design.md §6.1）----
// 10. 权限表：per-line 持有 {N, B, T} + 脏位 + line 数据。Get 类访问要求 >= B；
//     Put/Atomic 要求 T（Table 29）。权限不足时先 Acquire 升级。
// 11. Acquire：Grow 参数必须大于当前权限（对 N 发 NtoB 以外的降级/平级请求是
//     非法的）。同 line 已有在途 Acquire 未收 Grant 时不得再发（§9.2 Acquire
//     条； 本项目钉死：每 master 每 line 至多一个在途 Acquire，是实现边界不是
//     spec 要求）。
// 12. Probe 响应：收到 ProbeBlock/ProbePerm 后按 Cap
// 参数收缩权限。两个交错规则：
//       * 有在途自愿 Release（未收 ReleaseAck）时，ProbeAck 推迟到 ReleaseAck
//         之后（§9.2 Release 条，Figure 30）；
//       * 有在途 Acquire（pending Grant）时**仍必须**响应 Probe
//         （§9.2 Figure 29 step 3）。
//     ProbeAck param 报实际迁移（Prune/Report）；脏且被要求到 B/N 时发
//     ProbeAckData。ProbeAck 最早在 Probe fire() 的下一拍 present（设计文档
//     §3.3 寄存化规则，实现边界）。
// 13. GrantAck：收到 Grant{,Data} 后有限拍内回 GrantAck，e_sink = d_sink
//     （denied 的 Grant 也要回；denied 时权限不变，§9.3.7）。GrantAck 最早
//     在 Grant 握手的下一拍 present（同上的寄存化规则）。
// 14. 自愿 Release：param（Prune/Report）与实际迁移一致；发出后到收到
//     ReleaseAck 前，不得对同 line 发 Acquire、再发 Release、回 ProbeAck
//     （§9.2 Release 条）。
// 15. B 接收不得无限期推迟（§5 rule 3ii）：master 在 B 上是 receiver，比它
//     优先级高的通道上没有可用来豁免的在途消息形态。
// 16. level < Level::C 时 push() 一个 C opcode（6 / 7）必须 assert 崩掉
//     （取向同义务 9：assert 只加在主动发起侧）。

class TlMaster {
  struct MasterInFlightReq {

    MasterInFlightReq(){};
    MasterInFlightReq(uint64_t addr, uint32_t source, mask_t mask, uint8_t size,
                      uint32_t tx_index, DataPermCtxPtr pte)
        : valid(true), source(source), addr(addr), mask(mask), size(size),
          tx_index(tx_index), pte(pte) {}
    void invalidate() { valid = false; }
    bool is_valid() const { return valid; }
    void set_a_fire_cycle(uint64_t cycle) { a_cycle = cycle; }
    void set_d_fire_cycle(uint64_t cycle) { d_cycle = cycle; }
    void next_state() {
      switch (state) {
      case ReqState::InChanA:
        state = ReqState::InChanD;
        break;
      case ReqState::InChanB:
        state = ReqState::InChanC;
        break;
      case ReqState::InChanC:
        /* a master request in channel C is the last state */
        state = ReqState::InChanA;
        break;
      case ReqState::InChanD:
        if (opa == OpA::AcquireBlock || opa == OpA::AcquirePerm)
          state = ReqState::InChanE;
        else
          state = ReqState::InChanA;
        break;
      case ReqState::InChanE:
        state = ReqState::InChanA;
        break;
      }
    }
    // 全部给类内默认初值。`MasterInFlightReq(){}` 之前什么都不初始化，而当年
    // TlMaster 一构造就有一个默认构造的在途条目，于是 idle() 第一次被调用
    // 就在读未初始化的 bool —— UBSan 原话：
    //   master.h: runtime error: load of value 190, which is not a valid
    //   value for type 'bool'
    // 静默读垃圾正是本仓库其他地方用 assert 拼命消灭的失败模式，没有理由在
    // 状态结构上开例外。
    bool valid = false;
    uint64_t a_cycle = 0, b_cycle = 0, c_cycle = 0, d_cycle = 0, e_cycle = 0;
    uint32_t source = 0;
    uint64_t addr = 0;
    mask_t mask = 0;
    uint8_t size = 0;
    uint64_t data = 0;
    uint32_t tx_index = 0;
    // 与 ChanD::sink / ChanE::sink 同宽（uint32_t）。原来是 uint8_t —— e_sink
    // 的全部职责就是把 d_sink 原样回声（§6.4 / Table 40），一个只做回声的字段
    // 却比线上窄，i > 8 时会静默截断成另一个在途 Grant 的 sink。
    uint32_t e_sink = 0;
    DataPermCtxPtr pte;
    OpA opa = OpA::Get;
    OpB opb = OpB::ProbeBlock;
    OpC opc = OpC::ProbeAck;
    OpD opd = OpD::AccessAck;
    ReqState state = ReqState::InChanA;
  };

  struct MasterInFlightProbe {

    MasterInFlightProbe() {}
    MasterInFlightProbe(uint64_t addr, uint32_t source, mask_t mask,
                        uint8_t size, DataPermCtxPtr pte)
        : valid(true), source(source), addr(addr), mask(mask), size(size),
          pte(pte) {}
    void invalidate() { valid = false; }
    bool is_valid() const { return valid; }
    bool valid = false; // 同上：未初始化的 valid 被 is_valid() 直接读
    uint64_t a_cycle = 0, b_cycle = 0, c_cycle = 0, d_cycle = 0, e_cycle = 0;
    uint32_t source = 0;
    uint64_t addr = 0;
    mask_t mask = 0;
    Perm ask_perm = Perm::N;
    uint8_t size = 0;
    uint64_t data = 0;
    DataPermCtxPtr pte;
    OpB opb = OpB::ProbeBlock;
    OpC opc = OpC::ProbeAck;
  };

  // 在途自愿 Release（义务 14）。独立于 fly_reqs_ / fly_prob_req_：它的 source
  // 是 master 本地新分配的（义务 17 的 Release 那一半），响应是 D 上的
  // ReleaseAck，与 A 事务共用 D 通道但不共用在途表。
  //
  // 两个 bool 而不是一个状态枚举：valid 是「这条驱逐还没走完」，awaiting_ack 是
  // 「已经上线、在等 ReleaseAck」。c_chan_tick() 要靠后者区分「该 present」与
  // 「已 present 别再发」，而义务 14 的三条禁令（同 line 不得再 Acquire、不得
  // 再 Release、不得回 ProbeAck）看的是前者 —— 两个问题，两个位。
  struct MasterRelease {
    void invalidate() {
      valid = false;
      awaiting_ack = false;
    }
    bool is_valid() const { return valid; }
    bool valid = false;
    bool awaiting_ack = false;
    uint64_t line = 0;
    uint32_t source = 0;
    uint8_t param = 0;
    uint64_t data = 0;
    // Release 之后本地剩下的权限。容量替换是 N（整条交回），而「为了让接下来
    // 那条 Acquire 的 Grow 参数合法」而做的收缩可能只到 B（TtoB）。
    Perm target = Perm::N;
    DataPermCtxPtr pte;
    OpC opc = OpC::Release;
  };

public:
  // d_buf_depth：D 输入缓冲深度，至少 1。
  // cap_lines：缓存容量（line 数），仅 level == C 有意义——替换策略是 DUT 的
  //           设计参数而非测试旋钮（与 ReadyPattern 不得进 DUT 的裁决一致）。
  //           确定性撞车激励由 stub master 构造，不靠真 master 的策略巧合。
  explicit TlMaster(const LinkParams &p, uint32_t d_buf_depth = 1,
                    uint32_t cap_lines = 4);

  OutPort<ChanA> A;
  InPort<ChanD> D;
  // TL-C 端口（level < C 时保持未 bind，监控与 checker 不采样）。
  // B：接收 Probe（寄存侧接收方）；C：发送 ProbeAck{,Data} / Release{,Data}；
  // E：发送 GrantAck。
  InPort<ChanB> B;
  OutPort<ChanC> C;
  OutPort<ChanE> E;

  // 排入待发队列。txn_index 按 push 顺序从 0 递增。
  void push(const Txn &t);

  // 待发队列空 && 无在途 && D 缓冲空。
  bool idle() const;

  // 已完成响应，按完成顺序追加。
  const std::vector<Rsp> &done() const;

  void tick();

private:
  LinkParams p_;
  // 这里原来有个 `uint32_t d_buf_depth_`：构造函数存下来，没有任何一处读它。
  //
  // 删掉而不是「找个地方读一下」，因为义务 3 要求的那一级 D 输入缓冲在本实现里
  // 是**结构性满足**的，不需要容器：d_chan_tick() 无条件 set_ready() 并在同一
  // tick 内把这一拍的 D beat 处理完退休，所以任何时刻压在输入口的 beat 至多
  // 一个（D 上一拍最多一次握手）。depth > 1 在这个形状下不可观测 —— 留一个
  // 存了没人读的字段，只会让下一个人以为缓冲深度是可调的。
  // 构造参数保留（fixture 都在传），值在构造函数里 assert >= 1。
  // 缓存容量（line 数）。原来构造函数拿到它就 `(void)cap_lines;` 丢掉，于是
  // 权限表无限大、永不替换 ⟹ 自愿 Release 一条都不会发，义务 14 整条是死的。
  uint32_t cap_lines_;
  uint64_t cycle_ = 0;
  // 在途 A 事务，按发出顺序。原来是**单个** MasterInFlightReq：一条请求收到 D
  // 之前不发下一条，于是 depth > 1 的 slave 永远等不到第二条请求，义务 1 的
  // 「响应被接受那一周期不可复用 source」也测不到（只有一个 source 在流转）。
  //
  // 队尾是「刚 present、还没握手」的那条（present 的前提是 !A.is_valid()，所以
  // 至多一条）；队首是最老的在途事务。deque 而不是 map<source>：done() 要按 D
  // 到达顺序追加，而顺序信息本身就是这个容器。
  std::deque<MasterInFlightReq> fly_reqs_;
  MasterInFlightProbe fly_prob_req_;
  MasterRelease fly_rel_;
  // C 上这一拍 present 的是 Release 还是 ProbeAck。两族共用一个 OutPort，而
  // has_fired() 只说「握手了」，不说握手的是谁。
  bool c_presented_release_ = false;
  std::unordered_map<uint64_t, DataPermCtxPtr> pt;
  std::vector<Rsp> done_;
  std::queue<Txn> pending_req_;
  uint32_t tx_index;

  Level A_op_to_level(OpA op) {
    switch (op) {
    case OpA::Get:
    case OpA::PutFullData:
    case OpA::PutPartialData:
      return Level::UL;
    case OpA::ArithmeticData:
    case OpA::LogicalData:
    case OpA::Intent:
      return Level::UH;
    case OpA::AcquireBlock:
    case OpA::AcquirePerm:
      return Level::C;
    default:
      return Level::None;
    }
  }

  // a_mask 一律走 types.h 的 active_mask()：它带 4 条前提 assert（w 是 2 的幂、
  // w <= mask_t 位宽、size <= max_size、address 按 size 对齐）。这里曾有一份
  // 名为 make_bit_mask 的第二实现，零 assert 且 size 参数的单位是字节而非
  // log2 —— 两个单位约定共存正是本仓库最想消灭的静默假绿来源。
  source_ctr sc;

  // ---- 容量替换（义务 10 的 cap_lines_ 那一半）----
  // 只有权限 != N 的 entry 才占容量：一条 Get / Put 也会在 pt 里留下 entry，但
  // 它没有任何权限可交回，不该触发驱逐。
  bool holds_line(uint64_t line) const;
  uint32_t held_lines() const;
  // 建一条自愿 Release：把 pte 的权限降到 target。两个调用点，容量替换与
  // Grow 参数对齐（见 a_chan_tick）。
  void start_release(const DataPermCtxPtr &pte, Perm target);
  // 选牺牲者（LRU，用 DataPermContext::used_cycle）并建 fly_rel_。keep_line 是
  // 正要 Acquire 的那条，不能选它自己。
  bool start_eviction(uint64_t keep_line);
  void handle_release_ack();

  MasterInFlightReq *find_req(uint32_t source);
  bool has_coherent_req() const;
  Rsp handle_d_cmd(MasterInFlightReq &req, const ChanD &pkt);
  void a_chan_tick();
  void b_chan_tick();
  void c_chan_tick();
  void d_chan_tick();
  void e_chan_tick();

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 待发队列：std::deque<std::pair<size_t /*txn_index*/, Txn>>
  //   * 在途表：source -> {txn_index, opcode, size, a_cycle}
  //   * source 空闲池：含"响应周期不可复用、下周期归还"的延迟归还机制
  //   * D 输入缓冲：深度 d_buf_depth_ 的队列
  //   * 下一个 txn_index 计数器
  //   * TL-C：per-line 权限表 {perm, dirty, data}（容量 cap_lines_）、
  //     Probe 响应 FSM（义务 12 的两个交错规则）、GrantAck 待发队列
  //     （含 sink 回声）、自愿 Release 状态（发出未 Ack 标记，义务 14）、
  //     B 接收缓冲（B 是寄存侧输入，同 D 的 skid 论证）
};

} // namespace tl
