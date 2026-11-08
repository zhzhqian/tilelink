#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <vector>


#include "cache/config.h"
#include "tl/port.h"
#include "tl/types.h"

namespace cache {

using tl::ChanA;
using tl::ChanB;
using tl::ChanC;
using tl::ChanD;
using tl::ChanE;
using tl::InPort;
using tl::OutPort;
using tl::Rsp;
using tl::Txn;

// L1 数据 cache（每 CPU 一个）。CPU 侧是**直调**（决定 D7），下游是 TL-C caching
// master —— 也就是说它同时是 `TlMaster` 的角色与一个带 tag/set/way/MSHR 的 cache。
//
// 本文件由设计方交付（端口声明 + 义务清单，**无实现**）；`cache/src/l1cache.cc` 由开发者
// 实现，私有成员随实现一起加（CLAUDE.md 的分工边界）。
//
// ============================ tick 契约 ============================
// 顶层每周期严格按 l1.tick() -> l2.tick() -> dram.tick() -> monitors -> checkers。
// L1 处于下游链路的**寄存侧**，义务与 `include/tl/master.h` 的 tick 契约逐条相同：
//   * 算 A.valid / A.sig 时只读自身状态，不得读 *A.ready / *D.valid（§4.1）
//   * 算 D.ready 只由自身 D 缓冲余量决定，且不得无限期拉低
//   * tick() 开头读到的 *D.valid / D.ready 是**上周期**的值 —— 寄存输入
//   * 必须有至少一级 D 输入缓冲（§4.2 p.22：零延迟响应必须能被吸收）
//
// ============================ 实现义务 ============================
// 继承 `TlMaster` 的义务 1–16（source 分配、mask 自算、D 缓冲、Probe 响应、GrantAck、
// 自愿 Release、level 门控 assert）。**以下是 cache 层新增的**（spec §5.2）：
//
// 1. CPU 请求的 opcode 域：Get / PutFullData / PutPartialData / ArithmeticData /
//    LogicalData / Intent。收到 AcquireBlock / AcquirePerm 必须 **assert 崩掉** ——
//    coherence 动作由 L1 自己决定，不由 CPU 指定（取向同 TlMaster 义务 9/16：
//    断言只加在主动发起侧）。atomic 的 size 必须落在
//    [TlSlave::kMinAtomicSize, kMaxAtomicSize]。
//
// 2. 权限判据：Get / Intent 要求 >= B；Put* / atomic 要求 T（Table 29）。不足则先
//    AcquireBlock，Grow 参数按当前权限算（Table 31：N->B 用 NtoB，N->T 用 NtoT，
//    B->T 用 BtoT）。**一律用 AcquireBlock，不用 AcquirePerm**（spec §5.3：
//    后者要判"这条 Put 是否覆写整条 line"，会让填充路径分裂成有数据/无数据两种
//    形态，而 R1 的用例清单不覆盖"无数据填充之后 line 内容从哪来"）。
//
// 3. **push() 即 accept**（见下方 push 的头注：CPU 侧没有握手，若 L1 内部再有一个
//    队列，tb 就观测不到 accept 拍，而参考模型的全部预测都以它为原点）。每周期至多
//    一条；MSHR 满、或本拍数据阵列端口被填充占用时 can_accept() 为假，此时被调用
//    必须 assert。
//
// 4. 同 line 合并（D11）：同 line 的后续请求并入已有 MSHR，不能重复取数。
//    尚未 present 的读 Acquire 可提升为 NtoT；已 present 的 NtoB 必须先完成
//    GrantAck，再为合并写发 BtoT（无数据重填）。合并队列按 push 序。
//
// 5. 同地址保序（D11）：同一地址的多条请求按 push 序对数据阵列生效。跨地址无序
//    要求 —— 这条是参考模型能给出唯一答案的前提。
//
// 6. 乱序退休（D11）：done() 按**完成序**追加，不再是 push 序。命中不被在途 miss
//    阻塞（hit-under-miss）。测试按 Rsp::txn_index 匹配。
//
// 7. MSHR 仲裁：多个 MSHR 同时待发下游请求时按**分配序**（最老优先）present。
//    不钉死它，"第几拍该出现哪条下游请求"就没有可断言的等式。
//
// 8. 填充与产出：D 寄存输入拍即填充拍，同拍产出该 MSHR 队首的结果；其余合并请求
//    从下一拍起**每拍一条**按 push 序退休（单端口，§4.3）。
//
// 9. 替换（D9）：LRU，时间戳在每次命中/填充时更新。牺牲者选自目标 set 内权限 != N
//    的 way；有空位时先用空位。
//
// 10. 驱逐：牺牲者 dirty -> ReleaseData（带整 line 数据），clean -> Release；
//     param 报实际迁移（TtoN / BtoN）。**不得静默驱逐**（spec §5.3：TlCohChecker
//     的权限参考表靠线上握手折算，静默驱逐会让它与真实状态永久分叉）。
//
// 11. 驱逐与填充的顺序：同一 MSHR 内 Release 先于 Acquire present（相邻两拍）；
//     两者的响应（ReleaseAck / Grant）**可乱序**到达，MSHR 在两者都完成后释放。
//
// 12. Probe 响应：**即使 CPU 队列被 miss 堵住**也必须在有限拍内回 ProbeAck{,Data}
//     （§5 rule 3ii）。这是权限 recall / 新鲜度 Probe 能否收敛的关键，也是本轮最容易出现的
//     死锁形态。脏且被要求到 B/N 时回 ProbeAckData；有在途自愿 Release 时 ProbeAck
//     推迟到 ReleaseAck 之后（§9.2 / Figure 30）。
//
// 13. denied 的 Grant：仍必须回 GrantAck，**不填充、不改权限**（§9.3.7），并把
//     denied 原样传给 CPU 的 Rsp。
//
// 14. Rsp 的三个周期字段在本类上的语义**与 TlMaster 不同**（spec §4.4）：
//       a_cycle      = accept 周期
//       d_cycle      = 结果就绪周期（hit: a + hit_latency；miss: 填充拍）
//       retire_cycle = **== d_cycle**（CPU 侧无通道、无寄存输入）
//     TlMaster 那边是 retire == d_cycle + 1，那 1 拍来自 D 通道寄存输入。混用会让
//     每一条时序用例差 1 拍。
enum class CpuAccessKind { Normal, LoadReserved, StoreConditional };

// Observation at the array linearization point, not at CPU request admission.
// The observer is optional and must never change cache state.
struct CpuAccessEvent {
  Txn txn;
  Rsp response;
  CpuAccessKind kind = CpuAccessKind::Normal;
};

class L1Cache {
public:
  L1Cache(const tl::LinkParams &p, const L1Config &cfg);

