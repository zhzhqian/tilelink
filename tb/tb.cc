#include "tb.h"

#include <iostream>

#include "wave_log.h"

namespace tl {

void TlTb::build(const LinkParams& p, uint32_t latency_n, uint32_t depth,
                 uint64_t base, uint64_t bytes, uint32_t d_buf_depth,
                 WatchdogLimits w) {
  p_ = p;
  master_ = std::make_unique<TlMaster>(p, d_buf_depth);
  slave_  = std::make_unique<TlSlave>(p, base, bytes, latency_n, depth);

  bind(master_->A, slave_->A);   // A: master -> slave
  bind(slave_->D, master_->D);   // D: slave  -> master

  mon_ = std::make_unique<TlMonitor>(p, w);
  mon_->attach(master_->A, slave_->D);
  sb_ = std::make_unique<TlScoreboard>(p, base, bytes);

  cycle_ = next_idx_ = checked_ = 0;

  // assert()/段错误会让进程当场死，TearDown() 里那套波形转储一次都跑不到。
  // 把「怎么组装波形段」注册给崩溃处理器，让它在进程死前落一份 .crash 波形。
  // 和 TearDown 里的 dump_wave 用的是同一个表达式 —— 两处必须一致，否则崩溃
  // 波形与正常波形的段结构会悄悄分叉。
  wave_arm_crash_dump([this]() -> std::vector<WaveSection> {
    return {{"完整信号图", mon_->waveform_full()}};
  });
}

void TlTb::run(uint64_t cycles) {
  for (uint64_t i = 0; i < cycles; ++i) {
    // 顺序固定为 master -> slave：master 处于寄存侧、slave 处于组合侧，
    // 这样 slave 的 a_ready / d_valid 可以合法地组合依赖本周期的 a_valid
    // （§4.1、§4.2），零延迟 slave 也能被正确建模。
    master_->tick();
    slave_->tick();
    mon_->sample(cycle_);
    ++cycle_;

    const std::vector<Rsp>& d = master_->done();
    while (checked_ < d.size()) sb_->check(d[checked_++]);
  }
}

bool TlTb::run_until_idle(uint64_t budget, bool expect_timeout) {
  for (uint64_t i = 0; i < budget; ++i) {
    run(1);
    if (master_->idle()) return true;
  }
  if (expect_timeout) {
    std::cout << "\n(预期内的超时)\n" << deadlock_report();
  } else {
    ADD_FAILURE() << deadlock_report();
  }
  return false;
}

namespace {
// 若 v 是 2 的幂返回 log2(v)，否则返回 -1。仅用于在报错时猜测作者的真实意图。
int log2_if_pow2(uint32_t v) {
  if (v == 0 || (v & (v - 1)) != 0) return -1;
  int s = 0;
  while (v > 1) { v >>= 1; ++s; }
  return s;
}
}  // namespace

// 谓词与上报分开：ADD_FAILURE 无法被 EXPECT_NONFATAL_FAILURE 捕获（后者不允许
// 语句引用 this 的非静态成员，而 push 正是 fixture 成员），所以把判断逻辑单独
// 暴露出来，测试可以直接调用它。
bool validate_txn(const LinkParams& p, const Txn& t, std::string* why) {
  // opcode 的 level 门控。放在最前面：一个 UL 链路上的 ArithmeticData 若被放行，
  // monitor 会报 A_OPCODE，矛头指向 DUT，而错在调用方。
  //
  // op > 7 必须先挡掉再查表 —— kAInfo 只有 8 项，且 op & 7 会把 9 别名成
  // PutPartialData（与 monitor 里同一条理由）。
  const uint8_t op = static_cast<uint8_t>(t.opcode);
  if (op > 7 || !level_allows(kAInfo[op].level, p.level)) {
    *why = "opcode=" + std::to_string(op) +
           " 在 level=" + std::to_string(static_cast<uint8_t>(p.level)) +
           " 的链路上非法（Table 12/13；UH 的 2/3/5 需要 level=1）";
    return false;
  }

  // param 范围。Get / Put* 的 param_max 是 0（保留位，Table 16-18）；
  // Atomic / Intent 各有自己的命名空间上限（Table 23/25/27）。
  //
  // 挡在这里而不是只靠 monitor：一个越界 param 会一路走到 atomic_apply 的
  // assert 并 abort 整个测试进程，丢掉其余用例的结果。
  if (t.param > kAInfo[op].param_max) {
    *why = "param=" + std::to_string(t.param) + " 超过 opcode=" +
           std::to_string(op) + " 的上限 " +
           std::to_string(kAInfo[op].param_max) + "（Table 23/25/27）";
    return false;
  }

  if (t.size > p.max_size()) {
    std::string hint;
    const int guess = log2_if_pow2(t.size);
    if (guess >= 0 && guess <= static_cast<int>(p.max_size())) {
      hint = "; size 是 log2(bytes) 而非 bytes，你要的大概是 " +
             std::to_string(guess);
    }
    *why = "size=" + std::to_string(t.size) +
           " 超过 max_size=" + std::to_string(p.max_size()) + hint;
    return false;
  }

  const uint64_t nbytes = 1ull << t.size;
  if ((t.address & (nbytes - 1)) != 0) {
    *why = "address 未按 size=" + std::to_string(t.size) + "（" +
           std::to_string(nbytes) + " 字节）对齐（§4.5）";
    return false;
  }

  if (t.opcode == OpA::PutPartialData) {
    const mask_t am = active_mask(p, t.address, t.size);
    if ((t.mask & ~am) != 0) {
      *why = "PutPartialData 的 mask 超出 active 区间（§7.2.3）";
      return false;
    }
  }
  return true;
}

// 成员版转发：test/test_tb.cc 的 12 处以成员形式调用，一字不改。
bool TlTb::validate_txn(const Txn& t, std::string* why) const {
  // 全局限定的必要性：成员名 validate_txn 会遮蔽同名自由函数。
  return ::tl::validate_txn(p_, t, why);
}

size_t TlTb::push(const Txn& t) {
  // 在事务进入 DUT 之前挡掉非法参数。放行的话，非法 size 会一路走到 active_mask
  // 的 assert 并 abort 整个测试进程——虽然不至于假绿，但会丢掉其余用例的结果，
  // 而 assert 的信息也不会指出真正的手误在哪。
  //
  // 校验必须在自增 next_idx_ **之前**：若先自增再拒绝，fixture 的计数就比 master
  // 实际分配的多一个，此后每次 push 返回的 index 都与 master 的分配错位，而
  // tb.h 承诺的正是"与 master 的分配一致"。被拒事务也不登记到 scoreboard，
  // 否则 TearDown 的 pending 断言会再报一次，把一个错误放大成两条噪音。
  std::string why;
  if (!validate_txn(t, &why)) {
    ADD_FAILURE() << "txn " << next_idx_ << " (rejected, not issued): " << why;
    return kRejectedTxn;
  }

  const size_t idx = next_idx_++;
  sb_->expect(idx, t);
  master_->push(t);
  return idx;
}

void TlTb::poke(uint64_t addr, const uint8_t* src, size_t n) {
  slave_->poke(addr, src, n);
  sb_->poke(addr, src, n);
}

std::string TlTb::waveform() const { return mon_->waveform(); }

std::string TlTb::deadlock_report() const {
  std::string s = "DEADLOCK/LIVELOCK: master still busy after " +
                  std::to_string(cycle_) + " cycles\n";
  s += "  registered=" + std::to_string(next_idx_) +
       " completed=" + std::to_string(master_->done().size()) +
       " scoreboard_pending=" + std::to_string(sb_->pending()) + "\n";
  for (const auto& kv : mon_->outstanding()) {
    s += "  outstanding: a_source=" + std::to_string(kv.first) +
         " a_size=" + std::to_string(kv.second.size) +
         " issued@cycle " + std::to_string(kv.second.a_cycle) + "\n";
  }
  s += "  A: valid=" + std::to_string(master_->A.is_valid() ? 1 : 0) +
       " ready=" + std::to_string(slave_->A.is_ready() ? 1 : 0) + "\n";
  s += "  D: valid=" + std::to_string(slave_->D.is_valid() ? 1 : 0) +
       " ready=" + std::to_string(master_->D.is_ready() ? 1 : 0) + "\n";
  return s;
}

std::string TlTb::violations_report() const {
  std::string s = "PROTOCOL VIOLATIONS (" +
                  std::to_string(mon_->violations().size()) + "):\n";
  for (const Violation& v : mon_->violations()) {
    s += "  cycle " + std::to_string(v.cycle) + ": " + v.rule + "\n";
    if (!v.detail.empty()) s += "      " + v.detail + "\n";
  }
  return s;
}

std::string TlTb::mismatches_report() const {
  std::string s = "DATA MISMATCHES (" +
                  std::to_string(sb_->mismatches().size()) + "):\n";
  for (const std::string& m : sb_->mismatches()) s += "  " + m + "\n";
  return s;
}

void TlTb::TearDown() {
  // 波形转储的正常路径从这里开始，崩溃路径到此为止：解除注册，
  // 免得 producer 捕获的 this 在 fixture 析构后悬空（见 wave_log.h 头注）。
  wave_disarm_crash_dump();

  if (master_ && !expect_violations_) {
    EXPECT_TRUE(mon_->violations().empty()) << violations_report();
    EXPECT_TRUE(sb_->mismatches().empty()) << mismatches_report();
    EXPECT_EQ(sb_->pending(), 0u)
        << "registered " << next_idx_ << " transactions but "
        << sb_->pending() << " never completed";
    EXPECT_TRUE(master_->idle()) << "test ended with master not idle\n"
                                << deadlock_report();
    EXPECT_FALSE(master_->A.is_valid()) << "test ended with a_valid still high";
    EXPECT_FALSE(slave_->D.is_valid()) << "test ended with d_valid still high";
  }

  // 本用例只要失败过——无论失败在用例体的裸断言、还是上面任何一条——都补一份
  // 周期轨迹。这样测试代码里一个 `<< waveform()` 都不用写。
  //
  // 只在这里打、且只打一次，是刻意的：波形有 33 行，若让每个 report() 都内嵌，
  // 一个触发了三条断言的用例会刷出上百行，真正有用的那几行反而被埋掉。
  // 三个 report_() 因此都不再内嵌波形。
  if (mon_ && ::testing::Test::HasFailure()) {
    std::cout << "\n--- 最近 " << TlMonitor::kWaveTail << " 个周期 ---\n"
              << mon_->waveform();
  }

  // 独立的第二个 if，**不能**并进上面那条：TL_WAVE=all 的全部意义就是把跑绿的
  // 测试也导出来当 diff 基线，而上面那条带着 HasFailure()，并进去等于静默废掉 all。
  //
  // 单 link 只出一个段：跨 link 精简图在单 link 下是全量信号图的真子集，加了是噪音。
  if (mon_ && wave_should_write(::testing::Test::HasFailure())) {
    dump_wave({{"完整信号图", mon_->waveform_full()}});
  }
}

}  // namespace tl
