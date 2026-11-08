#include "tl/slave.h"

#include <cassert>
#include <cinttypes> // PRIx64：地址是 uint64_t，在别的平台上未必是 unsigned long
#include <cstdio>
#include <cstring>

namespace tl {

// ===================================================================
// TlSlave 的实现体（TL-C 轮起兼任 coherence manager）。
//
// 通道逻辑按 A/B/C/D/E 拆成五个 *_chan_tick()，tick() 按固定顺序调用；B/C/E
// 在 level < C 时未 bind，由 is_bound() 守卫。
//
// 函数上方的块注释描述**当前实现**，不是待办清单；未做的事一律写成
// TODO/XXX 并说明为什么先不做。理由见 master.cc 头注：本仓库的规格有相当
// 一部分压在注释里，撒谎的注释比缺注释贵。
// ===================================================================

TlSlave::TlSlave(const LinkParams &p, uint64_t base, uint64_t bytes,
                 uint32_t latency_n, uint32_t depth, uint32_t up_o)
    : p_(p), base_(base), bytes_(bytes), latency_n_(latency_n), depth_(depth),
      up_o_(up_o != 0 ? up_o : p.o), mem_(bytes, 0),
      // 池子的容量按 **p.i** 算：它分配的是 d_sink（值域 [0, 2^i)，§6.4），
      // 不是 source —— 别拿 p.o 填。名字原来叫 `sc`，一个说 source 的缩写管着
      // sink，所以这句提醒不得不写在这里；改名之后它才是自解释的。
      sink_pool_(1u << p.i) {
  assert(base % p.w == 0 && "slave base must be bus-width aligned");
  assert(bytes % p.w == 0 && "slave size must be a multiple of bus width");
  assert(p.i >= 1 && p.i <= 6 && "sink pool must fit in uint64_t");
  // 响亮崩掉而不静默钳位（本仓库的验证取向）：up_o_ > p_.o 时重映射会溢出下游
  // source 域，而溢出后的值在线上是完全合法的形态——monitor 只会报 source
  // 越界，追不回这里。
  assert(up_o_ <= p.o && "up.o must not exceed down.o (obligation 9)");
}

void TlSlave::poke(uint64_t addr, const uint8_t *src, size_t n) {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "poke out of range");
  for (size_t i = 0; i < n; ++i)
    mem_[addr + i - base_] = src[i];
}

void TlSlave::peek(uint64_t addr, uint8_t *dst, size_t n) const {
  assert(addr >= base_ && addr + n <= base_ + bytes_ && "peek out of range");
  for (size_t i = 0; i < n; ++i)
    dst[i] = mem_[addr + i - base_];
}

void TlSlave::dump_mem(uint64_t addr, size_t n, const char *tag) const {
  const uint64_t w = p_.w;
  const uint64_t first = addr & ~(w - 1); // 向下对齐到 beat 起点
  const uint64_t last = (addr + n + w - 1) & ~(w - 1); // 向上对齐到 beat 末端

  std::fprintf(stderr,
               "--- mem dump%s%s: 0x%" PRIx64 " +%zu  区间 [0x%" PRIx64
               ", 0x%" PRIx64 ") ---\n",
               tag ? " " : "", tag ? tag : "", addr, n, base_, base_ + bytes_);

  for (uint64_t row = first; row < last; row += w) {
    std::fprintf(stderr, "0x%08" PRIx64 ":", row);
    bool all_in = true;
    Beat beat;
    for (uint64_t i = 0; i < w; ++i) {
      const uint64_t a = row + i;
      if (a >= base_ && a < base_ + bytes_) {
        const uint8_t b = mem_[a - base_];
        std::fprintf(stderr, " %02x", b);
        beat[static_cast<uint32_t>(i)] = b;
      } else {
        std::fprintf(stderr, " --");
        all_in = false;
      }
    }
    // 行末那个 little-endian 组装值的用途是「直接与波形里的 a_data / d_data
    // 逐位对比」，所以它只在两边都是一个 u64 的时候才有意义：w > 8 时波形本身
    // 也不再打整拍值（monitor.cc 的 data 列改成了首 8B + 全拍 hash），而左边
    // 那串逐字节输出已经是完整信息，再拼一个 8 字节的截断值只会误导。
    if (!all_in)
      std::fprintf(stderr, "  | (含区间外字节，不给整拍值)\n");
    else if (w <= 8)
      std::fprintf(stderr, "  | 0x%016" PRIx64 "\n", u64_of_beat(beat));
    else
      std::fprintf(stderr, "  | (w > 8：整拍值见左侧逐字节)\n");
  }
}

// read / write 是一对镜像：同一个 (addr, mask) 下 write 后 read 必须还原。
//
// 三处与原实现的差别，都是为了让「镜像」这件事在代码形状上看得出来：
//   * 宽度取 p_.w，不再写死 8。原来两个函数各写死一次 `8` 与一次 `0xff`，
//     w 若改成 4，read 会去摸 mem_[off+4..7]（beat 之外的字节）。
//   * 两边都是「低位 lane → 低位字节」的正序循环。原来 read 是 int 倒序 +
//     `data <<= 8`、write 是 uint64_t 正序 + `data >>= 8`，两个方向要分别在
//     脑子里推一遍才能确认互逆。
//   * 位测试走 test_bit()，不再手写 `mask & (1 << idx)`（idx 为 int 时会踩
//     -Wsign-conversion）。
//
// 前提由 assert 强制而非静默钳位（本仓库的验证取向）：addr 必须落在
// [base_, base_ + bytes_) 内且整个 beat 都在范围内。越界访问 mem_ 只有 ASan
// 看得见，而 ASan 不是每一跑都开。
void TlSlave::read(uint64_t addr, Beat &data, mask_t mask) const {
  assert(addr >= base_ && addr + p_.w <= base_ + bytes_ &&
         "read beat out of slave range");
  // 整拍清零而不是只清 [0, w)：Beat 的不变式是「高于 w 的字节恒 0」（types.h），
  // 而 operator== 无条件比全部 64 字节。少了这一句，data 里上一次调用的残留会
  // 让一次比较在 w 之外的字节上失配 —— 现象是"数据错了"，原因在这一行。
  data = Beat{};
  const uint64_t off = addr - base_;
  for (uint32_t idx = 0; idx < p_.w; ++idx)
    if (test_bit(mask, idx))
      data[idx] = mem_[off + idx];
}

