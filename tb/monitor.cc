#include "monitor.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <vector>

namespace tl {
namespace {

std::string hex(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
  return b;
}

std::string dec(uint64_t v) { return std::to_string(v); }

}  // namespace

TlMonitor::TlMonitor(const LinkParams& p, WatchdogLimits w) : p_(p), w_(w) {
  // 一次性校验链路参数，让非法配置在构造时就崩，而不是等到仿真中途。
  // 尤其 o >= 32 时 check_a 里的 1u << p_.o 是 UB：实测 o=32 会让每一个合法
  // source 都被误判成越界。
  assert(p.w != 0 && (p.w & (p.w - 1)) == 0 && "bus width must be a power of two");
  assert(p.w <= 8 * sizeof(mask_t) && "bus width exceeds mask_t");
  assert(p.o > 0 && p.o < 32 && "source id width must be in (0, 32)");
}

void TlMonitor::attach(const OutPort<ChanA>& a, const OutPort<ChanD>& d) {
  a_ = &a;
  d_ = &d;
}

void TlMonitor::fail(uint64_t cycle, const char* r, std::string detail) {
  v_.push_back(Violation{cycle, r, std::move(detail)});
}

// op > 7 时顶替表项的「该编码不存在」占位行。
//
// a_opcode / d_opcode 都是 3-bit 域，取值 > 7 物理上不可表示，但 stub 能构造
// 出来。**绝不能用 kAInfo[op & 7] 索引**：那会把 opcode 9 别名成 1
// （PutPartialData）从而漏报违规。Monitor{A,D}OpcodeAboveSevenIsReported
// 两条测试钉着这一点。
//
// 用占位行而非 early return，有两个理由：
//   1. Level::None 让 level_allows 必然为假，自动报出 OPCODE 违规；param_max=0
//      与 corrupt_rule=nullptr 又让后续两项检查的行为与重构前逐字一致。
//   2. early return 会跳过 check_a 末尾的 out_ 登记与 check_d 末尾的 out_.erase。
//      一个 opcode 非法的请求在线上照样占着 source id、照样会被应答 —— 不登记
//      会让它的合法响应被误报成 D_SOURCE_ECHO，不退休会让该 source 复用时再报
//      一次 A_SOURCE_UNIQUE。这正是本文件另外两处注释所反对的「把一个错误级联
//      成两个」。
constexpr AOpInfo kUnrepresentableA{"?",     Level::None, false, 0,
                                    nullptr, OpD::AccessAck};
constexpr DOpInfo kUnrepresentableD{"?", Level::None, false, 0, nullptr};

void TlMonitor::check_a(uint64_t cycle, const ChanA& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  const AOpInfo& info = (op <= 7) ? kAInfo[op] : kUnrepresentableA;

  if (!level_allows(info.level, p_.level)) {
    fail(cycle, rule::kAOpcode,
         "a_opcode=" + dec(op) +
             (op > 7 ? " exceeds the 3-bit a_opcode field"
                     : " (" + std::string(info.name) + ") requires level " +
                           dec(static_cast<uint8_t>(info.level)) +
                           " but link level is " +
                           dec(static_cast<uint8_t>(p_.level))));
  }

  // 两条规则而非一条：param_max == 0 的消息（Get / Put*）其 a_param 是**保留位**
  // （Table 16-18 "Reserved; must be 0"）；param_max > 0 的消息（Atomic / Intent）
  // 其 a_param 是**有效编码**，越界属于取值超出该命名空间（Table 23/25/27）。
  // Table 出处与语义都不同，合成一条会让既有的 A_PARAM 断言与新增的 UH 断言
  // 互相无法区分。
  //
  // 判据是 `>`（不是 `>=`）：param_max 是**含**上限。
  if (s.param > info.param_max) {
    fail(cycle, info.param_max == 0 ? rule::kAParam : rule::kAParamRange,
         "a_param=" + dec(s.param) + " max=" + dec(info.param_max) +
             " for a_opcode=" + dec(op));
  }

  const bool size_ok = s.size <= p_.max_size();
  if (!size_ok) {
    fail(cycle, rule::kASize,
         "a_size=" + dec(s.size) + " max=" + dec(p_.max_size()));
  }

  if (s.source >= (1u << p_.o)) {
    fail(cycle, rule::kASource,
         "a_source=" + dec(s.source) + " width=" + dec(p_.o));
  }

  // 对齐与 mask 检查依赖 size 合法（否则 active_mask 的移位无意义）
  if (size_ok) {
    const uint64_t bytes = 1ull << s.size;
    if ((s.address & (bytes - 1)) != 0) {
      fail(cycle, rule::kAAddrAlign,
           "a_address=" + hex(s.address) + " a_size=" + dec(s.size));
    } else {
      // active_mask 的三条前提（w 是 2 的幂、size <= max_size、address 对齐）
      // 由它内部的 assert 强制。此处走到这一行时前两条已由上面的 size_ok 与
      // 对齐检查保证 —— 这个顺序是 load-bearing 的，不要重排。
      const mask_t am = active_mask(p_, s.address, s.size);
      const mask_t m  = s.mask;
      if (s.opcode == OpA::PutPartialData) {
        if ((m & ~am) != 0) {
          fail(cycle, rule::kAMaskSubset,
               "a_mask=" + hex(m) + " active=" + hex(am));
        }
      } else if (m != am) {
        fail(cycle, rule::kAMaskExact,
             "a_mask=" + hex(m) + " expected=" + hex(am));
      }
    }
  }

  // 不带数据 payload 的消息，其 corrupt 是保留位。各消息的 Table 出处不同，
  // 故规则常量从表里取（Get -> Table 16，Intent -> Table 26）。
  if (!info.carries_data && s.corrupt && info.corrupt_rule != nullptr) {
    fail(cycle, info.corrupt_rule, "a_corrupt=1");
  }

  auto it = out_.find(s.source);
  if (it != out_.end()) {
    fail(cycle, rule::kASourceUnique,
         "a_source=" + dec(s.source) + " outstanding since cycle " +
             dec(it->second.a_cycle));
  }
  // 无论是否重复，都用新请求覆盖该条目。若保留旧条目，线上真正在飞的那个请求
  // 就不在表里了：它的合法响应会被 check_d 报成 D_SOURCE_ECHO（误告 slave），
  // 而它自己也逃过 NO_PROGRESS 看门狗。这与 check_d 里"畸形响应也退休条目"是
  // 同一条原则——报出真正的错误，但不要让残留状态级联出假错误。
  out_[s.source] = Outstanding{s.opcode, s.size, s.address, s.mask, cycle,
                               /*progress_reported=*/false};
}

void TlMonitor::check_d(uint64_t cycle, const ChanD& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  const DOpInfo& info = (op <= 7) ? kDInfo[op] : kUnrepresentableD;

  if (!level_allows(info.level, p_.level)) {
    fail(cycle, rule::kDOpcode,
         "d_opcode=" + dec(op) +
             (op > 7 ? " exceeds the 3-bit d_opcode field"
                     : " (" + std::string(info.name) + ") requires level " +
                           dec(static_cast<uint8_t>(info.level)) +
                           " but link level is " +
                           dec(static_cast<uint8_t>(p_.level))));
  }

  if (s.param > info.param_max) {
    fail(cycle, rule::kDParam, "d_param=" + dec(s.param));
  }

  // 不带数据的响应，corrupt 是无条件保留位 —— denied 不是豁免。
  // AccessAck 引 Table 19、HintAck 引 Table 28，故规则常量从表取。
  if (!info.carries_data && s.corrupt && info.corrupt_rule != nullptr) {
    fail(cycle, info.corrupt_rule,
         "d_corrupt=1 d_denied=" + dec(s.denied ? 1 : 0));
  }

  // §4.4："When a response message that carries data is denied, it must mark
  // all beats of the message as corrupt." 用 carries_data 而非枚举比较，
  // 语义与 spec 原文一一对应。
  if (info.carries_data && s.denied && !s.corrupt) {
    fail(cycle, rule::kDDeniedNeedsCorrupt, "d_denied=1 d_corrupt=0");
  }

  auto it = out_.find(s.source);
  if (it == out_.end()) {
    fail(cycle, rule::kDSourceEcho, "d_source=" + dec(s.source));
    return;  // 无对应请求，后续按请求比对的检查无从进行
  }
  const Outstanding req = it->second;

  // 纯防御性备份，在正常驱动下**不可达**：a_cycle 只由 check_a 写入当前 cycle，
  // 而 sample() 的 cycle 单调不减，故命中在途表的条目必有 a_cycle <= cycle。
  // §4.2 "not before" 的实际执行者是上面的 D_SOURCE_ECHO —— 请求还没被接受时
  // 在途表里根本没有条目。留着这条是因为它的规则文本记录了 §4.2 的边界语义；
  // 不要因为"没有测试覆盖"就以为这条规则没在生效，真正生效的是 D_SOURCE_ECHO。
  if (cycle < req.a_cycle) {
    fail(cycle, rule::kDBeforeRequest,
         "d_cycle=" + dec(cycle) + " a_cycle=" + dec(req.a_cycle));
  }

  // Table 15 的强制配对从 A 表取。
  //
  // 注意 req.opcode 可能本身就非法（check_a 报了违规但仍把它登记进在途表，
  // 见上方 out_ 覆盖策略的注释）。此时 want 取到的是占位值，与重构前
  // `(req.opcode == OpA::Get) ? AccessAckData : AccessAck` 的行为一致，
  // 不引入新的误报。
  const uint8_t rop = static_cast<uint8_t>(req.opcode);
  const OpD want = (rop <= 7) ? kAInfo[rop].response : OpD::AccessAck;
  if (s.opcode != want) {
    fail(cycle, rule::kDPairing,
         "d_opcode=" + dec(op) + " expected=" +
             dec(static_cast<uint8_t>(want)) + " for a_opcode=" + dec(rop));
  }

  if (s.size != req.size) {
    fail(cycle, rule::kDSize,
         "d_size=" + dec(s.size) + " a_size=" + dec(req.size));
  }

  // 即使响应本身不合规（配对错、size 不符），也照样退休该在途条目：这个事务在
  // 线上确实已经被应答了。不退休会让同一个 source 在后续复用时再报一次
  // A_SOURCE_UNIQUE，把一个错误级联成两个。Task 6 的前进性看门狗读同一张表，
  // 因此"畸形响应也算应答"这条策略是它的前提。
  out_.erase(it);
}

void TlMonitor::sample(uint64_t cycle) {
  assert(a_ != nullptr && d_ != nullptr && "TlMonitor::sample() before attach()");
  assert(a_->ready != nullptr && d_->ready != nullptr &&
         "TlMonitor::sample() on unbound ports; call bind() first");
  // 单调性是多处逻辑的隐含前提：kDBeforeRequest 之所以"不可达"、以及下面所有
  // cycle - start 的无符号减法之所以安全，都依赖它。倒退一个周期会让 NO_PROGRESS
  // 报出 "unanswered for 18446744073709551615 cycles" 这种无意义信息。
  assert((!have_last_cycle_ || cycle >= last_cycle_) &&
         "TlMonitor::sample() called with a decreasing cycle");
  have_last_cycle_ = true;
  last_cycle_      = cycle;

  wave_.push_back(Beat{cycle,   a_->valid, *a_->ready, d_->valid, *d_->ready,
                       a_->sig, d_->sig});

  // 顺序是 load-bearing：A 必须先于 D 检查。
  //  - 零延迟 slave（§4.2）在同一周期 fire A 与 D，先 A 才能把请求登记进在途表
  //  - §6.4 的"响应被接受那一周期仍在途"由此顺序自动成立：同周期复用 source
  //    时，check_a 看到旧条目仍在表中，报 A_SOURCE_UNIQUE
  //
  // §4.2 的"请求被拒绝的同一周期其响应不得 fire"没有单独的规则常量，不是漏写：
  // 该情形必然表现为二者之一 —— 该 source 从未被接受过（check_d 找不到在途条目，
  // 报 D_SOURCE_ECHO），或该 source 正被非法复用（check_a 报 A_SOURCE_UNIQUE）。
  // 已被现有检查完全覆盖，不要再加一条。
  if (a_->valid && *a_->ready) check_a(cycle, a_->sig);
  if (d_->valid && *d_->ready) check_d(cycle, d_->sig);

  // §5 rule 3i：slave 也必须最终接受已 present 的 A beat —— 但它有豁免。
  // D 优先级高于 A，所以只要 slave 手上还有未应答的请求（在途表非空），它无限期
  // 拒绝新的 A 请求是合规的（§5.2 "Very slow arbiter (conforming)"）。故此检查
  // 以 out_.empty() 为门槛：表空意味着无豁免可用。
  //
  // 缺了这一条，A 侧死锁是完全静默的：a_valid 高、a_ready 低跑五百个周期不会
  // 产生任何违规，因为 NO_PROGRESS 只看已经 fire 过的请求。
  // a_stall_limit == 0 是禁用哨兵（设计文档 §5.4）：xbar 上游 link 的 monitor
  // 看不见下游，豁免判据在那里必然误报，改由 XBAR_A_STALL 接管。
  if (w_.a_stall_limit != 0 && a_->valid && !*a_->ready && out_.empty()) {
    if (!a_stalling_) {
      a_stalling_       = true;
      a_stall_reported_ = false;
      a_stall_start_    = cycle;
    } else if (!a_stall_reported_ &&
               cycle - a_stall_start_ >= w_.a_stall_limit) {
      fail(cycle, rule::kAStall,
           "a_ready low for " + dec(cycle - a_stall_start_ + 1) +
               " consecutive cycles while a_valid high and nothing outstanding"
               " (limit=" + dec(w_.a_stall_limit) + ")");
      a_stall_reported_ = true;
    }
  } else {
    a_stalling_ = false;
  }

  // §5 rule 3：master 必须最终接受已 present 的 D beat。master 在 TL-UL 中没有
  // 更高优先级通道（E 仅 TL-C 存在），故无豁免可用，无条件必须最终接受。
  // 停滞第 (d_stall_limit + 1) 个周期时报违规，每次停滞只报一次。
  if (d_->valid && !*d_->ready) {
    if (!d_stalling_) {
      d_stalling_       = true;
      d_stall_reported_ = false;
      d_stall_start_    = cycle;
    } else if (!d_stall_reported_ &&
               cycle - d_stall_start_ >= w_.d_stall_limit) {
      fail(cycle, rule::kDStall,
           "d_ready low for " + dec(cycle - d_stall_start_ + 1) +
               " consecutive cycles while d_valid high (limit=" +
               dec(w_.d_stall_limit) + ")");
      d_stall_reported_ = true;
    }
  } else {
    d_stalling_ = false;
  }

  // §5 forward progress。必须放在 check_d 之后：本周期被应答的请求已从表中移除，
  // 不应被误报。AnsweredOnTheLimitCycleIsNotReported 这条测试专门钉住该顺序。
  //
  // out_ 是 unordered_map，迭代顺序不确定。同一周期有多个请求同时超限时，若边迭代
  // 边上报，violations() 的先后就不可复现，依赖 violations()[0] 的测试会变 flaky。
  // 故先收集、按 source 排序，再上报。
  std::vector<uint32_t> tripped;
  for (const auto& kv : out_) {
    if (!kv.second.progress_reported &&
        cycle - kv.second.a_cycle >= w_.outstanding_limit) {
      tripped.push_back(kv.first);
    }
  }
  std::sort(tripped.begin(), tripped.end());
  for (uint32_t src : tripped) {
    Outstanding& o = out_.at(src);
    fail(cycle, rule::kNoProgress,
         "a_source=" + dec(src) + " unanswered for " +
             dec(cycle - o.a_cycle) + " cycles (limit=" +
             dec(w_.outstanding_limit) + ")");
    o.progress_reported = true;
  }
}

std::string TlMonitor::waveform() const {
  return waveform_range(wave_.size() > kWaveTail ? wave_.size() - kWaveTail : 0);
}

std::string TlMonitor::waveform_full() const { return waveform_range(0); }

std::string TlMonitor::waveform_range(size_t begin) const {
  // 名字来自 kAInfo / kDInfo，不再在此处硬编码第二份。
  //
  // 这里的 `& 7` 是**正确**的：它只防止越界索引，一个不可表示的 opcode 显示成
  // 什么名字无关紧要，该 opcode 的违规已由 check_a / check_d 报出。
  // **合法性判定处绝不能用 `& 7`** —— 那会把 opcode 9 别名成 PutPartialData
  // 从而漏报，Monitor{A,D}OpcodeAboveSevenIsReported 两条守卫正是钉这个区别。
  //
  // 两个分支的字段宽度必须逐列一致，否则 valid/invalid 两种行的分隔符对不齐，
  // 而这份转储的唯一用途就是被人眼扫读。
  //
  // 取舍标准是"无法从别处反推的信息必须占一列"，据此有两列是必须的：
  //   * a_data —— 诊断 PutFullData / PutPartialData 的数据失配时，master 实际
  //     驱动了什么值是最关键的信息。
  //   * a_src  —— 四条规则以 source 为核心判定依据（A_SOURCE、A_SOURCE_UNIQUE、
  //     D_SOURCE_ECHO、NO_PROGRESS），而 source 的分配策略本身就是被测行为，
  //     无法由 a_addr 反推。少了这一列，D_SOURCE_ECHO 的转储完全无法判读：
  //     violation 的 detail 只给出 d_source，而"这个 id 到底有没有在 A 侧被登记
  //     过"恰恰只能在波形里看。它排在 a_op 之后、与 d_src 同序，便于左右对照。
  //
  //   * a_prm  —— UH 下 a_param 携带 ALU 操作码，是失败时最关键的信息之一：
  //     一条 atomic 的波形不带 param，就分辨不出它是 ADD 还是 SWAP。UL 时代
  //     它恒 0，故曾被刻意省略，那个前提现已失效。
  //
  // d_sink 仍刻意省略：UL/UH 下 don't-care，占一列只会挤掉真正有自由度的字段。
  std::string s =
      "cycle  a_val a_rdy a_op     a_prm a_src a_addr     a_size a_mask "
      "a_data             | "
      "d_val d_rdy d_op    d_src d_size d_den d_cor d_data\n";
  for (size_t k = begin; k < wave_.size(); ++k) {
    const Beat& b = wave_[k];
    char line[256];
    if (b.a_valid) {
      std::snprintf(line, sizeof line,
                    "%6llu   %d     %d   %-8s %-5u %-5u 0x%08llx %-6u 0x%02x   "
                    "0x%016llx | ",
                    static_cast<unsigned long long>(b.cycle), b.a_valid ? 1 : 0,
                    b.a_ready ? 1 : 0,
                    kAInfo[static_cast<uint8_t>(b.a.opcode) & 7].name,
                    static_cast<unsigned>(b.a.param),
                    static_cast<unsigned>(b.a.source),
                    static_cast<unsigned long long>(b.a.address),
                    static_cast<unsigned>(b.a.size),
                    static_cast<unsigned>(b.a.mask),
                    static_cast<unsigned long long>(b.a.data));
    } else {
      std::snprintf(line, sizeof line,
                    "%6llu   0     %d   %-8s %-5s %-5s %-10s %-6s %-6s %-18s | ",
                    static_cast<unsigned long long>(b.cycle),
                    b.a_ready ? 1 : 0, "-", "-", "-", "-", "-", "-", "-");
    }
    s += line;
    if (b.d_valid) {
      std::snprintf(line, sizeof line,
                    "  %d     %d   %-7s %-5u %-6u %-5d %-5d 0x%016llx\n",
                    b.d_valid ? 1 : 0, b.d_ready ? 1 : 0,
                    kDInfo[static_cast<uint8_t>(b.d.opcode) & 7].name,
                    b.d.source,
                    static_cast<unsigned>(b.d.size), b.d.denied ? 1 : 0,
                    b.d.corrupt ? 1 : 0,
                    static_cast<unsigned long long>(b.d.data));
    } else {
      std::snprintf(line, sizeof line,
                    "  0     %d   %-7s %-5s %-6s %-5s %-5s %s\n",
                    b.d_ready ? 1 : 0, "-", "-", "-", "-", "-", "-");
    }
    s += line;
  }
  return s;
}

}  // namespace tl
