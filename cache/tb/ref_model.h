#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "cache/config.h"
#include "tl/types.h"

namespace cache {

// ============================================================
// cache 层次的参考模型（spec §7.1，决定 D8）。
//
// 它是「命中了没有 / 谁被换出 / 第几拍退休」这三个判据的**唯一权威来源**：DUT 在这些
// 维度上没有自由度，而 tb 绝不读 DUT 内部状态（CLAUDE.md 的分离禁令）。几何 / LRU /
// MSHR 规则在这里**独立实现一遍**，与 `cache/src/` 不共用一行代码 —— 共用等于让被测
// 者自己出考卷。
//
// ---- 为什么是「事件驱动的状态跟踪 + 开环时序预测」而不是纯预测器 ----
// 纯预测器在背压下会给出错误的**结构**预测。反例：
//   accept A(line X) @T      miss，干净时序下 T+26 填充完成
//   accept B(line X) @T+30   无背压 -> 命中；有背压时填充可能拖到 T+50 -> 应当并入 MSHR
// 两种都是合规行为，纯预测器必然报错一个。
//
// 所以状态迁移由**线上事件**驱动（on_l1_fill / on_l1_release / on_l1_probe_ack /
// on_l2_fill / on_l2_evict，fixture 在对应握手拍调用），结构预测在 on_accept() 当拍
// 按当前跟踪状态给出 —— 那部分**任何背压下都有效**。时序预测（retire_cycle）是开环的
// （spec §4.2 的等式 + §4.3 的端口日历），只在无背压的用例里可断言，由
// AccessPlan::timing_exact 标记。
// ============================================================

// 一条 CPU 请求的命中级别。**六个枚举子互斥且穷尽**，`L1Upgrade` 最容易被漏掉：
// 数据在本地但权限不足（读 miss 拿到 B 之后再写同一条 line）——它不搬数据，
// 但确实要发一条 AcquireBlock(BtoT)，下游可观测。
enum class HitLevel : uint8_t {
  L1Hit,     // 数据在、权限够
  L1Upgrade, // 数据在、权限不足（B -> T），发 Acquire(BtoT)，L2 回 Grant 无数据
  L1Merge,   // 同 line 已有在途 MSHR，并入它，**不得**发第二条下游请求
  L2Hit,     // L1 miss、L2 命中
  DramMiss,  // 两级都 miss，穿到 DRAM
  Denied,    // 地址在 DRAM 区间之外：一路 denied，不 allocate、不改权限
};

const char *to_string(HitLevel l);

// on_accept() 的返回：这条请求应当产生的**全部线上可观测后果** + 开环时序。
//
// 字段全部给默认值且**新增一律追加到末尾**（同型相邻字段的位置聚合初始化会静默
// 出错，仓库既有约定）。
struct AccessPlan {
  HitLevel level = HitLevel::L1Hit;
  size_t txn_index = 0;
  uint64_t accept_cycle = 0;
  uint64_t line = 0; // 本次访问的 line 起点

  // ---- 开环时序（spec §4.2 + §4.3）----
  // 只在无背压、无竞争的用例里可断言。timing_exact == false 时 retire_cycle 是
  // 「不早于」的下界，用例应当断言 >= 而不是 ==。
  uint64_t retire_cycle = 0;
  bool timing_exact = true;

  // ---- L1 侧的结构后果 ----
  bool l1_acquire = false; // 该发 AcquireBlock（L1Upgrade / L2Hit / DramMiss）
  tl::Grow l1_grow = tl::Grow::NtoB;
  bool l1_evict = false; // 该发 Release{,Data}（牺牲者权限 != N）
  bool l1_evict_dirty = false;
  uint64_t l1_evict_line = 0;
  uint32_t l1_way = 0; // 本次填充占用的 way（牺牲者所在的 way）

  // ---- L2 侧的结构后果 ----
  bool l2_fetch = false; // L2 该发下游 Get（整 line）
  bool l2_evict = false; // L2 该驱逐一条 line
  bool l2_evict_dirty = false; // 且要 PutFullData 回写
  uint64_t l2_evict_line = 0;
  uint32_t l2_way = 0;

