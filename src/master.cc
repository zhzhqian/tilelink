#include "tl/master.h"
#include <cstdio>

namespace tl {

// ===================================================================
// 本文件是留给开发者填写的实现体。当前为空骨架：可编译、可链接，但无任何行为。
// 依赖它的集成测试（test/test_ops.cc）因此全部失败，这是 TDD 的预期状态。
// ===================================================================

TlMaster::TlMaster(const LinkParams& p, uint32_t d_buf_depth)
    : free_source_bit((uint64_t)-1), req_cnter(0), p_(p), d_buf_depth_(d_buf_depth), fly_rsp(false){
      assert(p_.o < 6);
    }

void TlMaster::push(const Txn& t) {
  assert(A_op_to_level(t.opcode) <= p_.level);
  a_req_fly.push(t);
}

// 骨架返回 true，使 run_until_idle 立即返回而非耗尽预算：
// 测试随即在 done().size() 上失败，报"没有响应"，比等到超时报"死锁"更贴近真相。
bool TlMaster::idle() const {
  return a_req_fly.empty() && d_req_fly.empty() && fly_rsp == false;  // TODO(impl): 待发队列空 && 无在途 && D 缓冲空
}

const std::vector<Rsp>& TlMaster::done() const { return done_; }

void TlMaster::tick() {


  // last requst has been receive, send next
  if(A.has_fired()) {
    // 待发队列为空却观测到 A 握手，说明 A.valid 不是本层驱动的（tb 直接改写端口
    // 注入激励时就会这样）。事务层没有对应条目，跳过退休；空 queue 上 front()/
    // pop() 是 UB，会把一个全是垃圾的 Txn 推进 d_req_fly，随后污染 A.sig。
    if(!a_req_fly.empty()) {
      Txn &pkt = a_req_fly.front();
      pkt.a_cycle = cycle_;
      d_req_fly.push(pkt);
      a_req_fly.pop();
    }
    A.clear_fire();  // beat 无论如何都已被对侧接受，必须收掉
  }
  // no request, push one
  if(!A.valid && !a_req_fly.empty()) {
    Txn &tx = a_req_fly.front();
    tx.source = alloc_source();
    if(tx.opcode != OpA::PutPartialData)
      tx.mask =  make_bit_mask(tx.address, 1 << tx.size, p_.w);
    A.sig.from_txn(tx);
    A.valid = tx.source != UINT32_MAX;
  }

  if(fly_rsp) {
    done_.push_back(done_rsp);
    fly_rsp = false;
    // printf("push packet, size:%d\n", done_.size());
  }

  // 在途表为空却收到 D，是对侧的协议违规（§6.4：d_source 必须回声某个在途请求）。
  // 报错是 monitor 的职责（D_SOURCE_ECHO），master 这里只需不把它当成一次退休：
  // 空队列上 front() 是 UB，取到的 source 会拿去索引 abs_idx_map[64] 而越界。
  if(D.fire() && !d_req_fly.empty()) {
    Rsp rsp = D.sig->to_rsp();
    Txn tx = d_req_fly.front();
    d_req_fly.pop();
    // printf("rsp source:%d, tx source:%d\n", rsp.source, tx.source);
    // fflush(stdout);
    // assert(rsp.source == tx.source);
    rsp.source = tx.source;
    rsp.a_cycle = tx.a_cycle;
    rsp.d_cycle = cycle_;
    rsp.retire_cycle = cycle_ + 1;
    fly_rsp = true;
    free_source(tx.source, rsp.txn_index);
    done_rsp = rsp;
  }
  D.ready = true;
  ++cycle_;
}

}  // namespace tl
