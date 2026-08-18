#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "monitor.h"
#include "rules.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

// 权限参考模型 checker（设计文档 2026-08-11-tl-c-design.md §7.1）。
//
// 与既有组件的分层：
//   * TlMonitor     —— 单 link 线级合法性（opcode、param、echo、看门狗）
//   * TlXbarChecker —— 跨 link 路由与透传
//   * 本组件        —— 跨 link、跨通道、带状态的一致性语义：per-line × per-master
//                     权限表、脏位、缓存副本、manager 序列化规则（§9.2）
//
// **逻辑时间**：sample() 在每周期末按本周期各通道握手集合折算权限。Probe 发出
// 不立即改表（记录在途 cap），ProbeAck / Release 握手才落权限；Grant 握手落
// 新权限。因此「Grant 时刻」的参考表恒为收齐 ProbeAck 后的 settled 态——
// §9.2 禁止 manager 在 ProbeAck 未收齐时发 Grant，INV-P1/P2 在 Grant 处做
// 严格判定，无需对在途消息打折。
//
// COH_DIR_CONSISTENT（INV-P4）没有独立的运行时检查：directory 是 DUT 内部
// 状态，线上不可见；它的可观测后果（该探没探就 Grant）必然在 Grant 落权限时
// 触发 INV-P1/P2。附录 A 的规则表里没有它，不是漏写。
class TlCohChecker {
 public:
  // 参考模型自己的权限枚举。**刻意不用 `include/tl/types.h` 的 `tl::Perm`**：
  // 那一份是 DUT 的（`TlMaster` 的权限表、manager 的 directory 都用它），
  // 参考模型与被测者共用定义等于让被测者自己出考卷（设计文档 §3.5 的
  // 分离禁令，同 xbar 轮 §6.1）。数值与线上编码无关，只服务于本类的判定。
  enum class Perm : uint8_t { N = 0, B = 1, T = 2 };

  // n_masters >= 1。权限表按 link_id 索引，link_id 即 master 编号。
  explicit TlCohChecker(uint32_t n_masters);

  // 与 fixture 的 slave/scoreboard 同步预置内存初值（GrantData 新鲜度判定的
  // 基准）。地址按 8B line 对齐断言。
  void poke(uint64_t line_addr, data_t data);

  // 上游第 i 条 link：master 的 A/C/E 出口，xbar 的 up_b(i)/up_d(i) 出口。
  void attach_up(uint32_t i, const OutPort<ChanA>& master_a,
                 const OutPort<ChanC>& master_c, const OutPort<ChanE>& master_e,
                 const OutPort<ChanB>& xbar_b, const OutPort<ChanD>& xbar_d);
  // 下游 link：xbar 的 A/C/E 出口，slave 的 B/D 出口。
  void attach_down(const OutPort<ChanA>& xbar_a, const OutPort<ChanC>& xbar_c,
                   const OutPort<ChanE>& xbar_e, const OutPort<ChanB>& slave_b,
                   const OutPort<ChanD>& slave_d);

  // 在全部 tick 与 monitor.sample() 之后、每周期调用一次。
  void sample(uint64_t cycle);

  const std::vector<Violation>& violations() const { return v_; }

  // 测试与 fixture 的只读视图：当前参考权限。
  Perm perm_of(uint32_t master, uint64_t line) const;

 private:
  void fail(uint64_t cycle, const char* rule, std::string detail);

  // ---- 上游事件（权限归属到 master i）----
  void on_acquire(uint64_t cycle, uint32_t m, const ChanA& s);
  void on_probe(uint64_t cycle, uint32_t m, const ChanB& s);
  void on_probeack(uint64_t cycle, uint32_t m, const ChanC& s);
  void on_release(uint64_t cycle, uint32_t m, const ChanC& s);
  void on_grant(uint64_t cycle, uint32_t m, const ChanD& s);
  void on_releaseack(uint64_t cycle, uint32_t m, const ChanD& s);
  void on_grantack(uint64_t cycle, uint32_t m, const ChanE& s);

  // ---- 下游事件（manager 序列化规则，§9.2）----
  void on_dn_acquire(uint64_t cycle, const ChanA& s);
  void on_dn_probe(uint64_t cycle, const ChanB& s);
  void on_dn_probeack(uint64_t cycle, const ChanC& s);
  void on_dn_grant(uint64_t cycle, const ChanD& s);
  void on_dn_grantack(uint64_t cycle, const ChanE& s);

