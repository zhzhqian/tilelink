# 波形全量落盘设计规格

- 日期：2026-08-11
- 状态：待用户审阅
- 参考：`tilelink_spec_1.8.1.pdf`（本仓库根目录）；`§x.y` 一律指该 PDF
- 前序：
  - `docs/superpowers/specs/2026-07-29-tl-ul-testbench-design.md`（§10 失败报告）
  - `docs/superpowers/specs/2026-08-10-multi-master-xbar-design.md`（§8.2 跨 link 紧凑图）
- 本轮**纯 tb 侧改动**，不碰 `include/tl/`、`src/`，不影响 TDD 分工边界

---

## 1. 背景

现有波形转储只在终端打印**最近 32 个周期**（`TlMonitor::kWaveDepth`）。这个上限对早期
TL-UL 用例够用——它们几十拍内就结束；但多 master 轮的用例动辄跑几百拍，32 拍窗口几乎
必然只剩尾部的空闲态。

一个真实例子。`XbarBackpressureTest.DRejectedThenRePresented` 跑到第 611 拍失败，终端打出的
580–611 全长这样：

```
  580  L0:00/00 | dn:01/01
  ...
  611  L0:00/00 | dn:01/01
```

四个 `valid` 全低、三个 `ready` 空开着门——整条链路空转。而真正有信息的几拍（A 握手、
xbar 首次 present D）早在几百拍前就滚出了缓冲。**这份转储在它最该起作用的场合信息量为零。**

同一轮还暴露了第二个缺口：`RealXbarStubTb` 与 `StubXbarTb` 两个 fixture 的 `TearDown()`
压根没有波形转储分支（`TlTb`、三个 `StubTb`、`MultiMasterTb` 都有）。该缺口已在本设计之前
单独修掉（补 `waveform()` / `waveform(link_id)` / `HasFailure()` 分支，并把三份重复的
`snprintf` 收敛成 `wave_line()` 模板），本文档不再重复。

## 2. 目标与非目标

**目标**：把波形按全量周期历史写进文件，供调试时翻阅与跨版本 `diff`。

**非目标**（刻意不做，理由见 §11）：

- VCD / GTKWave 格式
- 波形上限与截断策略
- 给单 link fixture 补紧凑图
- 任何 DUT 侧改动

## 3. 四个已决策

| # | 决策 | 理由 |
|---|---|---|
| 1 | 文件留**全量**历史，终端仍只打最后 32 拍 | 32 拍环形是为了不刷屏，文件没有这个约束。§1 的例子证明窗口不够 |
| 2 | **纯文本**，现有紧凑图的全量延伸 | `grep` / `diff` / 贴进 issue 都能用，零学习成本，与项目「失败报告自带 spec 出处」的既有哲学一致 |
| 3 | 默认**只失败时写**，`TL_WAVE=all` 全写、`TL_WAVE=off` 不写 | `diff` 需要一份基线，而基线往往来自**通过**的测试，故必须有办法导出绿的 |
| 4 | 紧凑图与 monitor 完整信号图**两种都覆盖**，7 个 fixture 全上 | 紧凑图定位「第几拍开始不对」，完整信号图看 opcode / addr / source。少任一种都得靠猜 |

实现路线在三个候选中选定 **独立 `WaveLog` 组件 + 自由函数转储**：

- 否决「公共基类 `TlTestBase`」：7 个 `TearDown() override` 全要改成显式调基类，忘一个就
  **静默**失效。为省 14 行样板换一个静默陷阱不值——本项目的验证策略明确偏向响亮失败。
- 否决「gtest `TestEventListener` + 全局注册表」：`OnTestEnd` 时 fixture 已析构，注册表得
  持数据拷贝，引入全局可变状态与生命周期管理，换来的只是省掉 7 行。

## 4. 产物形态

`build/wave/wave_XbarBackpressureTest.DRejectedThenRePresented.txt`：

```
# XbarBackpressureTest.DRejectedThenRePresented
# 612 cycles, 2 links (1 master + downstream)

=== 跨 link 紧凑图 (cycle 0..611) ===
--- L{i}:a_valid a_ready/d_valid d_ready ---
    0  L0:10/00 a3 | dn:00/01
  ...
  611  L0:00/00 | dn:01/01

=== L0 完整信号图 (cycle 0..611) ===
cycle  a_val a_rdy a_op     a_prm a_src a_addr     ... | d_val d_rdy d_op ...
    0    1     0   Get      0     3     0x00001000  ...
  ...

=== dn 完整信号图 (cycle 0..611) ===
  ...
```

