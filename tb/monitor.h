#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "op_info.h"
#include "beat_fmt.h"
#include "rules.h"
#include "tl/port.h"
#include "tl/types.h"

namespace tl {

struct Violation {
  uint64_t    cycle;
  const char* rule;    // 具名常量，见 namespace rule
  std::string detail;  // 实际值
};

// 看门狗阈值。做成参数而非常量：重背压测试会合法地拉长在途时间，写死必然误报。
//
// 三个字段同型相邻，位置聚合初始化写错顺序不会有任何编译期诊断。**新增字段一律
// 追加到末尾**——插到中间会静默改变所有已有 `WatchdogLimits{a, b}` 的含义。
// a_stall_limit 就是后加的，因此排在最后而非按 A/D 字母序。
struct WatchdogLimits {
  // 容忍 master 拉低 d_ready 的连续周期数。越过后的下一个停滞周期即报违规。
  // 该值只受 master 自身 D 缓冲行为影响，与背压无关，64 已远超任何合法实现所需。
  uint64_t d_stall_limit = 64;
  // 单事务在途周期上限。需覆盖最差背压组合（percent=10 随机 + latency_n=5 +
  // depth=1），1000 留了充足余量。
  uint64_t outstanding_limit = 1000;
  // 容忍 slave 在**无豁免**（在途表为空）时拉低 a_ready 的连续周期数。
  // 有在途请求时 slave 可无限期拒绝 A（§5.2），那种情况不计入。
  // **0 = 禁用该检测**：挂在 xbar 上游 link 的 monitor 用——正确的豁免判据是
  // 「xbar 在**下游**有未答复消息」，而上游 monitor 看不见下游，照用本检查会
  // 误报（设计文档 §5.4），由 TlXbarChecker 的 XBAR_A_STALL 接管。
  uint64_t a_stall_limit = 64;
  // ---- xbar checker 用（多 master 轮新增，追加到末尾）----
  // A beat 从上游握手到出现在下游的周期上限。默认取宽：N=4 + slave depth=1 时
  // 队尾 beat 合法地等很久；具体用例可自行收紧。
  uint64_t xbar_a_forward_limit = 512;
  // D beat 从下游握手到出现在上游的周期上限。
  uint64_t xbar_d_forward_limit = 512;
  // 义务 11（下游无未答复请求时不得持续拒 A）的容忍周期数。
  uint64_t xbar_a_stall_limit = 256;
  // ---- TL-C 用（追加到末尾）----
  // 容忍 master 拉低 b_ready 的连续周期数。注意 §9.2 只允许 master 推迟
  // ProbeAck 的**发出**（有在途自愿 Release 时），不接受 Probe 本身无豁免。
  uint64_t b_stall_limit = 64;
  // Probe 握手到匹配 ProbeAck{,Data} 握手的周期上限。豁免：同 line 有在途
  // 自愿 Release 时 ProbeAck 合法推迟到 ReleaseAck 之后（§9.2 Release 条）。
  uint64_t probeack_limit = 256;
  // Grant{,Data} 握手到匹配 GrantAck 握手的周期上限。无豁免。
  uint64_t grantack_limit = 256;
  // Release{,Data} 握手到匹配 ReleaseAck 握手的周期上限。无豁免。
  uint64_t releaseack_limit = 256;
  // ---- TL-C 的 xbar 转发看门狗（追加到末尾）----
  uint64_t xbar_b_forward_limit = 512;  // 下游 B 握手到出现在上游
  uint64_t xbar_c_forward_limit = 512;  // 上游 C 握手到出现在下游
  uint64_t xbar_e_forward_limit = 512;  // 上游 E 握手到出现在下游
};

class TlMonitor {
 public:
  struct Outstanding {
    OpA      opcode;
    uint8_t  size;
    uint64_t address;
    mask_t   mask;
    uint64_t a_cycle;
    bool     progress_reported = false;
  };

  explicit TlMonitor(const LinkParams& p, WatchdogLimits w = {});

  // attach 只记下端口地址；对侧 ready 是在 sample() 时才读的，所以 attach 与
  // bind 的先后无所谓。但两者都必须在第一次 sample() 之前完成。
  void attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d);

  // TL-C 链路的额外三通道。level == C 时必须在第一次 sample() 前调用；
  // level < C 时不要调用（保持 nullptr，sample 据此跳过 B/C/E 检查）。
  void attach_c(const OutPort<ChanB>& b, const OutPort<ChanC>& c,
                const OutPort<ChanE>& e);

