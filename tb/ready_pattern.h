#pragma once

#include <cstdint>

namespace tl {

// 背压激励配置。**testbench-only**：spec §3 明确把激励排除在 DUT 之外，
// 两个 DUT 类的行为完全由构造参数决定，没有任何测试专用旋钮。
//
// 字段同型相邻，位置聚合初始化写错顺序不会有编译期诊断。**新增字段一律追加到
// 末尾**，插到中间会静默改变所有已有 `ReadyPattern{...}` 的含义。
struct ReadyPattern {
  enum Kind {
    Always,  // 恒高
    Never,   // 恒低。用于验证看门狗本身有效（负向用例）
    EveryK,  // 每 k 个周期高一次：cycle % k == 0
    Random   // 固定 seed 的 LCG，可复现
  };

  Kind     kind    = Always;
  uint32_t k       = 1;   // EveryK
  uint32_t seed    = 1;   // Random
  uint32_t percent = 50;  // Random，取值 [0, 100]

  // EveryK 的相位：ready 高发生在 (cycle + offset) % k == 0 的周期。
  //
  // 默认 0 意味着**第 0 周期就是高**。这一点很容易踩：想用 EveryK 制造"第一拍
  // 就被拒"的场景时，offset=0 做不到——beat 一出现就被接受，被拒/重新 present
  // 的路径根本不会被走到，测试会绿得毫无意义。那种场景要 offset=1。
  //
  // 本字段是后加的，故排在末尾——插到中间会静默改变所有已有位置初始化的含义。
  uint32_t offset = 0;
};

// 每周期调用一次 next()。序列完全由 ReadyPattern 决定，同 seed 必然同序列——
// 随机背压下的失败必须能原样重放，否则这类测试没有调试价值。
class ReadyGen {
 public:
  explicit ReadyGen(ReadyPattern p = {});

  bool next();
  void reset(ReadyPattern p);

  uint64_t cycle() const { return cycle_; }

 private:
  ReadyPattern p_;
  uint64_t     cycle_ = 0;
  uint32_t     lcg_   = 0;
};

}  // namespace tl