void TlSlave::write(uint64_t addr, const Beat &data, mask_t mask) {
  assert(addr >= base_ && addr + p_.w <= base_ + bytes_ &&
         "write beat out of slave range");
  const uint64_t off = addr - base_;
  for (uint32_t idx = 0; idx < p_.w; ++idx)
    if (test_bit(mask, idx))
      mem_[off + idx] = data[idx];
}

// handle_arith_op / handle_log_op 与 split_64 / merge_64 已合并进 slave.h 的
// atomic_apply()：那两份实现逐行 90% 相同，只差有符号/无符号与操作码表。

// static：不碰任何成员。原来是非 static 成员函数，于是"它会不会读 directory /
// p_"这个问题只能靠通读函数体回答。
TlSlave::PermPlan TlSlave::plan_perm(Grow req, Perm cur) {
  // cap 无条件先定下来。它只由请求方要的权限决定（NtoB 容得下共享 → 探到 B；
  // NtoT / BtoT 要独占 → 探到 N），与要不要 Probe 无关。
  //
  // 原来只在 need_probe 那一路写 send（那时它是个出参），于是「不需要 Probe」
  // 的两支会把上一条事务的 probe_cap 原样留给下一条 —— 与 probe_masters 同一
  // 形状的跨事务残留。改成返回结构体之后这类漏写在结构上就不可能了：三个字段
  // 每条 return 路径都必须给值。
  const Cap cap = (req == Grow::NtoB) ? Cap::toB : Cap::toN;
  // manager 自己持 T ⟹ 没有任何 master 持有这条 line ⟹ 直接给，不必 Probe。
  if (cur == Perm::T)
    return {false, req == Grow::NtoB ? Perm::B : Perm::N, cap};
  // 已有共享者、而请求方也只要共享 ⟹ 再加一个 sharer 就行。
  if (req == Grow::NtoB && cur == Perm::B)
    return {false, Perm::N, cap};
  return {true, get_cap_perm(cap), cap};
}

// a_opcode → 四个固定属性。纯函数，不碰成员（见 slave.h 的 OpPlan 头注）。
//
// 起手是一个**全默认**的 OpPlan 而不是靠 switch 覆盖全部枚举子：pkt.opcode 来自
// 线上，tb 可以注入任意值（义务 11 明令接收侧不得为此 assert），那时一支都不走，
// 默认值就是实际生效的配置。原来这件事由函数开头一句 `Grow req_grow =
// Grow::NtoB;` 加上 InflyReq 的成员默认初值分两处承担。
TlSlave::OpPlan TlSlave::plan_op(OpA opcode, uint8_t param) {
  OpPlan op;
  switch (opcode) {
  case OpA::Get:
    op.grow = Grow::NtoB;
    op.opd = OpD::AccessAckData;
    op.probe_self = true;
    break;
  case OpA::Intent:
    op.grow = Grow::NtoB;
    op.opd = OpD::HintAck;
    break;
  case OpA::PutFullData:
  case OpA::PutPartialData:
    op.grow = Grow::NtoT;
    op.opd = OpD::AccessAck;
    op.probe_self = true;
    break;
  case OpA::LogicalData:
  case OpA::ArithmeticData:
    op.grow = Grow::NtoT;
    op.opd = OpD::AccessAckData;
    break;
  case OpA::AcquirePerm:
    op.grow = static_cast<Grow>(param);
    op.opd = OpD::Grant;
    // 唯一用 ProbePerm 的地方：请求方声明整块将被覆写（§9.3.2），所以 holder
    // 的副本不需要连数据一起回收。义务 15 的另一半由 master 侧对上：它只在
    // opb == ProbeBlock 时才可能回 ProbeAckData。
    op.opb = OpB::ProbePerm;
    break;
  case OpA::AcquireBlock:
    op.grow = static_cast<Grow>(param);
    // Block / Perm 后缀问的是「要不要数据」，不是权限等级（docs/tilelink-
    // messages.md）：BtoT 的请求方已经有块，回 Grant 就够；NtoB / NtoT 手里
    // 什么都没有，必须 GrantData。原来这个三目是反的，而 do_a_chan_op() 无论
    // opd 是哪个都会填 d_data，于是「数据对、opcode 错」——断言 data 的用例
    // 照样绿，只有断言 opcode 的那几条报红。
    op.opd = op.grow == Grow::BtoT ? OpD::Grant : OpD::GrantData;
    break;
  }
  return op;
}

// 按名赋值而不是 `return {unmap_link(x), unmap_source(x)}`：两个字段同为
// uint32_t，位置写反不产生任何诊断（见 slave.h 的 SourceHalves 头注）。
TlSlave::SourceHalves TlSlave::split_source(uint32_t down_source) const {
  SourceHalves half;
  half.link = unmap_link(down_source);
  half.source = unmap_source(down_source);
  return half;
}