段序**先全局后细节**：紧凑图定位到「第几拍开始不对」，再翻对应 link 的完整信号图看字段。

文件名 `wave_<Suite>.<TestName>.txt`。测试名中非 `[A-Za-z0-9._-]` 的字符替换为 `_`
（参数化测试名含 `/`，虽然本项目目前没有，但不值得赌）。

## 5. 落盘位置：编译期注入，不用相对路径

`target_compile_definitions` 注入 `TL_WAVE_DIR_DEFAULT="${CMAKE_BINARY_DIR}/wave"`，
`TL_WAVE_DIR` 环境变量可覆盖。

加在 `tltb` 的**非 INTERFACE 分支**（`CMakeLists.txt:105-107`）里，用 `PRIVATE`——只有
`wave_log.cc` 需要这个宏：

```cmake
target_compile_definitions(tltb PRIVATE
  TL_WAVE_DIR_DEFAULT="${CMAKE_BINARY_DIR}/wave")
```

`else()` 那个 INTERFACE 分支不必加：它只在 `tb/` 为空时成立，那时 `wave_log.cc` 本身就
不存在。（该分支是早期 `tb/` 为空时的容错遗留，现已不可达，但不在本轮清理。）

相对路径不可用，因为 cwd 随调用方式漂移：

| 调用方式 | cwd |
|---|---|
| `cd build && ctest` | `build/` |
| `cmake --build build --target check` | `build/`（`CMakeLists.txt:133`） |
| `./build/tl_tests --gtest_filter=...` | **仓库根** |

第三种是单条用例调试时最常用的（CLAUDE.md 注明「可进 gdb」），相对路径会在仓库根拉出一个
未被 `.gitignore` 覆盖的 `wave/` 污染 `git status`。

编译期注入还顺带解决一个更要紧的问题：CLAUDE.md 要求 `build/` 与 `build-asan/` 两个构建
都跑，两者 `CMAKE_BINARY_DIR` 天然不同 → 波形自动分开。若用相对路径，两次都写
`build/wave/`，**后跑的覆盖前面的**——而 sanitizer 下的失败恰恰是最值得留波形的那种。

`/build/`、`/build-asan/` 已在 `.gitignore` 中，无需新增条目。

## 6. `TL_WAVE` 三档

| 值 | 行为 |
|---|---|
| 未设 / 无法识别 | 只在 `HasFailure()` 时写 |
| `all` | 每个测试都写（拿绿的当 `diff` 基线） |
| `off` | 一份不写 |

`off` 不只是「不写文件」：fixture 先问 `wave_should_write()`，为假就**不组装字符串**——
几百拍的 `snprintf` 一次都不跑。这对 `ctest` 整体耗时有实际意义。

无法识别的值按 `FailureOnly` 处理而非报错：拼错 `TL_WAVE=alll` 时退化成默认行为，比让
407 个测试全部 abort 好。

## 7. `WaveLog` 接口

新增 `tb/wave_log.{h,cc}`。**testbench-only**，两个 DUT 类不得引用。

```cpp
namespace tl {

// 周期行的全量累积器。
//
// 终端与文件的深度刻意不同：终端只打尾部若干行免得刷屏，文件留全量——32 拍窗口在跑
// 几百拍才失败的用例上几乎必然只剩空闲态。
//
// tail() 的 n 由调用方传，本头文件**不** include monitor.h：这个类只管字符串的累积
// 与切片，不该知道 TlMonitor 的存在。传 kWaveTail 是 fixture 的事。
class WaveLog {
 public:
  void clear();
  void push(std::string line);
  std::string tail(size_t n) const;   // 最后 n 行；不足 n 则全部
  std::string all() const;
  size_t size() const;
  bool empty() const;
 private:
  std::vector<std::string> lines_;
};

struct WaveSection { std::string title, body; };

enum class WavePolicy { FailureOnly, All, Off };

// 读 TL_WAVE。刻意不缓存解析结果：单测要能在同一进程内切换策略。
WavePolicy wave_policy();

// failed 传 ::testing::Test::HasFailure() 的结果。
bool wave_should_write(bool failed);

// 写 <dir>/wave_<Suite>.<Test>.txt。返回写入路径；空串 = 没写。
//
// **只能在 TearDown() 里调用**，见 §9。
std::string wave_write(const std::vector<WaveSection>& sections);

}  // namespace tl
```