  // 下游 TL-C 端口。B 收 Probe，C 发 ProbeAck{,Data} / Release{,Data}，E 发 GrantAck。
  OutPort<ChanA> A;
  InPort<ChanD> D;
  InPort<ChanB> B;
  OutPort<ChanC> C;
  OutPort<ChanE> E;

  // CPU 请求。**push() 本身就是 accept**（义务 3），不是"入队等以后处理"。
  //
  // 这不是风格问题，是可观测性问题：CPU 侧没有 valid/ready 握手（决定 D7），如果
  // L1 内部还有一个队列，**tb 就永远不知道哪一拍 accept 了哪一条**——而参考模型的
  // 全部预测（LRU 顺序、MSHR 合并、三条延迟等式）都以 accept 拍为原点。让 push()
  // 即 accept 之后，函数调用本身就是那个握手：can_accept() 是 ready，push() 是
  // valid && ready，tb 手上的那个周期数就是 a_cycle。
  //
  // 两条使用约定：
  //   * 必须在**本周期的 tick() 之前**调用，效果计入本周期
  //   * 每周期至多一次，且必须先问 can_accept()
  // can_accept() 为假时 push() 必须 **assert 崩掉**（取向同 TlMaster::push 的 level
  // 门控：静默丢弃或静默排队会让一条请求凭空消失，而现象出现在几百拍之后）。
  // push 一个 Acquire* 同样 assert（义务 1）。
  void push(const Txn &t);
  // Same admission/tick contract as push(); returns the completion tag.
  // LR/SC are CPU operations only; TileLink messages remain standard TL-C.
  size_t submit(const Txn &t, CpuAccessKind kind = CpuAccessKind::Normal);
  void clear_reservation();
  // Streaming consumers use take_done() to avoid unbounded result history.
  std::vector<Rsp> take_done();
  void set_access_observer(std::function<void(const CpuAccessEvent &)> observer);
  void set_permission_observer(std::function<void(uint64_t)> observer);


