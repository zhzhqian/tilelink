#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include <vector>

#include "monitor.h"
#include "stub_master.h"
#include "stub_slave.h"
#include "tl/master.h"
#include "tl/port.h"
#include "tl/slave.h"
#include "tl/types.h"

namespace tl {

// 违规清单里是否含某条规则。
//
// **必须做文本比较**，指针相等只能当快路径。看起来「规则是具名常量，fail() 存的
// 就是同一个指针」很自然，但这个前提不成立：`rule::kX` 是
// `inline constexpr const char*`，其初值是**读取它的那个翻译单元自己那份**字符串
// 字面量的地址；字面量不保证跨 TU 合并，constexpr 读取又会被就地常量折叠。实测
// 那条规则文本在最终二进制里有 4 份拷贝，`monitor.cc` 存的指针与测试传入的不等。
//
// 后果比「漏报」严重得多：`EXPECT_TRUE(...)` 恒红，`EXPECT_FALSE(...)` **恒空绿**。
//
// 之所以做成自由函数而不是每个 fixture 各写一份成员：它原本就是被抄了三份，
// 其中两份漏了 strcmp 兜底——一个函数一份实现，才不会再漂。
bool violations_contain(const std::vector<Violation>& v, const char* rule);

// 两个 stub 对接 + monitor。DUT 完全不参与，故本 fixture 上的测试**全部跑绿**。
//
// 存在意义：checker 的 20 条不变式需要被负向验证（"注入违规，断言 checker 报出
// 对应规则"），而这要求能构造任意信号组合，包括真 DUT 永远不会产生的非法值。
// 未经负向验证的 checker 等于没有——若某条规则写反了，正向测试全绿也发现不了。
class StubTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, WatchdogLimits w = {});

  // 推进 n 个周期，顺序与真 DUT 一致：master -> slave -> monitor.sample()
  void run(uint64_t cycles);

  uint64_t cycle() const { return cycle_; }

  size_t nviol() const { return mon_->violations().size(); }
  const Violation& last() const { return mon_->violations().back(); }

  // 是否报出过该规则。负向用例用它断言"恰好这条规则被触发"。
  bool has_rule(const char* r) const;

  // 违规清单 + 波形转储，供失败信息使用。
  std::string report() const;

  // 构造一个合法的 beat。
  //
  // 想构造**非法** beat 时，先用这些 helper 建一个合法的，再手工覆写目标字段。
  // 不要直接给 helper 传非法参数：它们内部调用 active_mask，而后者断言 size 与
  // 对齐，会在 helper 里就 abort，根本走不到 monitor。
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const;
  ChanA legal_put_full(uint64_t addr, uint8_t size, data_t data,
                       uint32_t src = 0) const;
  ChanA legal_put_partial(uint64_t addr, uint8_t size, mask_t mask,
                          uint32_t src = 0) const;

  // TL-UH。param 用 uint8_t 而非 AriOp/LogOp/HintOp：负向用例要能传越界值
  // （如 ArithmeticData 的 5）来触发 param 范围违规，而枚举类型传不进去。
  ChanA legal_arith(uint64_t addr, uint8_t size, uint8_t param, data_t data,
                    uint32_t src = 0) const;
  ChanA legal_logic(uint64_t addr, uint8_t size, uint8_t param, data_t data,
                    uint32_t src = 0) const;
  ChanA legal_intent(uint64_t addr, uint8_t size, uint8_t param,
                     uint32_t src = 0) const;

  // 按 Table 15 构造该请求的唯一合法响应。
  ChanD ack_for(const ChanA& a) const;

  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlStubMaster> m_;
  std::unique_ptr<TlStubSlave>  s_;
  std::unique_ptr<TlMonitor>    mon_;

  bool     expect_violations_ = false;  // 负向用例置 true 以关闭 TearDown 断言
  uint64_t cycle_ = 0;
};

// 真 master + stub slave。用于给真 master 施加任意 A 侧背压 pattern。
// 依赖 DUT，故本 fixture 上的测试**预期失败**，直到开发者填好 TlMaster。
class RealMasterStubSlaveTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, uint32_t d_buf_depth = 1,
             WatchdogLimits w = {});
  void run(uint64_t cycles);
  // 推进直到 master 空闲。超预算返回 false。
  //
  // expect_timeout=true 时**不**记 ADD_FAILURE，只打印诊断——供故意验证
  // "在这种条件下不可能完成" 的负向用例使用。
  //
  // 默认 false 是因为绝大多数调用点写的是 ASSERT_TRUE(run_until_idle(...))，
  // 超时就是真失败，内部的 ADD_FAILURE 负责把死锁报告（在途事务、两侧
  // valid/ready）带出来。但两者不能兼得：不加这个开关的话，一条
  // EXPECT_FALSE(run_until_idle(...)) 的负向用例会因内部断言而永远失败。
  bool run_until_idle(uint64_t budget, bool expect_timeout = false);
  uint64_t cycle() const { return cycle_; }
  size_t nviol() const { return mon_->violations().size(); }
  bool has_rule(const char* r) const;
  std::string report() const;
  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlMaster>    m_;
  std::unique_ptr<TlStubSlave> s_;
  std::unique_ptr<TlMonitor>   mon_;
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
};

// stub master + 真 slave。用于给真 slave 施加 D 侧背压 ——
// 这是唯一能触发 slave "被拒后必须重新 present"（§5 rule 2）义务的手段。
class StubMasterRealSlaveTb : public ::testing::Test {
 protected:
  void build(const LinkParams& p = {}, uint64_t base = 0x1000,
             uint64_t bytes = 0x1000, uint32_t latency_n = 1,
             uint32_t depth = 1, WatchdogLimits w = {});
  void run(uint64_t cycles);
  uint64_t cycle() const { return cycle_; }
  size_t nviol() const { return mon_->violations().size(); }
  bool has_rule(const char* r) const;
  std::string report() const;
  ChanA legal_get(uint64_t addr, uint8_t size, uint32_t src = 0) const;
  void TearDown() override;

  LinkParams p_;
  std::unique_ptr<TlStubMaster> m_;
  std::unique_ptr<TlSlave>      s_;
  std::unique_ptr<TlMonitor>    mon_;
  bool     expect_violations_ = false;
  uint64_t cycle_ = 0;
};

}  // namespace tl