  // 在 master.tick() 与 slave.tick() 之后调用。
  void sample(uint64_t cycle);

  const std::vector<Violation>& violations() const { return v_; }

  // 波形转储（spec §10）。wave_ 保留**全量**周期历史；kWaveTail 只约束终端输出的
  // 长度——名字曾是 kWaveDepth，那时它同时是环形容量，改成全量保留后继续叫 depth
  // 会让人误以为超出的数据被丢了。
  static constexpr size_t kWaveTail = 32;
  std::string waveform() const;       // 尾部 kWaveTail 拍，给终端
  std::string waveform_full() const;  // 全部周期，给 wave_write 落盘

  const std::unordered_map<uint32_t, Outstanding>& outstanding() const {
    return out_;
  }

 protected:
  void fail(uint64_t cycle, const char* rule, std::string detail);

 private:
  void check_a(uint64_t cycle, const ChanA& s);
  void check_d(uint64_t cycle, const ChanD& s);
  void check_b(uint64_t cycle, const ChanB& s);
  void check_c(uint64_t cycle, const ChanC& s);
  void check_e(uint64_t cycle, const ChanE& s);

  // wave_[begin, size()) 的格式化。waveform() 与 waveform_full() 只差 begin；
  // end 恒为 size()，故刻意不做成两参数——没人需要中间那一段窗口。
  std::string waveform_range(size_t begin) const;

  LinkParams p_;
  const OutPort<ChanA>* a_ = nullptr;
  const OutPort<ChanD>* d_ = nullptr;
  const OutPort<ChanB>* b_ = nullptr;
  const OutPort<ChanC>* c_ = nullptr;
  const OutPort<ChanE>* e_ = nullptr;
  std::vector<Violation> v_;
  std::unordered_map<uint32_t, Outstanding> out_;

  // TL-C 在途表。三通道各一张，key 即该通道的匹配标识（§6.4）：
  //   probe   —— (source, address)，B 的请求由 C 的 ProbeAck 应答
  //   grant   —— sink，D 的 Grant{,Data} 由 E 的 GrantAck 应答
  //   release —— c_source，C 的自愿 Release 由 D 的 ReleaseAck 应答
  struct ProbeOut {
    uint8_t  size;
    uint64_t b_cycle;
    bool     stall_reported = false;
  };
  struct GrantOut {
    uint64_t d_cycle;
    bool     stall_reported = false;
  };
  struct ReleaseOut {
    uint8_t  size;
    uint64_t address;
    uint64_t c_cycle;
    bool     stall_reported = false;
  };
  std::unordered_map<uint64_t, ProbeOut> out_probe_;    // (source << 32) | address
  std::unordered_map<uint32_t, GrantOut> out_grant_;    // d_sink
  std::unordered_map<uint32_t, ReleaseOut> out_rel_;    // c_source

  WatchdogLimits w_;
  bool     d_stalling_       = false;
  bool     d_stall_reported_ = false;
  uint64_t d_stall_start_    = 0;
  bool     a_stalling_       = false;
  bool     a_stall_reported_ = false;
  uint64_t a_stall_start_    = 0;
  bool     b_stalling_       = false;
  bool     b_stall_reported_ = false;
  uint64_t b_stall_start_    = 0;
  bool     have_last_cycle_  = false;
  uint64_t last_cycle_       = 0;

  // 一个**周期**的快照，不是一次 transfer —— 空闲拍也照记（valid/ready 全 0 的
  // 行正是「第几拍开始不对」的依据）。原名叫 Beat，两处不对：spec 里 beat 专指
  // 通道上的一次传输，而 R0 之后 `tl::Beat` 是 beat 的**数据载荷**类型；一个
  // 嵌套的 Beat 会在 TlMonitor 作用域内把 tl::Beat 遮住，于是本文件里想写
  // 载荷类型名时拿到的是波形采样。遮蔽不产生任何诊断。
  struct WaveSample {
    uint64_t cycle;
    bool     a_valid, a_ready, d_valid, d_ready;
    ChanA    a;
    ChanD    d;
    // TL-C 三通道快照。level < C 时保持默认（valid=false），waveform 不打印。
    bool  b_valid = false, b_ready = false;
    bool  c_valid = false, c_ready = false;
    bool  e_valid = false, e_ready = false;
    ChanB b{};
    ChanC c{};
    ChanE e{};
  };
  std::vector<WaveSample> wave_;   // 全量，不设上限（内存边界见设计文档 §11）
};

}  // namespace tl
