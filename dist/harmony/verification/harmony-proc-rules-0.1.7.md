# HarmonyOS procfs、线程 ID 与代码发布规则审查（0.1.7）

审查日期：2026-11-29（Asia/Shanghai）。本报告是只读源码和一手文档核查，没有目标手机执行结果。

## 1. 当前日志能确定的内容

输入：`ScarletNX-20261129T000224.txt`，SHA-256：`2b90b7abd042d7c8ae01febc547ead5641210b32d56e1f854e1ed8f332bb644d`。
当前会话：0.1.6 / `ba3ecf3`，Mate XT2、API 26、HongMeng Kernel 1.13.0。

- 出现 `probe backend=anonymous-wx` 后进入 `proc.deadline`。按 0.1.6 控制流，匿名代码页的 RW 写入和 RX 封页已返回成功，代码发布尚未完成。
- 约 1007.666 ms 后返回 `errno=110`，错误中的 `acknowledged=0, Threads=49`。
- `Threads` 只有成功读取进程 status 后才赋值。因此至少有一轮完成目录枚举和相应检查并读到进程线程数；不能把本次解释为一开始就无权打开 proc。
- `check_io_deadline()` 的通用 `failed(..., tid=0)` 会覆盖具体 TID；错误中的 `tid=0` 不能证明从未发送信号，也不能定位到哪个 status 或 getdents 调用。
- ACK 和 Threads 是最近完成的观察值，不一定是超时瞬间的完整状态。
- 日志没有目录条目计数、queue 成功/ESRCH、handler 入场与拒绝原因，无法在“目录 ID/系统调用 ID 不同”“枚举遗漏”“队列成功但 handler 拒绝”“proc 操作耗时”等原因之间确定唯一根因。

旧会话的 memfd RX / EACCES 属于 0.1.5，不能与本次 timeout 混为同一故障。

## 2. 一手规则与实现

### 2.1 getdents64 不要求每次由应用手动推进 offset

固定 OpenHarmony musl 提交：`07fa503bf652dcaad71e88c9c2bcb93bdc56efc2`。

