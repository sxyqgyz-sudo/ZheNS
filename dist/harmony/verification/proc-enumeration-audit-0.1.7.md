# 0.1.7 proc 枚举、线程身份及发布诊断审查

日期：2026-11-29（Asia/Shanghai）。生产变更仅限 `src/common/cpu/recompiler/loader/code_publish_ohos.c`。本报告不包含手机运行、HAP 签名或游戏启动成功声明。

## 当前真机日志能够确认的事实

输入：`ScarletNX-20261129T000224.txt`，SHA-256 `2b90b7abd042d7c8ae01febc547ead5641210b32d56e1f854e1ed8f332bb644d`。

当前 session 是 0.1.6 / `ba3ecf3`。它选择 signal-rendezvous 后打印 anonymous-wx 探针，随后约 1007.666 ms 返回 `proc.deadline / ETIMEDOUT`，`acknowledged=0, Threads=49`。旧 session 的 `memfd` RX / EACCES 属于 0.1.5，不与本次故障混算。

按 0.1.6 控制流，进入 publication 前已完成匿名页 reserve、RW、写入和 RX 保护切换；否则不会调用到 rendezvous。当前日志证明保护切换成功，不证明探针函数已经执行，函数调用位于 publication 成功之后。

`Threads=49` 只有 publication 至少完成过一次扫描、统计 ACK 并读取进程 status 后才会被记录。因此不是第一次打开 proc 就失败。旧 `proc.deadline` 的 failed() 把 tid 重置为 0；`tid=0` 不能证明从未发送信号。ACK 也是旧版上一次统计值，旧诊断不包含队列次数或 handler 拒绝原因。

## 能确认的兼容性缺口与仍不能确认的根因

0.1.6 把 `/proc/self/task` 的目录名称直接当作 `rt_tgsigqueueinfo` / `tgkill` 使用的 TID，并让 handler 将其与 raw gettid 比较。这假设 procfs 展示的身份与调用者 namespace 身份一致。OpenHarmony 官方 musl 明确另设 getprocpid()/getproctid()，分别从 `/proc/self/status` 的 Tgid 和 `/proc/thread-self/status` 的 Pid 取得 proc 身份，说明这两套身份值得明确区分。

但这份手机日志没有实际 Pid/Tgid/NSpid、proc TID、syscall TID 或 queue 返回统计，无法证明该手机本次恰好触发了 namespace 身份差异。空/不完整目录枚举、线程在信号投递后屏蔽信号、成功投递但 handler 拒绝 payload，也可能导致同类超时。

`verification/proc-audit-0.1.7/ambiguity-results.json` 使用冻结的 0.1.6 源码，在真实宿主信号和 proc 上分别注入“空 task 枚举”和“错误 queued token”；两者都得到 ACK=0、Threads=3 的超时。实验只说明旧摘要不能唯一定位，不模拟 HongMeng 内核。原 getdents64 结构对齐/长度验证、目标 syscall 号和目录 open flags 未发现第二处已确认 ABI 错误。

## 本轮实现

### 严格身份归一

1. 使用已有固定缓冲和 raw I/O 读取 `/proc/self/status`，要求有效正整数 Pid/Tgid，且两者相等。
2. 若 NSpid 存在，要求首项等于 proc Pid、每项为正整数、列表有界；raw getpid 在列表中必须恰好匹配一个位置。重复数值导致的歧义、缺匹配、无效列表均明确拒绝，不盲选第一项或最后一项。
3. 使用 `/proc/thread-self/status` 这一魔术路径交叉验证真正的当前线程。它必须映射到 raw gettid，并属于同一 proc Tgid。避免用猜测的数字路径误读另一个线程。
4. 每个目录条目保留 proc_tid 用来读取 status；验证其 Pid 等于目录 ID、Tgid 等于已确认进程 proc ID、NSpid 层数和首项一致，再取选定层的 syscall_tid。
5. slots、queue、live-check 和 handler 的线程比较统一使用 syscall_tid。目录名称不再跨层混用。每轮检查不同目录条目归一成同一 syscall_tid 的情况，并明确拒绝。
6. NSpid 缺失时，仅在当前进程和 thread-self 的身份字段与 raw getpid/gettid 相符的 identity 路径允许继续；非 identity 变换缺映射会拒绝。这些字段核对不被描述为对整个 namespace 拓扑的绝对证明，最终仍依赖限定当前进程的 signal syscalls 和完整 ACK 证明。
7. 每轮映射槽在读取该条目前清零，ENOENT/ESRCH 跳过不会遗留上一轮映射。已保留信号的 cached sender PID 在持锁且无 active epoch 时刷新；这不构成任意多线程 fork 后继承互斥锁的完整支持。