## 8. `TlMonitor` 的三处改动

1. **`wave_` 从环形改全量**：`sample()` 里无条件 `push_back`，`wave_head_` 整个删掉。
   `waveform()` 里那个 `(wave_head_ + k) % wave_.size()`（`monitor.cc:348`）随之消失，
   少一处能出 off-by-one 的地方。
2. **`waveform()` 语义不变**：仍返回**尾部** 32 行，终端输出逐字节一致。
3. **新增 `waveform_full()`**。两者共用私有 `waveform_range(begin, end)`，那段讲究的表头
   注释（`monitor.cc:319-342`，逐列解释了为什么 `a_data` / `a_src` / `a_prm` 必须占一列而
   `d_sink` 刻意省略）只保留一份。

**`kWaveDepth` 改名 `kWaveTail`。** 含义从「环形容量」变成「终端转储行数」，继续叫 depth
会让人以为超过 32 拍的数据被丢了——改动之后并没有。引用点 3 处（`monitor.cc` 2 处、
`multi_tb.cc` 的 `push_wave`）。

## 9. 硬约束：转储代码只能待在 `TearDown()`

`wave_write` 靠 `::testing::UnitTest::GetInstance()->current_test_info()` 取测试名。fixture
**析构函数**里那个指针已经是 null。所以这段代码不能挪进析构函数，否则静默拿到空文件名。

这条写进 `wave_log.h` 的头注，不只写在本文档里——以后「顺手重构」的人不会来读 spec。

## 10. fixture 段构成

4 个单 link fixture 的 monitor 成员名统一是 `mon_`，3 个 multi 的是 `mon_up_[i]` / `mon_dn_`，
样板高度一致：

| fixture | 紧凑图段 | 完整信号图段 | TearDown 新增 |
|---|---|---|---|
| `TlTb` | — | `mon_` ×1 | 3 行 |
| `StubTb` | — | `mon_` ×1 | 3 行 |
| `RealMasterStubSlaveTb` | — | `mon_` ×1 | 3 行 |
| `StubMasterRealSlaveTb` | — | `mon_` ×1 | 3 行 |
| `MultiMasterTb` | ✓ | `mon_up_[0..N-1]` + `mon_dn_` | 5 行 |
| `StubXbarTb` | ✓ | 同上 | 5 行 |
| `RealXbarStubTb` | ✓ | 同上 | 5 行 |

单 link 那 4 个**不给紧凑图**：单 link 下紧凑图是完整信号图的真子集，加了只是噪音。

样板形态（以 multi fixture 为例）：

```cpp
if (wave_should_write(::testing::Test::HasFailure())) {
  std::vector<WaveSection> secs{{"跨 link 紧凑图", wave_.all()}};
  for (uint32_t i = 0; i < mon_up_.size(); ++i)
    secs.push_back({"L" + dec(i) + " 完整信号图", mon_up_[i]->waveform_full()});
  secs.push_back({"dn 完整信号图", mon_dn_->waveform_full()});
  const std::string p = wave_write(secs);
  if (!p.empty()) std::cout << "波形已保存: " << p << "\n";
}
```

**终端必须回显路径。** 否则文件写了也没人知道在哪，这个功能等于没做。

3 个 multi fixture 的 `wave_lines_`（`std::deque<std::string>` + 手写环形）替换为 `WaveLog`；
`push_wave()` 自由函数随之删除，`wave_line()` 模板保留不变。

**随之而来的一处必改，容易漏：** 这 3 个 fixture 的 `waveform()` 目前直接遍历整个
`wave_lines_`，而那个 deque 有 32 条上限、遍历全部就等于尾部 32 行。换成全量 `WaveLog` 后
同样的代码会把几百行糊到终端上。故：