  // 这条请求属于哪一次 MSHR 分配（0 = 不经 MSHR，即 L1Hit）。
  //
  // 存在的理由是 ORD_SAME_ADDR：并入同一个 MSHR 的请求必须按 push 序退休，而
  // 「同一条 line 的两条请求」不足以判定它们同属一次分配 —— 中间可能夹着一次
  // 填充与再次驱逐。episode 号让 checker 不必去猜。
  uint64_t mshr_episode = 0;
  // Uncontended path minimum, independent of speculative port bookings.
  uint64_t earliest_cycle = 0;
  bool needs_tip = false;
};

// 参考 tag 阵列（一层）。
//
// 刻意不带时序：它只回答「谁在、谁脏、下一个牺牲者是谁」。directory 与数据阵列
// 的生命周期独立，另由 RefDirectory 跟踪。时序由
// CacheRefModel 统一算 —— 两件事混在一个类里，LRU 的判据就会不知不觉依赖周期数。
class RefArray {
public:
  static constexpr uint32_t kNoWay = ~0u;

  struct Entry {
    bool valid = false;
    uint64_t tag = 0;
    bool dirty = false;
    tl::Perm perm = tl::Perm::N; // L1 用；L2 恒 T（它是 manager）
    uint64_t stamp = 0;          // LRU：越大越新
    // 被某个在途 MSHR 预定了。**必须有这个位**：同一 set 的第二条 miss 不能挑中
    // 第一条已经选好的 way，否则两次填充落到同一个 way，其中一条的数据凭空消失。
    bool reserved = false;
  };

  explicit RefArray(const CacheGeometry &g);

  // 命中查询：返回 way 或 kNoWay。**不更新 LRU**（查询与访问是两件事，
  // checker 会在不代表访问的地方调它）。
  uint32_t find(uint64_t line) const;
  bool holds(uint64_t line) const;

  // 牺牲者：空位（含 !valid 且 !reserved）优先，否则 stamp 最小的未预定 way。
  // 全部 way 都被预定时返回 kNoWay —— 调用方必须能处理（MSHR 该阻塞了）。
  uint32_t victim(uint64_t line) const;

  Entry &at(uint32_t set, uint32_t way);
  const Entry &at(uint32_t set, uint32_t way) const;
  // line 所在 set 的 way 视图，供用例直接检查 LRU 顺序。
  const Entry &entry_of(uint64_t line, uint32_t way) const;

  void touch(uint64_t line, uint64_t stamp); // 命中/填充时更新 LRU
  void install(uint64_t line, uint32_t way, uint64_t stamp);
  void invalidate(uint64_t line);

  const CacheGeometry &geom() const { return g_; }
  uint32_t set_of(uint64_t line) const { return g_.index_of(line); }

  // 调试：一个 set 的内容，一行一 way。失败信息里比逐个 EXPECT 好读得多。
  std::string dump_set(uint32_t set) const;

private:
  CacheGeometry g_;
  std::vector<Entry> e_; // set-major：e_[set * ways + way]
};

// L2 的 metadata-inclusive directory。它故意独立于 RefArray：L2 data way 被替换
// 时 directory entry 仍须保留，直到最后一个 L1 holder 交回权限。几何按 L1 set
// 建索引，每 set 的 ways = l1.ways * n_l1，因此不会因 L2 data 容量较小而溢出。
class RefDirectory {
public:
  static constexpr uint32_t kNoWay = ~0u;

  struct Entry {
    bool valid = false;
    uint64_t tag = 0;
    uint8_t sharers = 0;
  };

  explicit RefDirectory(const CacheGeometry &g);

  uint32_t find(uint64_t line) const;
  bool holds(uint64_t line) const { return find(line) != kNoWay; }
  uint8_t sharers(uint64_t line) const;
  void add_sharer(uint64_t line, uint32_t l1);
  void del_sharer(uint64_t line, uint32_t l1);

  const CacheGeometry &geom() const { return g_; }

private:
  Entry &at(uint32_t set, uint32_t way);
  const Entry &at(uint32_t set, uint32_t way) const;
  uint32_t allocate(uint64_t line);

  CacheGeometry g_;
  std::vector<Entry> e_;
};

class CacheRefModel {
public:
  explicit CacheRefModel(const CacheParams &cfg);

  // ---------- CPU 请求 ----------
  // fixture 在 L1 accept 的那一拍调用。返回的 plan 同时被 fixture 存下来供 checker
  // 与用例断言。
  //
  // **它有副作用**：更新 LRU、置脏、分配/合并 MSHR、预定 way、往端口日历里插填充拍。
  // 一条请求只能 on_accept 一次。
  AccessPlan on_accept(size_t txn_index, const tl::Txn &t, uint64_t cycle);