### 保留原有发布条件

没有修改一秒截止、信号号选择规则、SI_QUEUE/sender/token/epoch/TID 校验、缓存维护、跨线程 ISB、停驻和 release 协议。完成条件仍是：先取得当前 epoch 的 ACK，再重新打开 status 读取 Threads，并要求 `Threads == ACK + 1`。新增身份映射不以目录条目数替代这一条件。

错误映射既不能跳过未知线程，也不能把 ESRCH 认作已同步；目标 syscalls 始终带当前 getpid，slots 按 actual syscall TID 唯一。一个未确认的活线程仍阻止成功发布。

### 可诊断的失败与成功

失败保留具体 I/O operation/path/proc_tid，不再丢失先前 pending_tid。报告 rounds、最后扫描 task_count、slots、queue_ok、queue_esrch、最新 ACK、unacked_slots，以及注明轮次的最近 live_pending。

handler 只更新明确 lock-free 的 lifetime 原子计数和一个有界、非等待的首拒绝记录，不调用 stdio/malloc。首拒绝分类包括 information、signal、code、sender、token、epoch、slot、thread、cas，保存实际 signo、si_code、sender、token 和 handler 的 raw TID。

拒绝记录 epoch 单调前进，旧 epoch 不能覆盖新记录；写记录使用非等待 CAS，字段完成后 release 发布 epoch。所有导出字段在 release 后、仍持 g_publish_lock 时复制到本轮局部 failure，再解锁格式化。快照不读取下一 publisher 已重置的状态。计数差是本轮观察到的异步 handler 活动，不参与安全证明。

成功日志仍沿用原有次数/大批次限制，附带 proc_pid/syscall_pid、proc_self_tid/syscall_self_tid、namespace_index/levels、task_count 和 queue_ok。identity 错误额外保留最后 status 的 Pid/Tgid、NSpid 项数/首末值和匹配数；不输出完整 proc 内容。

## 编译与当前核验范围

候选生产源码 SHA-256：`f2ea9d96f86d184dacf4b5de26bfeacee8ac7c06e8f1366ce1d30093ae028123`。

- 宿主 `cc -std=gnu2x -Wall -Wextra -Werror` 编译通过。
- 真实 OHOS AArch64 SDK clang 同等严格编译通过。
- AArch64 对象未出现额外 outline-atomic/libatomic helper 导入。
- `git diff --check` 通过。
- 定向运行结果由测试代理的最终报告记录；此报告不冒充其尚未冻结的最终次数或 root 的最终 HAP 验证。

## 一手来源与边界

- OpenHarmony musl，固定提交 `07fa503bf652dcaad71e88c9c2bcb93bdc56efc2`，本次通过 GitHub 插件读取；blob SHA `592af153f97ef63b55b21eba9f2a9f570c7f1627`：
  https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/linux/linux/getprocpid.c
- Linux 内核 proc 文档：Pid/Tgid、namespace 身份层级、Threads 和信号掩码字段：
  https://docs.kernel.org/filesystems/proc.html
- 华为官方 syscall 范围列出了 rt_tgsigqueueinfo 与 tgkill，并非由当前超时就能推定 syscall 被整体禁止：
  https://developer.huawei.com/consumer/en/doc/harmonyos-references/seccomp-symbol/
- 华为官方线程泄漏排查说明通过 `/proc/self/status` 的 Threads 获取线程数：
  https://developer.huawei.com/consumer/en/doc/best-practices/bpta-stability-threadleak-fault-mode-overreview/

公开 OpenHarmony/Linux 的实现和宿主模型用于核对兼容性设计，不等同于目标 HongMeng 内核源码、配置或本次真机根因证据。0.1.7 后续手机日志需要显示实际两套身份、queue 和 handler 统计，才能确定本机是否命中该兼容性问题。
