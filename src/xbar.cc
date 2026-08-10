#include "tl/xbar.h"

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为骨架：构造断言、端口容器、映射公式
// （义务 9 钉死、无实现自由度）已就位，但 tick() 无任何转发行为。
// 依赖它的集成测试（test/test_multi_*.cc）因此全部失败，这是 TDD 的预期状态。
// ===================================================================

TlXbar::TlXbar(const LinkParams& up, const LinkParams& down, uint32_t n_masters,
               uint32_t a_buf_depth, uint32_t d_buf_depth)
    : up_(up),
      down_(down),
      n_masters_(n_masters),
      a_buf_depth_(a_buf_depth),
      d_buf_depth_(d_buf_depth) {
  assert(n_masters >= 1 && "N == 1 是合法退化情形，N == 0 无意义");
  // 位拼接映射的值域要求：不满足则两个 master 的 source 会碰撞。
  assert(down.o >= up.o + ceil_log2(n_masters) &&
         "down.o must fit link_id bits plus upstream source bits");
  assert(down.o <= 31 && "source is uint32_t; down.o must leave headroom");
  // 本项目实现约定：xbar 不做宽度转换、不做协议降级（设计文档 §2.2）。
  assert(down.w == up.w && "xbar does not width-convert");
  assert(down.level == up.level && "xbar does not level-convert");
  assert(a_buf_depth >= 1 && d_buf_depth >= 1 &&
         "d_buf_depth >= 1 is mandatory (obligation 6), a_buf_depth >= 1 by convention");
  // 一次性定尺寸，此后绝不 resize（头文件注释的悬空陷阱）。
  up_a_.resize(n_masters);
  up_d_.resize(n_masters);
}

InPort<ChanA>& TlXbar::up_a(uint32_t i) {
  assert(i < n_masters_);
  return up_a_[i];
}

OutPort<ChanD>& TlXbar::up_d(uint32_t i) {
  assert(i < n_masters_);
  return up_d_[i];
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
  return true;  // TODO(impl): A/D 缓冲皆空 && 无在途下游请求
}

void TlXbar::tick() {
  // TODO(impl): 按头文件 12 条义务实现——
  //   1. 上游收 A（组合检测，a_ready 只由缓冲余量 + grant 决定）
  //   2. 下游发 A（寄存转发：T 接受、T+1 present；A.has_fired() 寄存检测）
  //   3. 下游收 D（D.fire() 寄存检测，输入缓冲吸收）
  //   4. 上游发 D（反映射 source，被拒后保持 present）
  ++cycle_;
}

}  // namespace tl
