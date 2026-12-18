# 0.1.7 proc / rendezvous 回归设计审查

审查日期：2026-11-29（Asia/Shanghai）。先完成只读设计，经父代理协调后实现了测试与回归；未修改生产代码，未执行手机代码。

## 最新日志能确定什么

输入 `ScarletNX-20261129T000224.txt`，当前会话版本 0.1.6 / ba3ecf3。匿名代码内存 begin 与 seal 返回成功，代码已经进入发布协议；还没有调用预检函数或进入游戏窗口。当前失败是 `proc.deadline / errno=110`，约 1007.666 ms，最后记录 `acknowledged=0, Threads=49`。

`Threads=49` 由 rendezvous 完成一次 `/proc/self/status` 读取与解析后才赋值，因此至少一轮完整的进程状态读取成功。不能把这个结果描述成所有 proc 文件访问均失败。

`proc.deadline` 是 `scan_threads()` 与 `read_status()` 共用的时间检查。它调用 `failed(..., tid=0)`，会覆盖之前保存的 pending_tid，并且不记录当前路径、枚举次数、列表条目、发送计数。`acknowledged` 也是最近一次遍历 slot 后的快照；如果随后在 proc I/O 内超时，未必代表失败时最新状态。

因此，当前日志不能区分：

- task 目录仅返回自己或不完整的可见线程，循环保持 `Threads > acknowledged + 1`；
- 枚举到线程，但发送全部遇到 ESRCH；
- 发送成功，但内核/handler 的 siginfo token 或身份检查没有产生 ACK；
- 有效数据在一秒期限内读取过慢，或者多次重复循环导致期限耗尽；
- 本轮最后一次 proc 读取中发生新的延迟，而前一轮诊断字段仍被保留。

这些只是具有相同现有错误表现的不同控制流，不是对设备行为的确认。

## 现有测试覆盖与缺口

`harmony_publish_rendezvous.c` 当前使用真实 Linux x86-64 宿主信号、线程、procfs、futex 和生成函数，模拟 OHOS 的 membarrier 能力。它已有目录打开错误、getdents EIO / EINTR、空 task 列表、status EIO / EINTR、坏 Threads 字段、发送失败、late signal、信号所有者、线程创建退出等场景。

`harmony_file_abi.py` 从真实 AArch64 SDK 提取文件参数并严格验证 openat 的参数，也编译实际生产结构体与 SDK dirent 偏移的断言。它没有运行 HongMeng 内核，也没有适配或验证目标 siginfo 字节布局及投递语义。不能把这些测试结果外推到当前手机的 proc / signal 行为。

缺少的有区分价值的场景如下：

| 场景 | 对现有结果的影响 | 预期要求 |
| --- | --- | --- |
| task 只包含 publisher，但真实进程仍有工作线程 | ACK=0，Threads>1，超时 | 必须拒绝发布，诊断能看出没有有效对端 |
| task 部分列表，部分线程已 ACK | 只同步可见部分，Threads更大 | 不得把枚举结束当全体同步；所有已停驻线程最终恢复 |
| getdents 返回重复 cookie / 重复页且无进展 | 可能耗时或128次预算耗尽 | 保持时间/调用上限并报告最后进展，不能接受重复数据当完整快照 |
| queue 返回成功但 handler 未执行 | ACK=0，Threads完整 | 必须拒绝，诊断发送成功数与进入handler数分离 |
| handler 收到但 si_code / si_pid / token / TID 不匹配 | handler拒绝ACK | 不放宽身份/token验证；显示不同拒绝计数 |
| task TID 每次 queue 都 ESRCH | slots使用但没有ACK | 不应把未知/退出slot当已停驻线程，有限重试并保留消失计数 |
| status 被分成多个有效短读或需要额外读到EOF | 宿主一般一次读完，现有未覆盖 | 解析必须正确，不能把正常短读直接当EOF |
| status 持续返回无EOF内容 | 太大/预算/期限之一拒绝 | 有限拒绝，FD关闭，所有已停驻线程恢复 |
| 49个以上真实工作线程 | 接近设备线程数量 | 成功路径或受控失败都必须具备可解释计数；测试线程应阻塞等待，避免49个忙循环人为制造调度超时 |
| proc错误发生时已有ACK | 旧f->acknowledged可能陈旧 | 失败日志使用释放前的最新快照，不再把过期0解释成从未同步 |

## 先补可区分证据，再选择修法

建议生产路径只在固定存储中维护数字和阶段标识，释放所有线程后一次格式化。对外诊断至少包含：

- publication 阶段、最后 proc operation/path/TID；
- scan轮数、getdents调用/字节、最近与最大唯一TID数、是否见到自身；
- slots_used、queue_ok、queue_esrch、queue_failed；
- handler进入次数、code/pid/token/tid拒绝次数和最新ACK数；
- 最近Threads计数、从开始至失败耗时。

避免在任何 peer 停驻期间调用 stdio、分配内存、C++设施或新的 libc 锁。计数需使用目标保证无锁的原子类型；publisher单独拥有的字段可以普通整数。handler生命周期仍永久存在，计数不能使旧epoch信号污染新epoch的成功判定。诊断不是降低安全门槛的理由。

## 负向基线与修复回归的约束

