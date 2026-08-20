#pragma once

#include <cassert>
#include <cstdint>
#include <queue>
#include <type_traits>
#include <vector>

#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// N→1 crossbar（多 master 共享单个 slave）。
//
// ============================ tick 契约 ============================
// 顶层每周期严格按 master[0..N-1].tick() -> xbar.tick() -> slave.tick() ->
// monitors.sample() -> checker.sample()
// 的顺序调用（升序固定，保证波形可复现）。 由此 xbar
// 的四个端口角色被完全决定（设计文档 §3.4）：
//
//   | 角色        | 对侧 tick 顺序     | 可见性 / 义务同构于          |
//   |-------------|--------------------|------------------------------|
//   | 上游收 A    | master 在它之前    | 组合检测握手；slave 收 A      |
//   | 上游发 D    | master 在它之前    | 读得到本周期 d_ready；slave 发 D |
//   | 下游发 A    | slave 在它之后     | 寄存检测（A.has_fired()
//   是上周期的）；master 发 A | | 下游收 D    | slave 在它之后     |
//   寄存检测，必须有输入缓冲；master 收 D |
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
// 6. 下游 D 必须有至少一级输入缓冲（d_buf_depth >= 1）。xbar 必须在还看不见
// slave
//    本周期 d_valid 的时候就把下游 d_ready 定下来——「先承诺、后知道」，承诺的
//    那一刻必须已经预留好落脚点。若 beat 已被接下却转发不出去，没有存储就只能
//    丢弃，而丢一个 D beat 的后果是死锁（对应请求永远等不到响应）。
//    引文同 master.h 义务 3（§4.2 p.22）："either proactively deal with the
//    possibility of a concurrent response, or place a buffer on the receiving
//    input port to absorb it."
// 7. 下游 D.ready 只能由该缓冲余量决定：不得依赖上游任何 link 的
// d_ready，也不得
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
//    反向 link_id = down_source >> up.o、up_source = down_source &
//    ((1<<up.o)-1)。 §6.4 明说映射是 implementation
//    defined，这里**选定**该形状作为本项目对 DUT 的规格——与
//    TlSlave::kMinAtomicSize 同类，是实现边界而非协议约束。
// 10. 除 source 外**逐字段透传**：A 方向 opcode/param/size/address/mask/data/
//    corrupt；D 方向 opcode/param/size/sink/denied/data/corrupt。不得凭空产生
//    消息，也不得丢弃或重复转发（§5.1、§5 rule 2）。
// 11. 下游**无未答复请求**时，不得持续拒绝上游 present 的 A（§5 rule 3i）。
//    反之，有未答复请求时可无限期拒绝——§5.2 明文允许。
// 12. **绝不能因「level == UL 却收到 UH opcode」而 assert。** 理由与 slave.h
//    义务 11 完全相同：StubXbarTb / RealXbarStubTb 的用途就是往 xbar 上注入任意
//    信号，那种情况应由 monitor 报 A_OPCODE，而不是让 xbar 崩掉。
//
// ---- TL-C 追加（设计文档 2026-08-11-tl-c-design.md §6.3）----
// 13. B/C/E 路由与合并：
//       * B：下游 → 上游单播，link = b_source >> up.o，上游 b_source 还原为
//         down & ((1<<up.o)-1)（§9.3.3 + 义务 9 的反向）；
//       * C：N 上游 → 1 下游仲裁合并，source 重映射同义务 9（ProbeAck 与
//         Release 一律适用，设计文档 §4.2），其余字段逐字段透传；
//       * E：N 上游 → 1 下游仲裁合并，**e_sink 透传不重映射**——sink 是下游
//         命名空间（§6.4：d_sink 由 manager 分配，对全部在途 Grant 唯一）。
// 14. 缓冲与转发：
//       * 下游 B 必须有至少一级输入缓冲（义务 6 的同构推论：slave 在 xbar
//         之后 tick，xbar 承诺接收时必然还看不见本周期 b_valid）；
//       * B/C/E 一律寄存转发（T 接受、T+1 present），义务 8b 的扩展；
//       * 下游 B.ready 只能由 B 缓冲余量决定（义务 7 同构）。
// 15. 通道优先级（§2.2：A < B < C < D < E）：内部仲裁不得让低优先级通道
//     消息**永久**阻塞高优先级通道；暂时阻塞允许。
// 16. 同义务 12：接收侧绝不因 level/opcode 非法 assert——B/C/E 同样适用
//     （StubCTb / RealXbarStubCTb 会往 B/C/E 上注入任意信号）。

class TlXbar {
  // 数据成员的**声明顺序就是初始化顺序**：channel 的构造函数要读 n_masters_，
  // 所以 up_/down_/n_masters_ 必须声明在五个 channel 之前（顺序不一致时
  // -Wreorder 会报，但那只是警告，真正的后果是 channel 拿到未初始化的 N）。
  LinkParams up_, down_;
  uint32_t n_masters_;