| 方法 | 改动后语义 |
|---|---|
| `waveform()`（fixture，终端 / `TearDown` 转储） | 返回 `wave_.tail(TlMonitor::kWaveTail)` —— 输出与改动前一致 |
| `waveform(link_id)`（fixture，单 link 完整图） | **不变**，仍转发 `mon_[*]->waveform()`（尾部 32 拍） |
| `wave_.all()` | 仅供 §4 的文件段使用 |

判据是 §13 验收标准第 1 条：终端逐字节一致。漏掉这一处会立刻违反它。

## 11. 已知边界与 YAGNI

**内存**：`sizeof(ChanA)=40`、`sizeof(ChanD)=32`（实测），故 `Beat` = 88 字节。

| 场景 | 估算 |
|---|---|
| 600 拍 × 2 monitor（§1 的用例） | ~105 KB + 紧凑图 ~27 KB |
| 5000 拍 × 4 monitor（背压矩阵量级） | ~1.8 MB |
| 假想 10 万拍 × 5 monitor | ~44 MB ← 边界 |

前两档可忽略。第三档目前不存在——**哪天真出现十万拍量级的长压力测试，这里就是内存热点**，
那时再引入上限。现在不做：为不存在的用例加旋钮违反项目既有原则。

**`TL_WAVE=off` 不是这个边界的逃生阀。** 它跳过的是**组装与落盘**（`waveform_full()` 里
每 beat 一次 snprintf、以及文件 IO），不跳过**累积**：`TlMonitor::sample()` 每周期
`push_back` 一个 `Beat`、`snap_wave()` 每周期调 `wave_line()`，两者都在 `tick()` 里，
远早于任何 `wave_should_write()` 被问到。真撞上内存边界时要加的是累积侧的上限，
不是把 `off` 拧上——但同样，等真出现了再加。

**磁盘**：`TL_WAVE=all` 下 407 次落盘会让 `ctest` 变慢。显式开关下的预期代价，不优化，
但在 CLAUDE.md 注明。

**VCD 不做**：本轮诉求是「保存到文档里方便查看」，指向可读文本。VCD 要写 writer、调试要开
GUI、不能 `grep`，也不能 `diff` 两次运行——而 `diff` 恰是选定纯文本的主要动机。

## 12. 测试策略

新增 `test/test_wave_log.cc`。`test/` 里已有 `MonitorTest.*`、`StubMasterTest` 这类测 tb
组件的先例，布局一致。

1. `WaveLog::tail` 边界——空 / 不足 n / 超过 n
2. `wave_policy()` 三档解析（含无法识别的值退化为 `FailureOnly`）+ `wave_should_write()` 真值表
3. **最关键的回归守卫**：跑 100 拍后，`waveform()` 行数恒等于 `kWaveTail + 1`（表头），
   `waveform_full()` 恒等于 `100 + 1`。这条同时钉住「终端输出没变」与「文件是全量」两个
   契约——将来谁把环形逻辑改回去，它立刻红
4. `wave_write` 落盘——`TL_WAVE_DIR` 指到临时目录，验证文件存在且含各段标题

两处要小心：

- **`setenv` 会污染后续测试**，必须用 RAII guard 在析构里恢复原值。同进程内 gtest 串行，
  不会并发打架，但残留的 `TL_WAVE=all` 会让后面 400 个测试全写文件。
- 落盘用例不得写进 `build/wave/`，否则和真实产物混在一起。一律走 `TL_WAVE_DIR`。

## 13. 验收标准

```bash
# 普通构建与 ASan 构建双跑，原有 407 的绿红分布不变（351 绿 + 56 红），
# test_wave_log.cc 的新增用例全绿
cmake --build build --target check
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j && (cd build-asan && ctest)
```

外加三条人工核对：

1. 终端输出与改动前逐字节一致，除了多一行 `波形已保存: ...`
2. `build/wave/` 与 `build-asan/wave/` 各自独立，不互相覆盖
3. `./build/tl_tests --gtest_filter=<单条>` 不在仓库根产生任何文件（`git status` 干净）

## 14. 交付后需同步的文档

- **CLAUDE.md**：新增 `TL_WAVE` / `TL_WAVE_DIR` 说明，并撤掉「波形只有最近 32 周期」的暗示
- 前序 spec `2026-07-29-tl-ul-testbench-design.md` §10 的 32 拍描述已被本轮取代，在本文档
  §1 注明即可，不回改历史 spec
