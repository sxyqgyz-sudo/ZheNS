# ScarletNX 0.1.4 动态代码发布同步：独立审查

审查日期：2026-11-29。范围：HarmonyOS / AArch64 不支持 `MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE` 时的实际代码发布后备方案。本文由独立子代理审查；不修改实现源文件。

**结论：对下列固定源码版本完成逐路径审查，未发现阻断本次候选包验证的并发或释放路径错误。可以进入真机验证；这不是游戏已能运行的证明。** 本文同时审阅了宿主测试记录和 AArch64 目标文件，未在手机上运行新实现，也未独立重跑主代理的测试套件。

审查文件及 SHA-256：

- `src/common/cpu/recompiler/loader/code_publish_ohos.c`：`53240cce1dd074f5daa0f8e7518bb671e09268f2731281ce9804590becf124f8`。
- `src/common/cpu/recompiler/loader/code_publish_ohos.h`：`e46d4733ba03ff4b6eaad7c881c45730f13eefd3223cb4305ff4e449a3d04ace`。

上述路径相对于 `/workspace/scratch/2bcebaed64a4/ScarletNX`。如后续源码变化，应重新对应哈希与测试记录；不能把本报告自动套用于其他版本。

## 已证实的故障边界

真机日志 `upload/ScarletNX-20261128T220528.txt` 表明，设备返回的 `membarrier QUERY` 掩码为 `0x19`，不包含 `SYNC_CORE` 和 `REGISTER_SYNC_CORE`。随后命令 64 返回 `EINVAL`，程序在代码发布前主动失败。该日志不能证明图形后端或游戏逻辑已经执行；也不能据此把普通内存屏障当作指令同步屏障。

## 公开依据

