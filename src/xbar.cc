#include "tl/xbar.h"

namespace tl {

// ===================================================================
// 转发逻辑本体在 xbar.h 的两个 channel 模板里（MtoSChannel = A/C/E，
// StoMChannel = B/D）。本文件只放构造断言、端口访问器与 tick 的通道顺序。
// ===================================================================

// 初始化列表顺序必须与头文件的声明顺序一致（-Wreorder）：
// up_/down_/n_masters_ → 五个 channel → 五个下游端口引用。
// 前三者在前不是风格问题——channel 的构造函数要读 n_masters_ 来定端口容器尺寸。
TlXbar::TlXbar(const LinkParams &up, const LinkParams &down, uint32_t n_masters,
               uint32_t a_buf_depth, uint32_t d_buf_depth, uint32_t b_buf_depth)
    : up_(up), down_(down), n_masters_(n_masters), a_chan(this, a_buf_depth),
      b_chan(this, b_buf_depth), c_chan(this, a_buf_depth),
      d_chan(this, d_buf_depth), e_chan(this, a_buf_depth),
      A(a_chan.down_s_), B(b_chan.down_s_), C(c_chan.down_s_),
      D(d_chan.down_s_), E(e_chan.down_s_) {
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
}

// 上游端口访问器。i 越界一律 assert：静默返回错误的 link 会让 bind() 把两条
// link 接到同一个端口上，之后表现为随机的串话，比崩掉难查得多。
InPort<ChanA> &TlXbar::up_a(uint32_t i) {
  assert(i < n_masters_ && "upstream link index out of range");
  return a_chan.up_m_[i];
}
OutPort<ChanD> &TlXbar::up_d(uint32_t i) {
  assert(i < n_masters_ && "upstream link index out of range");
  return d_chan.up_m_[i];
}
OutPort<ChanB> &TlXbar::up_b(uint32_t i) {
  assert(i < n_masters_ && "upstream link index out of range");
  return b_chan.up_m_[i];
}
InPort<ChanC> &TlXbar::up_c(uint32_t i) {
  assert(i < n_masters_ && "upstream link index out of range");
  return c_chan.up_m_[i];
}
InPort<ChanE> &TlXbar::up_e(uint32_t i) {
  assert(i < n_masters_ && "upstream link index out of range");
  return e_chan.up_m_[i];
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

// 五条通道各自的缓冲与 present 槽全空。fixture 的 run_until_idle 判据之一。
bool TlXbar::idle() const {
  return a_chan.is_idle() && b_chan.is_idle() && c_chan.is_idle() &&
         d_chan.is_idle() && e_chan.is_idle();
}

void TlXbar::tick() {
  a_chan.tick();
  // 未 bind 守卫：level < C 的 fixture（MultiMasterTb / RealXbarStubTb）只接
  // A/D，而 InPort::fire() 与 InPort::is_valid() 在未 bind 时按设计断言崩掉。
  // 这里查下游端口即可——B/C/E 在 fixture 里是全接或全不接。
  if (B.is_bound())
    b_chan.tick();
  if (C.is_bound())
    c_chan.tick();
  d_chan.tick();
  if (E.is_bound())
    e_chan.tick();
  ++cycle_;
}
} // namespace tl
