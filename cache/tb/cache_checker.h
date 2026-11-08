#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "cache/config.h"
#include "cache_rules.h"
#include "monitor.h" // tl::Violation / tl::WatchdogLimits
#include "ref_model.h"
#include "tl/port.h"
#include "tl/types.h"

namespace cache {

using tl::ChanA;
using tl::ChanB;
using tl::ChanC;
using tl::ChanD;
using tl::ChanE;
using tl::OutPort;

// cache 层不变式 checker（spec §7.2，规则文本见 cache_rules.h）。
//
// **只吃线上可观测量**：两条 link 的 5 + 2 个出口，加上 fixture 转发的两件事 ——
// 参考模型给出的 `AccessPlan`（accept 拍）与 `Rsp`（退休拍）。没有任何 DUT 内省接口。
//
// 与既有三个 checker 的分工：
//   * `TlMonitor`     —— 单 link 线级（opcode / param / echo / 看门狗）
//   * `TlCohChecker`  —— 权限迁移与 §9.2 序列化（per-line × per-master 参考表）
//   * `TlXbarChecker` —— 跨 link 路由与透传（R1 无 xbar，R2 才用）
//   * 本类            —— cache 层结构：几何 / 替换 / MSHR / directory-data 分离 / 回写 / 时序等式
// 判据：把 cache 换成一个无 tag 的权限表之后规则还成立吗？成立的归前三个，不成立的
// 归这里。
//
// **它同时是参考模型的驱动器。** 线上事件（Grant / Release / ProbeAck / 下游 Get 与
// PutFullData）由本类翻译成 `CacheRefModel::on_*`，于是"谁看线"只有一个答案。
// fixture 不要再自己驱动一遍 —— 驱动两次会让 LRU 时间戳走两步。
class CacheChecker {
public:
  CacheChecker(const CacheParams &cfg, CacheRefModel *ref,
               const tl::LinkParams &up, const tl::LinkParams &down,
               tl::WatchdogLimits w = {});

  // 上游 link（L1 <-> L2）的五个**出口**（谁驱动谁的出口）：
  //   l1_a / l1_c / l1_e —— L1 驱动；l2_d / l2_b —— L2 驱动。
  void attach_up(const OutPort<ChanA> &l1_a, const OutPort<ChanD> &l2_d,
                 const OutPort<ChanB> &l2_b, const OutPort<ChanC> &l1_c,
                 const OutPort<ChanE> &l1_e);
  // 下游 link（L2 <-> DRAM）：l2_a 由 L2 驱动，dram_d 由 DRAM 驱动。
  void attach_down(const OutPort<ChanA> &l2_a, const OutPort<ChanD> &dram_d);

  // fixture 在 accept 拍调用（`push()` 即 accept，spec §5.4），把参考模型的预测
  // 交给 checker。checker 靠它判 Grow 参数、牺牲者、命中级别与三条时序等式。
  void on_accept(const AccessPlan &plan);
  // fixture 在 `done()` 追加新条目的那一拍调用。
  void on_retire(const tl::Rsp &r);

  // 全部 tick 之后每周期调用一次。
  void sample(uint64_t cycle);

  // run_until_idle 收敛之后调用：查在途残留。directory coverage 由独立
  // metadata 模型维护，不能再拿 L2 data residency 代替。
  void check_quiescent(uint64_t cycle);

  const std::vector<tl::Violation> &violations() const { return v_; }

private:
  void fail(uint64_t cycle, const char *rule, std::string detail);

  void handle_up_a(uint64_t cycle, const ChanA &s);
  void handle_up_d(uint64_t cycle, const ChanD &s);
  void handle_up_b(uint64_t cycle, const ChanB &s);
  void handle_up_c(uint64_t cycle, const ChanC &s);
  void handle_up_e(uint64_t cycle, const ChanE &s);
  void handle_dn_a(uint64_t cycle, const ChanA &s);
  void handle_dn_d(uint64_t cycle, const ChanD &s);

