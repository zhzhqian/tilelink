#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "cache/config.h"
#include "cache/l1.h"
#include "cache/l2.h"
#include "cache_checker.h"
#include "coh_checker.h"
#include "monitor.h"
#include "ref_model.h"
#include "scoreboard.h"
#include "tl/port.h"
#include "tl/slave.h"
#include "tl/types.h"
#include "wave_log.h"

namespace cache {

struct L1L2TbConfig {
  CacheParams cache = {};
  uint32_t o = 4; // source 位宽（上下游同值：R1 无 xbar，重映射退化成恒等）
  uint32_t i = 4; // sink 位宽
  tl::WatchdogLimits w = {};
  // DRAM 的在途请求数（`TlSlave::depth`）。默认 4 而不是 1：depth=1 会把 L2 的
  // txn_slots 并发整个吐平，于是「4 条 miss 并发」那族用例测不到任何并发 —— 它们
  // 会绿，但绿得毫无意义。三条延迟等式都是单请求场景，不受这个值影响。
  uint32_t dram_depth = 4;
  // 同型相邻字段一律追加到末尾（仓库既有约定）。
};

// 真 L1 + 真 L2 + 真 DRAM（`TlSlave`）+ 2 monitor + coh checker + cache checker
// + scoreboard + 参考模型。R1 全部功能 / 几何 / MSHR / 驱逐 / directory-data 分离 / 时序用例的
// 载体。**依赖 cache DUT**，所以本文件的用例文件名一律 `test_cache_*.cc`
// （进 `cache_tests` 那个二进制，见 cache/CMakeLists.txt 的分组理由）。
//
// ============================ 它就是 DUT 的调用契约 ============================
// 实现 `L1Cache` / `L2Cache` 之前先读这三条，它们决定你的构造签名与 tick 行为：
//
// 1. **tick 顺序恒为 `l1.tick() -> l2.tick() -> dram.tick()`**，之后才是各 checker 的
//    sample()。由此 L2 上游是组合侧、下游是寄存侧（spec §3.2 那张表），与 `TlXbar`
//    完全同构。
//
// 2. **`push()` 即 accept**（spec §5.4）：本 fixture 在**本周期 tick 之前**调用它，
//    且只在 `can_accept()` 为真时调用。那一拍就是 `Rsp::a_cycle`，也是参考模型全部
//    预测的原点。
//
// 3. **`done()` 只增不减、按完成序追加**：fixture 每周期只看新增的那几条
//    （`checked_` 游标），拿它们喂 scoreboard 与 cache checker。往里插、重排、或把
//    已退休的条目改掉都会让 fixture 读到错的东西。
class L1L2Tb : public ::testing::Test {
protected:
  void build(const L1L2TbConfig &cfg = {});

  // 推进 n 拍。每拍：L1 -> L2 -> DRAM -> 两个 monitor -> coh checker ->
  // cache checker -> 收割 done() -> 记波形。
  void run(uint64_t cycles);

  // 推进到静止（L1 与 L2 都 idle）。超预算返回 false。
  // expect_timeout=true 时不记 ADD_FAILURE（故意期待不收敛的负向用例用）。
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);

  static constexpr size_t kRejectedTxn = static_cast<size_t>(-1);

  // 下发一条 CPU 请求（本周期生效），随后推进这一拍。返回 txn_index。
  // `can_accept()` 为假时返回 kRejectedTxn 且不消耗 index —— 用例应当先问
  // `can_push()`，或者接受"这一拍没发出去"并稍后重试。
  size_t push(const tl::Txn &t);
  bool can_push() const;

  // 阻塞式下发：每拍试一次，直到成功或超预算。MSHR 满时的自然反压由此吸收，
  // 而**不是**在 DUT 里排队（spec §5.4 的最后一段）。
  size_t push_when_ready(const tl::Txn &t, uint64_t budget = 200);

  // ---- 请求构造（把数据放到正确的 byte lane 上）----
  //
  // w = 64 之后这件事必须有 helper：一条写 0x10008 的 8B 请求，它的数据要坐在
  // lane 8..15，而不是 lane 0。手写 `t.data = value` 会让 scoreboard 比对 lane 8..15
  // 时看到 0 —— 现象是"数据错"，原因是没就位（§4.5）。
  tl::Txn make_read(uint64_t addr, uint8_t size = 3) const;
  tl::Txn make_write(uint64_t addr, uint64_t value, uint8_t size = 3) const;
  tl::Txn make_atomic(uint64_t addr, tl::AriOp op, uint64_t operand,
                      uint8_t size = 3) const;

  // 预置 DRAM 与全部参考模型的初值（三处必须同步，否则第一次读就失配）。
  void poke(uint64_t addr, const uint8_t *src, size_t n);
  void poke_u64(uint64_t addr, uint64_t value);

  uint64_t cycle() const { return cycle_; }

  // 某条请求的参考预测（用例断言命中级别 / 牺牲者 / 退休拍时用）。
  const AccessPlan &plan(size_t txn_index) const { return ref_->plan(txn_index); }
  // 已退休的响应，按 txn_index 索引（`done()` 是完成序，用例通常想按 index 找）。
  const tl::Rsp *rsp_of(size_t txn_index) const;
  // 从响应里取出该地址对应 lane 上的值（问题 2 的另一半：读回来也要从正确的 lane 取）。
  // 找不到该请求时 ADD_FAILURE 并返回 0 —— 静默返回 0 会让"没退休"伪装成"读到 0"。
  uint64_t value_of(size_t txn_index, uint64_t addr, uint8_t size = 3) const;

  // 某个地址所在 set 的 tag 阵列快照（一行一 way）。失败信息里比逐个 EXPECT 好读：
  // "LRU 选错了牺牲者"这类失败，看一眼 stamp 列就知道原因。
  std::string l1_dump(uint64_t addr) const;
  std::string l2_dump(uint64_t addr) const;

  std::string waveform() const;
  std::string violations_report() const;
  std::string mismatches_report() const;
  std::string deadlock_report() const;

  void TearDown() override;

  L1L2TbConfig cfg_;
  tl::LinkParams up_, down_;
  std::unique_ptr<L1Cache> l1_;
  std::unique_ptr<L2Cache> l2_;
  std::unique_ptr<tl::TlSlave> dram_;
  std::unique_ptr<tl::TlMonitor> mon_up_, mon_dn_;
  std::unique_ptr<tl::TlCohChecker> coh_;
  std::unique_ptr<CacheRefModel> ref_;
  std::unique_ptr<CacheChecker> chk_;
  std::unique_ptr<tl::TlScoreboard> sb_;

  bool expect_violations_ = false; // 负向用例置真以关掉 TearDown 的兜底断言
  uint64_t cycle_ = 0;
  size_t next_idx_ = 0;
  size_t checked_ = 0; // done() 的收割游标
  std::unordered_map<size_t, size_t> idx_to_done_; // txn_index -> done() 下标

  tl::WaveLog wave_;
  void snap_wave();
  void collect_done();
};

} // namespace cache
