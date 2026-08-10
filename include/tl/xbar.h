#pragma once

#include <cassert>
#include <cstdint>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// N→1 crossbar（多 master 共享单个 slave）。
//
// ============================ tick 契约 ============================
// 顶层每周期严格按 master[0..N-1].tick() -> xbar.tick() -> slave.tick() ->
// monitors.sample() -> checker.sample() 的顺序调用（升序固定，保证波形可复现）。
// 由此 xbar 的四个端口角色被完全决定（设计文档 §3.4）：
//
//   | 角色        | 对侧 tick 顺序     | 可见性 / 义务同构于          |
//   |-------------|--------------------|------------------------------|
//   | 上游收 A    | master 在它之前    | 组合检测握手；slave 收 A      |
//   | 上游发 D    | master 在它之前    | 读得到本周期 d_ready；slave 发 D |
//   | 下游发 A    | slave 在它之后     | 寄存检测（A.has_fired() 是上周期的）；master 发 A |
//   | 下游收 D    | slave 在它之后     | 寄存检测，必须有输入缓冲；master 收 D |
//
// ============================ 延迟约定 ============================
// D 方向的 +1 是**硬下界**（端口协议强制）：下游 D 在周期 X 握手，xbar 最早 X+1
// 才知道（接收侧读到的 *D.valid 是上周期值），上游 D 最早 X+1 出现（可旁路）。
// A 方向的 +1 是**实现约定**（义务 8b）：组合转发 A 也合规（valid->valid 路径，
// §4.1 只禁 ready->valid），本项目钉死寄存转发使延迟成为可断言的等式。
//   纯 spec 下界（任何合规实现）：上游 d_cycle >= 上游 a_cycle + latency_n + 1
//   本项目约定（寄存转发 A）：    上游 d_cycle == 上游 a_cycle + latency_n + 2
//                                 （无背压、无竞争、缓冲深度 1）
//   两者共同：retire_cycle == 上游 d_cycle + 1（master 的 D 寄存输入，恒差 1）
//
// ============================ 实现义务（12 条）============================
//
// --- 上游侧（角色同 slave）---
// 1. a_ready[i] 可组合依赖本周期 *a_valid[i] / *a_sig[i]（§4.1），但只能由
//    「A 缓冲余量 + 仲裁 grant」决定。**不得组合依赖下游 a_ready**——虽然 §4.1
//    允许 ready->ready，但 slave 在 xbar 之后 tick，读到的是上周期值，依赖它会
//    引入一拍错位。
// 2. d_valid[i] / d_sig[i] 可组合依赖本周期从 D 缓冲取出（含旁路）的内容。
// 3. 被拒的上游 D beat 必须最终重新 present（§5 rule 2）。§4.1 允许被拒后撤回或
//    改 payload，但该消息最终仍要送达。
// 4. 不得让某条上游 link 的暂时拒收导致其他 link **永久**停滞。短暂阻塞（共享
//    D 缓冲的自然后果）是允许的，永久不是。
//
// --- 下游侧（角色同 master）---
// 5. A.valid / A.sig 只读自身状态，**不得**读 *A.ready 或 *D.valid（§4.1）。
// 6. 下游 D 必须有至少一级输入缓冲（d_buf_depth >= 1）。xbar 必须在还看不见 slave
//    本周期 d_valid 的时候就把下游 d_ready 定下来——「先承诺、后知道」，承诺的
//    那一刻必须已经预留好落脚点。若 beat 已被接下却转发不出去，没有存储就只能
//    丢弃，而丢一个 D beat 的后果是死锁（对应请求永远等不到响应）。
//    引文同 master.h 义务 3（§4.2 p.22）："either proactively deal with the
//    possibility of a concurrent response, or place a buffer on the receiving
//    input port to absorb it."
// 7. 下游 D.ready 只能由该缓冲余量决定：不得依赖上游任何 link 的 d_ready，也不得
//    因下游 A.valid 为高而拉低（§4.2 点名后者是死锁源）。允许在缓冲为空且上游
//    当拍可接收时旁路转发，但缓冲槽位必须始终为「上游拒收」预留。
// 8. 下游 A 握手用寄存检测：tick() 开头 A.has_fired() 反映的是**上周期**的握手
//    （slave 在 xbar 之后 tick，它在周期 T 调 A.fire() 落的锁，xbar 到 T+1 才
//    轮询到）。
// 8b. **寄存转发 A**：上游 A 在周期 T 被接受，下游最早在 T+1 present。
//    这是**实现约定，不是 spec 要求**——组合转发（同一 tick 内先捕获上游、再驱动
//    下游 A.valid）也合规。钉死它是为了让延迟成为可断言的等式（见上「延迟约定」
//    与设计文档 §3.6）。
//
// --- 路由与前进性 ---
// 9. source 重映射：down_source = (link_id << up.o) | up_source；
//    反向 link_id = down_source >> up.o、up_source = down_source & ((1<<up.o)-1)。
//    §6.4 明说映射是 implementation defined，这里**选定**该形状作为本项目对 DUT
//    的规格——与 TlSlave::kMinAtomicSize 同类，是实现边界而非协议约束。
// 10. 除 source 外**逐字段透传**：A 方向 opcode/param/size/address/mask/data/
//    corrupt；D 方向 opcode/param/size/sink/denied/data/corrupt。不得凭空产生
//    消息，也不得丢弃或重复转发（§5.1、§5 rule 2）。
// 11. 下游**无未答复请求**时，不得持续拒绝上游 present 的 A（§5 rule 3i）。
//    反之，有未答复请求时可无限期拒绝——§5.2 明文允许。
// 12. **绝不能因「level == UL 却收到 UH opcode」而 assert。** 理由与 slave.h
//    义务 11 完全相同：StubXbarTb / RealXbarStubTb 的用途就是往 xbar 上注入任意
//    信号，那种情况应由 monitor 报 A_OPCODE，而不是让 xbar 崩掉。