// 只做构造，见 slave.h 的头注。probe_masters / probe_acked / state / rsp /
// rsp_ready 一律留默认值 —— 那些是「事务开始之后才产生」的状态，而不是从线上
// 这条 beat 抄下来的。原来这里有三行显式清零（probe_masters / probe_acked /
// probe_self），因为那时是往一个复用的成员上逐字段赋值；现在每条事务都是一个新
// 建的 InflyReq，跨事务残留在结构上就不可能了。
TlSlave::InflyReq TlSlave::make_req(const ChanA &pkt, const DataPermCtxPtr &pte,
                                    const OpPlan &op,
                                    const PermPlan &perm) const {
  InflyReq r;
  r.valid = true;
  const SourceHalves half = split_source(pkt.source);
  r.m_link = half.link;
  r.source = half.source;
  r.addr = pkt.address;
  r.size = pkt.size;
  r.pte = pte;
  r.ready_cycle = cycle_ + latency_n_;
  // 三个线上字段无条件抄下来，不按 opcode 挑。do_a_chan_op() 用 mask 决定写哪些
  // byte lane（PutPartialData 的 lane 选择完全来自它）、用 param 查 ALU 操作码。
  // 原来只在 Put / Atomic 两支里写，别的 opcode 会留着上一条事务的值 —— 今天
  // 没发作只因为读点的条件恰好等于写点的条件，那是下一次改动的陷阱。
  r.opa = pkt.opcode;
  r.mask = pkt.mask;
  r.data = pkt.data;
  r.param = pkt.param;
  // 以下四个来自两份 plan。opa / opd / opb 三个 opcode 缺任何一个的后果都不是
  // 编译错误：漏 opa 则 do_a_chan_op() 的 switch 全部按 Get 服务（内存不被写、
  // 返回读出来的旧值）；漏 opb 则 Probe 恒发默认的 ProbeBlock（值恰好合规，所以
  // 全绿）。
  r.opd = op.opd;
  r.opb = op.opb;
  r.probe_self = op.probe_self;
  r.req_perm = get_grow_perm(op.grow);
  r.next_perm = perm.next;
  r.probe_cap = perm.cap;
  return r;
}

/*
  accept 一条 A 请求：在 fly_reqs_ 尾部建一条在途事务，定下响应 opcode / 要不要
  Probe / 探到什么权限；不需要 Probe 的当场把效果与 payload 也算完（义务 10）。

  四步，每步一个名字：定 pte → plan_op（查 opcode 表）→ plan_perm（定权限计划，
  含 Get 的 cap 特例）→ make_req（建条目）。最后按要不要 Probe 决定初始 state。

  Probe 的 cap 由请求方要的权限决定（plan_perm）：
    1. Get / Hint（NtoB）—— 容得下共享，探到 B
    2. Put / Logic / Arith（NtoT）—— 要独占，探到 N
    3. AcquireBlock / AcquirePerm —— 按 a_param 的 Grow 决定上面两者之一
*/
void TlSlave::handle_a_chan_cmd(const ChanA &pkt) {
  DataPermCtxPtr pte;
  auto addr = pkt.address;
  auto addr_align = address_align(p_, addr);
  auto pte_it = pt_.find(addr_align);
  if (pte_it == pt_.end()) {
    pte = std::make_shared<DataPermContext>(addr, 0, Perm::T);
    pt_[addr_align] = pte;
    // 只在整条 beat 都落在 [base_, base_ + bytes_) 内时才回填 line 数据。
    // 范围外地址一律走 denied（义务 3），do_a_chan_op() 已在最前面 return，
    // 这里再去 read() 就是在 mem_ 之外取字节 —— 原来这一句没有守卫，越界读
    // 只有 ASan 看得见，而返回的垃圾还会被写进 pte->data 留到下一次命中。
    if (range_valid(addr_align, p_.w))
      read(addr_align, pte->data, active_mask(p_, addr_align, p_.max_size()));
  } else {
    pte = pte_it->second;
  }
  const Perm cur_perm = pte->p;
  const OpPlan op = plan_op(pkt.opcode, pkt.param);
  PermPlan perm = plan_perm(op.grow, cur_perm);
  const bool need_probe = perm.need_probe || op.probe_self;
  // 线上 Get 触发的 Probe 分两种目标，cap 不同（按目标二选一在 b_chan_tick()
  // 里做）：
  //   * 第三方 holder —— cap = toB（设计文档 §2.3：「Get 前把脏持有者 Probe 到
  //     B」）。脏的回 ProbeAckData 让 manager 回写后再服务，干净的回 Prune TtoB；
  //     两种都把持有者降到 B —— 读不需要独占，B 就够。
  //   * 请求方自己 —— §9.4 的隐式 cap 是 None，探到 N。
  //
  // probe_cap 这一行今天是**重申**而非改写：Get 在上面映射成 Grow::NtoB，而
  // plan_perm() 对 NtoB 给的也是 toB。留着是因为「Get 的 cap」与「NtoB 的
  // cap」是两件事，下一次动 plan_perm() 不该顺带改掉 Get 的策略。
  //
  // next_perm 保持 cur_perm：Get 不给请求方任何权限，manager 自己那份视图
  // （T = 无人持有 / B = 有共享者 / N = 有人持 T）不该因为一次读而变松。停在 N
  // 是保守的一侧 —— 后面一条 NtoB 会因此被判成需要 Probe，而被探的 holder 回
  // Report BtoB、权限不变，多探一次而已；反向的错（漏探）没有这么便宜。
  //
  // 这里曾经是 cap = toT，理由是「一个第三方的读不该改别人的权限」（§9.3.3 允许
  // 把 cap 定在比对方当前权限更宽松的等级且不产生权限变化）。代价是 COpsTest 两
  // 条断言的 perm == B 不可满足。设计方裁定按 §2.3 走 toB，连带
  // CReleaseRaceTest.WireGetDuringEvictionReleaseWindow 的终态断言改成顺序无关的
  // 形态（理由记在该用例里）。
  //
  // 改的是 plan（而不是建好的条目）：make_req() 因此保持"只做构造"，所有策略
  // 决定都在这一段可见。
  if (pkt.opcode == OpA::Get) {
    perm.cap = Cap::toB;
    perm.next = cur_perm;
  }

  fly_reqs_.push_back(make_req(pkt, pte, op, perm));
  InflyReq &req = fly_reqs_.back();
  // probe_todo() != 0 这一项不是优化，是防死锁：plan_perm() 只看 manager
  // 自己那一个 Perm，不看 directory 里到底有没有别人。典型触发是「唯一的共享者
  // 自己发 AcquirePerm BtoT」—— manager 的 p 是 B ⟹ 判成要 Probe，可要探的
  // holder 只有请求方自己（probe_master() 一律排除请求方），于是 b_chan_tick()
  // 无事可做、state 永远停在 InChanB。少了它，CPermTest.NtoBtoTFullPath 那一类
  // 升级路径直接超预算，而现象（run_until_idle 超时）离原因很远。
  if (need_probe && p_.level == Level::C && req.probe_todo() != 0 &&
      pkt.opcode != OpA::Intent) {
    req.state = ReqState::InChanB;
  } else {
    req.state = ReqState::InChanD;
    // 不需要 Probe ⟹ 效果与响应现在就定下来（义务 10：效果在 accept 时生效）。
    // 需要 Probe 的那一支推迟到 handle_c_chan_cmd() 探完，否则 Grant 会带上
    // ProbeAckData 之前的旧数据。
    apply_a_op(req);
  }
}