1. [Arm：Caches and Self-Modifying Code: Working with Threads](https://developer.arm.com/community/arm-community-blogs/b/architectures-and-processors-blog/posts/caches-self-modifying-code-working-with-threads)，2025-01-21。缓存清理、指令缓存失效和 DSB 不等同于远端处理器的指令流水线同步；执行新代码的线程需在发布之后经历 ISB 或其他上下文同步事件。本文明确列出系统调用、信号及调度中断等例子。
2. [Arm：Implementing `__clear_cache`](https://developer.arm.com/community/arm-community-blogs/b/architectures-and-processors-blog/posts/caches-self-modifying-code-implementing-clear-cache)，2025-01-20。解释 AArch64 数据缓存清理、DSB、指令缓存失效、DSB、ISB 的顺序以及 EL0 缓存维护前提。
3. [Android ART：`runtime/jit/jit_memory_region.cc`](https://android.googlesource.com/platform/art/+/master/runtime/jit/jit_memory_region.cc)。官方实现分别处理双映射的可写地址与可执行地址；源码明确指出 ARM/ARM64 的硬件 TLB 广播不能让应用假设 `mprotect` 会通过 IPI 完成远端流水线同步。
4. [华为：C/C++ 标准库机制概述](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/c-cpp-overview/)。信号 1–45 属于系统保留范围；`SIGRTMIN` 为 35 并不表示应用可以使用 35–45。应用实际应使用 46 及以上信号。另有同内容的 [OpenHarmony 官方文档](https://gitee.com/openharmony/docs/blob/master/zh-cn/application-dev/napi/c-cpp-overview.md)。
5. [华为：线程泄漏故障模式与分析](https://developer.huawei.com/consumer/en/doc/best-practices/bpta-stability-threadleak-fault-mode-overreview/)。官方说明可以在应用代码中读取 `/proc/self/status` 的 `Threads` 字段获得应用进程线程数量。
6. [Linux：`fs/proc/base.c`](https://kernel.googlesource.com/pub/scm/linux/kernel/git/torvalds/linux.git/+/627b7865c062ff642c0000f3a4775f1a44b986a4/fs/proc/base.c)。`first_tid` / `next_tid` / `proc_task_readdir` 表明枚举时线程退出可能造成短读或提前结束；不能把单次目录枚举当作原子线程快照。
7. [LLVM compiler-rt：`ThreadLister`](https://chromium.googlesource.com/external/github.com/llvm/llvm-project/compiler-rt/+/0bbf712d62680b1cebb7f411ab93fa5fe1e87646/lib/sanitizer_common/sanitizer_linux.cpp)。成熟实现显式把可能漏掉仍存活线程的枚举结果标记为 `Incomplete`；再次佐证简单枚举不足以证明全线程覆盖。
8. [musl：`synccall.c`](https://git.musl-libc.org/cgit/musl/tree/src/thread/synccall.c)。成熟的信号协作实现会稳定线程集合、收取执行确认并分阶段释放线程。本项目不调用其私有线程锁、内部函数或保留信号。
9. [Linux man-pages：`signal-safety(7)`](https://man7.org/linux/man-pages/man7/signal-safety.7.html)，以及[华为：数据竞争故障模式](https://developer.huawei.com/consumer/cn/doc/best-practices/bpta-stability-data-race-fault-mode/)。信号处理上下文必须避免非异步安全调用、普通锁、分配器、格式化输出及破坏被中断代码的错误码。
10. [OpenHarmony musl：`src/signal/sigfillset.c`](https://github.com/openharmony/third_party_musl/blob/master/src/signal/sigfillset.c)，读取时 Git blob 为 `16e7b4f5bc420516ad70ef636524fe4084dfc730`。64 位实现使用 `0xfffffffc7fffffff`，有意排除 32–34。因此 `sigfillset` 不能用于证明停住的线程屏蔽了所有可屏蔽信号。
11. [OpenHarmony musl：`src/signal/linux/sigaction.c`](https://github.com/openharmony/third_party_musl/blob/master/src/signal/linux/sigaction.c)，blob `001b0746c6d00e1850fc11286c85b75e03c575a1`。底层安装函数复制 8 字节的掩码；公开入口另经信号链拦截。[信号链实现](https://github.com/openharmony/third_party_musl/blob/master/src/sigchain/linux/sigchain.c)，blob `c7872c8b59a47a6b3a50c45ed759cded8456410d`，可能记录日志，并可返回逻辑用户处理函数而非内核实际入口。因此不能在其他线程停住时依赖公开 `sigaction` 查询的异步安全性，也不能只比较它返回的逻辑处理函数。
12. [OpenHarmony musl：`src/internal/ksigaction.h`](https://github.com/openharmony/third_party_musl/blob/master/src/internal/ksigaction.h)，blob `ef333f33ccfd3950b47eae7e11a365699a9dd488`；[AArch64 `bits/signal.h`](https://github.com/openharmony/third_party_musl/blob/master/arch/aarch64/bits/signal.h)，blob `5098c7341d116b94ad0a76f177bb8e3d8a9b31f4`。结合 AArch64 LP64 与 `SA_RESTORER` 定义，内核 action 依次为 8 字节 handler、flags、restorer、mask，总计 32 字节；`_NSIG=65`，系统调用掩码长度为 `_NSIG/8=8` 字节。这里核对 ABI 布局，不调用 libc 私有函数。
13. [OpenHarmony musl：`arch/aarch64/syscall_arch.h`](https://github.com/openharmony/third_party_musl/blob/master/arch/aarch64/syscall_arch.h)，blob `9fc491e54add650a2dad7c0dcb8823ad94d0695a`。libc 系统调用封装可进入 hook；新实现因此使用公开 AArch64 系统调用 ABI 的直接 SVC，保留正常内核权限检查及错误返回，并不使用特权接口。
14. [OpenHarmony musl：`src/errno/__errno_location.c`](https://github.com/openharmony/third_party_musl/blob/master/src/errno/__errno_location.c)，blob `7f9d6027a276a0b5574362f0e9aa547fed213523`。错误码地址来自当前线程的 TLS；处理函数保存并恢复被中断线程的错误码。
15. [华为：Native API 中没有导出的符号列表](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/musl-peculiar-symbol/)。列有 `pthread_cancel`、`pthread_setcancelstate`、`pthread_setcanceltype`、`pthread_testcancel`；本次实际 SDK 亦缺声明及导出。生产实现不为这些函数添加私有声明；宿主测试构建可使用 Linux 的公开取消 API。

以上来源提供架构要求、平台接口含义与设计参考，不代表华为提供了现成的用户态 `SYNC_CORE` 替代 API，也不代表 Linux 内核内部实现可以直接等同于 HongMeng 内核实现。

## 协议成立所需的不变量

实现采用的后备方案是：发布者完成代码写入和缓存维护后，请所有其他进程线程进入信号处理函数；处理函数先观察本次代数、执行显式 ISB，然后确认到达，并停留在处理函数中，直至发布者统一释放。

- 每个确认必须属于本次发布代数和唯一的存活线程；重复信号不得增加确认计数。
- 已确认线程只能执行同步处理函数的原子操作和底层等待，不能回到业务代码、创建线程或退出。任何等待错误也不能使线程提前离开。
- 发布者不得把 UI、Ark、音频或其他框架线程按名称排除。目录枚举只负责发现候选线程，独立的线程总数用于确认完整覆盖。
- 必须**先**采样已确认且仍停住的线程数 `A`，**再**获取新的 `/proc/self/status` 内容并读取线程总数 `N`。只有 `N == A + 1` 才能闭合；额外的 1 是发布者。
- 上述顺序成立时，在读取 `N` 的时刻，`A` 个已确认线程持续存活；总数恰好等于 `A + 1` 意味着没有遗漏的可运行线程。已停住的线程和发布者均不创建新线程，覆盖关系因此保持到统一释放。
- 反向读取存在反例：先读到旧总数 3，再由一个未同步线程创建两个孩子并退出，其中一个孩子确认后，新的确认数 2 会与旧总数 3 假相等，另一个孩子仍未同步。
- `/proc` 内容必须在采样 `A` 后新生成；不能把旧文件偏移或此前读入的 `seq_file` 内容当作本轮新计数。
- 已确认线程保持存活，阻止其 TID 被复用；未确认线程退出或 TID 复用通过重复枚举与本次代数处理，不能伪造本次确认。
- 所有已停住线程必须在成功、失败、超时、枚举错误、信号发送错误和容量耗尽路径得到释放。新代码地址仅在整个发布成功后变为可达。
- 一旦有其他线程停住，发布者也必须遵守与信号上下文相同的约束，避免等待被停住线程持有的分配器、stdio、动态链接器或应用锁。
- 信号处理函数、底层系统调用封装和原子操作必须经过生成代码检查，避免隐含的锁、运行库辅助函数和未初始化的延迟绑定路径。
- 发布线程需妥善处理线程取消；恢复信号屏蔽与取消状态不得在仍持有发布锁时触发可重入的业务回调。
- 旧代数的已排队信号、尚未返回的处理函数以及下一轮槽复用必须有明确生命周期协议，不能通过重置一个共享布尔量来模糊不同发布轮次。

## 源码逐路径审查结果

| 审查点 | 本版本实现与结论 |
| --- | --- |
| 缓存维护顺序 | 先处理可写别名，再处理可执行别名；发布者本身执行 ISB。远端处理函数在观察本轮状态后也执行 ISB。没有用普通 membarrier 或单独 mprotect 代替远端同步。 |
| 全线程闭合 | 未按 UI、Ark、音频或其他用途跳过线程。先读取各槽的 ACK，再新打开、读取并关闭 `/proc/self/status`，只有 `Threads == ACK + 1` 才通过。只枚举到一部分线程不会自动成为成功。 |
| 确认唯一性 | 信号携带 epoch 与槽号；处理函数核对 SI_QUEUE、发送 PID、当前 epoch、槽 token 与当前 TID，再进行唯一 CAS。重复或晚到信号不能重复计数。 |
| 跨轮生命周期 | epoch 不回绕；达到上限即拒绝。释放 epoch 单调增加。旧处理函数即使尚未返回，也不会重新停在新一轮门闩；已过期 CAS 不会写入新 token。槽和处理函数保留到进程退出，不释放后再接收晚到信号。 |
| 已确认线程不能退出 | 处理函数使用完整掩码，并读取内核 action 核验所有可屏蔽位，包括 libc 私有信号。只有 SIGKILL、SIGSTOP 被排除。处理函数不调用业务回调或线程退出接口。 |
| 等待错误 | EINTR、EAGAIN、ETIMEDOUT 之后重新检查释放条件；其他 futex 错误设置原子故障字段，仍不能提前离开。等待带 10 ms 相对超时，唤醒系统调用失败也不会把线程永久留在一次无限 futex 等待里。 |
| 失败释放 | 进入 active epoch 后的目录、状态、容量、信号队列、计数、时钟及超时错误均汇入 release；释放 epoch、清 active epoch、唤醒之后才格式化诊断。发布者身份失败发生在 active epoch 建立之前。 |
| 信号选择 | 仅尝试 46 至 SIGRTMAX 范围内的应用信号。候选必须未被观察到屏蔽或挂起，内核实际 disposition 和公开逻辑 disposition 都为默认值。安装经公开 sigaction；安装后、每轮开始、释放后使用只读内核查询核验实际入口和完整掩码。 |
| 信号链与所有权 | 隐藏的 sigchain 入口不会被当作空闲信号。发现不同处理函数或掩码变化即拒绝。不存在对任意不合作安装者的原子抢占保护；协议明确要求选定信号在运行期间由本模块独占。 |
| 发布锁与信号屏蔽 | 等待发布锁时保持协作信号可达，避免上一发布者无法停住等待者。获得锁后屏蔽业务信号但保留协作信号；释放发布锁之后再恢复原掩码，避免业务处理函数重入锁。保留协作信号也覆盖“解锁后、恢复掩码前”的下一发布者窗口。 |
| 线程取消 | Linux TEST 构建在加锁前关闭取消，解锁后恢复。生产 OHOS 没有公开取消 API，使用内核信号屏蔽保护发布阶段；不把这解释成支持第三方通过私有接口异步取消发布线程。 |
| 时间与边界 | CLOCK_MONOTONIC 的秒、纳秒范围及加 deadline 的溢出均检查。状态读取最多 16 KiB；单个 I/O 辅助循环有 128 次系统调用预算且每轮检查 deadline；目录记录长度、终止符、数值字段、重复字段、容量均验证。 |
| 生成代码安全性 | 实际 SDK 目标对象包含 32 处 SVC、2 处 ISB。处理函数的原子操作为内联 ldxr/stlxr；没有额外原子运行库调用。未定义符号中无 libc syscall、memset 或 memcpy；处理函数正常调用仅 TLS errno 获取，异常栈损坏路径调用 stack_chk_fail。 |
| 调用侧事务 | 调用侧在发布失败时返回错误，未将本批全局符号、返回地址或 loader 水位提交为成功。该事务另有宿主 loader 测试；本报告不将 loader 测试冒充真实 AArch64 游戏执行。 |

### 审查期间发现并已修正的事项

最初版本使用 `sigfillset`，不能覆盖 libc 私有信号；现已改为完整掩码并读取内核实际掩码验证。最初用公开 `sigaction` 查询所有权，可能触及日志锁或只看到逻辑处理函数；现已改为只读 `rt_sigaction` 查询，安装仍走公开库接口。最初使用 libc `syscall` 封装，可能进入 OpenHarmony hook；生产版本改为公开 ABI 的直接 SVC。I/O 辅助循环的重复 EINTR、单轮枚举预算、时钟计算与取消 API 的目标 SDK 差异也已处理。

这些结论针对上方哈希的版本。没有通过“忽略无法同步的线程”或“遇到不支持即当作成功”完成兼容。

### 保守失败及诊断界限

- 同轮未确认的 TID 退出并迅速被复用时，现有旧槽可能导致未再次发送信号，最终保守超时。已确认线程保持停住，不会发生该种 TID 复用，因此这不制造错误确认。
- 槽容量为 4096，生产等待 deadline 为 1 秒，状态缓冲区为 16 KiB。超过边界拒绝发布。这些是用户态的有限等待策略，不能承诺被内核阻塞或长期未调度的系统调用严格在 1 秒内返回。
- 日志包含失败阶段、errno、信号号、待确认 TID、确认数和最近线程总数。顶层 `rendezvous.timeout` 保留已识别 pending TID；本审查哈希中 I/O 内部 `proc.deadline` 和时钟错误会把 TID 置 0。因此该字段为 0 不能解释为没有待确认线程。
- 如果恢复发布者的信号掩码本身遭内核拒绝，函数报告错误；不能据错误返回声称原掩码已恢复。这与所有已停住线程的释放是两个不同的清理结果。
- `/proc/self/status` 必须反映真实的本进程线程总数；被裁剪、虚构或不兼容的 proc 语义不在证明内。Linux/华为文档支持其接口含义，但本次没有 HongMeng 内核源码级证明或新真机验证。
- 安装与后续使用要求其他组件不抢占所选应用信号。公开 sigaction 没有原子 compare-and-install。检查可发现通常的替换，不能保证对恶意或任意不合作的同时修改仍正确。
- 新代码在发布成功前必须不可达；已经可执行的旧代码不能被本协议同时改写。这里只解决首次发布/增量装入的同步，不证明任意在线指令补丁安全。

## 验证边界

本次独立审查已读取以下生成物，路径相对于 `/workspace/scratch/2bcebaed64a4`：

| 证据文件 | 已观察到的结果与范围 |
| --- | --- |
| `verification/rendezvous-0.1.4/results.json` | 23 个场景均 exit 0、汇总 passed=true；测试输出合计 554 checks、0 failures。使用真实 Linux pthread、信号、futex、proc 和 RW/RX 双映射；注入 OHOS membarrier 能力/错误。 |
| `verification/loader-publish-0.1.4/results.json` | 101 checks、0 failures，验证宿主 loader 的映射、重定位及发布失败事务；后备同步结果由该套件注入。 |
| `verification/native-pack-0.1.4-independent/summary.json` | 独立 pack 审查 69 checks 通过，ASan/UBSan；该套件不编译或执行本次同步模块，不能作为信号协议的证据。 |
| `verification/publication-loader-sdk/code_publish_ohos.o` 及同目录反汇编 | 实际 OHOS SDK AArch64 编译产物；独立核验 ISB、SVC、处理函数内联原子操作和未定义符号。 |
| `verification/release-0.1.4/native-build-candidate-0.1.4.json` | 完整 native 候选构建 exit_code=0；记录明确 phone_execution=false。 |

23 个协议场景覆盖正常发布、已屏蔽/占用/被替换的信号、目录权限及 getdents 错误、状态读取错误、发送错误、不完整枚举、错误线程总数、直接执行小型探针、SYNC_CORE 成功/失败、目录与状态持续 EINTR、futex 等待/唤醒错误、晚到旧信号、QUERY 不可用、注册拒绝以及线程创建/退出；最后两项针对 sigchain 逻辑处理函数掩盖内核实际入口，以及探针 RX 映射被拒绝。测试中的 ISB 在 x86-64 上替换为宿主 fence，生成的小代码亦为 x86-64；不由这些测试推断 ARM 指令缓存已经在设备上正确同步。

TEST 构建实际调用了 `pthread_setcancelstate`，但测试没有发送 `pthread_cancel`，所以**没有验证实际异步取消竞争**。同样，跨线程测试和反汇编不等于已在所有 HongMeng 调度、信号链及线程创建时序上验证完成。

下一份真机日志应首先确认选择的后备名称、信号号、同步线程数和探针结果，再确认 `.snxobj` 实际映射及入口调用阶段。除非出现明确的新设备日志，不应声称本修复已经在用户手机上运行游戏、显示窗口或验证了图形驱动。
