#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "cache/config.h"
#include "tl/port.h"
#include "tl/types.h"

namespace cache {
using namespace tl;

// L2 cache（唯一，data non-inclusive、metadata-inclusive）。**同时是上游 TL-C
// 的 coherence manager 与下游 TL-UL 的 master** —— 与 `TlXbar`
// 完全同构的双角色部件。
//
// 本文件由设计方交付（端口声明 + 义务清单，无实现）；`cache/src/l2cache.cc`
// 由开发者实现。
//
// ============================ tick 契约 ============================
// 顶层顺序 l1.tick() -> l2.tick() -> dram.tick() -> monitors ->
// checkers，于是四个端口 角色被完全决定（照抄 `include/tl/xbar.h`
// 头注那张表）：
//
//   | 角色      | 对侧 tick 顺序 | 义务同构于           |
//   |-----------|----------------|----------------------|
//   | 上游收 A  | L1 在它之前    | 组合检测握手；slave 收 A |
//   | 上游发 D  | L1 在它之前    | 读得到本周期 d_ready；slave 发 D |
//   | 上游发 B  | L1 在它之前    | 寄存化生成（触发事件的下一拍） |
//   | 上游收 C/E| L1 在它之前    | 组合检测，同 A |
//   | 下游发 A  | DRAM 在它之后  | 寄存检测；master 发 A |
//   | 下游收 D  | DRAM 在它之后  | 寄存检测，**必须有输入缓冲** |
//
// 两条最容易踩的：
//   * 上游 A.ready **不得**组合依赖下游 A.ready（DRAM 在它之后
//   tick，读到的是上周期
//     值，依赖它会引入一拍错位）。
//   * 下游 D.ready 只能由自身缓冲余量决定，且不得因下游 A.valid 为高而拉低
//     （§4.2 点名这是死锁源）。
//
// ============================ 实现义务 ============================
// 继承 `TlSlave` 的义务 1–18（含 coherence manager 那一半：directory、§9.2
// 序列化四条、 Release 撞车收纳、§9.4 隐式 cap、接收侧绝不 assert）与 `TlXbar`
// 的下游义务 5–8。
// **以下是 cache 层新增的**（spec §6.2）：
//
// 1. L2 data tag / data array + LRU，几何见 spec §3.4（默认 64 set × 8 way
//    × 64B = 32KB）。data tag 只描述 L2 数据是否驻留。
//
// 2. 独立 inclusive directory：几何由 CacheParams::directory_geometry() 从上游
//    L1 的 sets/ways 与 n_l1 推出。L1 持有 line 时 directory 必须有 entry，但
//    L2 data array 可以没有；反过来，替换 L2 data way 不再触发
//    back-invalidate。
//
// 3. 时序：accept + tag_latency 拍知道 hit/miss；hit 在 accept + hit_latency
// present
//    上游 D；miss 在 accept + tag_latency + 1 present 下游 A（寄存化，spec
//    §3.3）。
//
// 4. 下游请求形态：填充读一律 Get、size = 6（整 line）、地址 = line
// 起点；回写一律
//    PutFullData、size = 6、mask = full_mask(down)。**不得把上游那条请求的 size
//    / address 原样转发** —— 与 `slave.cc` 的 b_chan_tick() 头注记的是同一个坑
//    （那里是 Probe 抄了 a_size，b_size 被发成 2）。
//
// 5. 多 line 并发、同 line 串行（D13）：txn_slots 个槽，不同 line
// 可同时在途；同一
//    line 的第二条上游请求必须等第一条走完 §9.2 的 per-line 状态机
//    （Idle -> ProbeSent -> 收齐 ack -> GrantSent -> 收 GrantAck -> Idle）。
//
// 6. §9.4 隐式 cap：C 链路上的 Get / Put* / atomic / Intent（非 Acquire）照旧先
// Probe
//    再服务。R1 的 L1 不会发这些（它只发 Acquire 与 Release），但 stub 会 ——
//    **接收侧不得 assert**（`TlSlave` 义务 11/18）。
//
// 7. 回写：脏 line 被驱逐 -> PutFullData 到 DRAM。ProbeAckData / ReleaseData
// 带回的
//    脏数据写进 L2 阵列并置 dirty，**不立即穿透到 DRAM**（write-back）。
//
// 8. denied 传播：下游 AccessAckData{denied} -> 上游 **Grant{denied}**（不是
// GrantData），
//    **不填充自己的阵列、不改 directory**。§9.3.7：denied 的 Grant 其 param
//    被忽略、 权限不变，但 L1 仍须回 GrantAck（checker 规则 DENIED_NO_ALLOC）。
//
// 9. 前进性：上游无未答复消息时不得持续拒收 A（§5 rule 3i）；B/C/E
// 的缓冲与转发义务
//    照抄 `TlXbar` 义务 14。
//
// 10. 递归驱逐（spec §6.3）：一条 CPU store 最坏会连锁出「L1 ReleaseData +
//     L2 data victim 回写 + DRAM 填充」。L2 data 替换本身不再 back-invalidate；
//     只有权限冲突或 dirty Tip owner 使回写存在 stale 风险时才发 Probe。

class L2Directory {
public:
  struct Entry {
    bool valid = false;
    uint64_t tag = 0;
    uint8_t sharers = 0;
    uint8_t tip_owners = 0;