  // 本周期还能不能 accept，即 CPU 侧 ready。每拍最多一次；MSHR、阵列端口或
  // way 预留不可用时反压。接口没有地址参数，way 耗尽时采用保守的全局拒收，
  // 而不是承诺 ready 后在 push() 中因同 set 冲突崩溃。
  bool can_accept() const;

  // 无在途 miss && 无在途驱逐 && 无待发 C/E beat。
  // （没有"队空"这一项——push() 即 accept，L1 里没有 CPU 队列。）
  bool idle() const;

  // 已完成响应，按**完成顺序**追加（义务 6）。
  const std::vector<Rsp> &done() const;

  void tick();

  // ------------------------------------------------------------------
  // 以下由开发者填：tag 阵列、MSHR 表、LRU 时间戳、待发队列、C/E 的待发 beat……
  //
  // 这条 private 线是刻意的，形状与 `include/tl/slave.h` 那条相同：上面公开的恰好是
  // tb 真正用到的全部（五个端口 + push / can_accept / idle / done / tick）。tb 一旦
  // 碰到内部状态，参考模型就和 DUT 耦上了 —— 那正是本项目 tb/DUT 分工要禁止的事
  // （CLAUDE.md：「参考模型与 DUT 共用实现等于让被测者自己出考卷」）。
  //
  // **不要为了让测试好写而把内部状态开成 public。** 需要"命中了没有 / 谁被换出"这类
  // 判据时，答案在 `cache/tb/ref_model.h` 的参考模型里，它按同一组 config 独立算，
  // 只吃线上可观测量（决定 D8）。
  // ------------------------------------------------------------------
private:
  struct Line {
    uint64_t tag = 0;
    uint64_t stamp = 0;
    tl::Beat data;
    tl::Perm perm = tl::Perm::N;
    bool valid = false;
    bool reserved = false;
    bool dirty = false;
  };
  struct CpuReq {
    Txn txn;
    CpuAccessKind kind = CpuAccessKind::Normal;
    size_t index = 0;
    uint64_t accepted = 0;
    uint64_t ready = 0;
  };
  struct Miss {
    uint64_t line = 0;
    uint64_t victim_line = 0;
    uint32_t way = 0;
    uint64_t present_at = 0;
    tl::Grow grow = tl::Grow::NtoB;
    uint32_t source = 0;
    uint32_t release_source = 0;
    uint32_t sink = 0;
    bool release_needed = false;
    bool release_presented = false;
    bool release_sent = false;
    bool release_acked = true;
    bool acquire_presented = false;
    bool acquire_sent = false;
    bool grant_received = false;
    bool grant_acked = false;
    bool denied = false;
    bool corrupt = false;
    size_t next = 0;
    uint64_t next_cycle = 0;
    std::deque<CpuReq> requests;
  };
  struct Probe {
    ChanB sig;
  };

  bool reserved(uint64_t address, uint8_t size) const;
  bool reservation_valid_ = false;
  uint64_t reservation_address_ = 0;
  uint8_t reservation_size_ = 0;
  std::function<void(const CpuAccessEvent &)> access_observer_;
  std::function<void(uint64_t)> permission_observer_;
  void lose_permission(uint64_t line);

  tl::LinkParams p_;
  L1Config cfg_;
  std::vector<Line> lines_;
  std::deque<CpuReq> hits_;
  std::deque<Miss> misses_;
  std::vector<Rsp> done_;
  tl::IdPool source_pool_;
  uint64_t cycle_ = 0;
  uint64_t stamp_ = 0;
  size_t next_index_ = 0;
  bool c_is_release_ = false;
  bool probe_pending_ = false;
  Probe probe_;
  bool accepted_this_cycle_ = false;
  struct GrantAck {
    uint32_t sink = 0;
    uint64_t ready = 0;
  };
  std::deque<GrantAck> grant_acks_;

  Line &way(uint32_t set, uint32_t index);
  const Line &way(uint32_t set, uint32_t index) const;
  Line *find(uint64_t addr);
  const Line *find(uint64_t addr) const;
  Miss *find_miss(uint64_t line);
  void finish_cpu(const CpuReq &req, Line &line, bool denied = false,
                  bool corrupt = false);
  void handle_response(const ChanD &d);
  void handle_probe();
  void handle_c_fire();
  void present_a();
  void present_c();
};

} // namespace cache