- [`src/dirent/readdir.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/dirent/readdir.c)：缓存用完后连续调用目录 syscall，按 `d_reclen` 走记录；`d_off` 保存为目录当前位置，没有每批 lseek。
- [`src/internal/syscall.h`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/internal/syscall.h)：有 `SYS_getdents64` 时将内部 `SYS_getdents` 归一到该 syscall。
- [`src/dirent/seekdir.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/dirent/seekdir.c) 与 [`rewinddir.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/dirent/rewinddir.c)：显式 seek/rewind 才执行 lseek。

没有查到一手证据支持“鸿蒙 getdents64 必须在每轮读取后手动 lseek 到 d_off”。不能据当前 timeout 擅自加目录回绕或跳跃。

### 2.2 当前所用 syscall 有公开支持说明

[华为 Seccomp Symbols](https://developer.huawei.com/consumer/en/doc/doccenter-references/api/seccomp-symbol/) 列出 getdents64、rt_tgsigqueueinfo、futex、nanosleep 等用于所有架构/平台设备。该表说明 syscall 层面的支持，不保证每个对象访问、参数或信号目标都成功。

实际 SDK AArch64 头中的编号如下；头文件 SHA-256：`ecc074a87945efea65a14323f0e63981f33684fe564e7e580e23330498734524`。

| syscall | 编号 |
| --- | ---: |
| getdents64 | 61 |
| read | 63 |
| nanosleep | 101 |
| clock_gettime | 113 |
| tgkill | 131 |
| rt_sigaction | 134 |
| getpid | 172 |
| gettid | 178 |
| rt_tgsigqueueinfo | 240 |

这与公开 OpenHarmony musl AArch64 syscall 声明一致，不是需要替换为宿主 x86 编号的地方。

### 2.3 OpenHarmony 确实存在 proc ID 与 namespace ID 的转换工具，但调用情形要区分

固定 faultloggerd 提交：`4f45c60ad9e7feb4485c6f70beaee0974967ea6c`。

- [`interfaces/innerkits/procinfo/procinfo.cpp`](https://github.com/openharmony/hiviewdfx_faultloggerd/blob/4f45c60ad9e7feb4485c6f70beaee0974967ea6c/interfaces/innerkits/procinfo/procinfo.cpp)：`GetProcStatusByPath` 解析 Pid/NSpid；`TidToNstid` 读取指定 thread status；`GetTidsByPid` 可同时返回目录 ID 与 namespace ID。此版本解析器只处理一或两级，不应原样照搬为通用多级 parser。
- [`tools/process_dump/dfx_process.cpp`](https://github.com/openharmony/hiviewdfx_faultloggerd/blob/4f45c60ad9e7feb4485c6f70beaee0974967ea6c/tools/process_dump/dfx_process.cpp)：远程 dump 的 `InitOtherThreads` 使用上述两组 ID，并交给 `DfxThread`。
- [`interfaces/innerkits/backtrace/backtrace_local.cpp`](https://github.com/openharmony/hiviewdfx_faultloggerd/blob/4f45c60ad9e7feb4485c6f70beaee0974967ea6c/interfaces/innerkits/backtrace/backtrace_local.cpp)：本地 `GetProcessStacktrace` 使用 `GetTidsByPidWithFunc(getpid(),...)`，直接消费目录 TID，没有逐个 NSpid 转换。
- [`interfaces/innerkits/unwinder/src/unwind_local/thread_context.cpp`](https://github.com/openharmony/hiviewdfx_faultloggerd/blob/4f45c60ad9e7feb4485c6f70beaee0974967ea6c/interfaces/innerkits/unwinder/src/unwind_local/thread_context.cpp)：本地信号请求用当前 getpid、目标 TID、siginfo 和 rt_tgsigqueueinfo。

因此，公开转换工具证明“需区分身份的情况存在”，不证明当前 Mate XT2 HAP 就处在这样的情况。修复可以消除隐含的身份相等假设，但发布说明必须写成兼容性修复与诊断增强，不能称为已实测定位了 namespace 根因。

### 2.4 NSpid、Tgid 与 thread-self 的公共语义

[Linux man-pages：proc_pid_status](https://man7.org/linux/man-pages/man5/proc_pid_status.5.html) 说明：Pid 是线程 ID，Tgid 是线程组 ID；NSpid 列从 procfs 挂载所关联的 PID namespace 开始，依次向更内层 namespace 排列。Threads 是该线程所属进程的线程数。

[Linux man-pages：proc_thread-self](https://man7.org/linux/man-pages/man5/proc_thread-self.5.html) 说明 thread-self 指向正在访问 procfs 的那个线程。它比拼接某个数字的 task 路径更明确地指认调用者。

这是 Linux 接口的公开语义，不能冒充专有 HongMeng 内核的全部实现契约。

### 2.5 公开 musl 的 syscall、SI_QUEUE 与 proc 身份接口

继续核对同一固定 musl 提交，未发现 rt_tgsigqueueinfo 专属的 TID 或 siginfo 转换包装。

- [`musl_src.gni`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/musl_src.gni) 的 AArch64 构建选择排除通用 `src/misc/syscall.c`，加入 `src/misc/aarch64/syscall.s`；[`scripts/porting.sh`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/scripts/porting.sh) 将 Linux 目录中的汇编复制到该构建位置。
- [`src/misc/aarch64/linux/syscall.s`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/misc/aarch64/linux/syscall.s) 仅移动 syscall 号和六个参数、执行 SVC、转到错误返回处理，没有特定于线程信号的变换。
- [`arch/aarch64/syscall_arch.h`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/arch/aarch64/syscall_arch.h) 的内部 inline syscall 支持可注册 hook；[`src/syscall_hooks/linux/syscall_hooks.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/syscall_hooks/linux/syscall_hooks.c) 默认 table/entry 为 NULL，提供通用注册机制。公开源码本身没有在该机制中强制安装一个 rt_tgsigqueueinfo 身份转换。
- [`src/signal/sigqueue.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/signal/sigqueue.c) 对 SI_QUEUE 明确填入当前 getpid、getuid 和用户 value。DFX 的 DUMP_TYPE_LOCAL 是不同的自定义 si_code；其未赋 si_pid 不能用来证明本项目应删除 sender 校验。
- [`src/unistd/getpid.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/unistd/getpid.c) 与 [`src/linux/gettid.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/linux/gettid.c) 使用 pthread 缓存或相应 syscall。
- 更直接的双身份先例是 [`src/linux/linux/getprocpid.c`](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/linux/linux/getprocpid.c)：getprocpid 读取 `/proc/self/status` 的 Tgid；getproctid 读取 `/proc/thread-self/status` 的 Pid。公开库显式提供两类身份，不应把所有 proc ID 自动当成系统调用 ID。该实现使用 stdio，不能直接放进已停驻 peers 的区域。

这些是公开源码的实际分支与调用，仍不能证明手机所装专有 libc 与其字节相同。本轮没有理由通过改用可能进入未知 hooks 的 libc 包装来牺牲停驻阶段的无锁要求，也没有理由擅自改变 SI_QUEUE 的 sender/token 验证。

## 3. 对最小兼容改造的审查要求

1. 从自己的 status 验证 Pid/Tgid，并用 NSpid 与实际 getpid 建立明确的 namespace 列。正整数、字段个数、重复字段、溢出、层数上限、不完整字段都需检查；不一致不得静默选择一个值。
2. 各线程 status 的 Pid 必须和目录条目对应，Tgid 必须属于当前 proc/self 线程组；选择同一 namespace 列得到发送 syscall 使用的 TID。目录身份和 syscall 身份应分别保存。
3. 所有信号发送仍以当前 getpid 作为 tgid，禁止扫描全 PID 空间寻找“可能的”线程。
4. slots 按实际 syscall TID 去重；队列失败为 ESRCH 只表明本次目标已不存在或身份无效，不能将它计作已同步。批量 ESRCH 必须进入诊断。
5. 无 NSpid 时，用 `/proc/thread-self/status` 验证调用者 Pid/gettid 与 Tgid/getpid 比仅检查 `/proc/self/task/<gettid>/status` 更可靠。后者的数字可能碰巧对应另一个线程。即使采用严格的 identity 候选路径，也不能仅凭一次数字相等声称证明所有 namespace 相同；最后的完成证明不可删除。
6. 缺失所需信息或无法形成明确映射时保留具体错误，避免悄悄退回不同 namespace 的 ID。已有进程内普通 identity 路径也须被回归覆盖。

## 4. 发布协议必须保留的安全条件

- ACK 只来自当前 epoch、当前 slot token、正确进程和该 slot 的真实接收线程；不要为了消除 timeout 放宽 handler 的身份、token 或 epoch 验证。
- 同一个真实线程不能贡献多个 ACK。只从仍在 park 的当前 epoch slot 计数。
- 必须先计算 ACK，再重新读取进程 Threads；仅接受 Threads == ACK + 1。目录枚举不是原子快照，单凭“所有看见的线程已 ACK”不充分。
- 延迟到来的旧信号不得覆盖新 epoch 状态；slot 生命周期和 handler 生命周期不能随一次失败结束而销毁。
- peers 被停驻后，仅固定存储、无锁原子与原始 syscall；记录数字型诊断，释放所有 peers 后再格式化/日志。禁止在 handler 内加入 printf、malloc、目录流或锁。
- deadline 继续有界，失败仍 fail closed。单纯放大 timeout 不解释本次 ACK=0。

建议新增的数字型诊断：最近 proc 操作及线程路径、目录扫描次数/条目数、读返回长度或调用数、已分配 slot、queue 成功/ESRCH、live check ESRCH、handler 进入和各类拒绝计数、最后观察到的 self/proc/syscall ID。所有字符串格式化应在 release 之后进行。

## 5. 独立实现审查状态

本报告先记录一手来源与设计要求；具体 0.1.7 补丁完成后，将另行记录 production 源码 SHA、namespace map、handler、完成证明及旧 epoch 不变量的独立复核。此处不预先宣称该补丁或手机结果通过。
