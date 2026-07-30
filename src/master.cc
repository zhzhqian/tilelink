#include "tl/master.h"

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// 依赖它的集成测试（test/test_ops.cc）因此全部失败，这是 TDD 的预期状态。
// ===================================================================

TlMaster::TlMaster(const LinkParams& p, uint32_t d_buf_depth)
    : p_(p), d_buf_depth_(d_buf_depth) {}

void TlMaster::push(const Txn& t) {
  (void)t;  // TODO(impl): 分配 txn_index，排入待发队列
}

// 骨架返回 true，使 run_until_idle 立即返回而非耗尽预算：
// 测试随即在 done().size() 上失败，报"没有响应"，比等到超时报"死锁"更贴近真相。
bool TlMaster::idle() const {
  return true;  // TODO(impl): 待发队列空 && 无在途 && D 缓冲空
}

const std::vector<Rsp>& TlMaster::done() const { return done_; }

void TlMaster::tick() {
  ++cycle_;
  // TODO(impl):
  //   1. 先处理 D：if (D.ready && *D.valid) 收 *D.sig 进缓冲（两者均为上周期值）
  //   2. 从缓冲取响应，填 Rsp 的 a_cycle / d_cycle / retire_cycle，追加到 done_，
  //      并把 source 排入"下周期归还"队列
  //   3. 归还上周期到期的 source
  //   4. 若有待发事务且有空闲 source，驱动 A.sig / A.valid（不得读 *A.ready）
  //   5. 依缓冲余量驱动 D.ready（不得因 A.valid 为高而拉低）
}

}  // namespace tl