    void add_sharer(uint32_t l1) { sharers = set_bit(sharers, l1); }
    void del_sharer(uint32_t l1) {
      sharers = clr_bit(sharers, l1);
      tip_owners = clr_bit(tip_owners, l1);
    }
    void set_tip(uint32_t l1) {
      add_sharer(l1);
      tip_owners = set_bit(uint8_t{0}, l1);
    }
    void clear_tip(uint32_t l1) { tip_owners = clr_bit(tip_owners, l1); }
    uint8_t get_sharers() const { return sharers; }
    uint8_t get_tip_owners() const { return tip_owners; }
    void reset() { *this = Entry{}; }
  };
  using Location = std::pair<uint32_t, uint32_t>;

  explicit L2Directory(const CacheGeometry &geom)
      : geom_(geom), entries_(static_cast<size_t>(geom.sets) * geom.ways) {
    geom_.check();
  }

  Entry &at(uint32_t set, uint32_t way);
  const Entry &at(uint32_t set, uint32_t way) const;
  std::optional<Location> match(uint64_t addr) const;
  Location allocate(uint64_t addr);
  void erase(uint64_t addr);
  const CacheGeometry &geom() const { return geom_; }

private:
  CacheGeometry geom_;
  std::vector<Entry> entries_;
};

class L2Cache {
public:
  L2Cache(const LinkParams &up, const LinkParams &down, const CacheParams &cfg,
          uint32_t up_o = 0);

  InPort<ChanA> up_a;
  OutPort<ChanD> up_d;
  OutPort<ChanB> up_b;
  InPort<ChanC> up_c;
  InPort<ChanE> up_e;
  OutPort<ChanA> dn_a;
  InPort<ChanD> dn_d;

  void poke(uint64_t addr, const uint8_t *src, size_t n);
  void peek(uint64_t addr, uint8_t *dst, size_t n) const;
  bool idle() const;
  void tick();

private:
  struct Line {
    Beat data;
    uint64_t tag = 0;
    uint64_t stamp = 0;
    bool valid = false;
    bool dirty = false;
    bool reserved = false;
  };
  struct Request {
    uint64_t id = 0;
    ChanA a;
    ChanD d;
    uint64_t tag_at = 0;
    uint64_t respond_at = 0;
    uint64_t probe_at = 0;
    uint8_t probe_todo = 0;
    bool permission_only = false;
    bool tag_checked = false;
    bool data_ready = false;
    bool data_hit = false;
    bool probes_started = false;
    bool response_ready = false;
    bool response_sent = false;
    bool awaiting_e = false;
    Beat data;
  };
  struct Release {
    ChanC c;
    uint64_t respond_at = 0;
  };
  struct DownRequest {
    uint64_t id = 0;
    uint64_t owner = 0; // read: Request ID; write: Install ID (0 = poke)
    uint64_t address = 0;
    uint64_t present_at = 0;
    Beat data;
    bool write = false;
  };
  struct Install {
    uint64_t id = 0;
    uint64_t owner = 0; // 0 = upstream writeback, otherwise a Request ID
    uint64_t address = 0;
    Beat data;
    uint32_t way = UINT32_MAX;
    bool dirty = false;
    bool waiting_writeback = false;
    bool writeback_presented = false;
    uint64_t victim_address = UINT64_MAX;
    uint64_t probe_at = 0;
    uint8_t probe_todo = 0;
  };
  struct Probe {
    uint64_t owner = 0;
    uint64_t address = 0;
    uint32_t link = 0;
    uint32_t source = 0;
    bool active = false;
    bool for_install = false;
  };

  LinkParams up_;
  LinkParams down_;
  CacheParams params_;
  uint32_t up_o_;
  uint64_t cycle_ = 0;
  uint64_t stamp_ = 0;
  uint64_t next_id_ = 1;
  std::vector<Line> lines_;
  L2Directory directory_;
  IdPool source_pool_;
  IdPool sink_pool_;
  std::vector<uint32_t> retired_sinks_;
  std::deque<Request> requests_;
  std::deque<Release> releases_;
  std::deque<DownRequest> down_pending_;
  std::map<uint32_t, DownRequest> down_inflight_;
  std::deque<Install> installs_;
  Probe probe_;

  Line &way(uint32_t set, uint32_t index);
  const Line &way(uint32_t set, uint32_t index) const;
  uint32_t find(uint64_t address) const;
  uint32_t victim(uint32_t set) const;
  Request *request(uint64_t id);
  bool line_busy(uint64_t address) const;
  void retire_outputs();
  void receive_e();
  void receive_c();
  void receive_down();
  void receive_a();
  void check_tags();
  void install_data();
  void execute(Request &req);
  void present_down();
  void present_b();
  void present_d();
  void queue_install(uint64_t address, const Beat &data, bool dirty,
                     uint64_t owner = 0);
  void queue_writeback(uint64_t address, const Beat &data, uint64_t owner);
  void update_directory(uint64_t address, uint32_t link, Perm perm);
  void accept_writeback(uint64_t address, const Beat &data);
  uint32_t link_of(uint32_t source) const { return source >> up_o_; }
  bool in_range(uint64_t address, uint64_t bytes) const;
};

} // namespace cache