  // N 上游 → 1 下游：仲裁合并（A / C / E）。
  template <typename C> class MtoSChannel {
    friend TlXbar;
    TlXbar *xbar_;
    std::vector<InPort<C>> up_m_;
    OutPort<C> down_s_;
    std::queue<C> buf_;
    uint32_t buf_depth_;
    uint32_t grant_;
    MtoSChannel(TlXbar *xbar, uint32_t buf_depth)
        : xbar_(xbar), up_m_(xbar_->n_masters_), buf_depth_(buf_depth),
          grant_(0) {}
    void tick() {
      // --- 下游发（寄存转发，义务 8b：T 接受、T+1 present）---
      // clear_fire() 同时清 fired 与 valid，不必再 unset_valid()。
      if (down_s_.has_fired()) {
        buf_.pop();
        down_s_.clear_fire();
      }
      if (!buf_.empty() && !down_s_.is_valid()) {
        down_s_.set_signal(buf_.front());
        down_s_.set_valid();
      }

      // --- 上游收（组合检测，ready 只由缓冲余量 + grant 决定，义务 1）---
      // ready 每拍全量清零重算：残留的高会变成「ready 高 / valid 低」的悬空
      // 授权，下一拍上游一 present 就被同 tick 消费掉，线上永远看不到
      // valid && ready 同高 —— checker 报 XBAR_A_NO_INVENT。
      const uint32_t n = static_cast<uint32_t>(up_m_.size());
      for (uint32_t i = 0; i < n; i++)
        up_m_[i].unset_ready();
      if (buf_.size() >= buf_depth_)
        return;
      for (uint32_t i = 0; i < n; i++) {
        // 轮转基准固定为 grant_，绝不在循环体内把它当基准改（改了会让 link
        // 序列塌掉：n=3 时变成 1,0,0，link 2 永远不被扫到）。
        const uint32_t link = (grant_ + i) % n;
        if (!up_m_[link].is_valid())
          continue;
        // ready 与 fire 必须落在**同一条** link 上：拉高 A 的 ready 却去 fire
        // 别的通道，等于 winner 永远收不到 fired、转发出去的是另一条 link 的
        // （很可能已撤回、全零的）payload。
        up_m_[link].set_ready();
        if (up_m_[link].fire()) {
          auto sig = up_m_[link].get_signal();
          // 义务 9：A/C 的 source 按 (link_id << up.o) | up_source 重映射。
          // 义务 13 第三条：E 的 e_sink 是**下游命名空间**（§6.4，由 manager
          // 分配、对全部在途 Grant 唯一），透传不重映射——ChanE 连 source
          // 字段都没有，这里必须编译期分流。
          if constexpr (!std::is_same_v<C, ChanE>)
            sig.source = xbar_->map_source(link, sig.source);
          buf_.push(sig);
          grant_ = (link + 1) % n; // round-robin：下一拍从下一条起
        }
        // 一拍最多授权一条 link：不 break 的话会给所有 valid 的上游同时拉高
        // ready 并逐个 push，buf_depth_ == 1 也能压进 N 个 beat。
        break;
      }
    }
    bool is_idle() const { return buf_.empty() && !down_s_.is_valid(); }
  };
  // 1 下游 → N 上游：按 source 单播（B / D）。
  template <typename C> class StoMChannel {
    friend TlXbar;
    TlXbar *xbar_;
    std::vector<OutPort<C>> up_m_;
    InPort<C> down_s_;
    std::queue<C> buf_;
    uint32_t buf_depth_;
    uint32_t active_link_;
    StoMChannel(TlXbar *xbar, uint32_t buf_depth)
        : xbar_(xbar), up_m_(xbar->n_masters_), buf_depth_(buf_depth),
          active_link_(UINT32_MAX) {}
    void tick() {
      // --- 下游收（寄存检测，输入缓冲吸收，义务 6）---
      // 顺序 load-bearing，两条：
      //  * **先 fire、后写 ready**：fire() 里的 *valid 是上一拍的值（slave 在
      //    xbar 之后 tick），必须与**上一拍 present 出去的** ready 相与才等于
      //    线上真实握手。反过来写会让 ready 0->1 那拍提前一拍抓走 beat，并在
      //    下游握手同拍就转发到上游 —— checker 报 XBAR_D_NO_INVENT。
      //  * **本段必须在「上游发」之前**：这样本拍收下的 beat 当拍就能向上游
      //    present（义务 7 明确允许的旁路）。挪到后面会让每个响应多走一拍，
      //    d_cycle == a_cycle + latency_n + 2 变成 +3，MultiTimingTest 整组红。
      if (down_s_.fire())
        buf_.push(down_s_.get_signal());

      // --- 上游发：present 槽退休（被拒后保持 present，义务 3）---
      // 必须取**引用**：OutPort 自己持有 sig/valid/fired（port.h），按值拷贝
      // 之后 set_valid()/set_signal()/clear_fire() 全写在副本上，真端口一辈子
      // 不动 —— 整条上游通道是死的。
      if (active_link_ != UINT32_MAX) {
        auto &act = up_m_[active_link_];
        if (act.has_fired()) {
          buf_.pop();
          act.clear_fire();
          active_link_ = UINT32_MAX;
        }
      }
      if (!buf_.empty() && active_link_ == UINT32_MAX) {
        auto sig = buf_.front();
        // 单播路由 = 义务 9 的反向（B 同理，义务 13 第一条）。
        const uint32_t link = xbar_->unmap_link(sig.source);
        // 越界一律响亮崩掉，不静默钳位（本仓库的验证取向）。合规的下游只会
        // echo 回 xbar 自己发出去的 source，越界意味着上游 link 不存在，没有
        // 任何可路由的去处。注意这与义务 12/16 不冲突：那两条管的是
        // level/opcode 非法，不是路由目标不存在。
        assert(link < up_m_.size() &&
               "downstream source maps to a nonexistent upstream link");
        sig.source = xbar_->unmap_source(sig.source);
        auto &ch = up_m_[link];
        ch.set_signal(sig);
        ch.set_valid();
        active_link_ = link;
      }

      // 为**下一拍**承诺落脚点（义务 6/7）：此刻 buf_ 已完成本拍的 pop 与 push。
      down_s_.set_ready(buf_.size() < buf_depth_);
    }
    // present 槽里还挂着没被收走的 beat 时不算 idle，否则 run_until_idle 会在
    // 上游还有一个 valid 没落地的时候提前返回。
    bool is_idle() const { return buf_.empty() && active_link_ == UINT32_MAX; }
  };