  // ---------- 线上事件（fixture 按握手拍调用）----------
  // Grant{,Data} 在上游握手：填充 L1 的预定 way，解决该 MSHR 的等待队列。
  void on_l1_fill(uint64_t line, tl::Perm granted, uint64_t cycle);
  // Denied completes the miss without installing data or changing permission.
  void on_l1_denied(uint64_t line);
  void on_l1_acquire_present(uint64_t line);
  void on_contention(uint64_t line);
  void on_retire(size_t txn_index);
  // Release{,Data} 在上游握手：L1 交回权限（本模型不做静默驱逐，见 spec §5.3）。
  //
  // `remaining` 是**交回之后本地剩下的**权限，由 c_param 折算（Prune/Report -> Perm）。
  // 默认 N 是容量驱逐那一路；但 `Release(TtoB)` 同样合法（为了让接下来那条 Acquire 的
  // Grow 参数成立而只收缩到 B），把它当成 N 会让参考表凭空丢掉一条仍然驻留的 line。
  void on_l1_release(uint64_t line, tl::Perm remaining = tl::Perm::N,
                     bool with_data = false);
  // ProbeAck{,Data} 在上游握手：按 master 报告的权限收缩。
  //
  // `with_data` 决定**脏数据落到哪里**：带数据 ⟹ 那份修改现在归 L2，L2 的脏位必须
  // 置起来。少了它，L2 手里一条其实是脏的 line 在参考模型里是干净的，于是它被换出时
  // 「没看到 PutFullData」这条 WB_NO_LOSS 永远不会报 —— 一个静默失效的规则。
  void on_l1_probe_ack(uint64_t line, tl::Perm reported, bool with_data = false);
  // 下游 AccessAckData 在握手：L2 填充。
  void on_l2_fill(uint64_t line, uint64_t cycle);
  // L2 驱逐一条 line（way 被复用，或回写完成）。
  void on_l2_evict(uint64_t line);

  // ---------- 查询 ----------
  bool l1_holds(uint64_t line) const { return l1_.holds(line); }
  bool l2_holds(uint64_t line) const { return l2_.holds(line); }
  bool directory_holds(uint64_t line) const { return directory_.holds(line); }
  uint8_t directory_sharers(uint64_t line) const {
    return directory_.sharers(line);
  }
  tl::Perm l1_perm(uint64_t line) const;
  bool l1_dirty(uint64_t line) const;
  bool l2_dirty(uint64_t line) const;
  bool mshr_active(uint64_t line) const;
  uint32_t mshr_used() const { return static_cast<uint32_t>(mshr_.size()); }
  bool mshr_full() const { return mshr_used() >= cfg_.l1.mshr_n; }

  const AccessPlan &plan(size_t txn_index) const;
  bool has_plan(size_t txn_index) const;

  const RefArray &l1() const { return l1_; }
  const RefArray &l2() const { return l2_; }
  const RefDirectory &directory() const { return directory_; }
  const CacheParams &cfg() const { return cfg_; }

  // 背压一开，开环时序失效。fixture 在 build() 里按是否配了 ReadyPattern 调它，
  // 之后所有 plan 的 timing_exact 都是 false。
  void set_timing_exact(bool v) { timing_exact_ = v; }

private:
  // 端口占用日历（D12 / spec §4.3）：数据阵列每周期只服务一次访问，填充优先。
  // 少了它，任何含填充的用例都会差 1~2 拍。
  uint64_t next_free_array_slot(uint64_t at) const;
  void occupy_array(uint64_t cycle);

  bool in_dram_range(uint64_t addr, uint64_t bytes) const;
  static bool needs_tip(const tl::Txn &t); // Put* / atomic 要 T（Table 29）
  static bool touches_data(const tl::Txn &t); // Intent 什么都不做（§8）

  // 一条在途 miss。
  struct Mshr {
    uint64_t line = 0;
    uint32_t l1_way = 0;
    uint64_t alloc_cycle = 0;
    // 预测的填充拍（开环）。合并进来的请求按队列位置逐拍退休（单端口）。
    uint64_t fill_cycle = 0;
    // 等待该填充的请求，按 push 序。
    std::deque<size_t> queue;
    bool write_after_fill = false; // 队列里有写 ⟹ 填充后置脏
    uint64_t episode = 0;
    bool acquire_presented = false;
  };

  CacheParams cfg_;
  RefArray l1_;
  RefArray l2_;
  RefDirectory directory_;
  std::map<uint64_t, Mshr> mshr_; // line -> MSHR
  std::map<size_t, AccessPlan> plans_;
  std::map<size_t, uint64_t> array_bookings_;
  std::set<size_t> retired_;
  std::set<uint64_t> array_busy_; // L1 数据阵列被占用的周期
  uint64_t stamp_ = 0;            // LRU 单调计数
  uint64_t episode_ = 0;          // MSHR 分配序号，从 1 开始（0 表示"不经 MSHR"）
  bool timing_exact_ = true;
};

} // namespace cache
