#include "monitor.h"

#include "beat_fmt.h"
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

void TlMonitor::attach_c(const OutPort<ChanB>& b, const OutPort<ChanC>& c,
                         const OutPort<ChanE>& e) {
  b_ = &b;
  c_ = &c;
  e_ = &e;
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
constexpr BOpInfo kUnrepresentableB{"?", Level::None, false, 0};
constexpr COpInfo kUnrepresentableC{"?", Level::None, false, 0, nullptr};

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
  // Acquire 的 param 命名空间是 Grow（Table 32/33），违规报 kAParamGrow 而非
  // kAParamRange——后者的文本写的是 Atomic/Intent 的 Table 23/25/27。
  if (s.param > info.param_max) {
    const bool is_acquire =
        s.opcode == OpA::AcquireBlock || s.opcode == OpA::AcquirePerm;
    fail(cycle,
         info.param_max == 0 ? rule::kAParam
                             : (is_acquire ? rule::kAParamGrow
                                           : rule::kAParamRange),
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
    const bool is_acquire =
        s.opcode == OpA::AcquireBlock || s.opcode == OpA::AcquirePerm;
    if (is_acquire && p_.level == Level::C) {
      // D3（设计文档 §3.4）：C 链路上的 Acquire 是整条 line 的单拍传输，
      // size == max_size、address 8B 对齐、mask 恒 0xFF。这是本项目的实现
      // 边界（比 spec 严），违规报 C_ACQ_MASK_FULL 而非通用 mask 规则。
      if (s.size != p_.max_size() ||
          (s.address & ((1ull << p_.max_size()) - 1)) != 0 ||
          s.mask != full_mask(p_)) {
        fail(cycle, rule::kCAcquireMaskFull,
             "a_size=" + dec(s.size) + " a_address=" + hex(s.address) +
                 " a_mask=" + hex(s.mask) + " max_size=" + dec(p_.max_size()));
      }
    } else {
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

  const bool is_grant = s.opcode == OpD::Grant || s.opcode == OpD::GrantData;

  // param 检查三种情况分流：
  //   * ReleaseAck：param/denied 是无条件保留位（Table 43），走下面的专属分支
  //   * Grant/GrantData：param ∈ Cap，但 **denied 时 d_param 忽略**（§9.3.7），不查
  //   * 其余：param_max == 0 的是保留位（kDParam），否则越界（kDParamCap）
  if (is_grant && !s.denied && s.param > info.param_max) {
    fail(cycle, rule::kDParamCap, "d_param=" + dec(s.param));
  } else if (!is_grant && s.opcode != OpD::ReleaseAck &&
             s.param > info.param_max) {
    fail(cycle, rule::kDParam, "d_param=" + dec(s.param));
  }

  // 不带数据的响应，corrupt 是无条件保留位 —— denied 不是豁免。
  // AccessAck 引 Table 19、HintAck 引 Table 28、Grant 引 Table 38、
  // ReleaseAck 引 Table 43，故规则常量从表取。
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

  // ReleaseAck 应答的是 C 通道的自愿 Release，配对的请求在 out_rel_（key 是
  // c_source 命名空间），与 A 通道的在途表互不干扰（§6.4：A 与 C 命名空间独立，
  // 数值可相撞）。
  if (s.opcode == OpD::ReleaseAck) {
    if (s.param != 0 || s.denied) {
      fail(cycle, rule::kDReleaseAckReserved,
           "d_param=" + dec(s.param) + " d_denied=" + dec(s.denied ? 1 : 0));
    }
    auto rit = out_rel_.find(s.source);
    if (rit == out_rel_.end()) {
      fail(cycle, rule::kDEchoReleaseAck,
           "d_source=" + dec(s.source) + " has no outstanding Release");
      return;
    }
    if (s.size != rit->second.size) {
      fail(cycle, rule::kDEchoReleaseAck,
           "d_size=" + dec(s.size) + " c_size=" + dec(rit->second.size));
    }
    // 与 check_d 末尾 out_.erase 同一原则：畸形应答也退休条目，不级联假错误。
    out_rel_.erase(rit);
    return;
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

  // Table 15 的强制配对从 A 表取；TL-C 的 Acquire 配对是集合成员判定
  // （Table 30）：AcquireBlock -> {Grant, GrantData}，AcquirePerm -> {Grant}。
  //
  // 注意 req.opcode 可能本身就非法（check_a 报了违规但仍把它登记进在途表，
  // 见上方 out_ 覆盖策略的注释）。此时 want 取到的是占位值，与重构前
  // `(req.opcode == OpA::Get) ? AccessAckData : AccessAck` 的行为一致，
  // 不引入新的误报。
  if (req.opcode == OpA::AcquireBlock) {
    if (!is_grant) {
      fail(cycle, rule::kDPairing,
           "d_opcode=" + dec(op) + " expected Grant/GrantData for AcquireBlock");
    }
  } else if (req.opcode == OpA::AcquirePerm) {
    if (s.opcode != OpD::Grant) {
      fail(cycle, rule::kDPairing,
           "d_opcode=" + dec(op) + " expected Grant for AcquirePerm");
    }
  } else {
    const uint8_t rop = static_cast<uint8_t>(req.opcode);
    const OpD want = (rop <= 7) ? kAInfo[rop].response : OpD::AccessAck;
    if (s.opcode != want) {
      fail(cycle, rule::kDPairing,
           "d_opcode=" + dec(op) + " expected=" +
               dec(static_cast<uint8_t>(want)) + " for a_opcode=" + dec(rop));
    }
  }

  if (s.size != req.size) {
    fail(cycle, rule::kDSize,
         "d_size=" + dec(s.size) + " a_size=" + dec(req.size));
  }

  // Grant{,Data} 是"响应 + 请求"双重身份（§5.1）：A 侧事务已应答，但它还欠一个
  // GrantAck。denied 的 Grant 同样需要 GrantAck（§9.3.7 权限不变不等于事务
  // 消失），故 sink 登记不区分 denied。sink 对全部在途 Grant 必须唯一（§6.4）。
  if (is_grant) {
    auto git = out_grant_.find(s.sink);
    if (git != out_grant_.end()) {
      fail(cycle, rule::kDSinkUnique,
           "d_sink=" + dec(s.sink) + " outstanding since cycle " +
               dec(git->second.d_cycle));
    }
    out_grant_[s.sink] = GrantOut{cycle, /*stall_reported=*/false};
  }

  // 即使响应本身不合规（配对错、size 不符），也照样退休该在途条目：这个事务在
  // 线上确实已经被应答了。不退休会让同一个 source 在后续复用时再报一次
  // A_SOURCE_UNIQUE，把一个错误级联成两个。Task 6 的前进性看门狗读同一张表，
  // 因此"畸形响应也算应答"这条策略是它的前提。
  out_.erase(it);
}

// D3 的整 line 单拍检查（设计文档 §3.4），B/C 共用。C 通道没有 mask 域
// （Table 8），调用方传 mask=0xFF 的期望值由 has_mask 区分。
static bool full_line_ok(const LinkParams& p, uint8_t size, uint64_t address,
                         mask_t mask, bool has_mask) {
  if (size != p.max_size()) return false;
  if ((address & ((1ull << p.max_size()) - 1)) != 0) return false;
  if (has_mask && mask != full_mask(p)) return false;
  return true;
}

void TlMonitor::check_b(uint64_t cycle, const ChanB& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  const BOpInfo& info = (op <= 7) ? kBInfo[op] : kUnrepresentableB;

  if (!level_allows(info.level, p_.level)) {
    fail(cycle, rule::kBOpcode,
         "b_opcode=" + dec(op) +
             (op > 7 ? " exceeds the 3-bit b_opcode field"
                     : " is not ProbeBlock/ProbePerm (§9.5 forwarding is out of "
                       "scope)"));
  }

  if (s.param > info.param_max) {
    fail(cycle, rule::kBParamCap,
         "b_param=" + dec(s.param) + " max=" + dec(info.param_max));
  }

  if (!full_line_ok(p_, s.size, s.address, s.mask, /*has_mask=*/true)) {
    fail(cycle, rule::kCAcquireMaskFull,
         "b_size=" + dec(s.size) + " b_address=" + hex(s.address) +
             " b_mask=" + hex(s.mask));
  }

  // §6.4：在途 Probe 的 (b_source, b_address) 必须唯一——该组合是 manager 同时
  // 探多个 master 同 line、或探同 master 多 line 时的区分依据。
  const uint64_t key = (static_cast<uint64_t>(s.source) << 32) | s.address;
  auto it = out_probe_.find(key);
  if (it != out_probe_.end()) {
    fail(cycle, rule::kBSourceUnique,
         "b_source=" + dec(s.source) + " b_address=" + hex(s.address) +
             " outstanding since cycle " + dec(it->second.b_cycle));
  }
  // 覆盖策略同 check_a 的 out_：新请求覆盖旧条目，不让残留状态级联假错误。
  out_probe_[key] = ProbeOut{s.size, cycle, /*stall_reported=*/false};
}

void TlMonitor::check_c(uint64_t cycle, const ChanC& s) {
  const uint8_t op = static_cast<uint8_t>(s.opcode);
  const COpInfo& info = (op <= 7) ? kCInfo[op] : kUnrepresentableC;

  if (!level_allows(info.level, p_.level)) {
    fail(cycle, rule::kCOpcode,
         "c_opcode=" + dec(op) +
             (op > 7 ? " exceeds the 3-bit c_opcode field"
                     : " is not ProbeAck/ProbeAckData/Release/ReleaseData"));
  }

  if (s.param > info.param_max) {
    fail(cycle, rule::kCParamShrinkReport,
         "c_param=" + dec(s.param) + " max=" + dec(info.param_max));
  }

  if (!info.carries_data && s.corrupt && info.corrupt_rule != nullptr) {
    fail(cycle, info.corrupt_rule, "c_corrupt=1");
  }

  if (!full_line_ok(p_, s.size, s.address, 0, /*has_mask=*/false)) {
    fail(cycle, rule::kCAcquireMaskFull,
         "c_size=" + dec(s.size) + " c_address=" + hex(s.address));
  }

  if (s.opcode == OpC::ProbeAck || s.opcode == OpC::ProbeAckData) {
    // ProbeAck echo b_source/b_address/b_size（Table 36/37）。匹配不上在途
    // Probe 的 ProbeAck 就是"未收到请求先收到响应"（§5.1 answered 定义）。
    const uint64_t key = (static_cast<uint64_t>(s.source) << 32) | s.address;
    auto it = out_probe_.find(key);
    if (it == out_probe_.end()) {
      fail(cycle, rule::kCEchoProbe,
           "c_source=" + dec(s.source) + " c_address=" + hex(s.address) +
               " has no outstanding Probe");
    } else {
      if (s.size != it->second.size) {
        fail(cycle, rule::kCEchoProbe,
             "c_size=" + dec(s.size) + " b_size=" + dec(it->second.size));
      }
      out_probe_.erase(it);
    }
  } else {
    // Release/ReleaseData：c_source 是 master 本地命名空间，在途必须唯一。
    auto it = out_rel_.find(s.source);
    if (it != out_rel_.end()) {
      fail(cycle, rule::kCSourceUnique,
           "c_source=" + dec(s.source) + " outstanding since cycle " +
               dec(it->second.c_cycle));
    }
    out_rel_[s.source] =
        ReleaseOut{s.size, s.address, cycle, /*stall_reported=*/false};
  }
}

void TlMonitor::check_e(uint64_t cycle, const ChanE& s) {
  // e_sink echo d_sink（Table 40）；匹配不上在途 Grant 即违规。E 通道没有
  // 其他字段可查（Table 10）。
  auto it = out_grant_.find(s.sink);
  if (it == out_grant_.end()) {
    fail(cycle, rule::kEEchoSink,
         "e_sink=" + dec(s.sink) + " has no outstanding Grant");
    return;
  }
  out_grant_.erase(it);
}

void TlMonitor::sample(uint64_t cycle) {
  assert(a_ != nullptr && d_ != nullptr && "TlMonitor::sample() before attach()");
  assert(a_->is_bound() && d_->is_bound() &&
         "TlMonitor::sample() on unbound ports; call bind() first");
  const bool is_c = p_.level == Level::C;
  assert((!is_c || (b_ != nullptr && c_ != nullptr && e_ != nullptr)) &&
         "TlMonitor::sample() on a TL-C link before attach_c()");
  if (is_c) {
    assert(b_->is_bound() && c_->is_bound() && e_->is_bound() &&
           "TlMonitor::sample() on unbound B/C/E ports; call bind() first");
  }
  // 单调性是多处逻辑的隐含前提：kDBeforeRequest 之所以"不可达"、以及下面所有
  // cycle - start 的无符号减法之所以安全，都依赖它。倒退一个周期会让 NO_PROGRESS
  // 报出 "unanswered for 18446744073709551615 cycles" 这种无意义信息。
  assert((!have_last_cycle_ || cycle >= last_cycle_) &&
         "TlMonitor::sample() called with a decreasing cycle");
  have_last_cycle_ = true;
  last_cycle_      = cycle;

  WaveSample beat{cycle,   a_->is_valid(), a_->is_ready(), d_->is_valid(), d_->is_ready(),
            a_->get_signal(), d_->get_signal()};
  if (is_c) {
    // 逐字段按名赋值（Rsp 约定）：bool 同型相邻，位置初始化写错顺序无诊断。
    beat.b_valid = b_->is_valid(); beat.b_ready = b_->is_ready(); beat.b = b_->get_signal();
    beat.c_valid = c_->is_valid(); beat.c_ready = c_->is_ready(); beat.c = c_->get_signal();
    beat.e_valid = e_->is_valid(); beat.e_ready = e_->is_ready(); beat.e = e_->get_signal();
  }
  wave_.push_back(beat);

  // 顺序是 load-bearing：A 必须先于 D 检查。
  //  - 零延迟 slave（§4.2）在同一周期 fire A 与 D，先 A 才能把请求登记进在途表
  //  - §6.4 的"响应被接受那一周期仍在途"由此顺序自动成立：同周期复用 source
  //    时，check_a 看到旧条目仍在表中，报 A_SOURCE_UNIQUE
  //
  // §4.2 的"请求被拒绝的同一周期其响应不得 fire"没有单独的规则常量，不是漏写：
  // 该情形必然表现为二者之一 —— 该 source 从未被接受过（check_d 找不到在途条目，
  // 报 D_SOURCE_ECHO），或该 source 正被非法复用（check_a 报 A_SOURCE_UNIQUE）。
  // 已被现有检查完全覆盖，不要再加一条。
  if (a_->is_valid() && a_->is_ready()) check_a(cycle, a_->get_signal());
  if (d_->is_valid() && d_->is_ready()) check_d(cycle, d_->get_signal());

  // TL-C 通道的检查顺序同 A/D 的 load-bearing 推论：
  //  - B 先于 C：ProbeAck 的 echo 匹配读 out_probe_，同周期先登记 Probe
  //  - D 先于 E：GrantAck 的 echo 匹配读 out_grant_，同周期先登记 Grant sink
  // 设计文档 §3.3 的寄存化规则钉死了跨通道生成至少隔一拍，所以"同周期请求与
  // 响应"在合规 DUT 下本不会出现；这里的顺序只是让 stub 注入的非法序列也
  // 报在正确的规则上。
  if (is_c) {
    if (b_->is_valid() && b_->is_ready()) check_b(cycle, b_->get_signal());
    if (c_->is_valid() && c_->is_ready()) check_c(cycle, c_->get_signal());
    if (e_->is_valid() && e_->is_ready()) check_e(cycle, e_->get_signal());
  }

  // §5 rule 3i：slave 也必须最终接受已 present 的 A beat —— 但它有豁免。
  // D 优先级高于 A，所以只要 slave 手上还有未应答的请求（在途表非空），它无限期
  // 拒绝新的 A 请求是合规的（§5.2 "Very slow arbiter (conforming)"）。故此检查
  // 以 out_.empty() 为门槛：表空意味着无豁免可用。
  //
  // 缺了这一条，A 侧死锁是完全静默的：a_valid 高、a_ready 低跑五百个周期不会
  // 产生任何违规，因为 NO_PROGRESS 只看已经 fire 过的请求。
  // a_stall_limit == 0 是禁用哨兵（设计文档 §5.4）：xbar 上游 link 的 monitor
  // 看不见下游，豁免判据在那里必然误报，改由 XBAR_A_STALL 接管。
  if (w_.a_stall_limit != 0 && a_->is_valid() && !a_->is_ready() && out_.empty()) {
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
  if (d_->is_valid() && !d_->is_ready()) {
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

  if (!is_c) return;

  // §5 rule 3ii：master 必须最终接受已 present 的 Probe。§9.2 只允许它推迟
  // ProbeAck 的**发出**（有在途自愿 Release 时），不接受 Probe 本身无豁免。
  if (b_->is_valid() && !b_->is_ready()) {
    if (!b_stalling_) {
      b_stalling_       = true;
      b_stall_reported_ = false;
      b_stall_start_    = cycle;
    } else if (!b_stall_reported_ &&
               cycle - b_stall_start_ >= w_.b_stall_limit) {
      fail(cycle, rule::kBStall,
           "b_ready low for " + dec(cycle - b_stall_start_ + 1) +
               " consecutive cycles while b_valid high (limit=" +
               dec(w_.b_stall_limit) + ")");
      b_stall_reported_ = true;
    }
  } else {
    b_stalling_ = false;
  }

  // 三张在途表的应答看门狗。与 NO_PROGRESS 同理：先收集、排序、再上报，
  // 保证 violations() 的顺序可复现。
  //
  // probeack 的豁免（§9.2 Release 条）：同 line 有在途自愿 Release 时，
  // ProbeAck 合法推迟到 ReleaseAck 之后。判据用 out_rel_ 里的 address。
  std::vector<uint64_t> probe_tripped;
  for (const auto& kv : out_probe_) {
    if (kv.second.stall_reported ||
        cycle - kv.second.b_cycle < w_.probeack_limit) {
      continue;
    }
    const uint64_t addr = kv.first & 0xffffffffull;
    bool exempt = false;
    for (const auto& rv : out_rel_) {
      if (rv.second.address == addr) { exempt = true; break; }
    }
    if (!exempt) probe_tripped.push_back(kv.first);
  }
  std::sort(probe_tripped.begin(), probe_tripped.end());
  for (uint64_t key : probe_tripped) {
    ProbeOut& o = out_probe_.at(key);
    fail(cycle, rule::kProbeAckStall,
         "Probe (b_source=" + dec(key >> 32) + " b_address=" +
             hex(key & 0xffffffffull) + ") unanswered for " +
             dec(cycle - o.b_cycle) + " cycles (limit=" +
             dec(w_.probeack_limit) + ")");
    o.stall_reported = true;
  }

  std::vector<uint32_t> grant_tripped;
  for (const auto& kv : out_grant_) {
    if (!kv.second.stall_reported &&
        cycle - kv.second.d_cycle >= w_.grantack_limit) {
      grant_tripped.push_back(kv.first);
    }
  }
  std::sort(grant_tripped.begin(), grant_tripped.end());
  for (uint32_t sink : grant_tripped) {
    GrantOut& o = out_grant_.at(sink);
    fail(cycle, rule::kGrantAckStall,
         "Grant (d_sink=" + dec(sink) + ") unanswered for " +
             dec(cycle - o.d_cycle) + " cycles (limit=" +
             dec(w_.grantack_limit) + ")");
    o.stall_reported = true;
  }

  std::vector<uint32_t> rel_tripped;
  for (const auto& kv : out_rel_) {
    if (!kv.second.stall_reported &&
        cycle - kv.second.c_cycle >= w_.releaseack_limit) {
      rel_tripped.push_back(kv.first);
    }
  }
  std::sort(rel_tripped.begin(), rel_tripped.end());
  for (uint32_t src : rel_tripped) {
    ReleaseOut& o = out_rel_.at(src);
    fail(cycle, rule::kReleaseAckStall,
         "Release (c_source=" + dec(src) + ") unanswered for " +
             dec(cycle - o.c_cycle) + " cycles (limit=" +
             dec(w_.releaseack_limit) + ")");
    o.stall_reported = true;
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
  //   * d_prm / d_sink —— 同一个前提在 TL-C 下对 D 也失效了，故一并补回：
  //     Grant/GrantData 的 d_param ∈ Cap（kDInfo param_max=2），是 manager 实际
  //     授予的权限，COH_* 那族规则（权限迁移、INV-P1/P2）的判定核心；d_sink 则
  //     决定 E 通道 GrantAck 的配对对象。两者在 UL/UH 下确实恒 0 / don't-care，
  //     但列的存在与否不能随 level 变——那会让 UL 与 C 的转储无法互相 diff。
  //
  // TL-C 追加 B/C/E 三组列（b 带 src：单播路由的依据；c 带 prm：权限迁移是
  // 失败时最关键的信息；e 只有 sink）。这三组仅 level == C 时打印。
  //
  // 注意 d_prm / d_sink 两列**无条件打印**，于是 UL/UH 的输出也随之变化：
  // TL-C 之前的波形文件不能再当 diff 基线用，需要重新取一份。
  const bool is_c = p_.level == Level::C;
  // ---- mask / data 两列的宽度跟着 w 走（R0 加宽）----
  // w <= 8 时三个数字算出 2 / 6 / 18，与加宽前写死的 `0x%02x` / `%-6s` /
  // `0x%016llx` / `%-18s` **逐字符相同** —— 既有波形文件仍可当 diff 基线。
  // w = 64 时 mask 是 16 位十六进制、data 是「首 8B + 全拍指纹」（见
  // beat_fmt.h：一行一拍是硬约束，128 个十六进制字符印不下）。
  const int mask_digits = static_cast<int>((p_.w + 3) / 4);
  const int mask_w = mask_digits + 2 > 6 ? mask_digits + 2 : 6;
  const int data_w = static_cast<int>(beat_wave_width(p_.w));
  auto pad = [](const char* t, int n) {
    std::string r = t;
    while (static_cast<int>(r.size()) < n) r += ' ';
    return r;
  };
  std::string s =
      "cycle  a_val a_rdy a_op     a_prm a_src a_addr     a_size " +
      pad("a_mask", mask_w) + " " + pad("a_data", data_w) + " | " +
      "d_val d_rdy d_op    d_prm d_src d_sink d_size d_den d_cor d_data";
  if (is_c) {
    s += " | b_val b_rdy b_op     b_prm b_src b_addr"
         " | c_val c_rdy c_op      c_prm c_src c_addr"
         " | e_val e_rdy e_sink";
  }
  s += "\n";
  for (size_t k = begin; k < wave_.size(); ++k) {
    const WaveSample& b = wave_[k];
    char line[256];
    if (b.a_valid) {
      char mask_s[24];
      std::snprintf(mask_s, sizeof mask_s, "0x%0*llx", mask_digits,
                    static_cast<unsigned long long>(b.a.mask));
      std::snprintf(line, sizeof line,
                    "%6llu   %d     %d   %-8s %-5u %-5u 0x%08llx %-6u %-*s %-*s | ",
                    static_cast<unsigned long long>(b.cycle), b.a_valid ? 1 : 0,
                    b.a_ready ? 1 : 0,
                    kAInfo[static_cast<uint8_t>(b.a.opcode) & 7].name,
                    static_cast<unsigned>(b.a.param),
                    static_cast<unsigned>(b.a.source),
                    static_cast<unsigned long long>(b.a.address),
                    static_cast<unsigned>(b.a.size),
                    mask_w, mask_s,
                    data_w, beat_wave_field(b.a.data, p_.w).c_str());
    } else {
      std::snprintf(line, sizeof line,
                    "%6llu   0     %d   %-8s %-5s %-5s %-10s %-6s %-*s %-*s | ",
                    static_cast<unsigned long long>(b.cycle),
                    b.a_ready ? 1 : 0, "-", "-", "-", "-", "-",
                    mask_w, "-", data_w, "-");
    }
    s += line;
    // C 模式下 B/C/E 列要接在同一行，故 D 列的行尾换行此时不印，由末尾统一补。
    const char* nl = is_c ? "" : "\n";
    if (b.d_valid) {
      std::snprintf(line, sizeof line,
                    "  %d     %d   %-7s %-5u %-5u %-6u %-6u %-5d %-5d "
                    "%s%s",
                    b.d_valid ? 1 : 0, b.d_ready ? 1 : 0,
                    kDInfo[static_cast<uint8_t>(b.d.opcode) & 7].name,
                    static_cast<unsigned>(b.d.param),
                    b.d.source, b.d.sink,
                    static_cast<unsigned>(b.d.size), b.d.denied ? 1 : 0,
                    b.d.corrupt ? 1 : 0,
                    beat_wave_field(b.d.data, p_.w).c_str(), nl);
    } else {
      std::snprintf(line, sizeof line,
                    "  0     %d   %-7s %-5s %-5s %-6s %-6s %-5s %-5s %s%s",
                    b.d_ready ? 1 : 0, "-", "-", "-", "-", "-", "-", "-", "-",
                    nl);
    }
    s += line;
    if (is_c) {
      if (b.b_valid) {
        std::snprintf(line, sizeof line,
                      " |   %d     %d   %-8s %-5u %-5u 0x%08llx",
                      b.b_valid ? 1 : 0, b.b_ready ? 1 : 0,
                      kBInfo[static_cast<uint8_t>(b.b.opcode) & 7].name,
                      static_cast<unsigned>(b.b.param),
                      static_cast<unsigned>(b.b.source),
                      static_cast<unsigned long long>(b.b.address));
      } else {
        std::snprintf(line, sizeof line,
                      " |   0     %d   %-8s %-5s %-5s %s",
                      b.b_ready ? 1 : 0, "-", "-", "-", "-");
      }
      s += line;
      if (b.c_valid) {
        std::snprintf(line, sizeof line,
                      " |   %d     %d   %-9s %-5u %-5u 0x%08llx",
                      b.c_valid ? 1 : 0, b.c_ready ? 1 : 0,
                      kCInfo[static_cast<uint8_t>(b.c.opcode) & 7].name,
                      static_cast<unsigned>(b.c.param),
                      static_cast<unsigned>(b.c.source),
                      static_cast<unsigned long long>(b.c.address));
      } else {
        std::snprintf(line, sizeof line,
                      " |   0     %d   %-9s %-5s %-5s %s",
                      b.c_ready ? 1 : 0, "-", "-", "-", "-");
      }
      s += line;
      if (b.e_valid) {
        std::snprintf(line, sizeof line, " |   %d     %d   %u",
                      b.e_valid ? 1 : 0, b.e_ready ? 1 : 0,
                      static_cast<unsigned>(b.e.sink));
      } else {
        std::snprintf(line, sizeof line, " |   0     %d   -",
                      b.e_ready ? 1 : 0);
      }
      s += line;
      s += "\n";
    }
  }
  return s;
}

}  // namespace tl
