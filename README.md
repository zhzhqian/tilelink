# TileLink cycle-accurate C++ model

TileLink 1.8.1 的 **cycle-accurate** C++ 行为模型,最终服务于 CPU simulator。
不是 RTL、不生成硬件 —— 目标是在 C++ 里逐周期复现 TileLink 的握手、仲裁与
coherence 时序,让上层 simulator 拿到与真实总线一致的拍数。

拓扑固定为 **N master → `TlXbar`(仲裁 + source ID 重映射)→ 1 slave(模拟 cache /
coherence manager)**,`N >= 1`(`N == 1` 是合法退化情形)。多 slave、宽度转换、
协议降级不在范围内。

## 完成度

conformance level 由 `LinkParams::level` 门控(`Level{UL, UH, C, None}`,默认 `UL`):

| | testbench | DUT | 备注 |
|---|---|---|---|
| **TL-UL** | ✅ | ✅ | Get / PutFull / PutPartial |
| **TL-UH** Atomic + Hint | ✅ | ✅ | ArithmeticData / LogicalData / Intent |
| **TL-UH** burst | — | — | 未开始;当前严格单 beat |
| **多 master + crossbar** | ✅ | ✅ | 含 `TlXbar` 的 source 重映射与 B/C/E 路由 |
| **TL-C** | ✅ | ✅ | Acquire/Grant、Probe/ProbeAck、Release/ReleaseAck、GrantAck |

**基线:545 条测试全绿,普通构建与 sanitizer 构建都是 545/545。** 红一条就是回归。

## 快速开始

```bash
cmake -S . -B build && ln -sf build/compile_commands.json compile_commands.json
cmake --build build --target check      # 构建 + 跑全部测试(推荐)
```

`check` 把构建和测试绑在一起,**不要直接跑 `ctest`**:它只读已生成的测试清单,
新增 `test/*.cc` 后不先构建就跑会在旧清单上报绿并返回 0。

sanitizer 那一跑不是可选项 —— 本项目已经出现过三处只有 ASan/UBSan 才看得见、
普通构建照常报绿的 bug:

```bash
cmake -S . -B build-asan -DTL_SANITIZE=ON && cmake --build build-asan -j \
  && (cd build-asan && ctest --output-on-failure)
```

`--output-on-failure` 不能省:不加它 `ctest` 会把测试输出整个吞掉,于是
`grep -c 'ERROR: AddressSanitizer'` 结构上恒为 0 —— 一份看起来干净的报告。

要求:CMake ≥ 3.20、C++17、GCC 或 Clang。GoogleTest 优先用系统包,找不到则
`FetchContent` 拉取(需要网络)。

其他构建开关:`-DTL_ALLOW_NDEBUG=ON`(允许 NDEBUG,会关掉全部 assert 与 4 个死亡
测试)、`-DTL_TIDY=ON`(构建时跑 clang-tidy)。

## 目录结构

项目采用**测试先行(TDD)**:testbench 与全部用例先写好,DUT 由实现者填。
这条分工边界是硬约定 ——

| 目录 | 归属 | 内容 |
|---|---|---|
| `include/tl/`、`src/` | **DUT**(实现) | `TlMaster`、`TlSlave`、`TlXbar`、端口层、公共类型 |
| `tb/` | **规格**(设计方提供) | monitor、xbar checker、coh checker、scoreboard、stub、10 个 fixture |
| `test/` | **规格**(设计方提供) | 34 个文件、545 条用例 |
| `docs/` | 参考 | 消息分类表、信号逐字段映射、各轮设计规格与实施计划 |

**改代码前先确认自己在哪一侧。** 测试只依赖 `include/tl/` 中的声明;一条集成测试
失败时,默认假设是 DUT 有 bug,而不是去改 `test/` 让它变绿 —— 那等于删掉规格。
唯一的例外是能证明该断言对任何合规 DUT 都不可能满足。

## 最重要的一条:tick 契约

顶层每周期严格按