  uint64_t line_of(uint64_t addr) const { return cfg_.l1.geom.line_of(addr); }

  CacheParams cfg_;
  CacheRefModel *ref_;
  tl::LinkParams up_, down_;
  tl::WatchdogLimits w_;
  std::vector<tl::Violation> v_;

  const OutPort<ChanA> *up_a_ = nullptr;
  const OutPort<ChanD> *up_d_ = nullptr;
  const OutPort<ChanB> *up_b_ = nullptr;
  const OutPort<ChanC> *up_c_ = nullptr;
  const OutPort<ChanE> *up_e_ = nullptr;
  const OutPort<ChanA> *dn_a_ = nullptr;
  const OutPort<ChanD> *dn_d_ = nullptr;

  // ---- 上游在途 ----
  struct AcqOut {
    uint64_t line = 0;
    uint64_t cycle = 0;
    tl::Grow grow = tl::Grow::NtoB;
  };
  std::map<uint32_t, AcqOut> acq_;  // a_source -> 在途 Acquire
  std::set<uint64_t> acq_lines_;    // 在途 Acquire 覆盖的 line（MSHR_NO_DUP）
  std::map<uint32_t, uint64_t> rel_; // c_source -> line（自愿 Release，等 ReleaseAck）
  std::map<uint32_t, uint64_t> grant_ack_; // d_sink -> line（等 GrantAck）
  std::set<uint64_t> grant_pending_lines_; // L2_LINE_SERIAL

  // ---- accept 拍拿到的预测 ----
  std::map<size_t, AccessPlan> plans_;       // txn_index -> plan
  std::map<uint64_t, AccessPlan> alloc_plan_; // line -> 分配该 MSHR 的那条 plan
  // episode -> 上一条退休的 txn_index（ORD_SAME_ADDR）
  std::map<uint64_t, size_t> last_retired_in_episode_;

  // ---- L2 的 allocate-on-fill 窗口 ----
  //
  // 下游数据回来那一拍记下"若此刻填充会换出谁"，然后 L2 必须在 Grant 之前完成
  // 「PutFullData（若脏）」。L2 data 是 non-inclusive，干净 victim 即使仍被 L1
  // 持有也可以直接替换；判决点在 Grant，因为安装本身
  // 线上不可见 —— Grant 是"这条 line 已经进 L2 了"的最早可观测证据。
  struct PendInstall {
    uint64_t line = 0;
    uint64_t fetch_cycle = 0;
    bool denied = false;
    bool has_victim = false;
    uint64_t victim_line = 0;
    bool victim_dirty = false;
    bool wb_seen = false;     // 看到对牺牲者的 PutFullData
    // 窗口开着期间出现了一次**没人认领**的回写/Probe。
    //
    // 只为 denied 窗口服务：allocate-on-fill 之下，一条被拒的取数根本不该挑牺牲者，
    // 所以它的窗口里不该有任何驱逐动作。但"这次回写属于哪次取数"线上并不自带标记，
    // 于是判据只能是**归属法**：能被某个非 denied 窗口认领（victim_line 匹配）的回写
    // 是合法的，认领不到而又恰有 denied 窗口开着的，就记在它头上。
    // 这是一条启发式，代价说清楚：若某个 DUT 改成 allocate-on-miss（回写早于取数
    // 返回），它会误报 —— 而那种实现本身就违反义务 10。
    bool orphan_evict = false;
  };
  std::map<uint64_t, PendInstall> pend_install_; // line -> 窗口
  std::map<uint32_t, uint64_t> dn_out_;          // 下游 a_source -> line
  std::map<uint32_t, bool> dn_is_write_;         // 下游 a_source -> 是否回写

  // ProbeAckData/ReleaseData 在 L2 data 已缺失时会重新安装该 line。若这次安装
  // 选中了脏 victim，必须看到对应 PutFullData；key=victim，value=新安装 line。
  std::map<uint64_t, uint64_t> upstream_install_wb_;

};

} // namespace cache
