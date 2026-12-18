# 0.1.7 线程发布补丁独立源码审查

日期：2026-11-29（Asia/Shanghai）。结论：**PASS（只读源码审查）**，未发现阻断。没有修改生产代码或测试，也不宣称手机运行通过。

审查生产文件：`src/common/cpu/recompiler/loader/code_publish_ohos.c`。
SHA-256：`f2ea9d96f86d184dacf4b5de26bfeacee8ac7c06e8f1366ce1d30093ae028123`。

## 已核查的不变量

- **proc_and_syscall_identity**：Directory paths retain proc IDs. Signals, slot identities and live checks use normalized syscall IDs. Every target remains constrained by current raw getpid as tgid.
- **namespace_parser**：Bounded positive integer parsing; at most 64 namespace IDs; duplicate/malformed fields, absent required identity or selected namespace column, ambiguous matches, depth and process/thread inconsistencies reject. NSpid can be absent only in the constrained identity case; a matching process column must be unique.
- **caller_identity**：Uses /proc/thread-self/status to identify the actual caller. Normalized caller TID must equal raw gettid. No-NSpid identity fallback requires equal process IDs and actual caller validation; closure proof is still required.
- **unique_ack_contributors**：Each current scan de-duplicates normalized TIDs; skipped disappearing entries are zeroed first. Across rounds a syscall TID has at most one slot. TID reuse cannot create a second ACK slot; it may conservatively time out.
- **handler_identity_and_epoch**：Retains SI_QUEUE, sender, active epoch, token, slot state and actual gettid checks; ACK uses compare-exchange. Old delayed tokens cannot replace new slot state or park on a newer release gate.
- **completion_proof**：Counts acknowledged current tokens before freshly opening process status. Accepts only Threads == ACK + 1; verifies process status Pid/Tgid identity. No exemption for ESRCH or unseen threads.
- **release_on_failure**：All failures after active_epoch publication converge on release. Early identity failure occurs before active_epoch and clears the I/O deadline. Wake failure remains failure; handlers observe monotonic released_epoch with bounded timed wait.
- **handler_diagnostics**：Lifetime atomic counters avoid reset races. Rejection record uses a nonblocking CAS claim, writes at most once per epoch and publishes its epoch with release semantics. No printf, allocation, directory streams or locks in handler.
- **diagnostic_snapshot**：Snapshot occurs after release while g_publish_lock remains held; no future epoch can replace current first-rejection fields. Formatting occurs after unlock. Proc path/operation, pending TID and counters preserve causes hidden in 0.1.6.
- **authorization_and_scope**：No process-wide PID scan, policy bypass, arbitrary thread exclusion, forced signal mask changes, relaxed publication success condition or timeout-only fix. Public ABI and granted operations continue to be checked.

## 证据解释边界

当前手机日志能证明匿名代码页已成功写入并封为 RX，随后停在发布同步；不能证明 proc 与 syscall ID 的差异就是该手机根因。修复消除已发现的兼容性假设，并补足队列/handler/目录诊断。

公开资料报告见 `harmony-proc-rules-0.1.7.md`。其中同时列出了 faultloggerd 远程转换调用、本地不转换调用、musl getprocpid/getproctid、实际 AArch64 syscall 汇编选择和 SI_QUEUE 构造。不能只引用远程转换工具而遗漏本地路径。

诊断中的 ACK 在 release 后重新快照，Threads 和 live_pending 可能来自最后一次完成的观察；这些用于分析失败进展，不能重新拼成一个成功发布证明。真实成功仍取决于 release 前、ACK 计数后读取 Threads 的原有顺序。

动态故障注入、真实 SDK 编译和最终 HAP 验证由其他报告承担。本文结论只对上述 SHA 的源码成立。
