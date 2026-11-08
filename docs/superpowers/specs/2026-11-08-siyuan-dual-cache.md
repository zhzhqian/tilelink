# Siyuan 双核 TileLink cache 集成

## 已确认的范围

本阶段交付双核裸机：共享内存通信、标准 RV64A AMO、LR/SC、IPI 与逐 hart Dromajo 校验。默认双核；`--ncpus 1` 显式单核，两种模式使用同一 TileLink 后端。Linux SMP/OpenSBI HSM 留到下一阶段。Zacas `amocas.w/d` 产生非法指令异常。

| 参数 | 配置 |
|---|---|
| 私有 L1 | 每 hart 独立 I/D；双核共 4 个 |
| L1 几何 | 每个 16 sets × 4 ways × 64B = 4KiB，LRU |
| L1 MSHR / hit latency | 4 / 1 |
| 共享 L2 | 64 sets × 8 ways × 64B = 32KiB，LRU |
| L2 tag / hit latency / slots | 1 / 4 / 4 |
| 包含关系 | L2 data non-inclusive，独立 directory metadata-inclusive |
| 双核 directory | 16 sets × 16 ways，覆盖全部私有 L1 |
| 链路 | L1/xbar/L2 为 TL-C；L2/DRAM adapter 为 TL-UL；64B 单 beat |
| source bits | 本地 3；双核聚合 5；下游 3；sink bits 4 |
| DRAM | 共用 Siyuan 的 mmap RAM / asynchronous FIFO bus |

架构图：`2026-11-08-siyuan-dual-cache.mmd`、同名 `.svg`。

## 构建和运行

消费者通过 `cache/library.cmake` 导入 `tilelink_cache`，仅编译 xbar、L1、L2 DUT；无需 GoogleTest/TB，不复制源文件。Siyuan 的 `SY_TILELINK_DIR` 默认指向兄弟目录 `../tilelink`，可通过 CMake PATH 覆盖。

```sh
cmake -S /workspace/zq/architecture/siyuan_sim -B /tmp/siyuan-dual-build
cmake --build /tmp/siyuan-dual-build -j4
/tmp/siyuan-dual-build/sy_sim /workspace/zq/architecture/siyuan_sim/test/dual/dual_shared
/tmp/siyuan-dual-build/sy_sim /workspace/zq/architecture/siyuan_sim/test/isa/rv64ui-p-add --ncpus 1
ctest --test-dir /tmp/siyuan-dual-build --output-on-failure
```

旧 ISA、MMU、micro/timing 注册显式使用单核；双核 ELF 不传 `--ncpus`，同时验证默认配置。`test/dual/build.sh` 可重建预编译裸机 ELF。

## 时钟与接入

每个全局周期：

1. L1 按 I0/D0/I1/D1 升序 tick；xbar；L2；DRAM adapter。
2. 两个 core 按 hart 升序 tick，收集 cache 结果、推进 MMU/流水线与 RF 时钟。
3. shared CLINT tick；sys_bus tick；UART/PLIC 更新。
4. 按 hart 收集退休记录并进行参考校验。

CPU 阶段提交的请求进入下一轮 fabric 时钟，遵循 L1 的 submit-before-tick 契约。cache 模块自身的周期参数不变，CPU 端时序包含连接和流水线成本。MMIO 保持异步、单 outstanding、重试轮询；CLINT `mtime` 仍在 RF 时钟之后被总线采样，避免一周期偏移。

`sy_cache_clients.h` 取代旧运行时 cache 数组。取指直接使用 L1 Get；PTW 使用真实 D-cache 端口，不再同步 peek。D-cache 按 `(owner, request_id)` 保存请求与完成结果，LSU、PTW、store drain、HTIF 使用不同 owner。flush 回收推测请求的消费者记录，已发出的 TL 事务继续完成。取指只允许 DRAM/boot ROM，外设取指不执行 MMIO 读取。

I-cache 同样参与一致性。旧 `dcache.clean()` 的同步绕行写回不再需要；fence.i 先排空更老 store，再清除取指/流水线中的旧结果。`base_cache` 与 MSHR 旧辅助单测保留，但不作为 CPU 运行后端。绑定、reset 为启动流程；本阶段未实现运行中 hart 的 HSM 启停。

## 原子操作

- LR/SC/AMO 仅在稳定 ROB 头、旧 store 已排空后发出。等待中的 store 退休脉冲也纳入屏障。
- AMO 直接映射到 L1 `ArithmeticData` / `LogicalData`，由 cache 在 T 权限下完成 RMW并返回旧值；不经过分拆读写或 speculative store buffer。
- LR/SC 通过 CPU-only `CpuAccessKind`，不增加 TileLink opcode。reservation 粒度为 64B line，SC 同时检查地址、宽度和有效性。Probe shrink、eviction、同 line 写及 flush 可失效 reservation。SC 的判断与条件写入发生在同一次阵列访问。
- 请求开始后不可被退休端 interrupt squash；完成后才退休，防止 replay 重复修改内存。
- 长期结果消费者使用 `take_done()`，完成 tag 单调唯一，避免 append-only history 增长。

## 校验职责

Dromajo 保持执行参考指令并比较 PC/INSN/rd；每 hart GPR/FPR 全状态校验沿用原有开关，CSR 扩展校验使用 `SY_CHECK_CSR`。独立字节内存模型不读取 DUT cache 私有数组、不共享原子 ALU算法：

- 根据初始化镜像、CPU 阵列完成事件，检查 load/LR/AMO 旧值、SC 成功条件并计算期望写入。
- 在真实 TL C 握手处核对 64B ProbeAckData/ReleaseData。
- 普通 store 的数据由参考寄存器与参考实际地址独立重建；校验不阻塞 DUT。
- load forwarding 记录旧 store 的共享 proof；退休时使用已验证的参考操作数重建转发结果。
- 向 Dromajo 准备的是独立模型在读取时刻的期望快照，而不是直接覆盖 DUT `rd`。这样不强迫两核访存按合并退休顺序串行执行。
- wrapper 分 hart 保存待注入 trap，避免 Dromajo machine-level pending trap 被错误 hart 消费；CLINT 参考时间注入共享 hart0 timebase。
- HTIF 必须经真实 coherent Get 读到 DUT 的 tohost 值才终止，不能仅凭参考侧 store 或 Ack 报成功。

## R2 修复与覆盖

持续 LR/SC 交错测试最初在 cycle 60 检测到读取 0、期望 2。原因：B→T 请求在 xbar 中等待期间被旧事务 Probe 到 N，manager 仍返回无数据 Grant，重新启用了旧字节。

L2 现在在 tag lookup 时重查请求者 directory 副本。副本保留时仍走无重填的 permission-only Grant；副本已失效时 AcquireBlock 返回新鲜 GrantData，必要时读取下游并回收其他 owner 的数据。原有 R1 断言不变。

新增 8 个四-L1 fixture 回归：多读者/dirty owner 转移、并发 AMO 唯一旧值、小 L2 驱逐、远端 reservation 失效、竞争 SC、持续 LR/SC、流式 completion tags、四路冷缺失。fixture 同时使用 6 个 monitor、xbar checker、coherence checker，支持失败/崩溃全量波形。

CPU 新增独立 checker 正向/负向、LSU/PTW tag 与 I/D coherence、双 hart CLINT/PLIC、双核共享/原子/IPI、Zacas w/d trap 测试。现有功能断言保留；三个精确周期断言针对新后端重新标定，结果记录在实施日志。

## 验证记录

最终普通、ASan/UBSan、tidy 结果与 CPU 校准数据见 `../plans/2026-11-08-siyuan-dual-cache-implementation.md`。
