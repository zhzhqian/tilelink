#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "op_info.h"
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

  // wave_[begin, size()) 的格式化。waveform() 与 waveform_full() 只差 begin；
  // end 恒为 size()，故刻意不做成两参数——没人需要中间那一段窗口。
  std::string waveform_range(size_t begin) const;

  LinkParams p_;
  const OutPort<ChanA>* a_ = nullptr;
  const OutPort<ChanD>* d_ = nullptr;
  std::vector<Violation> v_;
  std::unordered_map<uint32_t, Outstanding> out_;

  WatchdogLimits w_;
  bool     d_stalling_       = false;
  bool     d_stall_reported_ = false;
  uint64_t d_stall_start_    = 0;
  bool     a_stalling_       = false;
  bool     a_stall_reported_ = false;
  uint64_t a_stall_start_    = 0;
  bool     have_last_cycle_  = false;
  uint64_t last_cycle_       = 0;

  struct Beat {
    uint64_t cycle;
    bool     a_valid, a_ready, d_valid, d_ready;
    ChanA    a;
    ChanD    d;
  };
  std::vector<Beat> wave_;   // 全量，不设上限（内存边界见设计文档 §11）
};

}  // namespace tl