/*
  内存副作用 + 响应 payload，一次算完存进 req.rsp；D present 只负责搬上线。
  调用点两个：accept 当拍（不需要 Probe）与探完那拍（需要 Probe，否则 Grant 会带
  上 ProbeAckData 之前的旧数据）。

  为什么不放在 D present 那一拍（本函数出现之前就是那样）——两条理由：

  1. 义务 10（本文件头部第 10 条，§6.5）字面要求「效果必须在 accept 时生效，不能
     推迟到响应发出时」。这是规格侧写下的义务，不靠「有测试红」成立。
  2. 幂等性。present 会因背压保持多拍、也可能被重新驱动；把带副作用的动作放在那
     里，任何「重复 present」的 bug 就从「重发一个 beat」升级成「重复执行副作用」
     —— 多分配一个 d_sink、一条 ADD 1 加成 2。d_chan_tick() 头注记的那次重复
     present 事故（漏判 rsp_ready）在那种形态下就不会只表现成 D_SOURCE_ECHO。

  **实测：当前测试集区分不出 eager 与 lazy。** 把效果挪回 present 那一拍跑全量，
  红的是同一批用例、一条不差。两个原因：
    * 响应严格按 fly_reqs_ 队首出队，所以 lazy 版的效果也是 FIFO 有序的 —— 同地址
      多在途的先后两种设计都对。
    * 唯一能在「accept 之后、present 之前」这个窗口里改内存的是 C 通道写回，而它
      目前**不可达**：master 的 pte->dirty 从来没有任何一处置位（见 master.cc
      make_release() 处的注释），于是 ReleaseData / ProbeAckData 永远不会上线，
      tb 的 TlScoreboard::apply_writeback() 一次都不会被调用。

  所以这两条理由都是「规格要求」+「防将来」，不是在修今天看得见的 bug。等 dirty
  那条待办落地，窗口就打开，届时 scoreboard 在**下游 A 握手**冻结期望值
  （tb/multi_c_tb.cc 的 sb_->apply() 挂在 xbar_->A.has_fired() 上）会直接把 eager
  选中：lazy 版会读到窗口内那次写回之后的值，与冻结值不符。

  历史注释在这里写过两条别的理由，都不成立，别再抄：「latency_n > 0 时两条同地址
  ADD 1 会都读到旧值」（FIFO present 下不会）、「队里第二条的效果会在第一条还没
  答复时被算出来，顺序反了」（那描述的恰好是 eager 自己的行为）。义务 10 那一条
  举的例子同样是这个错例子 —— 结论对，例子错。
*/
void TlSlave::apply_a_op(InflyReq &req) {
  do_a_chan_op(req, req.rsp);
  req.pte->p = req.next_perm;
  req.rsp_ready = true;
}

// 本拍能不能再收一条 A 请求（义务 2 的 depth）。
bool TlSlave::can_accept() const {
  // coherence 事务独占在途表。§9.2 的四条序列化点（有 pending ProbeAck 不发
  // Grant、Grant 未 Ack 不发 Probe……）要求 per-line 状态机，本实现把它简化成
  // 「探针/GrantAck 在途期间完全不收新请求」，并且在 C 链路上退化成单在途。
  // 实现边界，不是 spec 要求 —— 与 master 侧 has_coherent_req() 成对。
  for (const auto &r : fly_reqs_)
    if (r.state != ReqState::InChanD)
      return false;
  if (p_.level == Level::C && !fly_reqs_.empty())
    return false;

  size_t n = fly_reqs_.size();
  // 队首这一拍就要退休 ⟹ 它当拍腾出位置，本拍即可再收一条。
  //
  // 判据用 has_fired() 而不是 `D.is_valid() && D.is_ready()`：后者在有 xbar 的
  // 拓扑上会漏。xbar 在 slave **之前** tick，所以它对上一拍那个 D beat 的
  // fire() 与随后的 set_ready(buf 满 ⟹ 低) 都发生在本拍、且在这里之前 —— 于是
  // 「握手已经成立」的那一拍读到的 ready 恰好是刚被拉低的那个值。has_fired()
  // 是锁存的（port.h：保持到 clear_fire()），而 clear_fire() 在本 tick 更后面的
  // d_chan_tick() 里，所以这里读到的就是「刚刚被取走」。
  //
  // 少了这个旁路，depth == 1 的 slave 会比它该有的慢一拍：退休发生在
  // d_chan_tick()，而 a_chan_tick()
  // 在它之前跑，于是「答完」与「能收下一条」之间 空出一整拍，d_cycle == a_cycle
  // + latency_n + 2 的时序约定（设计文档 §3.6） 就差 1。
  if (n > 0 && !d_presenting_release_ && D.has_fired())
    --n;
  return n < depth_;
}

void TlSlave::a_chan_tick() {

  /* only one coherent request can exist */
  A.set_ready(can_accept());
  if (A.fire()) {
    handle_a_chan_cmd(A.get_signal());
  }
}

