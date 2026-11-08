#include "tl/master.h"
#include <cstdio>

// TODO: use a class to contain signals
namespace tl {

// ===================================================================
// TlMaster 的实现体。
//
// 通道逻辑按 A/B/C/D/E 拆成五个 *_chan_tick()，tick() 按固定顺序调用它们；
// B/C/E 在 level < C 时未 bind，由 is_bound() 守卫（未 bind 的端口读对侧会
// 按设计 assert，不是段错误）。
//
// 每个 *_chan_tick() 上方的块注释描述的是**该函数当前的实现**，不是待办清单。
// 改了行为就同步改注释：这个仓库的规格有相当一部分压在注释里（spec §引用、
// 踩过的坑），一条撒谎的注释比没有注释贵得多——它会让下一个读的人按错的前提
// 去改对的代码。
// ===================================================================

TlMaster::TlMaster(const LinkParams &p, uint32_t d_buf_depth,
                   uint32_t cap_lines)
    : p_(p), cap_lines_(cap_lines), next_tx_index_(0),
      // source 池的容量就是 o 位能表示的 ID 数（§6.4 值域 [0, 2^o)）。
      // 原来这个池子无条件给 64 位、再用 assert(p_.o < 6) 兜住，
      // 等于把值域约束搬到了错误的地方。
      source_pool_(1u << p.o) {
  assert(p_.o >= 1 && p_.o <= 6 && "source pool must fit in uint64_t");
  assert(cap_lines >= 1 &&
         "cap_lines == 0 leaves nowhere to put a granted line");
  // 义务 3 的那一级 D 输入缓冲是结构性满足的（见 master.h 里删掉 d_buf_depth_
  // 的说明），所以这里只守住「调用方没传 0」这个前提，不再存一个没人读的字段。
  assert(d_buf_depth >= 1 && "master needs at least one D input buffer slot");
  (void)d_buf_depth;
  fly_prob_req_.invalidate();
  fly_rel_.invalidate();
}

bool TlMaster::holds_line(uint64_t line) const {
  auto it = pt_.find(line);
  return it != pt_.end() && it->second->p != Perm::N;
}

uint32_t TlMaster::held_lines() const {
  uint32_t n = 0;
  for (const auto &kv : pt_)
    if (kv.second->p != Perm::N)
      ++n;
  return n;
}

// 牺牲者 = used_cycle 最小的持权 line（LRU）。used_cycle 由 a_chan_tick() 在
// present 每条请求时打上 —— 这个字段原来标着「TODO: not used now」，替换策略
// 正是它存在的理由。
void TlMaster::start_release(const DataPermCtxPtr &pte, Perm target) {
  assert(target < pte->p && "voluntary Release must actually shrink");
  fly_rel_.valid = true;
  fly_rel_.awaiting_ack = false;
  fly_rel_.line = address_align(p_, pte->addr);
  // Release 的 c_source 是**本地新分配**的，不是任何 Probe 的回声（义务 17）。
  fly_rel_.source = source_pool_.alloc();
  fly_rel_.pte = pte;
  fly_rel_.target = target;
  fly_rel_.param = static_cast<uint8_t>(make_prune_perm(pte->p, target));
  // 脏则带数据回写。dirty 目前没有任何一处置位（那是另一条待办），所以这一支
  // 现在走不到；写在这里是为了「置位那天不用再回来改一遍 Release 路径」。
  if (pte->dirty) {
    fly_rel_.opc = OpC::ReleaseData;
    fly_rel_.data = pte->data;
  } else {
    fly_rel_.opc = OpC::Release;
    fly_rel_.data = 0;
  }
}

bool TlMaster::start_eviction(uint64_t keep_line) {
  DataPermCtxPtr victim;
  for (const auto &kv : pt_) {
    if (kv.second->p == Perm::N || kv.first == keep_line)
      continue;
    if (!victim || kv.second->used_cycle < victim->used_cycle)
      victim = kv.second;
  }
  if (!victim)
    return false;
  start_release(victim, Perm::N);
  return true;
}

// ReleaseAck 到达：权限落 N、source 归还。**不产生 done() 项** —— 驱逐是
// master 自发的内部动作，不对应任何 push() 进来的事务，混进 done() 会让
// 每一条按下标取 done()[k] 的用例整体错位。
void TlMaster::handle_release_ack() {
  fly_rel_.pte->p = fly_rel_.target;
  fly_rel_.pte->dirty = false;
  source_pool_.free(fly_rel_.source);
  fly_rel_.invalidate();
}

void TlMaster::push(const Txn &t) {
  assert(A_op_to_level(t.opcode) <= p_.level);
  pending_req_.push(t);
}

// 待发队列空 && 无在途 A/D 事务 && 无在途 Probe 响应。
//
// TODO(impl)：还差一项——D 输入缓冲为空。当前实现没有独立的 D skid buffer
// （d_chan_tick() 无条件 set_ready() 并在 fire() 当拍就把响应退休），所以
// 「缓冲空」恒真、这里漏掉它不影响判据。真加了缓冲之后必须补上，否则
// run_until_idle() 会在还有一个 beat 压在缓冲里的时候提前返回。
bool TlMaster::idle() const {
  return pending_req_.empty() && !fly_prob_req_.is_valid() &&
         fly_reqs_.empty() && !fly_rel_.is_valid();
}

const std::vector<Rsp> &TlMaster::done() const { return done_; }

// 按 d_source 找在途事务（§6.4：d_source 必须回声某条在途请求的 a_source）。
// 找不到返回 nullptr —— 那是对侧违规，报违规是 monitor 的事（D_SOURCE_ECHO），
// 接收侧不崩（取向同 d_chan_tick 里那段说明）。
TlMaster::MasterInFlightReq *TlMaster::find_req_by_source(uint32_t source) {
  for (auto &r : fly_reqs_)
    if (r.is_valid() && r.source == source)
      return &r;
  return nullptr;
}

// 在途队列里是否有 coherence 事务（Acquire）。有则不再 present 新请求：§9.2 的
// 序列化点（Grant 未 Ack 不发 Probe、同 line 至多一个在途 Acquire）要求
// coherence 事务独占，本实现把它简化成「Acquire 期间完全不流水」。这是实现边界
// 而非 spec 要求，与 slave 侧 accept_limit() 的取舍成对。
bool TlMaster::has_coherent_req() const {
  for (const auto &r : fly_reqs_)
    if (r.opa == OpA::AcquireBlock || r.opa == OpA::AcquirePerm)
      return true;
  return false;
}

void TlMaster::handle_d_cmd(MasterInFlightReq &req, const ChanD &pkt) {
  Rsp rsp;
  auto pte = req.pte;
  rsp.opcode = pkt.opcode;
  rsp.size = pkt.size;
  rsp.denied = pkt.denied;
  rsp.data = pkt.data;
  rsp.corrupt = pkt.corrupt;
  rsp.source = req.source;
  rsp.a_cycle = req.a_cycle;
  // 三个周期字段语义不同（master.h 义务 6），这里三个都不能用裸 cycle_：
  //   a_cycle      A 握手成立的周期        —— a_chan_tick() 记的 cycle_ - 1
  //   d_cycle      D 握手成立的**线上**周期 —— d_chan_tick() 记的 cycle_ - 1
  //   retire_cycle 本条进入 done() 的周期   —— 就是现在，cycle_
  //
  // master 在 D 上是寄存侧：D.fire() 读到的 *valid / ready 都是上一拍的值，
  // 所以本拍检测到的握手发生在 cycle_ - 1。原来这里写 `d_cycle = cycle_`、
  // `retire_cycle = cycle_ + 1`，两个都晚一拍。
  //
  // 恒等式 retire_cycle == d_cycle + 1 由此自动成立，不是硬编码出来的 ——
  // 原来那对写法也满足它，所以这条断言过去一直绿，掩盖了 d_cycle 的偏移。
  // 真正暴露偏移的是 d_cycle == a_cycle + latency_n。
  rsp.d_cycle = req.d_cycle;
  rsp.retire_cycle = cycle_;
  rsp.txn_index = req.tx_index;

  if (pkt.opcode == OpD::AccessAckData || pkt.opcode == OpD::GrantData) {
    pte->data = pkt.data;
  }
  req.next_state();

  switch (pkt.opcode) {
  case OpD::AccessAck:
  case OpD::AccessAckData:
  case OpD::HintAck:
  case OpD::ReleaseAck:
    source_pool_.free(req.source);
    // 只标失效，容器里的位置留给 d_chan_tick() 统一清理：这里 req 是队列元素的
    // 引用，当场 erase 会让引用悬空（后面还要读它）。
    req.invalidate();
    break;
  case OpD::Grant:
  case OpD::GrantData:
    req.e_sink = pkt.sink;
    // denied 的 Grant：d_param 忽略、权限不变（§9.3.7 / 义务 13）。GrantAck
    // 照旧要回，所以只跳过权限折算，不跳过 e_sink 与状态推进。
    //
    // 原来这里无条件 `pte->p = get_cap_perm(param)`：pkt.denied 被读进了 rsp
    // 却没参与权限决策，于是一条被拒的 Acquire 会让 master 以为自己拿到了
    // 权限 —— 之后对该 line 的 Put 会跳过 Acquire 直接上线，而 manager 那边
    // 从未记它是 holder。
    if (!pkt.denied)
      pte->p = get_cap_perm(static_cast<Cap>(pkt.param));
    break;
  }
  done_.push_back(rsp);
}

/*
  把待发请求通过 A 通道发出去。

  1. 上一拍 present 的 beat 被接受了 ⟹ 退休待发队首、记 a_cycle、推状态机
  2. 还能再发就发下一条：
    2.1 查找或创建 permission entry（level < C 时它只是数据副本）
    2.2 分配 source、算 a_mask、在 fly_reqs_ 尾部建在途条目
    2.3 UL/UH 请求可以流水（多在途、source 互不相同）；Acquire 类独占在途表，
        且可能要先发一条自愿 Release 才轮到它上线（见函数内两处 return）
*/
void TlMaster::a_chan_tick() {

  if (A.has_fired()) {
    // 上一拍的 A beat 已被接受：退休队首、记 a_cycle、推进状态机。
    A.clear_fire();
    // 这里原本**无条件** pop()，没有守卫 pending_req_ 是否为空。
    // 前一版注释声称「事务层没有对应条目就跳过退休」，代码从来没有那么做过 ——
    // 注释和代码相反，这里改成陈述实际行为并留下未做的守卫。
    //
    // 缺守卫的场景：tb 直接改写端口注入激励时，A.is_valid() 不是本层驱动的，
    // 于是能观测到一次事务层并不知道的握手。空 queue 上 pop() / front() 是 UB。
    // 守卫已补上。三行一起进守卫是安全的：本层 present 的前提是
    // `!pending_req_.empty()`，present 到 fire 之间没有任何一处动这个 queue，
    // 所以**本层驱动的**握手在 fire 那拍队首必然还在 —— 守卫对合法流量是纯粹的
    // no-op，只在「握手不是本层驱动的」那种情况下跳过退休，取向同下面
    // d_chan_tick() 的 find_req_by_source() == nullptr 守卫。
    //
    // 不补的后果是 UB 而不是错值，而且只有 ASan 看得见：空 queue 上 pop() 之后
    // `!pending_req_.empty()` 返回真、`front()` 取到未初始化内存，于是
    // active_mask() 拿着 size = 0xbe 崩在自己的前提 assert 上（普通构建里那块
    // 内存恰好是 0，一路静默通过）。TbSelfTest.WaveformColumnsAlign... 就是这么
    // 只在 build-asan 里 abort 的：它手工拨了 master A.valid + slave A.ready。
    //
    // 握手的一定是队尾那条：present 的前提是 !A.is_valid()，所以「已 present
    // 未握手」的至多一条，就是最后建的那条。
    if (!pending_req_.empty() && !fly_reqs_.empty()) {
      pending_req_.pop();
      fly_reqs_.back().set_a_fire_cycle(cycle_ - 1);
      fly_reqs_.back().next_state();
    }
  }
  // no request, push one
  //
  // 三个不 present 的理由：
  //   * fly_rel_ 有效 —— 在途自愿 Release 期间不得对同 line 发 Acquire（义务
  //     14）。这里挡的是**所有** A 请求而不只是同 line 的，图的是让 ReleaseAck
  //     不必和别的 D 响应竞争在途表。保守选择，不是 spec 要求。
  //   * has_coherent_req() —— coherence 事务不流水（见该函数的说明）。
  //   * source 池空 —— alloc() 在池空时 assert 崩掉，流控必须在这里做而不是
  //     拿崩溃兜底。§6.4：响应被接受那一周期 source 仍算在途，归还发生在
  //     handle_d_cmd()（retire 拍，即 d_cycle + 1），所以池空是真的满了。
  if (!A.is_valid() && !pending_req_.empty() && !fly_rel_.is_valid() &&
      !has_coherent_req() && source_pool_.has_free()) {
    Txn &tx = pending_req_.front();
    // 两种「先发 Release，本拍不 present A」的情形。都靠上面那个
    // !fly_rel_.is_valid() 守卫等 ReleaseAck 回来再继续。
    if (tx.opcode == OpA::AcquireBlock || tx.opcode == OpA::AcquirePerm) {
      // coherence 事务要独占在途表：前面还有别的在途请求时先等它们退休。
      if (!fly_reqs_.empty())
        return;
      const uint64_t want_line = address_align(p_, tx.address);
      auto it = pt_.find(want_line);
      const Perm cur = (it == pt_.end()) ? Perm::N : it->second->p;
      // (1) Grow 参数对齐。a_param 是**迁移**而不是目标：NtoB / NtoT 断言"我现在
      //     是 N"，BtoT 断言"我现在是 B"（Table 31/32，规则 COH_GROW_LEGAL）。
      //     手里已经有更多权限时，那条 Acquire 上线就是撒谎 —— 合法的做法是先
      //     自愿 Release 收缩到 Grow 声明的起点，再发。
      //
      //     为什么不能「已经够了就本地命中、不上线」：本项目的事务契约规定
      //     pushed Acquire 的 done() 项来自 Grant{,Data}（CLAUDE.md / 设计文档
      //     §7.5），静默命中会让 done() 少一项，把所有按下标取 done()[k] 的用例
      //     整体错位。
      const Perm need = (static_cast<Grow>(tx.param) == Grow::BtoT) ? Perm::B
                                                                    : Perm::N;
      if (cur > need) {
        start_release(it->second, need);
        return;
      }
      // (2) 容量替换：要 Acquire 一条还没持权的 line，而权限表已满 ⟹ 先驱逐。
      if (!holds_line(want_line) && held_lines() >= cap_lines_ &&
          start_eviction(want_line))
        return;
    }
    // a_mask 一律走 types.h 的 active_mask()：它带 4 条前提 assert（w 是 2 的幂、
    // w <= mask_t 位宽、size <= max_size、address 按 size 对齐）。这里曾有一份
    // 名为 make_bit_mask 的第二实现，零 assert 且 size 参数的单位是字节而非
    // log2 —— 两个单位约定共存正是本仓库最想消灭的静默假绿来源。
    if (tx.opcode != OpA::PutPartialData)
      tx.mask = active_mask(p_, tx.address, tx.size);
    tx.source = source_pool_.alloc();

    DataPermCtxPtr pte;
    const uint64_t addr_aligned = address_align(p_, tx.address);
    auto pte_it = pt_.find(addr_aligned);
    if (pte_it == pt_.end()) {
      // TODO: currently we have infinite pt_
      pte = std::make_shared<DataPermContext>(addr_aligned, tx.data, Perm::N);
      // 存 pte，不是在途事务的 pte —— 后者此刻还是**上一条**请求的 entry（首条
      // 请求时是空 shared_ptr）。存错的后果不在这里发作：下一条命中同一 line
      // 的请求会从 pt_ 里取回那个空指针，然后 handle_d_cmd() 的
      // `pte->data = pkt.data` 往空指针写。ASan：
      //   SEGV on unknown address 0x8 ... WRITE ... master.cc in handle_d_cmd
      pt_[addr_aligned] = pte;
    } else {
      pte = pte_it->second;
    }

    // 「先建一条干净的、再逐字段按名填」，形状与 TlSlave::handle_a_chan_cmd()
    // 一致。原来这里走一个 6 位置参数的构造函数 + 一行补 opa，其中三个参数
    // （addr / mask / size）存进去从来没人读，而 (addr, source) 相邻两个整数
    // 写反不产生任何诊断。
    //
    // valid 必须显式置位：类内默认初值是 false（那是复位值），原来由构造函数的
    // `valid(true)` 承担。漏掉它 idle() 会立刻返回真、find_req_by_source() 找不到这一条。
    fly_reqs_.emplace_back();
    MasterInFlightReq &req = fly_reqs_.back();
    req.valid = true;
    req.source = tx.source;
    req.tx_index = next_tx_index_++;
    req.pte = pte;
    // next_state() 用 opa 决定 D 之后要不要进 InChanE：
    //   if (opa == AcquireBlock || opa == AcquirePerm) state = InChanE;
    // 少了这一行该条件恒假 ⟹ 收到 Grant 后永远不进 E ⟹ GrantAck 一条都不发
    // （义务 13）。
    req.opa = tx.opcode;
    // LRU 时间戳。start_eviction() 拿它选牺牲者；不打这一下，替换策略退化成
    // 「unordered_map 的遍历顺序」，同一份激励换个 libstdc++ 版本就换个受害者。
    pte->used_cycle = cycle_;
    A.signal().from_txn(tx);
    A.set_valid();
  }
}

/*
  B,C channel与A,D,E
  channel是独立的，所以有独立的request状态fly_prob_req_，同样，
  为了实现简单，当前只同时支持一个在途请求
  1. 如果B通道有消息就接收，根据消息来创建fly_prob_req_，
  2. 设置ready信号
*/
void TlMaster::b_chan_tick() {
  // 这里原本贴着一段讲 **D 通道** d_source 回声的注释（提到 abs_idx_map，那个
  // 成员已经删了）—— 是从 d_chan_tick() 抄过来忘了改的，整段与本函数无关。
  //
  // 本函数实际做的事：收 Probe → 建 fly_prob_req_ → 按「无在途 Probe」置
  // B.ready。真正属于本通道的两条待办：
  //   * B 是寄存侧输入，按 master.h 义务 12 的同构论证也需要 skid buffer；
  //     当前靠「至多一个在途 Probe」+ ready 回压顶着。
  if (B.fire()) {
    auto pkt = B.get_signal();
    auto ask_perm = get_cap_perm(static_cast<Cap>(pkt.param));
    // 这里原来是 `assert(pte_it != pt_.end())` + `assert(ask_perm <= old_perm)`，
    // 两条都违反义务 15/18 的取向：B 是接收侧，「探一条本 master 没有的 line」
    // 或「探一个比当前权限更高的 cap」都该由 monitor / coh checker 报违规，接收
    // 侧不该崩（slave.h 义务 11 是同一类事故的先例）。
    //
    // 而且这两种形态在**合规**流量里就会出现：自愿 Release 与 manager 的 Probe
    // 在线上交错时（§9.2 Figure 30 的撞车），Probe 到达时本地权限可能已经落到
    // N。spec 给的答案不是崩，是回一条不收缩的 Report（NtoN / BtoB），由下面
    // c_chan_tick() 的 `want >= cur ⟹ Report` 分支产出。
    auto pte_it = pt_.find(address_align(p_, pkt.address));
    DataPermCtxPtr pte;
    if (pte_it == pt_.end()) {
      pte = std::make_shared<DataPermContext>(address_align(p_, pkt.address), 0,
                                              Perm::N);
      pt_[address_align(p_, pkt.address)] = pte;
    } else {
      pte = pte_it->second;
    }

    // 先整体复位再逐字段填。**复位那一步不能省**：fly_prob_req_ 是复用的成员，
    // 漏掉会让上一条 Probe 的 opc / data 留给下一条（形状同 slave 侧
    // probe_masters 那个跨事务残留 bug）。原来这一步由构造函数的返回值赋值
    // 顺带完成，代价是一个 5 位置参数、其中 mask 存了没人读的构造函数。
    fly_prob_req_ = MasterInFlightProbe();
    fly_prob_req_.valid = true;
    fly_prob_req_.addr = pkt.address;
    fly_prob_req_.source = pkt.source;
    fly_prob_req_.size = pkt.size;
    fly_prob_req_.pte = pte;
    fly_prob_req_.opb = pkt.opcode;
    fly_prob_req_.ask_perm = ask_perm;
  }
  B.set_ready(!fly_prob_req_.is_valid());
}

/*
  C 通道上有两族消息共用一个端口，优先级不对称（义务 12 / 14）：

    自愿 Release{,Data} —— 由容量替换触发，优先。
    ProbeAck{,Data}     —— 有在途 Release（未收 ReleaseAck）时**必须推迟**到
                           ReleaseAck 之后（§9.2 Release 条 / Figure 30）。

  握手退休时要知道刚才 present 的是哪一族：has_fired() 只说「握手了」。所以在
  present 那一刻记 c_presented_release_，退休时按它分流。
*/

void TlMaster::c_chan_tick() {

  if (C.has_fired()) {
    C.clear_fire();
    if (c_presented_release_) {
      // Release 上线了，从这一刻起等 ReleaseAck。fly_rel_ 仍然 valid ——
      // 义务 14 的三条禁令覆盖的是「发出后到 Ack 前」的整个区间。
      fly_rel_.awaiting_ack = true;
    } else {
      fly_prob_req_.invalidate();
    }
    c_presented_release_ = false;
  }

  if (!C.is_valid() && fly_rel_.is_valid() && !fly_rel_.awaiting_ack) {
    ChanC c_req;
    // Release 是整条 line 的单拍传输（D3 / 规则 C_ACQ_MASK_FULL）：size 取
    // max_size()、address 取对齐后的 line，不能抄触发驱逐的那条请求的 a_size。
    c_req.address = fly_rel_.line;
    c_req.size = p_.max_size();
    c_req.source = fly_rel_.source;
    c_req.opcode = fly_rel_.opc;
    c_req.param = fly_rel_.param;
    c_req.data = fly_rel_.data;
    c_req.corrupt = false;
    C.set_valid();
    C.set_signal(c_req);
    c_presented_release_ = true;
    return;
  }

  // 有在途 Release 时不回 ProbeAck（义务 12 第一条）。撞车的另一半在
  // b_chan_tick()：那边照旧收下 Probe 并建 fly_prob_req_，只是压在这里不发。
  if (!C.is_valid() && fly_prob_req_.is_valid() && !fly_rel_.is_valid()) {
    auto pte = fly_prob_req_.pte;
    if (pte->dirty && fly_prob_req_.opb == OpB::ProbeBlock) {
      fly_prob_req_.opc = OpC::ProbeAckData;
      fly_prob_req_.data = pte->data;
    } else {
      fly_prob_req_.opc = OpC::ProbeAck;
    }
    ChanC c_req;
    c_req.address = fly_prob_req_.addr;
    c_req.corrupt = false;
    c_req.data = fly_prob_req_.data;
    c_req.opcode = fly_prob_req_.opc;
    c_req.size = fly_prob_req_.size;
    c_req.source = fly_prob_req_.source;
    // c_param 是两套编码共用一个 3-bit 域（Table 33）：真的收缩了权限报 Prune
    // （TtoB/TtoN/BtoN），权限没变则必须报 Report（TtoT/BtoB/NtoN）。少了 Report
    // 这一半的后果不是错值而是 abort —— make_prune_perm(B, B) 落在它自己的
    // `assert(false)` 上。触发条件是「Probe 要的 cap 正好等于当前权限」，多
    // sharer 才有：三个 B 持有者里被探 toB 的那两个都会走到这里。
    //
    // 判据是 `want >= cur` 而不是 `want == cur`：撞车时 Probe 要的 cap 可能比
    // 当前权限**更高**（探 toB 而本地已经因 Release 落到 N），那也没有任何权限
    // 可收缩，同样报 Report。权限本身取 min(cur, want)——只会降，不会因为一条
    // Probe 反而升上去。
    const Perm cur_perm = fly_prob_req_.pte->p;
    const Perm want_perm = fly_prob_req_.ask_perm;
    const bool shrinks = want_perm < cur_perm;
    c_req.param = shrinks ? static_cast<uint8_t>(
                                make_prune_perm(cur_perm, want_perm))
                          : static_cast<uint8_t>(make_report_perm(cur_perm));
    if (shrinks)
      fly_prob_req_.pte->p = want_perm;
    C.set_valid();
    C.set_signal(c_req);
  }
}
/*
  D 通道：寄存侧接收。

  1. ready 恒高。D 上一拍最多一次握手，而本函数当拍就把收到的 beat 处理完，
     所以「输入缓冲余量」恒有 —— 义务 4/5（ready 只由余量决定、不得无限期拉低）
     结构性满足。
  2. fire 之后按 opcode 分流：
    2.1 ReleaseAck —— 属于 fly_rel_，与 A 事务的在途表无关
    2.2 其余按 d_source 找在途条目（find_req_by_source）：Grant{,Data} 之后还要回 GrantAck，
        条目留到 E 通道；其他响应当场退休并归还 source
    2.3 每条响应都追加一项 done()，权限/数据折算进 pte
*/
void TlMaster::d_chan_tick() {
  if (D.fire()) {
    // 在途表为空却观测到 D 握手，是对侧的协议违规（§6.4：d_source 必须回声某个
    // 在途请求）。报违规是 monitor 的职责（D_SOURCE_ECHO），**接收侧不得为此
    // 崩掉** —— 这里只是不把它当成一次退休。
    //
    // 原来是 `assert(fly_req_.is_valid())`，而 tb 可以直接改写端口注入激励：
    // test_tb.cc 的 WaveformColumnsAlignAcrossValidAndInvalidRows 就手工拨了
    // slave_->D.set_valid() + master_->D.set_ready() 来制造一行两侧皆 valid 的
    // 波形，于是这条 assert 把一个纯粹检查波形列对齐的用例打成 abort。
    //
    // 取向同 slave.h 义务 11 / xbar.h 义务 12：接收侧的过度防御会把测试基础
    // 设施本身变成故障源（stub_master 手写 valid && ready 让真 slave 被误判
    // 违反 §5 rule 2，是同一类事故的先例）。
    //
    // ReleaseAck 先分流：它回声的是自愿 Release 的 c_source，与 A 事务的在途表
    // 无关，而且可以在完全没有 A 事务在途时到来（驱逐是 master 自发的）。原来
    // 它落在 handle_d_cmd() 里跟 AccessAck 同一支，会把在途 A 事务判成已完成。
    const ChanD &pkt = D.get_signal();
    if (pkt.opcode == OpD::ReleaseAck) {
      if (fly_rel_.is_valid() && fly_rel_.awaiting_ack)
        handle_release_ack();
    } else if (MasterInFlightReq *req = find_req_by_source(pkt.source)) {
      // cycle_ - 1：见 handle_d_cmd() 里对三个周期字段的说明。cycle_ == 0 时
      // D.fire() 不可能为真（本拍之前没人驱动过 D.valid / D.ready）。
      assert(cycle_ > 0 && "D handshake cannot be observed on cycle 0");
      req->set_d_fire_cycle(cycle_ - 1);
      handle_d_cmd(*req, pkt);
    }
    // 退休已完成的条目。放在这里而不是 handle_d_cmd() 里：那边持的是元素引用，
    // 当场 erase 会让它悬空。Grant{,Data} 的条目此刻还 valid（等 GrantAck）。
    while (!fly_reqs_.empty() && !fly_reqs_.front().is_valid())
      fly_reqs_.pop_front();
  }
  D.set_ready();
}

void TlMaster::e_chan_tick() {
  if (E.has_fired()) {
    E.clear_fire();
    // GrantAck 上线 ⟹ 那条 Acquire 彻底结束。coherence 事务独占在途表
    // （has_coherent_req），所以队里那条 InChanE 的就是它。
    for (auto it = fly_reqs_.begin(); it != fly_reqs_.end(); ++it) {
      if (it->state == ReqState::InChanE) {
        source_pool_.free(it->source);
        fly_reqs_.erase(it);
        break;
      }
    }
  }
  if (!E.is_valid()) {
    for (const auto &req : fly_reqs_) {
      if (req.is_valid() && req.state == ReqState::InChanE) {
        E.set_valid();
        E.signal().sink = req.e_sink;
        break;
      }
    }
  }
}

void TlMaster::tick() {

  a_chan_tick();
  if (B.is_bound())
    b_chan_tick();
  if (C.is_bound())
    c_chan_tick();
  d_chan_tick();
  if (E.is_bound())
    e_chan_tick();
  ++cycle_;
}

} // namespace tl
