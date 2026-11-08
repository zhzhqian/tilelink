#include "real_l2_stub_tb.h"

#include <cstdio>
#include <iostream>

namespace cache {
namespace {

std::string dec(uint64_t v) { return std::to_string(v); }

std::string wave_line(uint64_t cycle, const tl::TlStubMaster &l1,
                      const L2Cache &l2, const tl::TlStubSlave &dram) {
  char b[192];
  std::snprintf(b, sizeof b,
                "  %6llu  up:a%d%d b%d%d c%d%d d%d%d e%d%d | dn:a%d%d d%d%d",
                static_cast<unsigned long long>(cycle),
                l1.A.is_valid() ? 1 : 0, l2.up_a.is_ready() ? 1 : 0,
                l2.up_b.is_valid() ? 1 : 0, l1.B.is_ready() ? 1 : 0,
                l1.C.is_valid() ? 1 : 0, l2.up_c.is_ready() ? 1 : 0,
                l2.up_d.is_valid() ? 1 : 0, l1.D.is_ready() ? 1 : 0,
                l1.E.is_valid() ? 1 : 0, l2.up_e.is_ready() ? 1 : 0,
                l2.dn_a.is_valid() ? 1 : 0, dram.A.is_ready() ? 1 : 0,
                dram.D.is_valid() ? 1 : 0, l2.dn_d.is_ready() ? 1 : 0);
  return b;
}

std::vector<tl::WaveSection> sections(const tl::WaveLog &compact,
                                      const tl::TlMonitor &up,
                                      const tl::TlMonitor &dn) {
  return {
      {"跨 link 紧凑图（一行一拍）", compact.all()},
      {"上游 link（stub L1 <-> 真 L2）", up.waveform_full()},
      {"下游 link（真 L2 <-> stub DRAM）", dn.waveform_full()},
  };
}

} // namespace

void RealL2StubTb::build(const RealL2StubTbConfig &cfg) {
  cfg_ = cfg;
  cfg_.cache.check();
  up_ = up_link_params(cfg_.o, cfg_.i);
  down_ = down_link_params(cfg_.o);

  l1_ = std::make_unique<tl::TlStubMaster>(up_);
  l2_ = std::make_unique<L2Cache>(up_, down_, cfg_.cache);
  dram_ = std::make_unique<tl::TlStubSlave>(down_);

  bind(l1_->A, l2_->up_a);
  bind(l2_->up_d, l1_->D);
  bind(l2_->up_b, l1_->B);
  bind(l1_->C, l2_->up_c);
  bind(l1_->E, l2_->up_e);
  bind(l2_->dn_a, dram_->A);
  bind(dram_->D, l2_->dn_d);

  l1_->set_d_ready_pattern(cfg_.up_d_ready);
  l1_->set_b_ready_pattern(cfg_.up_b_ready);
  dram_->set_a_ready_pattern(cfg_.dn_a_ready);
  dram_->set_auto_respond(cfg_.dn_latency);

  mon_up_ = std::make_unique<tl::TlMonitor>(up_, cfg_.w);
  mon_up_->attach(l1_->A, l2_->up_d);
  mon_up_->attach_c(l2_->up_b, l1_->C, l1_->E);
  mon_dn_ = std::make_unique<tl::TlMonitor>(down_, cfg_.w);
  mon_dn_->attach(l2_->dn_a, dram_->D);

  cycle_ = 0;
  next_src_ = 0;
  d_seen_ = 0;
  b_seen_ = 0;
  d_streak_ = 0;
  max_d_streak_ = 0;
  auto_grant_ack_ = true;
  auto_probe_ack_ = true;
  wave_.clear();

  tl::wave_arm_crash_dump([this] {
    return sections(wave_, *mon_up_, *mon_dn_);
  });
}

// ---------------- 上游脚本 ----------------

uint32_t RealL2StubTb::issue_acquire(uint64_t line, tl::Grow g) {
  const uint32_t src = next_src_++;
  tl::ChanA s;
  s.opcode = tl::OpA::AcquireBlock;
  s.param = static_cast<uint8_t>(g);
  s.size = up_.max_size(); // 整 line（D3）
  s.source = src;
  s.address = cfg_.cache.l1.geom.line_of(line);
  s.mask = tl::full_mask(up_);
  l1_->drive_a(s, true);
  return src;
}

uint32_t RealL2StubTb::issue_get(uint64_t line) {
  const uint32_t src = next_src_++;
  tl::ChanA s;
  s.opcode = tl::OpA::Get;
  s.size = up_.max_size();
  s.source = src;
  s.address = cfg_.cache.l1.geom.line_of(line);
  s.mask = tl::full_mask(up_);
  l1_->drive_a(s, true);
  return src;
}

void RealL2StubTb::stop_a() { l1_->drive_a(tl::ChanA{}, false); }

// ---------------- 自动应答 ----------------

void RealL2StubTb::tick_scripts() {
  // Retire last cycle's script before scheduling new acknowledgements. A new
  // Grant can arrive on the same cycle the previous E fires; reversing this
  // order would silently cancel the new GrantAck.
  if (l1_->E.has_fired())
    l1_->drive_e(tl::ChanE{}, false);
  if (l1_->C.has_fired())
    l1_->drive_c(tl::ChanC{}, false);
  // GrantAck：Grant 握手之后必须在有限拍内回（§9.2 的全局序列化点）。stub 不会
  // 自己回，所以由 fixture 代劳 —— 关掉它是写"故意不回"负向用例的手段。
  const std::vector<tl::ChanD> &d = l1_->captured();
  while (d_seen_ < d.size()) {
    const tl::ChanD &beat = d[d_seen_++];
    if (!auto_grant_ack_)
      continue;
    if (beat.opcode != tl::OpD::Grant && beat.opcode != tl::OpD::GrantData)
      continue;
    tl::ChanE e;
    e.sink = beat.sink;
    l1_->drive_e(e, true);
  }
  // ProbeAck：同理。stub L1 手上没有权限表，所以一律报"我什么都没有"（NtoN）——
  // 那是 Report 里合法的一支（Table 41/42），且不需要交数据。
  //
  // **代价说清楚**：这使本 fixture 无法验证"脏数据随 ProbeAckData 交回"那条链，
  // 那归 `L1L2Tb`（真 L1 会带数据）。这里只验证 Probe 的**前进性与重新 present**。
  const std::vector<tl::ChanB> &b = l1_->captured_b();
  while (b_seen_ < b.size()) {
    const tl::ChanB &beat = b[b_seen_++];
    if (!auto_probe_ack_)
      continue;
    tl::ChanC c;
    c.opcode = tl::OpC::ProbeAck;
    c.param = static_cast<uint8_t>(tl::Report::NtoN);
    c.size = beat.size;
    c.source = beat.source; // ProbeAck 回声 b_source（§6.4）
    c.address = beat.address;
    l1_->drive_c(c, true);
  }
  // 脚本运行在 l2_->tick() 之后：此时接收侧刚通过 fire() 把本周期的
  // 握手锁存在对应 OutPort 上，而 *_fired_last_cycle() 要等下一拍
  // l1_->tick() 才更新。用后者会晚一拍撤回，导致同一个 A/C/E beat 在
  // ready 连续为高时再次握手。
  // A 被接受之后撤回，免得同一条 Acquire 被当成第二条（source 唯一性会报）。
  if (l1_->A.has_fired())
    stop_a();
}

void RealL2StubTb::track_d_streak() {
  if (!l2_->up_d.is_valid()) {
    d_streak_ = 0;
    return;
  }
  ++d_streak_;
  if (d_streak_ > max_d_streak_)
    max_d_streak_ = d_streak_;
}

// ---------------- 推进 ----------------

void RealL2StubTb::run(uint64_t cycles) {
  for (uint64_t k = 0; k < cycles; ++k) {
    l1_->tick();
    l2_->tick();
    dram_->tick();
    mon_up_->sample(cycle_);
    mon_dn_->sample(cycle_);
    track_d_streak();
    tick_scripts();
    wave_.push(wave_line(cycle_, *l1_, *l2_, *dram_));
    ++cycle_;
  }
}

bool RealL2StubTb::run_until_idle(uint64_t budget, bool expect_timeout) {
  // 先推进再判静默（与 TlTb / MultiMasterTb / MultiCTb / RealMasterStubSlaveTb
  // 同款）：stub 的 drive_a/drive_c/drive_e 只寄存"待发"，要到下一次 tick 才
  // 落到端口上。先判后推会把"刚 issue 了一条 Acquire"误判成全静默——一拍不跑
  // 就直接返回 true，用例随后在空捕获上炸。
  for (uint64_t k = 0; k < budget; ++k) {
    run(1);
    if (l2_->idle() && !l1_->A.is_valid() && !l1_->C.is_valid() &&
        !l1_->E.is_valid())
      return true;
  }
  if (!expect_timeout) {
    ADD_FAILURE() << "run_until_idle exceeded " << budget << " cycles\n"
                  << deadlock_report() << "\n" << waveform();
  }
  return false;
}

// ---------------- 报告 ----------------

std::string RealL2StubTb::waveform() const {
  std::string s = "\n--- 跨 link 紧凑图（尾部 32 拍）---\n";
  s += wave_.tail(32);
  s += "\n--- 上游 link ---\n";
  s += mon_up_->waveform();
  s += "\n--- 下游 link ---\n";
  s += mon_dn_->waveform();
  return s;
}

std::string RealL2StubTb::violations_report() const {
  std::string s;
  for (const auto &x : mon_up_->violations())
    s += "[up] cycle " + dec(x.cycle) + ": " + x.rule + "\n    " + x.detail + "\n";
  for (const auto &x : mon_dn_->violations())
    s += "[dn] cycle " + dec(x.cycle) + ": " + x.rule + "\n    " + x.detail + "\n";
  return s.empty() ? "(no violations)" : s;
}

std::string RealL2StubTb::deadlock_report() const {
  std::string s = "cycle " + dec(cycle_) + "  L2 idle=" +
                  dec(l2_->idle() ? 1 : 0) + "\n";
  s += "  up: a.valid=" + dec(l1_->A.is_valid() ? 1 : 0) +
       " a.ready=" + dec(l2_->up_a.is_ready() ? 1 : 0) +
       "  d.valid=" + dec(l2_->up_d.is_valid() ? 1 : 0) +
       " d.ready=" + dec(l1_->D.is_ready() ? 1 : 0) +
       "  b.valid=" + dec(l2_->up_b.is_valid() ? 1 : 0) +
       " b.ready=" + dec(l1_->B.is_ready() ? 1 : 0) +
       "  c.valid=" + dec(l1_->C.is_valid() ? 1 : 0) +
       " e.valid=" + dec(l1_->E.is_valid() ? 1 : 0) + "\n";
  s += "  dn: a.valid=" + dec(l2_->dn_a.is_valid() ? 1 : 0) +
       " a.ready=" + dec(dram_->A.is_ready() ? 1 : 0) +
       "  d.valid=" + dec(dram_->D.is_valid() ? 1 : 0) +
       " d.ready=" + dec(l2_->dn_d.is_ready() ? 1 : 0) + "\n";
  s += "  captured: D=" + dec(l1_->captured().size()) +
       " B=" + dec(l1_->captured_b().size()) +
       "  dn accepted=" + dec(dram_->accepted().size()) +
       "  max D present streak=" + dec(max_d_streak_) + "\n";
  return s;
}

void RealL2StubTb::TearDown() {
  tl::wave_disarm_crash_dump();
  if (l2_ && !expect_violations_) {
    EXPECT_TRUE(mon_up_->violations().empty())
        << "upstream violations:\n" << violations_report();
    EXPECT_TRUE(mon_dn_->violations().empty())
        << "downstream violations:\n" << violations_report();
  }
  if (l2_ && ::testing::Test::HasFailure())
    std::cout << "\n" << waveform();
  if (mon_dn_ && tl::wave_should_write(::testing::Test::HasFailure()))
    tl::dump_wave(sections(wave_, *mon_up_, *mon_dn_));
}

} // namespace cache