  // Prune/Report param -> (from, to)。param 合法性（0..5）由 monitor 保证；
  // 越界值返回 false，调用方跳过权限判定（monitor 已报，不级联）。
  static bool decode_shrink(uint8_t param, Perm& from, Perm& to);
  static Perm cap_to_perm(uint8_t cap);  // 调用方保证 cap <= 2
  static const char* perm_name(Perm p);

  struct LineState {
    std::vector<Perm> perm;
    // 不跟踪 dirty / 缓存副本：master 的本地写（持 T 时）在线上不可见，
    // 参考模型无从核对。ProbeAckData/ReleaseData 的可验证判据降为「发送方
    // 迁移前权限 == T」（只有 Tip 持有者才可能有脏数据）；数据本身的正确性
    // 由 mem_ 写回链 + COH_GRANT_FRESH 端到端覆盖。
  };
  LineState& line(uint64_t addr);  // 惰性创建（perm 全 N）

  using ML = std::pair<uint32_t, uint64_t>;  // (master, line)

  struct AcqOut {
    OpA     opcode;
    uint8_t grow;   // Grow 参数（0..2）
    uint64_t line;
  };
  // D 通道没有 address 域（Table 9）——Acquire 按 (master, source) 登记，
  // Grant 到达时经它取回 line（§6.4：d_source echo a_source）。
  using MS = std::pair<uint32_t, uint32_t>;  // (master, source)
  std::map<MS, AcqOut> acq_src_;              // 在途 Acquire
  std::map<ML, bool>   acq_line_;             // (m, line) 在途标记（COH_ACQ_SERIAL）
  std::map<ML, uint8_t> probe_pend_;    // 在途 Probe 的 Cap 参数
  std::map<ML, bool> rel_out_;          // 在途自愿 Release（COH_RELEASE_BLOCK）
  std::map<MS, uint64_t> rel_src_;      // (m, c_source) -> line（ReleaseAck 取回）
  std::map<ML, bool> grant_unacked_;    // 已收 Grant 未回 GrantAck

  struct UpPorts {
    const OutPort<ChanA>* a = nullptr;  // master 的 A 出口
    const OutPort<ChanC>* c = nullptr;  // master 的 C 出口
    const OutPort<ChanE>* e = nullptr;  // master 的 E 出口
    const OutPort<ChanB>* b = nullptr;  // xbar 的 up_b(i) 出口
    const OutPort<ChanD>* d = nullptr;  // xbar 的 up_d(i) 出口
  };
  struct DnPorts {
    const OutPort<ChanA>* a = nullptr;  // xbar 的 A 出口
    const OutPort<ChanC>* c = nullptr;  // xbar 的 C 出口
    const OutPort<ChanE>* e = nullptr;  // xbar 的 E 出口
    const OutPort<ChanB>* b = nullptr;  // slave 的 B 出口
    const OutPort<ChanD>* d = nullptr;  // slave 的 D 出口
  };
  std::map<uint32_t, UpPorts> ups_;
  DnPorts dn_{};

  // manager 侧（下游观测）：per-line 序列化状态。D 无 address：line 经
  // dn_acq_src_（d_source -> Acquire 登记的 line）与 dn_sink2line_（d_sink ->
  // line）取回；E 只有 sink，GrantAck 经 dn_sink2line_ 找到对应 line。
  std::map<uint32_t, uint64_t> dn_acq_src_;    // d_source -> line
  std::map<uint32_t, uint64_t> dn_sink2line_;  // d_sink -> line
  std::map<uint64_t, uint32_t> dn_probe_out_;  // line -> 未收齐的 ProbeAck 数
  std::map<uint64_t, bool>     dn_grant_out_;  // line -> Grant 已发未收 GrantAck

  // manager 内存参考（GrantData 新鲜度 / 写回落点）。known=false 时跳过
  // COH_GRANT_FRESH（partial/atomic 副作用不建模，见 .cc 注释）。
  struct MemEnt {
    data_t data = 0;
    bool   known = false;
  };
  std::map<uint64_t, MemEnt> mem_;

  uint32_t n_;
  std::map<uint64_t, LineState> lines_;
  std::vector<Violation> v_;
  bool     have_last_cycle_ = false;
  uint64_t last_cycle_      = 0;
};

}  // namespace tl