```
master[0..N-1].tick()   (link_id 升序固定)
  → xbar.tick()
  → slave.tick()
  → 各 monitor.sample()
  → checker.sample()
```

推进。由此推出的**不对称职责**是整个模型的地基:

| | master(**寄存侧**) | slave(**组合侧**) |
|---|---|---|
| 算 `A.valid` / `A.sig` | 只读自身状态,**不得**读 `*A.ready` / `*D.valid` | — |
| 算 `A.ready` | — | **可**组合依赖本周期 `*A.valid` / `*A.sig`,也可依赖 `*D.ready` |
| 算 `D.valid` / `D.sig` | — | **可**组合依赖本周期 `*A.valid` → 支持 `latency_n == 0` |
| 算 `D.ready` | 只读自身状态(D 缓冲余量) | — |
| 检测握手 | `tick()` 开头读到的是**上周期**的值(寄存输入) | 组合检测:`*A.valid && 本周期 A.ready` |

依据:§4.1 允许 `ready` 组合依赖 `valid` 但禁止反向;`a_ready` 可依赖 `d_ready`
而不可反之;§4.2 明确零延迟 slave 合规。三条最容易踩的推论(master 必须有 D 侧
skid buffer、`D.ready` 不得因 `A.valid` 拉低、`Rsp` 三个周期字段不可混用)见
`CLAUDE.md`。

端口层有一条同等重要的约定:**握手用 `InPort::fire()` / `OutPort::has_fired()` +
`clear_fire()`,手写 `valid && ready` 是 bug** —— 手写版对侧的 `fired` 不会被置位,
发送侧会无限重复 present 同一个 beat。

## 调试

失败报告是刻意设计的:违规自带 spec 出处、转储 ASCII 波形、scoreboard 按字节 diff
并标出 active lane、`run_until_idle` 超预算时打印在途事务表与两侧 valid/ready。
**定位 cycle-accurate 问题时先读这些输出,再动手改代码**,不要加 printf。

终端里那份波形只有尾部 32 拍,全量周期历史另有落盘:

```bash
ctest                      # 默认：只写失败的用例
TL_WAVE=all ctest          # 全写 —— 拿通过的用例当 diff 基线时用
TL_WAVE=off ctest          # 一份不写
TL_WAVE_DIR=/tmp/w ctest   # 改落盘目录
```

产物在 `<构建目录>/wave/wave_<Suite>.<Test>.txt`,两次运行的文件可以直接 `diff`
—— 定位回归比读 GUI 波形快得多。`assert()`/段错误那类进程当场死的失败另有
`.crash.txt` 一份(信号处理器在进程死前落盘,随后恢复默认处置让崩溃照旧向上传)。

## 参考资料

- `tilelink_spec_1.8.1.pdf`(仓库根目录)—— 权威出处,代码注释里的 `§x.y` / `Table n` 一律指它
- `docs/tilelink-messages.md` —— 按通道的消息分类与强制响应配对表
- `docs/tilelink-signal-mapping.md` —— 每条消息 → 通道信号的逐字段映射,含 spec 自身的 12 处错误
- `docs/superpowers/specs/` —— 四轮设计规格(TL-UL testbench、TL-UH Atomic+Hint、多 master+xbar、TL-C)
- `docs/superpowers/plans/` —— 对应的实施计划,每份末尾有「as-built 状态与交付后修正」附录
- `CLAUDE.md` —— **完整开发约定**:构建/门禁命令、20 条不变式、10 个 fixture 的选用、本仓库的陷阱清单
- `AGENTS.md` —— AI agent 入口(指向 CLAUDE.md)

## 一条阅读提示

本仓库的规格有相当一部分**压在注释里** —— spec 条款引用、踩过的坑、为什么某个
写法不能改。删注释前先确认它记的不是一条判据。同理,改了行为要同步改注释:一条
撒谎的注释比没有注释贵得多,它会让下一个人按错的前提去改对的代码。
