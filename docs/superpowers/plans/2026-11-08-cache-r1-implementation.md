# Cache R1 实现与验证记录（2026-11-08）

## 范围与起点

实现单 L1 → L2 → DRAM 的 R1；上游 TL-C、下游 TL-UL，line = beat = 64B。
L2 data non-inclusive，metadata-inclusive directory 独立覆盖 L1。
R2 多 L1 + xbar 不在本次验收范围。

起点：706 条测试中 679 通过、27 失败；原有协议层 559 条全部通过。
未修改根目录 `include/tl/`、`src/`、`tb/` 或 `test/`，也没有删掉或放宽原有 cache 用例断言。

## DUT 改动

### L2

- 用事务 ID 关联上游请求、下游响应和填充，`txn_slots` 限制上游并发。
- 下游分配独立 source；同 line 保持串行，不同 line 可以重叠。
- 各 Grant 的 sink 保持到 GrantAck，回收 ID 的周期不重新分配它。
- 下游输入按寄存侧消费，零延迟 miss 不再被 hit latency 多拖一拍。
- 改为 allocate-on-fill：denied 不选择 victim、不毁掉驻留数据。
- dirty victim 保存到独立回写事务；复用 way 前确认 PutFullData 已握手，数据保留到下游应答。
- dirty L2 copy 的 Tip owner 可能持有更新数据时，先 Probe 到 B，拿到最新数据再回写。
- L2 demand hit 刷新本层 LRU；L1-local hit 不影响 L2 LRU。
- arithmetic ADD 使用无符号位模式实现 32/64 位回绕。
- 移除 L2 的公开内部事务表，以及头文件中复制的 ALU/旧 tag-array 实现。

### L1

- 每拍至多 accept 一条 CPU 请求。
- MSHR 之外也检查 way 预留；无地址的 ready 接口采用保守反压，避免承诺可收后崩溃。
- GrantAck 使用队列，连续 Grant 不会覆盖待发 sink。
- Release 保存 victim 地址，Probe 与在途 Release 的串行判断不依赖已被复用的 tag。
- sender 退休只匹配确实 present 过的 source，排除未分配条目的默认 ID。
- 合并写在 Acquire present 前提升 Grow；NtoB 已上线则完成原 GrantAck 后发 BtoT，
  数据在权限升级期间被 pin，写入前断言 T 权限。

## 验证基础设施修正与依据

1. **CPU fixture 同拍多发**：原 helper 的相邻 `push()` 会具有相同 accept cycle，
   与规格“每拍最多一条”矛盾。成功下发后由 fixture 推进这一拍，仍在调用拍登记 accept；
   DUT 不增加隐藏 CPU 队列。新增 API 死亡测试验证第二次同拍 push 会被拒绝。
2. **denied 遗留 MSHR**：原参考模型只在成功 fill 时释放 MSHR，第二次越界访问会被预测成
   并入不存在的 miss。现在 denied 显式结束 MSHR，保持无填充、权限不变。
3. **权限升级未预留 way**：DUT 的 BtoT MSHR 会 pin 原 way，参考模型原升级分支却未预留，
   另一条同 set miss 可选中它。新增 10 个 seed × 150 次访问的回归发现此分叉；
   用波形与只读 gdb 核对首次状态差异后修正，另有独立参考模型自检。
4. **竞争下误用时序等式**：E1/E2/E3 只在无竞争窗口是等式。多个独立 MSHR、线上 A 背压、
   或填充时实际选到 dirty victim 时，保持独立路径的下界；不把不确定的端口预订当成
   其他请求必须满足的下界。观测到 fill 后重排被其占用端口的待处理 hit。
   单请求精确时序断言保留，并新增“无竞争 cold miss 晚退休仍报 TIME_E3”的负向自检。
5. **stub Ack 脚本覆盖**：先退休旧 C/E，再安排新 ProbeAck/GrantAck，避免旧 E fire
   与新 Grant 同拍时取消新 Ack。

## 合并权限的规格补充

已上线的 Acquire(NtoB) 不能变成 Acquire(NtoT)，而 Table 29 禁止持 B 执行写。
因此“合并写永不增加 Acquire”不能作为无条件要求。
现在要求 **不重复取数、同 line 不存在重复在途 Acquire**：未上线时提升 Grow；
已上线时先完成原 GrantAck，再在同 MSHR 内串行 BtoT，后续 CPU 操作仍按 accept 序生效。
该补充已同步到设计规格和 L1 接口义务。

## 回归覆盖

新增 20 条：14 条 DUT/API 回归 + 5 条参考模型自检 + 1 条 checker 负向自检。
覆盖并发与槽位限制、同 line GrantAck 串行、低 source/sink 位宽的 ID 复用、
合并写前后两种权限路径、L2 data 缺失时的升级、way 压力反压、L2 hit LRU、
stale-owner recall、atomic 回绕和更多随机 seed。

## 验证结果

| 分组 | 用例数 |
|---|---:|
| 原有协议层 `tl_tests` | 559 |
| cache 自检 `cache_tb_tests` | 40 |
| cache DUT `cache_tests` | 127 |
| 合计 | 726 |

普通构建 `cmake --build build --target check -j 8`：**726/726 通过**。
ASan/UBSan（`build-asan`，`ctest --output-on-failure`）：**726/726 通过**，
`ERROR: AddressSanitizer` 与 `runtime error:` 均为 0。
测试在沙箱外执行：沙箱的 ptrace 限制会导致 LeakSanitizer 在发现阶段失败。

clang-tidy 构建及 `check`：**726/726 通过**。新 DUT 与新增回归没有遗留告警；
仍有未改动文件的存量告警：`tb/op_info.h` 的结构 padding，以及旧 cache 用例的
32 位乘法结果隐式扩宽。本次没有为了消除这些告警重排已有聚合字段或修改旧用例。

最终日志：
- 普通：`/tmp/tilelink-cache-final-normal.log`
- ASan/UBSan：`/tmp/tilelink-cache-final-asan4.log`
- clang-tidy：`/tmp/tilelink-cache-final-tidy2.log`、`/tmp/tilelink-cache-final-tidy4.log`