/*
  B 通道：按 directory 逐个单播 Probe 给持有该 line 的其他 master。
  每拍最多 present 一条，probe_master() 从 directory 里取出下一个 holder 并把
  它记进 probe_masters；收齐后 is_probe_comp() 为真，不再发。

  Probe 是**整条 line** 的单拍传输（设计文档 §3.4 / D3），所以 size / address /
  mask 三者都由 line 决定，**不能抄发起方那条请求的 a_size / a_address**：
  义务 16 的隐式 cap 场景下，一条 size=2 的 Get 也会触发 Probe，抄过来 b_size
  就发成 2、b_address 可能不对齐，而 monitor 的 full_line_ok() 判的是
  size == max_size() && address 8B 对齐 && mask == 0xFF（规则
  C_ACQ_MASK_FULL）。
*/
void TlSlave::b_chan_tick() {
  // coherence 事务独占在途表（can_accept），所以要探的一定是队首那条。
  if (fly_reqs_.empty())
    return;
  InflyReq &req = fly_reqs_.front();
  // 三个条件缺一不可：还有没探过的 holder（probe_todo）、上一条 Probe 的
  // ProbeAck 已经回来（!probe_outstanding，§9.2 序列化点）、B 上没有未退休的
  // beat。原来的判据是 `!is_probe_comp()`，它只看「有没有探完」——在第一条
  // Probe 的 ack 还没回来时同样为真，于是 n >= 2 个 holder 时会连发。
  if (!B.is_valid() && req.is_valid() &&
      req.state == ReqState::InChanB && req.probe_todo() != 0 &&
      !req.probe_outstanding() && !awaiting_probe_ack_) {
    auto probe_id = req.probe_master();
    assert(req.probe_masters);
    B.set_valid();
    B.signal().address = address_align(p_, req.addr);
    // 整条 line 全部 lane。原来是 req.mask —— 那个字段从未被赋值，恒 0。
    B.signal().mask = full_mask(p_);
    B.signal().opcode = req.opb;
    B.signal().size = p_.max_size();
    B.signal().source = map_source(probe_id, req.source);
    B.signal().param = (probe_id == req.m_link)
                           ? static_cast<uint8_t>(Cap::toN)
                           : static_cast<uint8_t>(req.probe_cap);
    awaiting_probe_ack_ = true;
  }

  if (req.is_probe_comp()) {
    awaiting_probe_ack_ = false;
    B.unset_valid();
    // 探空兜底。accept 那拍目录里确实还有 holder（handle_a_chan_cmd() 的
    // probe_todo() != 0 守卫成立才会进 InChanB），但在 Probe 发出之前那个
    // holder 自愿 Release 走了，目录位被 handle_c_chan_cmd() 清掉 —— 于是
    // probe_todo() 归零、一条 Probe 都发不出去，而 InChanB -> InChanD 只发生在
    // 收到 ProbeAck 时（handle_c_chan_cmd），那条 ProbeAck 永远不会来。
    //
    // 少了这一支就是死锁：队首永远停在 InChanB ⟹ can_accept() 在 level == C 下
    // 恒假 ⟹ 上游 A 再也不被接受。现象是 run_until_idle() 超预算、xbar 报
    // XBAR_A_NO_DROP（「A beat 交给 xbar 后没能上下游链路」），离真正的原因很远。
    //
    // 判据必须是外层这个 is_probe_comp() 而不是 probe_todo() == 0：后者在
    // 「Probe 已 present、ProbeAck 还没回来」时同样为真，那会让 Grant 抢在
    // ProbeAck 前面发出去（§9.2 明禁，coh checker 的 COH_PROBE_SERIAL 会报）。
    //
    // 状态守卫不能省：收到最后一条 ProbeAck 那一拍 is_probe_comp() 也为真，而
    // handle_c_chan_cmd() 已经转过 InChanD 并 apply 过了，这里再 apply 一次就是
    // 重复执行副作用（多分配一个 sink、一条 ADD 1 加成 2）。
    if (req.is_valid() && req.state == ReqState::InChanB) {
      req.state = ReqState::InChanD;
      apply_a_op(req);
    }
  }

  if (B.has_fired()) {
    B.clear_fire();
  }
}

