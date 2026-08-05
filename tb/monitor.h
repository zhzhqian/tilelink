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
  uint64_t a_stall_limit = 64;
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

  // 最近 kWaveDepth 个周期的全部信号，供失败时转储（spec §10）。
  static constexpr size_t kWaveDepth = 32;
  std::string waveform() const;

  const std::unordered_map<uint32_t, Outstanding>& outstanding() const {
    return out_;
  }

 protected:
  void fail(uint64_t cycle, const char* rule, std::string detail);

 private:
  void check_a(uint64_t cycle, const ChanA& s);
  void check_d(uint64_t cycle, const ChanD& s);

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
  std::vector<Beat> wave_;   // 环形：size() <= kWaveDepth
  size_t            wave_head_ = 0;
};

}  // namespace tl