class TlXbar {
 public:
  // up   —— 全部上游 link 共用的参数
  // down —— 下游 link 的参数；要求 down.o >= up.o + ceil_log2(n_masters)
  //         （位拼接映射的值域要求，不满足则两个 master 的 source 会碰撞）
  // a_buf_depth / d_buf_depth —— 下游方向的 A 输出缓冲与 D 输入缓冲深度，均 >= 1
  //         （d_buf_depth >= 1 是强制的，不是优化，见义务 6）
  TlXbar(const LinkParams& up, const LinkParams& down, uint32_t n_masters,
         uint32_t a_buf_depth = 1, uint32_t d_buf_depth = 1);

  // 上游第 i 条 link（i < n_masters）。xbar 在上游是「slave 角色」：收 A、发 D。
  InPort<ChanA>&  up_a(uint32_t i);
  OutPort<ChanD>& up_d(uint32_t i);

  // 下游 link。xbar 在下游是「master 角色」：发 A、收 D。
  OutPort<ChanA> A;
  InPort<ChanD>  D;

  uint32_t n_masters() const { return n_masters_; }

  // A/D 缓冲皆空 && 无在途下游请求。fixture 的 run_until_idle 判据之一。
  bool idle() const;

  void tick();

  static uint32_t ceil_log2(uint32_t v);

 private:
  // 重映射公式（义务 9）。私有：testbench 侧的 checker 必须自己实现一份，
  // 不得调用这里——参考模型与 DUT 共用实现等于让被测者自己出考卷（设计文档 §6.1）。
  uint32_t map_source(uint32_t link_id, uint32_t up_source) const {
    return (link_id << up_.o) | up_source;
  }
  uint32_t unmap_link(uint32_t down_source) const {
    return down_source >> up_.o;
  }
  uint32_t unmap_source(uint32_t down_source) const {
    return down_source & ((1u << up_.o) - 1u);
  }

  LinkParams up_, down_;
  uint32_t n_masters_;
  uint32_t a_buf_depth_, d_buf_depth_;
  uint64_t cycle_ = 0;

  // 端口容器在构造时一次性定尺寸，此后绝不 resize / push_back：bind() 存的是
  // 裸指针，容器一旦重分配，全部 sig/valid/ready/fired 指针同时悬空（设计文档
  // §4.1 的悬空陷阱，本仓库已有三次先例，ASan 才看得见）。
  std::vector<InPort<ChanA>>  up_a_;
  std::vector<OutPort<ChanD>> up_d_;

  // TODO(impl): 以下状态需要实现者补齐——
  //   * 上游 A 缓冲（深度 a_buf_depth_）与 N→1 仲裁（固定优先级即合规，§5.2）
  //   * 下游 A 输出寄存（义务 8b：T 接受、T+1 present）
  //   * 下游 D 输入缓冲（深度 d_buf_depth_，义务 6）
  //   * 上游 D 派发：每 link 一个 present 槽（被拒后保持，义务 3）
  //   * 在途下游请求计数（idle() 与义务 11 的豁免判据）
};

}  // namespace tl