/*
  C 通道：组合侧接收 ProbeAck{,Data} 与 Release{,Data}。

  两族**必须先按 opcode 分流再各自匹配**（义务 17）：ProbeAck 的 c_source 是从
  B 回声来的，用来匹配在途 Probe；Release 的 c_source 是 master 本地新分配的，
  按新请求处理。§6.4 允许两者数值相撞，所以不能先按 source 找。
*/
void TlSlave::handle_c_chan_cmd(const ChanC &pkt) {
  DataPermCtxPtr pte;
  const SourceHalves half = split_source(pkt.source);
  const uint32_t m_link = half.link;
  const uint32_t m_source = half.source;
  const Beat &data = pkt.data;
  // C 通道消息是整条 line（D3），key 与 handle_a_chan_cmd() 必须是**同一把
  // 钥匙**：那边插的是 address_align(p_, addr)，这里原来查的是原始 addr，于是每条
  // Release 都 miss、新建一个 entry，directory 的历史全丢。
  const uint64_t line = address_align(p_, pkt.address);
  auto new_p = get_prune_report_perm(pkt.param);
  auto pte_it = pt_.find(line);
  const mask_t line_mask = full_mask(p_);
  switch (pkt.opcode) {
  case OpC::ProbeAckData:
  case OpC::ProbeAck: {
    awaiting_probe_ack_ = false;
    // ProbeAck 只可能属于队首那条事务（coherence 独占在途表，见 can_accept）。
    // 队空说明对侧发来一条没有对应 Probe 的 ProbeAck —— 那是违规，由 monitor
    // 的 C_ECHO_PROBE 报，接收侧不崩（义务 18）。
    if (fly_reqs_.empty())
      break;
    InflyReq &req = fly_reqs_.front();
    if (pkt.opcode == OpC::ProbeAckData) {
      req.pte->data = data;
      /* writeback data */
      write(line, data, line_mask);
    }
    assert(m_source == req.source);
    // 记 ack + 按 c_param 报告的权限维护 directory（细节见
    // InflyReq::probe_ack）。 这里原来还写了一次 req.opc —— 那个字段只有
    // fly_release_ 那份被 do_release() 读，A 事务这份写完没有任何一处读，删掉。
    req.probe_ack(m_link, new_p);
    // 完成判据换成 is_probe_comp()：既要「没有待探的 holder」也要「没有在途
    // ProbeAck」。原来判的是 `directory 除请求方外为空`，那等于要求每个 holder
    // 都交回 N —— 报 TtoB 的共享者会把它永远卡住（而现在 directory 会留位）。
    if (req.is_probe_comp()) {
      /* probe ok, change perm and so send grant*/
      req.state = ReqState::InChanD;
      // 探完才算效果与 payload：Grant{,Data} 要带的是 ProbeAckData 回写之后的
      // 数据。apply_a_op() 里也会写 pte->p = next_perm。
      apply_a_op(req);
    }
    break;
  }
  case OpC::ReleaseData:
  case OpC::Release:
    fly_release_.valid = true;
    fly_release_.source = m_source;
    // 下面四行原来都没有，各自的后果：
    //   * size —— ReleaseAck 的 d_size 必须回声 c_size（Table 43，规则
    //     D_ECHO_RELEASEACK）。不设就发默认值 0。
    //   * opc  —— do_release() 用 `req.opc == OpC::ReleaseData` 决定要不要回写
    //     脏数据。不设就是默认的 Release，ReleaseData 的数据永远不落内存。
    //   * m_link —— do_release() 用它 clr_bit(directory, m_link)。不设恒为 0，
    //     于是无论哪个 master 发 Release，清掉的都是 link 0 的位。
    //   * addr —— do_release() 的回写地址走 pte->addr；这里把它钉在 line 上，
    //     不再依赖 pte 建立时传的是对齐前还是对齐后的地址。
    fly_release_.size = pkt.size;
    fly_release_.opc = pkt.opcode;
    fly_release_.m_link = m_link;
    fly_release_.addr = line;

    if (pte_it != pt_.end()) {
      pte = pte_it->second;
    } else {
      pte = std::make_shared<DataPermContext>(line, 0, Perm::T);
      pt_[line] = pte; // 原来新建的 entry 没有存回 pt_，下一次访问又是 miss
    }
    // holder 少了一个。**这里绝不能写 `pte->p = new_p`** —— new_p 是
    // get_prune_report_perm(c_param) 的产物，即**master
    // 交回后自己剩下的**权限， 而 pte->p 是**manager 自己对这条 line
    // 的**权限（T = 没有任何 master 持有、 B = 有共享者、N = 有人持
    // T）。两个命名空间恰好用同一个 enum，混用不产生 任何诊断。
    //
    // 混用的后果是死锁：一条 TtoN 的 Release 把 manager 的权限也写成 N（"有人
    // 持 T"），于是下一条同 line 的 Acquire 被 plan_perm() 判成需要
    // Probe，而 directory 里已经没有 holder 可探 —— probe_todo() 恒 0、
    // b_chan_tick() 无事可做、state 永远停在 InChanB。表现是
    // run_until_idle() 超预算，离真正的原因很远。
    //
    // 目录位与权限都在 accept 当拍就更新（§6.5：效果必须在 accept 时生效，不能
    // 推迟到响应发出时）。do_release() 里那句 clr_bit 因此变成幂等的重复动作。
    pte->directory = clr_bit(pte->directory, m_link);
    pte->p = (pte->directory == 0) ? Perm::T : Perm::B;
    if (pkt.opcode == OpC::ReleaseData)
      pte->data = data;
    fly_release_.pte = pte;
    fly_release_.ready_cycle = cycle_ + latency_n_;
    break;
  default:
    break;
  }
}

void TlSlave::c_chan_tick() {
  C.set_ready();
  if (C.fire()) {
    handle_c_chan_cmd(C.get_signal());
  }
}

void TlSlave::do_release(InflyRelease &req, ChanD &d_sig) {
  // 每个字段都要驱动，理由同 do_a_chan_op()：d_sig 是常驻信号（这里传进来的是
  // D.signal() 本身，不是 do_a_chan_op() 那样的新建 ChanD）。
  // Table 43：ReleaseAck 的 d_param 与 d_denied 都是 reserved，必须为 0。
  d_sig.source = map_source(req.m_link, req.source);
  d_sig.size = req.size;
  // Release{,Data} 的强制响应只有这一种（Table 43），所以写常量而不是从在途
  // 条目里取 —— 一个只能取一个值的字段只会让人以为它可配。
  d_sig.opcode = OpD::ReleaseAck;
  d_sig.denied = false;
  d_sig.corrupt = false;
  d_sig.param = 0;
  d_sig.sink = 0;
  d_sig.data = 0;
  if (req.opc == OpC::ReleaseData) {
    write(req.addr, req.pte->data, full_mask(p_));
  }
  req.pte->directory = clr_bit(req.pte->directory, req.m_link);
}

