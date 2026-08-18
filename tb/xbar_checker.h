#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "monitor.h"
#include "rules.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 跨 link 不变式 checker（设计文档 §5.2 的 11 条，规则文本见 rules.h 的 XBAR_*）。
// 只观察线上信号，无任何 DUT 内省接口。
//
// 与 TlMonitor 的分工：monitor 保持单 link 语义、实例化 N+1 份；跨 link 规则
// （source 重映射、路由、透传、前进性、最小延迟）全部在这里。
//
// 映射公式与 ceil_log2 是 tb 自己那份，**刻意不复用 TlXbar 的 private 版本**——
// 参考模型与 DUT 共用实现等于让被测者自己出考卷（设计文档 §6.1）。这两份重复
// 代码各约 3 行，是有意为之，不要「顺手」重构掉。
class TlXbarChecker {
 public:
  // 断言与 TlXbar 构造相同：n >= 1、down.o >= up.o + ceil_log2(n)、down.o <= 31。
  explicit TlXbarChecker(const LinkParams& up, const LinkParams& down,
                         uint32_t n_masters, WatchdogLimits w = {});

  // 上游第 i 条 link：master 的 A 出口、xbar 的 up_d(i) 出口。
  void attach_up(uint32_t i, const OutPort<ChanA>& master_a,
                 const OutPort<ChanD>& xbar_d);
  // 下游 link：xbar 的 A 出口、slave 的 D 出口。
  void attach_down(const OutPort<ChanA>& xbar_a, const OutPort<ChanD>& slave_d);

  // TL-C 通道（level == C 时必须在首次 sample 前调用）。
  // 上游第 i 条 link：master 的 C/E 出口、xbar 的 up_b(i) 出口。
  void attach_up_c(uint32_t i, const OutPort<ChanC>& master_c,
                   const OutPort<ChanE>& master_e, const OutPort<ChanB>& xbar_b);
  // 下游 link：slave 的 B 出口、xbar 的 C/E 出口。
  void attach_down_c(const OutPort<ChanB>& slave_b,
                     const OutPort<ChanC>& xbar_c,
                     const OutPort<ChanE>& xbar_e);

  // 在全部 tick 之后、每周期调用一次。
  void sample(uint64_t cycle);

  const std::vector<Violation>& violations() const { return v_; }

  // ---- tb 侧独立映射（fixture 的下游 A 握手归档也用这两个反解，§7.3）----
  static uint32_t encode(const LinkParams& up, uint32_t link, uint32_t src) {
    return (link << up.o) | src;
  }
  static uint32_t decode_link(const LinkParams& up, uint32_t down_source) {
    return down_source >> up.o;
  }
  static uint32_t decode_source(const LinkParams& up, uint32_t down_source) {
    return down_source & ((1u << up.o) - 1u);
  }
  static uint32_t ceil_log2(uint32_t v);

 private:
  void fail(uint64_t cycle, const char* rule, std::string detail);
  // 除 source 外逐字段比较（义务 10 的透传判据）。
  static bool a_payload_eq(const ChanA& x, const ChanA& y);
  static bool d_payload_eq(const ChanD& x, const ChanD& y);
  static bool b_payload_eq(const ChanB& x, const ChanB& y);
  static bool c_payload_eq(const ChanC& x, const ChanC& y);
  void handle_up_d(uint64_t cycle, uint32_t link, const ChanD& sig);
  void handle_down_a(uint64_t cycle, const ChanA& sig);
  void handle_up_b(uint64_t cycle, uint32_t link, const ChanB& sig);
  void handle_down_c(uint64_t cycle, const ChanC& sig);
  void handle_down_e(uint64_t cycle, const ChanE& sig);

  LinkParams up_, down_;
  uint32_t   n_;
  WatchdogLimits w_;

  struct UpLink {
    const OutPort<ChanA>* a = nullptr;
    const OutPort<ChanD>* d = nullptr;
    const OutPort<ChanB>* b = nullptr;  // xbar 的 up_b(i) 出口
    const OutPort<ChanC>* c = nullptr;  // master 的 C 出口
    const OutPort<ChanE>* e = nullptr;  // master 的 E 出口
  };
  std::vector<UpLink>     links_;
  const OutPort<ChanA>*   dn_a_ = nullptr;
  const OutPort<ChanD>*   dn_d_ = nullptr;
  const OutPort<ChanB>*   dn_b_ = nullptr;  // slave 的 B 出口
  const OutPort<ChanC>*   dn_c_ = nullptr;  // xbar 的 C 出口
  const OutPort<ChanE>*   dn_e_ = nullptr;  // xbar 的 E 出口

  std::vector<Violation>  v_;

  using Key = std::pair<uint32_t, uint32_t>;  // (link, up_source)
  struct UpAPending {
    ChanA    sig;
    uint64_t cycle;
    bool     drop_reported = false;
  };
  // 已握手、尚未出现在下游的上游 A beat（XBAR_A_NO_DROP / 匹配 / STALL 豁免）
  std::map<Key, UpAPending> pend_a_;
  // (link, up_source) -> 上游 a_cycle（XBAR_LATENCY_MIN；上游 D 握手时退休）
  std::map<Key, uint64_t> lat_;
  // down_source -> 在途下游请求（XBAR_A_STALL 的豁免判据；下游 D 握手时退休）
  std::map<uint32_t, ChanA> down_out_;
  struct DownDPending {
    ChanD    sig;
    uint64_t cycle;
    bool     drop_reported = false;
  };
  // down_source -> 已握手、尚未出现在上游的下游 D beat（XBAR_D_NO_DROP / 匹配）
  std::map<uint32_t, DownDPending> pend_d_;

  // ---- TL-C ----
  struct BPending {
    ChanB    sig;
    uint64_t cycle;
    bool     drop_reported = false;
  };
  // down_source -> 已握手、尚未出现在上游的下游 B beat（B_NO_DROP / 路由匹配）
  std::map<uint32_t, BPending> pend_b_;
  // (link, opcode, up_source) —— opcode 入 key：ProbeAck 与自愿 Release 的
  // source 命名空间可相撞（§6.4），先按 opcode 分流再匹配（设计文档 §4.2）
  using CKey = std::tuple<uint32_t, uint32_t, uint32_t>;
  struct UPCPending {
    ChanC    sig;
    uint64_t cycle;
    bool     drop_reported = false;
  };
  std::map<CKey, UPCPending> pend_c_;
  struct EPending {
    uint32_t link;
    uint64_t cycle;
    bool     drop_reported = false;
  };
  // sink -> 已握手、尚未出现在下游的上游 E beat（E_NO_DROP / 透传匹配）
  std::map<uint32_t, EPending> pend_e_;

  bool     stall_          = false;
  bool     stall_reported_ = false;
  uint64_t stall_start_    = 0;
  bool     have_last_cycle_ = false;
  uint64_t last_cycle_      = 0;
};

}  // namespace tl
