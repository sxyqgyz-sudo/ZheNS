# 0.1.4：修复内核缺少 SYNC_CORE 导致的启动退出

## 这次的日志说明了什么

依据 `ScarletNX-20261128T220528.txt` 的 `session-current.log`，实际安装版本是
0.1.3，native 提交为 `bb73065`。游戏编译已完成，主对象包大小为 320,470,976 字节，
包含 87 个对象。加载器已读入并测量这个对象包，随后在准备代码发布能力时拒绝继续：

```text
HarmonyOS code pack: stage=reserve.begin; input_bytes=320470976; objects=87; ...
HarmonyOS code publish: membarrier QUERY mask=0x19, SYNC_CORE=0, REGISTER_SYNC_CORE=0
reserve-arena: membarrier REGISTER_SYNC_CORE failed:
command=64, flags=0, errno=22 (Invalid argument); code is not published
```

`0x19` 不包含 `SYNC_CORE`（32）和 `REGISTER_SYNC_CORE`（64）。因此，本次失败点是
当前内核没有提供加载器原先要求的指令同步操作。它发生在代码 arena 分配之前，
还没有执行到 GPU 或游戏窗口初始化。该记录不能归因为 `prod.keys` 未导入、文件写入
权限不足或显卡初始化失败。

前面的 512 / 256 GiB 地址空间保留尝试失败后，128 GiB 虚拟保留已成功；这不是实际占用
128 GiB RAM。本次日志在该阶段的 `VmRSS` 约为 239,000 KiB，而最终错误是明确的
`REGISTER_SYNC_CORE / EINVAL`。旧会话仍保留用于对比，不应混入本次故障结论。

0.1.3 的不足是只支持原来的内核同步方式，并且在关闭游戏库界面之后才发现此能力缺失。
本版同时修复发布路径和启动前检查。

## 代码调整

### 1. 增加 OHOS 的同步后备实现

支持 `SYNC_CORE` 时继续使用它。缺少该能力或注册失败时，选择应用可用范围内的一个
实时信号，由所有相关进程线程执行指令同步，再返回可执行地址。

实现中的主要约束是：

- 只考虑 46 至 `SIGRTMAX`，避开鸿蒙保留的 1–45；候选须未被占用、屏蔽或挂起。
- 通过公开系统调用的只读 `rt_sigaction` 检查真实内核处理器，避免把框架的逻辑
  `sigaction` 结果误当作实际处理器。信号处理器及其静态状态保留到进程退出。
- 分别维护实际 writable alias 和 executable alias 的缓存；每个目标线程执行 `ISB`
  后确认本轮 token，并保持停驻。写入的新代码在这一流程完成前仍不可达。
- `/proc/self/task` 不是快照。先统计已确认且仍停驻的线程数 `A`，再重新读取进程的
  `Threads`，只有 `Threads == A + 1` 才允许完成；`+1` 是发布者自身。
- 停驻期间仅使用预分配状态、无锁原子和公开系统调用 ABI，避免进入框架、日志或分配器锁。
  生产 AArch64 的调用通过 `SVC` 进入内核，全部权限检查和错误处理仍由内核执行。
- 设定一秒尝试预算及有界 proc 读取；信号不可用、未完成确认、线程计数异常、系统调用失败
  均拒绝发布。任何结果都先释放已停驻线程，再格式化诊断。

普通 `PRIVATE_EXPEDITED`、单个加载线程上的 `ISB` 或一次 `mprotect` 成功，都没有被当作
替代的跨线程指令同步证明。已经可执行的旧函数不会被改写或临时撤销执行权限。

该后端接在通用对象加载器上，因此主游戏包、NRO 以及后续 JIT 使用一致的发布约束。
失败不提交新符号、函数地址或 arena 使用量，已发布的旧代码继续保留。

### 2. 关闭游戏库之前执行真实预检

每次启动请求都先分配一页共享 RW / RX 视图，写入小函数，通过相同发布后端同步，实际调用
并验证返回值 42。生产 AArch64 函数包含 `BTI c; mov w0,#42; ret`。

预检成功后才提交启动参数、记录运行状态、清理原有 `.next` 交接文件并结束游戏库界面。
预检返回错误时，保留游戏库、选中的条目、游戏文件及编译结果，显示中文说明和具体错误；
原有“导出日志”按钮继续可用。普通手动启动和编译后的自动启动都走此入口。

