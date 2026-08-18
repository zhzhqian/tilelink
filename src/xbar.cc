#include "tl/xbar.h"

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为骨架：构造断言、端口容器、映射公式
// （义务 9 钉死、无实现自由度）已就位，但 tick() 无任何转发行为。
// 依赖它的集成测试（test/test_multi_*.cc）因此全部失败，这是 TDD 的预期状态。
// ===================================================================

TlXbar::TlXbar(const LinkParams &up, const LinkParams &down, uint32_t n_masters,
               uint32_t a_buf_depth, uint32_t d_buf_depth, uint32_t b_buf_depth)
    : up_(up), down_(down), n_masters_(n_masters), a_chan(this, a_buf_depth),
      b_chan(this, a_buf_depth), c_chan(this, a_buf_depth),
      d_chan(this, d_buf_depth), e_chan(this, a_buf_depth) {
  assert(n_masters >= 1 && "N == 1 是合法退化情形，N == 0 无意义");
  // 位拼接映射的值域要求：不满足则两个 master 的 source 会碰撞。
  assert(down.o >= up.o + ceil_log2(n_masters) &&
         "down.o must fit link_id bits plus upstream source bits");
  assert(down.o <= 31 && "source is uint32_t; down.o must leave headroom");
  // 本项目实现约定：xbar 不做宽度转换、不做协议降级（设计文档 §2.2）。
  assert(down.w == up.w && "xbar does not width-convert");
  assert(down.level == up.level && "xbar does not level-convert");
  assert(a_buf_depth >= 1 && d_buf_depth >= 1 &&
         "d_buf_depth >= 1 is mandatory (obligation 6), a_buf_depth >= 1 by "
         "convention");
  assert(b_buf_depth >= 1 && "b_buf_depth >= 1 is mandatory (obligation 14)");
  (void)b_buf_depth;
}

uint32_t TlXbar::ceil_log2(uint32_t v) {
  assert(v >= 1);
  uint32_t s = 0;
  uint32_t x = 1;
  while (x < v) {
    x <<= 1;
    ++s;
  }
  return s;
}

// 骨架恒 true（无状态）：让 run_until_idle 立即返回，测试在「没有响应」上失败，
// 比等到超时报死锁更贴近真相——与 master.cc 骨架的同一取舍。
bool TlXbar::idle() const {

  return a_chan.is_idle() && b_chan.is_idle() && c_chan.is_idle() &&
         d_chan.is_idle() && e_chan.is_idle();
}

// void TlXbar::a_chan_tick() {

//   //   2. 下游发 A（寄存转发：T 接受、T+1 present；A.has_fired() 寄存检测）
//   if (A.has_fired()) {
//     a_buf_.pop();
//     A.clear_fire();
//   }

//   if (!a_buf_.empty() && !A.valid) {
//     auto sig = a_buf_.front();
//     A.valid = true;
//     A.sig = sig;
//   }

//   //   1. 上游收 A（组合检测，a_ready 只由缓冲余量 + grant 决定）
//   //
//   // 与下游 D 相反，这里必须**先定 ready、同 tick 内 fire**：master 在 xbar
//   之前
//   // tick，*a_valid 是本拍的值，只有和本拍的 ready 相与才等于线上握手（义务 1
//   +
//   // tick 契约表「组合检测：*A.valid && 本周期 A.ready」）。
//   //
//   // ready 每拍全量清零重算：残留的高会变成「ready 高 / valid
//   低」的悬空授权，
//   // 下一拍 master 一 present 就被同 tick 消费掉，线上永远看不到 valid&&ready
//   // 同高 —— checker 报 XBAR_A_NO_INVENT，master 侧 monitor 报
//   D_SOURCE_ECHO。 for (auto i = 0U; i < n_masters_; i++)
//     up_a(i).ready = false;
//   if (a_buf_.size() < a_buf_depth_) {
//     for (auto i = 0U; i < n_masters_; i++) {
//       // 轮转基准固定为 grant_a_，绝不在循环体内改它——改了会让 link 序列塌掉
//       // （n=3 时变成 1,0,0，link 2 永远不被扫到）。
//       const uint32_t link = (grant_a_ + i) % n_masters_;
//       auto &a_chan = up_a(link);
//       if (!*a_chan.valid)
//         continue;
//       // ready 与 fire 必须落在**同一条** link 上：拉高 a_chan 的 ready 却去
//       // fire 别的通道，等于 winner 的 master 永远收不到
//       fired、而转发出去的是
//       // 另一条 link 的（很可能已撤回、全零的）payload。
//       a_chan.ready = true;
//       if (a_chan.fire()) {
//         ChanA sig = *a_chan.sig;
//         sig.source = map_source(link, sig.source);
//         a_buf_.push(sig);
//         grant_a_ = (link + 1) % n_masters_; // round-robin：下一拍从下一条起
//       }
//       break;
//     }
//   }
// }

// void TlXbar::d_chan_tick() {

//   //   3. 下游收 D（D.fire() 寄存检测，输入缓冲吸收）
//   // 顺序 load-bearing（两条，别只记住一条）：
//   //  * **先 fire、后写 ready**：fire() 里的 *D.valid 是上一拍的值（slave 在
//   //  xbar
//   //    之后 tick），必须与**上一拍 present 出去的** ready
//   相与，才等于线上真实
//   //    握手。反过来写会让 ready 0->1 的那一拍提前一拍抓走 beat，并在下游握手
//   //    同拍就转发到上游 —— checker 报 XBAR_D_NO_INVENT。同 master.cc /
//   //    stub_master.cc。
//   //  * **本段必须在步骤 4 之前**：这样本拍收下的 beat 当拍就能向上游 present
//   //    （义务 7 明确允许的旁路）。挪到步骤 4 之后会让每个响应多走一拍，
//   //    d_cycle == a_cycle + latency_n + 2 的等式变成 +3，MultiTimingTest
//   //    整组红。
//   if (D.fire()) {
//     auto sig = *D.sig;
//     d_buf_.push(sig);
//   }

//   //   4. 上游发 D（反映射 source，被拒后保持 present）
//   if (last_active_d_ != UINT32_MAX) {
//     auto &d_chan = up_d(last_active_d_);
//     if (d_chan.has_fired()) {
//       d_buf_.pop();
//       last_active_d_ = UINT32_MAX;
//       d_chan.valid = false;
//       d_chan.clear_fire();
//     }
//   }

//   if (!d_buf_.empty() && last_active_d_ == UINT32_MAX) {
//     auto sig = d_buf_.front();
//     auto link = unmap_link(sig.source);
//     auto &d_chan = up_d(link);
//     sig.source = unmap_source(sig.source);
//     d_chan.sig = sig;
//     d_chan.valid = true;
//     last_active_d_ = link;
//   }

//   // 为**下一拍**承诺落脚点（义务 6/7）：此刻 d_buf_ 已完成本拍的 pop 与
//   push。 D.ready = d_buf_.size() < d_buf_depth_;
// }

void TlXbar::tick() {
  a_chan.tick();
  b_chan.tick();
  c_chan.tick();
  d_chan.tick();
  e_chan.tick();
  ++cycle_;
}
} // namespace tl