void TlSlave::do_a_chan_op(InflyReq &req, ChanD &d_sig) {
  auto req_bytes = 1U << req.size;
  // 每个字段都要在这里定下来，后面的 switch 只负责覆盖它管的那几个。
  //
  // 这条规矩原来的理由是「d_sig 是 D 端口**常驻**的信号结构，没显式驱动的字段会
  // 原样留着上一条 beat 的值」。那对 do_release() 仍然成立（它拿到的是
  // D.signal()），但对本函数已经不成立：唯一的调用点 apply_a_op() 传进来的是
  // req.rsp，而 InflyReq 由 fly_reqs_.emplace_back() 新建、ChanD 有全套默认成员
  // 初值。规矩照旧保留 —— 下一次有人把本函数接回端口信号（那正是它以前的形态），
  // 逐字段驱动是唯一挡住下面这类残留的东西。
  //
  // 漏 denied 的后果实测过：master 0 一条越界 Put 拿到 denied=1 之后，master 1
  // 紧接着那条**范围内**的 Put 也带着 denied=1 上线，scoreboard 报
  // 「was denied but addr=0x1000 was within range and processable at apply
  // time」。param / sink 同理 —— 一条 Grant 之后的 AccessAck 会带着上一条的
  // d_param，而 Table 19 要求它恒 0。
  d_sig.source = map_source(req.m_link, req.source);
  d_sig.size = req.size;
  d_sig.opcode = req.opd;
  d_sig.denied = false;
  d_sig.corrupt = false;
  d_sig.param = 0;
  d_sig.sink = 0;
  d_sig.data = 0;

  if (!range_valid(req.addr, req_bytes)) {
    d_sig.denied = true;
    d_sig.corrupt = denied_corrupt(req.opd);
    return;
  }
  const uint64_t req_addr_align = address_align(p_, req.addr);
  // 整拍掩码。原来这四处写的是字面量 `0xff` —— 它同时表达了「8 条 lane」与
  // 「整条 beat」两件事，而加宽之后只有后者是本意（w = 64 时 0xff 只盖住 1/8
  // 条 line，剩下 56 字节保持旧值，且 scoreboard 只比 active lane，查不出来）。
  const mask_t line_mask = full_mask(p_);
  const mask_t mask = req.mask;
  auto pte = req.pte;
  // atomic 的 lane 搬运（slave.h atomic_apply 的右对齐契约）：操作数从线上位置
  // 收到 lane 0，结果再放回去。lane_off 由 a_address 与 w 决定，与 mask 一致性
  // 由 atomic_apply 自己校验。
  const uint32_t lane_off = static_cast<uint32_t>(req.addr & (p_.w - 1));
  Beat ori_beat;
  uint64_t res_data = 0;
  switch (req.opa) {
  case OpA::Get:
    write(req_addr_align, pte->data, line_mask);
    read(req_addr_align, d_sig.data, mask);
    pte->directory = set_bit(pte->directory, req.m_link);
    break;
  case OpA::PutFullData:
  case OpA::PutPartialData:
    write(req_addr_align, req.data, mask);
    read(req_addr_align, pte->data, line_mask);
    break;
  case OpA::ArithmeticData:
    write(req_addr_align, pte->data, line_mask);
    d_sig.denied = !is_arith_op_valid(req.param);
    if (d_sig.denied)
      break;
    read(req_addr_align, ori_beat, mask);
    d_sig.data = ori_beat; // 旧值，线上位置（§8.2.1）
    // 宽度门槛挡在**取操作数之前**：beat_get_u64 只做到 8 字节，一条 size = 6
    // 的 atomic 会撞它的 assert 而不是拿到 denied。atomic_apply 内部那份同样的
    // 判据留着（两道，取向同 slave.h 那条「不是冗余」的注释）。
    //
    // 位置是 load-bearing：**必须在 read + d_sig.data 之后**。挡在它们之前会让
    // 被拒的窄 atomic 把 d_data 驱动成 0，而加宽前驱动的是旧值。两者都合规
    // （denied 的 AccessAckData 必然 corrupt=1，d_data 是 don't-care），但 R0
    // 的判据是「w = 8 下逐位不变」—— 实测正是这一处让
    // wave_AtomicTest.SizeBelowMinIsDenied.txt 成为 362 份波形里唯一不一致的
    // 那份（d_data 0x2211 -> 0x0）。
    if (!atomic_size_ok(req.size)) {
      d_sig.denied = true;
      break;
    }
    d_sig.denied = !handle_arith_op(beat_get_u64(ori_beat, lane_off, req_bytes),
                                    beat_get_u64(req.data, lane_off, req_bytes),
                                    res_data, mask, req_bytes,
                                    static_cast<AriOp>(req.param));
    if (!d_sig.denied) {
      Beat res_beat;
      beat_set_u64(res_beat, lane_off, req_bytes, res_data);
      write(req_addr_align, res_beat, mask); // 只改 active lane
      read(req_addr_align, pte->data, line_mask);
      req.next_perm = Perm::T;
    }
    break;
  case OpA::LogicalData:
    d_sig.denied = !is_logic_op_valid(req.param);
    if (d_sig.denied)
      break;
    read(req_addr_align, ori_beat, mask);
    d_sig.data = ori_beat;
    // 同 ArithmeticData：挡板在 read 之后（见那边的注释）。
    if (!atomic_size_ok(req.size)) {
      d_sig.denied = true;
      break;
    }
    d_sig.denied = !handle_log_op(beat_get_u64(ori_beat, lane_off, req_bytes),
                                  beat_get_u64(req.data, lane_off, req_bytes),
                                  res_data, mask, req_bytes,
                                  static_cast<LogOp>(req.param));
    if (!d_sig.denied) {
      Beat res_beat;
      beat_set_u64(res_beat, lane_off, req_bytes, res_data);
      write(req_addr_align, res_beat, mask);
      read(req_addr_align, pte->data, line_mask);
      req.next_perm = Perm::T;
    }
    break;
  case OpA::Intent:
    break;
  case OpA::AcquireBlock:
    d_sig.data = pte->data;
    // 有意贯穿：AcquireBlock 比 AcquirePerm 多带一拍数据（§9.3.7：AcquirePerm
    // 恒回 Grant、不得 GrantData），param / sink / directory 的处理相同。
    [[fallthrough]];
  case OpA::AcquirePerm:
    d_sig.param = static_cast<uint8_t>(make_cap_perm(req.req_perm));
    d_sig.sink = sink_pool_.alloc();
    pte->directory = set_bit(pte->directory, req.m_link);
    break;
  default:
    d_sig.denied = true;
    break;
  };
  if (d_sig.denied)
    d_sig.corrupt = denied_corrupt(d_sig.opcode);
}

