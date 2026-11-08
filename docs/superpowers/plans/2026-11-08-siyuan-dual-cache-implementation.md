# Siyuan 双核 cache 实施与验证

## 设计确认

经过 grill-me 追问确认：默认双核，单/双核唯一 TileLink 后端；64B line、每个 L1 4KiB、共享 L2 32KiB；允许周期变化；标准 AMO 直接调用 cache 原子操作且仅在 ROB 头发出；LR/SC 保守提交；分层独立内存校验和 Dromajo 回放；Zacas 延后。阶段验收是双核裸机而非 Linux SMP。

设计：`../specs/2026-11-08-siyuan-dual-cache.md`。

## 实施顺序

1. 四个真实 L1 → xbar → 真实 L2 → DRAM fixture，验证多读者、dirty transfer、并发 AMO、驱逐和进展。
2. 扩展 L1 CPU submit/LR/SC/streaming 结果与可选观察事件；DUT-only CMake 导入。
3. Siyuan shared fabric、DRAM adapter、tagged CPU clients、真实 PTW cache 端口。
4. 默认双核驱动、共享 CLINT/PLIC、native atomic 提交与 per-hart reference。
5. 独立内存/operand/forwarding 校验、coherent HTIF 读回。
6. 回归、精确时序校准、sanitizer、tidy、文档。

## 发现和修复

- R2 BtoT stale-copy race：独立 cache regression 在 cycle 60 失败，读到 0 而非 2。L2 重查 requester copy，失效后返回新鲜数据；未修改原有 R1 测试。
- atomic 不能只检查 `sb.drain_ready()`：当前周期尚未消费的旧 store retire pulse 也必须阻挡发起。
- illegal AMO decode 仍向 LSU 派发：illegal 改为已完成 TO_NONE，确保无内存副作用。
- Dromajo `last_data_paddr` 在 load 后可能被 MMIO classification 的 PTE walk覆盖；使用执行前参考 GPR快照和独立地址重建验证。
- reference machine 的 pending trap 为共享状态：wrapper 延迟到对应 hart step 才注入。
- 校验仅观察，不等待 golden proof 来调度 DUT；store 在实际 cache completion 上检查 proof。
- 补齐未初始化命令字段、定义 ALU wrapping add/sub、释放 per-hart stages/CSR、避免覆盖 ASan fault handlers。
- 严格 sanitizer 发现既有 Dromajo C++ UB 与生命周期缺口：零长度 FDT memcpy 跳过；canonical address 左移、低位乘法及 mulhu 使用 unsigned wrapping；未对齐 instruction 读取使用 memcpy；ELF/hex loader 拷贝后释放输入；machine teardown 按 UART callback 释放自建 opaque，并释放自建 console。CLINT/PLIC opaque 与共享 FILE 保留。这些修正保留参考位值、异常和指令决策；未关闭 sanitizer 或更换既有 submodule 版本。
- 指令上限不是裸机成功：增加 DUT / golden cap 负向用例，只有 coherent DUT HTIF 读回才能通过；启动时每个 hart 复制各自参考权限。

## 最终门槛

2026-11-08 最终工作树验证：

| 门槛 | 结果 | 日志 |
|---|---|---|
| TileLink normal `check` | 734/734（559 protocol + 40 cache TB + 135 cache DUT） | `/tmp/tilelink-dual-normal-complete.log` |
| TileLink ASan/UBSan `check` | 734/734，halt_on_error，LSan 开启，无 sanitizer 错误 | `/tmp/tilelink-dual-asan-complete.log` |
| TileLink tidy `check` | 734/734 | `/tmp/tilelink-dual-tidy-complete.log` |
| CPU normal | 271/271 | `/tmp/siyuan-dual-normal-final-tests.log` |
| CPU ASan/UBSan | 271/271，halt_on_error，LSan 开启，无 sanitizer 错误 | `/tmp/siyuan-dual-asan-final-tests.log` |
| CPU fabric scoped clang-tidy | 新增 fabric/checker 无诊断；3 条旧 memory bus/node 诊断 | `/tmp/siyuan-cache-tidy.log` |
| 双仓库及 Dromajo diff whitespace | `git diff --check` 通过 | 本次命令输出 |

CPU 门槛包含 122 ISA-p、107 ISA-v、19 个 unit、4 MMU boot、12 micro、3 timing、2 dual 功能与 2 cap 负向用例。各功能测试保持退出码断言，timing 的功能 twin 保留。TileLink tidy 保留旧 padding 等诊断；不宣称全仓库 warning-free。Dromajo 的既有 PCI compiler warning 也未抑制。

单核精确校准（新后端，普通/ASan 均通过）：

| probe | instructions | cycles | 说明 |
|---|---:|---:|---|
| PTW latency | 388 | 2388 | 所有 PTE 请求走真实 D-cache |
| dep_chain | 2066 | 3066 | IPC 0.674；awake 时钟契约保留 |
| uncache latency | 280 | 1998 | 单次 MMIO bus access 仍为 13 cycles |

复跑输出：`/tmp/siyuan-dual-timing-complete.log`。默认双核 `dual_shared` 实际完成 2820 instructions / 5767 cycles，hart0 1312、hart1 1508；`dual_zacas_illegal` 两种编码在两核均陷入非法指令异常后成功。日志分别为 `/tmp/siyuan-dual-shared-complete.log`、`/tmp/siyuan-dual-zacas-complete.log`。

构建目录：TileLink `build` / `build-asan` / `build-tidy`；CPU `/tmp/siyuan-dual-build` / `/tmp/siyuan-dual-asan`。sanitizer 因 sandbox ptrace 限制在批准的非 sandbox 环境中运行，未关闭泄漏检查。临时日志不作为版本化交付物。

本阶段范围已完成：默认双核与显式单核共用唯一 coherent cache 后端，双核裸机通信/AMO/LR-SC/IPI 与独立 reference 验证通过。Linux SMP/OpenSBI HSM 仍属于下一阶段。本记录完成时尚未暂存或提交；后续按用户要求进行本地提交。