  MtoSChannel<ChanA> a_chan;
  StoMChannel<ChanB> b_chan;
  MtoSChannel<ChanC> c_chan;
  StoMChannel<ChanD> d_chan;
  MtoSChannel<ChanE> e_chan;

public:
  // up   —— 全部上游 link 共用的参数
  // down —— 下游 link 的参数；要求 down.o >= up.o + ceil_log2(n_masters)
  //         （位拼接映射的值域要求，不满足则两个 master 的 source 会碰撞）
  // a_buf_depth / d_buf_depth —— 下游方向的 A 输出缓冲与 D 输入缓冲深度，均 >=
  // 1
  //         （d_buf_depth >= 1 是强制的，不是优化，见义务 6）
  // b_buf_depth —— 下游 B 输入缓冲深度（义务 14，>= 1，强制理由同 d_buf_depth）
  TlXbar(const LinkParams &up, const LinkParams &down, uint32_t n_masters,
         uint32_t a_buf_depth = 1, uint32_t d_buf_depth = 1,
         uint32_t b_buf_depth = 1);

  // 下游 link。xbar 在下游是「master 角色」：发 A、收 D；TL-C 扩展：收 B、
  // 发 C/E。端口实体由各 channel 持有（down_s_），这里是绑到它们身上的引用，
  // 所以必须声明在五个 channel **之后**（引用成员的初始化顺序同样看声明顺序）。
  OutPort<ChanA> &A;
  InPort<ChanB> &B;
  OutPort<ChanC> &C;
  InPort<ChanD> &D;
  OutPort<ChanE> &E;

  // 上游第 i 条 link（i < n_masters）。xbar 在上游是「slave 角色」：收 A、发
  // D。 TL-C 扩展：发 B、收 C/E（义务 13 的角色表见设计文档 §3.1）。
  InPort<ChanA> &up_a(uint32_t i);
  OutPort<ChanD> &up_d(uint32_t i);
  OutPort<ChanB> &up_b(uint32_t i);
  InPort<ChanC> &up_c(uint32_t i);
  InPort<ChanE> &up_e(uint32_t i);

  uint32_t n_masters() const { return n_masters_; }

  // A/D 缓冲皆空 && 无在途下游请求。fixture 的 run_until_idle 判据之一。
  bool idle() const;

  void tick();

  static uint32_t ceil_log2(uint32_t v);

private:
  // 重映射公式（义务 9）。私有：testbench 侧的 checker 必须自己实现一份，
  // 不得调用这里——参考模型与 DUT 共用实现等于让被测者自己出考卷（设计文档
  // §6.1）。
  uint32_t map_source(uint32_t link_id, uint32_t up_source) const {
    return (link_id << up_.o) | up_source;
  }
  uint32_t unmap_link(uint32_t down_source) const {
    return down_source >> up_.o;
  }
  uint32_t unmap_source(uint32_t down_source) const {
    return down_source & ((1u << up_.o) - 1u);
  }

  // 端口容器在各 channel 的构造函数里一次性定尺寸，此后绝不 resize /
  // push_back：bind() 存的是裸指针，容器一旦重分配，全部
  // sig/valid/ready/fired 指针同时悬空（设计文档 §4.1 的悬空陷阱，本仓库已有
  // 三次先例，ASan 才看得见）。

  uint64_t cycle_ = 0;
};

} // namespace tl