每次重试都会重新执行预检，不缓存上一次成功结果。失败会回收参数副本，允许再次尝试；
第一次已接受后发生的重复点击不会取消已安排的交接。

这项预检证明基础映射、同步和小函数执行能力。它不能提前证明约 320 MB 游戏对象包的
全部分配与重定位、GPU 初始化、完整游戏画面或后续运行一定成功。进入 `snx_main` 后
没有添加不安全的 runtime 重入或吞掉 fatal 的处理。

### 3. 诊断日志

新增记录包括：

```text
HarmonyOS launch: stage=preflight.begin
HarmonyOS code publish: QUERY mask=...; backend=...; signal=...
HarmonyOS launch: stage=preflight.complete; elapsed_ms=...
```

若预检失败，则记录 `preflight.failed`、耗时、状态及完整原因。后备同步错误包括阶段、
`errno`、信号编号、已确认线程数、`Threads` 和可用时的待确认 TID。I/O deadline 中的
`tid=0` 表示该错误未携带具体 TID，并不证明没有待确认线程。

正常的小 JIT 批次采用限量日志，较大代码包及失败仍记录，避免成功消息快速挤掉启动诊断。
日志继续不导出密钥内容、游戏文件或存档。

## 更新和验证

1. 用原来的设备签名配置签名 **0.1.4**，覆盖更新 `org.scarletnx.harmony`。
2. 保留现有应用数据，不需要重新选择已安装的 `prod.keys`。
3. 打开已有游戏。符合现有 ABI 的 `.snxobj` 可复用；本次版本更新本身不要求重新编译。
4. 如果停留在游戏库并出现预检错误，直接导出日志。
5. 如果进入 runtime 后仍退出，重新打开应用，优先在欢迎页导出日志，再做下一次启动尝试。

下一份日志可按以下标记判断进度：

| 标记 | 表示完成的环节 |
| --- | --- |
| `preflight.complete` | 基础 RW/RX 映射、指令发布及小函数执行已通过 |
| `backend=signal-rendezvous` | 已选择适用于无 SYNC_CORE 内核的后备路径 |
| `module_load.done` | 主对象包加载并返回描述符，之后仍有 ABI 检查 |
| `guest_memory.done` | guest 内存初始化已返回 |
| `gpu_init.done` | GPU 初始化已返回 |
| `video_init.done` | 游戏显示初始化已返回 |
| `guest_main.started` | guest 主线程已启动，不等于首帧已经渲染 |

## 验证边界与实现条件

本版的真实主机信号/线程/双映射测试、loader 事务测试、GUI 状态测试、对象包集成测试、
SDK 编译、完整 native 构建及 HAP 核验分别记录在 `verification/` 中带 0.1.4 的文件里。
主机机器码是 x86-64；测试模式明确用宿主 fence 代替 ARM64 的 `ISB`，并注入内核能力返回。
不能将这些结果写成真机 ARM64 游戏执行成功。主机测试没有实际发送 `pthread_cancel`。

真实 SDK 编译及反汇编已检查生产 `SVC` / `ISB`，没有导入鸿蒙未公开的 pthread cancellation
接口。后备方案依赖系统真实提供进程线程计数及公开信号系统调用；所有应用组件需继续遵守
选定信号的所有权约定。同一轮中 TID 恰好复用可导致保守超时，不能导致漏同步后继续执行。

本次交付仍为 unsigned HAP；需按此前使用的手机签名方式完成签名和覆盖安装。

## 依据

- 用户提供的 `ScarletNX-20261128T220528.txt` 当前会话与编译记录。
- [Arm：多线程下的自修改代码和指令同步](https://developer.arm.com/community/arm-community-blogs/b/architectures-and-processors-blog/posts/caches-self-modifying-code-working-with-threads)。
- [Android ART：JIT 双映射、缓存维护及 mprotect 的同步限制](https://android.googlesource.com/platform/art/+/master/runtime/jit/jit_memory_region.cc)。
- [华为：C/C++ 开发概述及应用信号范围](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/c-cpp-overview/)。
- [华为：musl 特有符号及未导出的 Native API](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/musl-peculiar-symbol/)。
- 更多具体实现来源、并发证明及审查边界见 `verification/publish-rendezvous-0.1.4-review.md`。