/*
  D 通道：组合侧发送。义务 1 —— 请求在周期 T 被接受，响应在周期 T+N 出现在
  D 上。ready_cycle 在 accept 时算成 T + latency_n_，所以门槛是
  「已经到点了」= cycle_ >= ready_cycle。

  方向不能反：原来写的是 `timeout_cycle >= cycle_`（字段那时叫 timeout_cycle，
  也是误导：它不是超时门限而是「最早可发」的时刻）。那个方向在 accept 当拍
  就恒为真（T + N >= T 对任何 N >= 0 成立），于是**任何 latency_n
  都表现成 0**。只有 latency_n == 1 的用例能过，是因为 master 那边 d_cycle 也
  正好晚记了一拍，两个 bug 互相抵消 —— 这是最难查的一类：唯一能过的那个配置
  恰好是默认配置。

  N == 0 仍然是同拍响应：a_chan_tick() 在本函数之前跑，accept 那一拍
  cycle_ == T 而 ready_cycle == T，条件成立（§4.2 明示零延迟 slave 合规）。

  响应按 accept 顺序出队（义务 2：本轮不做乱序），所以只看队首。**必须同时查
  rsp_ready 和 state**：只查 state 会**重复发同一条响应**——握手完成时下面只清
  valid/出队，若判据不带「这条的 payload 已经算好且还没发过」，同一条会被再
  present 一次，而效果是有副作用的（写内存、分配 sink）。

  这个 bug 在 latency_n 恒等于 0 的时候看不见：响应被取走那一拍紧接着就有下一条
  请求被 accept，队首整个换人、state 重算，复发窗口正好被填掉。修好 latency
  之后出现了空闲拍，它立刻在 MultiTimingTest 上表现成
  「d_source=16 没有对应的在途请求」（D_SOURCE_ECHO）。
*/
void TlSlave::d_chan_tick() {
  if (!D.is_valid()) {
    // 判据只有 valid + 到点：Release 只有「在途」与「退休」两态，原来那个
    // `state == InChanD` 是 valid 的第二份拷贝（见 InflyRelease 头注）。
    if (fly_release_.is_valid() && cycle_ >= fly_release_.ready_cycle) {
      D.set_valid();
      do_release(fly_release_, D.signal());
      d_presenting_release_ = true;
      // 这里原来还有一句 `req.pte->p = req.next_perm;` —— 抄自下面那
      // 支，与 Release 无关。Release 的权限在 handle_c_chan_cmd() 里 accept 时
      // 就按 c_param 折算好了；而且自愿 Release 可以在没有任何在途 A 事务时到
      // 来，那时 pte 是空指针。
    } else if (!fly_reqs_.empty()) {
      InflyReq &head = fly_reqs_.front();
      if (head.is_valid() && head.state == ReqState::InChanD &&
          head.rsp_ready && cycle_ >= head.ready_cycle) {
        D.set_valid();
        // payload 与内存副作用在 accept（或探完）那拍就做完了，这里只搬上线。
        D.set_signal(head.rsp);
        d_presenting_release_ = false;
      }
    }
  }
  if (D.has_fired()) {
    // opcode 要在 clear_fire() 之前取：clear_fire() 会退休这个 beat。
    const OpD op = D.get_signal().opcode;
    D.clear_fire(); // 同时清 fired 与 valid，不必再 unset_valid()
    if (op == OpD::ReleaseAck) {
      // 退休的是 Release 那条，不是队首的 A 事务。原来这一支落在下面的 else
      // 里，于是一条 ReleaseAck 的握手会把在途 A 事务判成已完成。
      fly_release_.invalidate();
      d_presenting_release_ = false;
    } else if (!fly_reqs_.empty()) {
      if (op == OpD::Grant || op == OpD::GrantData) {
        // 等 GrantAck（义务 13）：条目留在队首，E 通道收到 GrantAck 才出队。
        fly_reqs_.front().state = ReqState::InChanE;
      } else {
        fly_reqs_.pop_front();
      }
    }
  }
}
void TlSlave::e_chan_tick() {
  E.set_ready();
  if (E.fire()) {
    /* mark coherence handle success */
    if (!fly_reqs_.empty() && fly_reqs_.front().state == ReqState::InChanE)
      fly_reqs_.pop_front();
  }
}

/*
  通道调用顺序是 load-bearing 的，不是随手排的。四条相邻约束来自设计文档
  §3.3 的「消息生成寄存化规则」，缺一不可：

    b 在 a 前 —— A→B 寄存：Probe 最早在 Acquire 握手的**下一拍** present。
                 反过来会让 B.valid 组合依赖本拍收到的 A（D7 明禁）。
    a 在 d 前 —— A→D 允许同周期组合：latency_n == 0 的响应必须在 accept 那一拍
                 就上线（§4.2 明示零延迟 slave 合规）。反过来 accept 发生在 D
                 present 之后，**任何 latency_n == 0 都退化成 1**。
    d 在 c 前 —— C→D 寄存：ReleaseAck 最早下一拍；Grant 也不与 ProbeAck 同拍。
    b 在 c 前 —— C→B 寄存：下一条 Probe 最早在 ProbeAck 的**下一拍** present
                 （§9.2 序列化点）。反过来 c_chan_tick() 清掉
                 awaiting_probe_ack_ 后，同一 tick 里的 b_chan_tick() 会立刻
                 连发第二条 Probe。

  这四条唯一确定 {a,b,c,d} 的顺序为 b → a → d → c。e 放最前：GrantAck 腾出的
  在途表位置本拍即可被 a_chan_tick() 复用（E 优先级最高，A.ready 组合依赖本拍
  的 E 是允许方向）。

  这里原来是 e → d → c → b → a，违反上面第 2、4 条，代价是 11 条用例：5 条
  latency（latency_n == 0 被记成 1）+ 6 条 COH_PROBE_SERIAL（ProbeAck 与下一条
  Probe 同拍）。那个顺序还让两处注释变成谎话 —— d_chan_tick() 头注的
  「a_chan_tick() 在本函数之前跑」与 can_accept() 里 D.has_fired() 旁路的
  「clear_fire() 在本 tick 更后面的 d_chan_tick() 里」都描述的是**本顺序**；
  在旧顺序下前者不成立、后者让整个旁路变成死代码（fired 早被清掉）。
*/
void TlSlave::tick() {
  if (E.is_bound())
    e_chan_tick();
  if (B.is_bound())
    b_chan_tick();
  a_chan_tick();
  d_chan_tick();
  if (C.is_bound())
    c_chan_tick();
  ++cycle_;
}

} // namespace tl
