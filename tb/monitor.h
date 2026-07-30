#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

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

// 规则文本以稳定的短 id 开头，便于测试用 EXPECT_STREQ 精确比对。
namespace rule {
inline constexpr const char* kAOpcode =
    "A_OPCODE Table 12/13: TL-UL a_opcode must be 0 (PutFullData), "
    "1 (PutPartialData) or 4 (Get)";
inline constexpr const char* kAParam =
    "A_PARAM Table 16-18: a_param is reserved and must be 0";
inline constexpr const char* kASize =
    "A_SIZE §7.2.1-3: in TL-UL, a_size cannot be larger than the width of "
    "the physical data bus";
inline constexpr const char* kASource =
    "A_SOURCE §6.4: a_source exceeds the link source id width";
inline constexpr const char* kASourceUnique =
    "A_SOURCE_UNIQUE §6.4: each outstanding request identifier must be unique; "
    "the id is still outstanding on the cycle its response is received";
inline constexpr const char* kAAddrAlign =
    "A_ADDR_ALIGN Table 6 / §4.5: a_address must be aligned to a_size";
inline constexpr const char* kAMaskExact =
    "A_MASK_EXACT §4.5 / §7.2.1-2: for all messages other than PutPartialData, "
    "mask must be HIGH on every active byte lane and LOW elsewhere";
inline constexpr const char* kAMaskSubset =
    "A_MASK_SUBSET §7.2.3: PutPartialData mask bits must be contained within "
    "an aligned region of a_size";
inline constexpr const char* kACorruptGet =
    "A_CORRUPT_GET Table 16 / §7.2.1: a_corrupt is reserved and must be 0 "
    "for Get";
inline constexpr const char* kDOpcode =
    "D_OPCODE Table 12: TL-UL d_opcode must be 0 (AccessAck) or "
    "1 (AccessAckData)";
inline constexpr const char* kDParam =
    "D_PARAM Table 19/20: d_param is reserved and must be 0";
inline constexpr const char* kDSourceEcho =
    "D_SOURCE_ECHO §6.4 / §5.1: d_source must echo the a_source of an "
    "outstanding request; it is illegal to receive a response without "
    "receiving the request";
inline constexpr const char* kDPairing =
    "D_PAIRING Table 15: Get must be answered with AccessAckData and "
    "PutFullData/PutPartialData with AccessAck; these are the only responses "
    "possible";
inline constexpr const char* kDSize =
    "D_SIZE §7.2.4/5: in a request/response message pair, d_size and a_size "
    "must always correspond";
inline constexpr const char* kDCorruptAccessAck =
    "D_CORRUPT_ACCESSACK Table 19: d_corrupt is reserved and must be 0 for "
    "AccessAck, unconditionally (denied is not an exception)";
inline constexpr const char* kDDeniedNeedsCorrupt =
    "D_DENIED_NEEDS_CORRUPT §7.2.5 / §4.4: if d_denied is HIGH on a response "
    "carrying data then d_corrupt must also be HIGH";
inline constexpr const char* kDBeforeRequest =
    "D_BEFORE_REQUEST §4.2: the response may be valid on the same cycle as the "
    "request, but not before";
inline constexpr const char* kDStall =
    "D_STALL §5 rule 3: a master must eventually accept a presented D beat; "
    "the rule-3 exemption requires a higher-priority message in flight, and "
    "the master's D receive side has none in TL-UL";
inline constexpr const char* kNoProgress =
    "NO_PROGRESS §5 forward progress: agents must eventually answer a received "
    "request message";
inline constexpr const char* kAStall =
    "A_STALL §5 rule 3i: a slave must eventually accept a presented A beat; "
    "the rule-3 exemption requires a higher-priority message in flight or "
    "unanswered, i.e. a non-empty outstanding table";
}  // namespace rule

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