在根因尚未确定时，不能先假设某一种 HongMeng 行为再声称测试重现了真机根因。可以先对同一 0.1.6 生产源注入多个具有不同原因的故障，展示它们产生相同旧错误；修复版应能正确分类并全部 fail closed。这一基线证明诊断缺口，不证明哪种故障真实发生在手机。

如果父代理确认了可修复的生产错误，则为该错误单独固定 0.1.6 源码负向基线：同一输入在旧源复现错误、在修复源满足正确行为，再保留上述错误分类与释放安全检查。禁止只修改测试预期，使原有不安全行为看似通过。

现阶段不建议仅延长一秒期限、忽略缺失线程、把 `Threads` 替换成目录计数、接受queue成功而无ACK，或取消handler身份检查。这些做法会掩盖不同故障或破坏当前全线程同步证明。

## 最终实现与结果

仅修改/新增测试文件：

- `tests/harmony_publish_rendezvous.c`：受控 proc namespace 模型、真实线程与信号对照、18 个新增风险场景；
- `tests/harmony_publish_rendezvous.py`：新增场景清单、解析实际 stderr 完整诊断；
- `tests/harmony_file_abi.py`：保留真实 SDK 文件 ABI 与 0.1.4 负向基线，支持 `--baseline-source`；
- `tests/harmony_proc_identity.py`：0.1.6 原始源负向基线与修复后的同条件对照，支持 `--baseline-source`。

### 可重复的旧版缺口证据

固定旧版 `ba3ecf3` 的原始 `code_publish_ohos.c`，将真实宿主 proc 目录 TID 改写为 `real_tid + 100000000`，状态文件的 Pid、Tgid、NSpid 同步表达外层和真实层的身份。普通 proc 路径转换回真实宿主路径，但信号 syscall 的参数绝不翻译或放宽。

旧版准备成功，随后把外层 ID 直接传给真实信号 syscall，3 次请求全部没有投递成功；约一秒后 timeout，ACK=0、Threads=3。去掉模型后同一进程恢复正常发布，工作线程继续执行。此结果证明旧实现的 namespace 等同假设确有可重复缺口；不证明真实 HongMeng 手机一定采用这一 proc 视图。

### 修复源的真实宿主验证

| 套件 | 场景 | C 断言检查 | 完整诊断分类检查 |
| --- | ---: | ---: | ---: |
| proc identity 定向对照 | 18 | 435 | 14 个失败场景全部通过 |
| 完整宿主 rendezvous | 42 | 997 | 14 个失败场景全部通过 |
| 真实 SDK 文件参数适配宿主回归 | 42 | 1039 | 14 个失败场景全部通过 |

三个套件都使用 ASan / UBSan，LSan 关闭。场景有重合：18 个定向场景包含在另外两套中，数字不是独立缺陷数量。旧 0.1.6 namespace 负向基线符合预期；旧 0.1.4 错误文件参数负向基线也继续符合预期。

修复后的模型执行真实宿主线程、信号、futex、映射、生成小函数，以及在其他线程执行旧代码时的第二批发布。另验证非进程主线程作为 publisher（实际 `gettid != getpid`，主线程也参与同步）、没有 NSpid 时的同一 namespace、缺失/不一致/歧义身份与重复映射拒绝、thread-self 身份不一致拒绝、消失的目录条目不复用上轮 scratch 值，以及错误解除后的恢复和线程释放。

完整诊断通过 Python runner 解析 `HarmonyOS code publish diagnostics` 实际 stderr 行验证，不要求 UI 短错误缓冲区容纳全部信息。空/仅自身目录、部分可见目录、queue 成功但不投递、handler 拒绝 sender/code/token 均能区分，拒绝时没有把“成功排队”当作 ACK。

### 源码一致性与可复现材料

三套最终记录全部对应生产文件 SHA-256：

`f2ea9d96f86d184dacf4b5de26bfeacee8ac7c06e8f1366ce1d30093ae028123`

定向套件 7 份、完整宿主套件 5 份、SDK 参数套件 8 份记录的源码哈希与最终文件全部一致。详细汇总 `proc-regression-results-0.1.7.json`；原始记录分别位于 `proc-identity-0.1.7/results.json`、`rendezvous-0.1.7-host/results.json`、`file-abi-0.1.7/results.json`。

两种负向基线在这次最终运行中实际使用 `--baseline-source`，没有依赖 Git show 提取路径。发布时应附：

- `proc-identity-0.1.7/baseline_code_publish_ohos_0.1.6.c`；
- `file-abi-0.1.7/baseline_code_publish_ohos.c`（0.1.4）。

这些测试与 SDK 编译不验证 ARM64 指令执行、目标 HongMeng 的 proc 语义、实际信号投递，或游戏窗口。已充分验证本次指定风险，测试文件冻结，不继续扩展无关测试。

## 最终测试源码快照

- `tests/harmony_publish_rendezvous.c`: `b9300df28649ba82425a1ee77ab80bac206e945f128b57121666159cf7e61a0c`
- `tests/harmony_publish_rendezvous.py`: `6560333d91b9b18cba7a99276ad3b652f43b5d3c49bcae83c5a3d6c8035b3e06`
- `tests/harmony_file_abi.py`: `1755c879cce692f8cd09d77a355cae615abdeae34ea0198ecfc59c3189498036`
- `tests/harmony_proc_identity.py`: `d0599d9ee97edbaf113bb90f947a62a7e85fcb0a96a49c8e26ad03929613d185`
