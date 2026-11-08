#include "stub_cache_tb.h"

#include <cstdio>

namespace cache {

CacheParams StubCacheTb::default_cfg() {
  CacheParams c;
  c.l1.geom = {2, 2};
  c.l1.mshr_n = 2;
  c.l2.geom = {2, 1};
  c.n_l1 = 1;
  return c;
}

void StubCacheTb::build(const CacheParams &cfg) {
  cfg_ = cfg;
  up_ = up_link_params();
  down_ = down_link_params();
  ref_ = std::make_unique<CacheRefModel>(cfg_);
  chk_ = std::make_unique<CacheChecker>(cfg_, ref_.get(), up_, down_);

  bind(up_a_out_, up_a_in_);
  bind(up_d_out_, up_d_in_);
  bind(up_b_out_, up_b_in_);
  bind(up_c_out_, up_c_in_);
  bind(up_e_out_, up_e_in_);
  bind(dn_a_out_, dn_a_in_);
  bind(dn_d_out_, dn_d_in_);
  // ready 恒高：本 fixture 要测的是 checker 的判定，不是背压。背压归
  // RealL2StubTb（那里对面是真 L2）。
  up_a_in_.set_ready();
  up_d_in_.set_ready();
  up_b_in_.set_ready();
  up_c_in_.set_ready();
  up_e_in_.set_ready();
  dn_a_in_.set_ready();
  dn_d_in_.set_ready();

  chk_->attach_up(up_a_out_, up_d_out_, up_b_out_, up_c_out_, up_e_out_);
  chk_->attach_down(dn_a_out_, dn_d_out_);
}

void StubCacheTb::drive_up_a(const tl::ChanA &s) {
  up_a_out_.set_signal(s);
  up_a_out_.set_valid();
}
void StubCacheTb::drive_up_d(const tl::ChanD &s) {
  up_d_out_.set_signal(s);
  up_d_out_.set_valid();
}
void StubCacheTb::drive_up_b(const tl::ChanB &s) {
  up_b_out_.set_signal(s);
  up_b_out_.set_valid();
}
void StubCacheTb::drive_up_c(const tl::ChanC &s) {
  up_c_out_.set_signal(s);
  up_c_out_.set_valid();
}
void StubCacheTb::drive_up_e(const tl::ChanE &s) {
  up_e_out_.set_signal(s);
  up_e_out_.set_valid();
}
void StubCacheTb::drive_dn_a(const tl::ChanA &s) {
  dn_a_out_.set_signal(s);
  dn_a_out_.set_valid();
}
void StubCacheTb::drive_dn_d(const tl::ChanD &s) {
  dn_d_out_.set_signal(s);
  dn_d_out_.set_valid();
}

void StubCacheTb::step(uint64_t n) {
  for (uint64_t k = 0; k < n; ++k) {
    chk_->sample(cycle_);
    // 履行对端义务：接收侧 fire()，发送侧 has_fired() -> clear_fire()。
    // 少了这一段，同一个 beat 下一拍会被再采样一次（一条 Acquire 变两条）。
    auto retire = [](auto &out, auto &in) {
      in.fire();
      if (out.has_fired())
        out.clear_fire();
    };
    retire(up_a_out_, up_a_in_);
    retire(up_d_out_, up_d_in_);
    retire(up_b_out_, up_b_in_);
    retire(up_c_out_, up_c_in_);
    retire(up_e_out_, up_e_in_);
    retire(dn_a_out_, dn_a_in_);
    retire(dn_d_out_, dn_d_in_);
    ++cycle_;
  }
}

// ---------------- 合法 beat ----------------

tl::ChanA StubCacheTb::acquire(uint64_t line, tl::Grow g, uint32_t src) const {
  tl::ChanA s;
  s.opcode = tl::OpA::AcquireBlock;
  s.param = static_cast<uint8_t>(g);
  s.size = up_.max_size(); // 整 line（D3）
  s.source = src;
  s.address = line;
  s.mask = tl::full_mask(up_);
  return s;
}

tl::ChanD StubCacheTb::grant(uint32_t src, uint32_t sink, tl::Cap cap,
                             bool with_data) const {
  tl::ChanD s;
  s.opcode = with_data ? tl::OpD::GrantData : tl::OpD::Grant;
  s.param = static_cast<uint8_t>(cap);
  s.size = up_.max_size();
  s.source = src;
  s.sink = sink;
  return s;
}

tl::ChanD StubCacheTb::release_ack(uint32_t src) const {
  tl::ChanD s;
  s.opcode = tl::OpD::ReleaseAck;
  s.size = up_.max_size();
  s.source = src;
  return s;
}

tl::ChanB StubCacheTb::probe(uint64_t line, tl::Cap cap, uint32_t src) const {
  tl::ChanB s;
  s.opcode = tl::OpB::ProbeBlock;
  s.param = static_cast<uint8_t>(cap);
  s.size = up_.max_size();
  s.source = src;
  s.address = line;
  s.mask = tl::full_mask(up_);
  return s;
}

tl::ChanC StubCacheTb::probe_ack(uint64_t line, uint8_t param, uint32_t src,
                                 bool with_data) const {
  tl::ChanC s;
  s.opcode = with_data ? tl::OpC::ProbeAckData : tl::OpC::ProbeAck;
  s.param = param;
  s.size = up_.max_size();
  s.source = src;
  s.address = line;
  return s;
}

tl::ChanC StubCacheTb::release(uint64_t line, uint8_t param, uint32_t src,
                               bool with_data) const {
  tl::ChanC s;
  s.opcode = with_data ? tl::OpC::ReleaseData : tl::OpC::Release;
  s.param = param;
  s.size = up_.max_size();
  s.source = src;
  s.address = line;
  return s;
}

tl::ChanE StubCacheTb::grant_ack(uint32_t sink) const {
  tl::ChanE s;
  s.sink = sink;
  return s;
}

tl::ChanA StubCacheTb::dn_get(uint64_t line, uint32_t src) const {
  tl::ChanA s;
  s.opcode = tl::OpA::Get;
  s.size = down_.max_size();
  s.source = src;
  s.address = line;
  s.mask = tl::full_mask(down_);
  return s;
}

tl::ChanA StubCacheTb::dn_put(uint64_t line, uint32_t src) const {
  tl::ChanA s;
  s.opcode = tl::OpA::PutFullData;
  s.size = down_.max_size();
  s.source = src;
  s.address = line;
  s.mask = tl::full_mask(down_);
  return s;
}

tl::ChanD StubCacheTb::dn_data(uint32_t src, bool denied) const {
  tl::ChanD s;
  s.opcode = tl::OpD::AccessAckData;
  s.size = down_.max_size();
  s.source = src;
  s.denied = denied;
  s.corrupt = denied; // §7.2.5：带数据的响应被拒时必须 corrupt
  return s;
}

// ---------------- 参考模型入口 ----------------

tl::Txn StubCacheTb::read(uint64_t addr) const {
  tl::Txn t;
  t.opcode = tl::OpA::Get;
  t.address = addr;
  t.size = 3;
  return t;
}

tl::Txn StubCacheTb::write(uint64_t addr) const {
  tl::Txn t;
  t.opcode = tl::OpA::PutFullData;
  t.address = addr;
  t.size = 3;
  t.data = 0xA5A5A5A5A5A5A5A5ull;
  return t;
}

AccessPlan StubCacheTb::accept(const tl::Txn &t, size_t txn_index) {
  const AccessPlan p = ref_->on_accept(txn_index, t, cycle_);
  chk_->on_accept(p);
  return p;
}

AccessPlan StubCacheTb::bring_in(uint64_t line, bool for_write,
                                 size_t txn_index) {
  const uint32_t src = next_src_++;
  const uint32_t sink = next_sink_++;
  const uint32_t dsrc = next_src_++;

  const AccessPlan p =
      accept(for_write ? write(line) : read(line), txn_index);
  drive_up_a(acquire(line, p.l1_grow, src));
  step();
  if (p.level == HitLevel::DramMiss || p.level == HitLevel::Denied) {
    drive_dn_a(dn_get(line, dsrc));
    step();
    drive_dn_d(dn_data(dsrc));
    step();
  }
  drive_up_d(grant(src, sink, for_write ? tl::Cap::toT : tl::Cap::toB,
                   p.level != HitLevel::L1Upgrade));
  step();
  drive_up_e(grant_ack(sink));
  step();
  return p;
}

bool StubCacheTb::violations_contain(const char *rule) const {
  for (const auto &v : chk_->violations()) {
    // 文本比较：`rule::kX` 会被常量折叠成多份拷贝，指针相等恒假（那会让
    // EXPECT_FALSE 空绿）。前缀比较足够——规则文本以稳定短 id 开头。
    if (std::string(v.rule) == std::string(rule))
      return true;
  }
  return false;
}

std::string StubCacheTb::violations_report() const {
  if (chk_->violations().empty())
    return "(no cache-checker violations)";
  std::string s = "cache checker violations:\n";
  char b[64];
  for (const auto &v : chk_->violations()) {
    std::snprintf(b, sizeof b, "  cycle %llu: ",
                  static_cast<unsigned long long>(v.cycle));
    s += b;
    s += v.rule;
    s += "\n    ";
    s += v.detail;
    s += "\n";
  }
  return s;
}

} // namespace cache
