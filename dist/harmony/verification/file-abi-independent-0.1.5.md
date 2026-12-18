# ScarletNX 0.1.5 ARM64 文件标志独立复核

## 结论

对这次 `O_DIRECTORY` 修复和新增文件诊断的独立审查通过，未发现阻断问题。实际生产源文件通过真实 OHOS/AArch64 SDK 编译；实际目标 LLVM IR 的 `openat` 参数也已经修正。此结论是源码、目标编译和 ABI 的验证，不代表已经在用户手机上启动游戏成功。

当前日志失败于 `task.open`，`errno=22 (EINVAL)`，尚未进入执行映射验证。旧版将 `O_DIRECTORY` 写成了 `00200000`：这个值在 x86-64 是目录标志，在真实 OHOS/AArch64 SDK 则是 `O_DIRECT`。因此这次已确定存在平台参数错误，不能把这条失败等同于未取得文件权限。

## 复核对象

- 生产源文件：`src/common/cpu/recompiler/loader/code_publish_ohos.c`
- 修复后源 SHA-256：`805dadadd8a9214734c884286128df7d0206eea1f5a17e1d9f0d91206cae69b8`
- 旧版源提交：`56448abece53c28ae38e94b4a53bc5f59955b5b0`
- 旧版源 SHA-256：`53240cce1dd074f5daa0f8e7518bb671e09268f2731281ce9804590becf124f8`
- 工具链：真实 SDK sysroot，`--target=aarch64-linux-ohos`，项目 C23、pedantic、格式检查和原子检查编译参数。
- 仅读取生产代码；此次独立审查未改动任何生产文件或其他代理的测试。

## 目标 ABI 和实际调用

| 项目 | OHOS ARM64 数值 | 证据 |
|---|---:|---|
| `O_RDONLY` | `0x0` | SDK `<fcntl.h>` |
| `O_DIRECTORY` | `0x4000` | SDK AArch64 `bits/fcntl.h`，目标静态断言 |
| `O_DIRECT` | `0x10000` | 同上 |
| `O_CLOEXEC` | `0x80000` | 同上 |
| 旧生产 `scan_threads` 的 `openat` flags | `0x90000` | 旧生产 TU 的目标 LLVM IR |
| 新生产 `scan_threads` 的 `openat` flags | `0x84000` | 新生产 TU 的目标 LLVM IR |
| 新生产 `read_status` 的 `openat` flags | `0x80000` | 新生产 TU 的目标 LLVM IR |

这不是仅编译一个常量探针：旧版和修复后的**实际生产翻译单元**都已用目标 SDK 编译为 LLVM IR，检查了 `SYS_openat=56` 对应的实参。

修复后目录枚举调用：

```llvm
%20 = call i64 @publication_syscall6(i64 noundef 56, i64 noundef -100, i64 noundef ptrtoint (ptr @.str.30 to i64), i64 noundef 540672, i64 noundef 0, i64 noundef 0, i64 noundef 0)
```

其中 `540672 = 0x84000`。

修复后状态文件调用：

```llvm
%84 = call i64 @publication_syscall6(i64 noundef 56, i64 noundef -100, i64 noundef %83, i64 noundef 524288, i64 noundef 0, i64 noundef 0, i64 noundef 0)
```

其中 `524288 = 0x80000`。

编译 O0 IR 和 O2 目标对象均退出 0，诊断为空。优化后目标对象保留 32 处 `svc` 和 2 处 `isb`。未解析符号中没有 `malloc`、`calloc`、`memcpy`、`memset` 或 libc `syscall`；因此新增复制逻辑在这个生产编译配置下没有引入这些外部调用。

旧值与真实目标 `O_DIRECTORY` 相等的负例静态断言按预期失败，明确显示 `65536 != 16384`。在 x86 Linux 上，旧字面量恰好仍是合法目录 flags，因此仅使用宿主平台宏的测试可能漏掉此错误；该现象已单独归档，不能当成手机执行结果。

## 新增诊断的生命周期与暂停区安全

1. `PublishFailure` 拥有 `char file_path[80]`。`read_status` 的本地 `path[80]` 通过逐字节复制保存，不保留栈指针，返回后可安全格式化。
2. `failed_open` 最多复制 79 字节并补 `NUL`，只写调用者拥有的固定结构；未分配内存，未增加互斥锁，没有在复制阶段调用字符串格式化或日志接口。
3. 两个调用点仅传内部 `/proc/self/task` 或由整数线程 ID 生成的 `/proc/self/task/<tid>/status`、`/proc/self/status` 路径。不记录用户导入 URI、密钥或游戏内容。
4. `failed()` 清空 `file_path[0]` 与 `file_flags`，后续非 open 错误不会携带先前暂态文件错误的路径。
5. `rendezvous()` 的活动期失败先进入 release 路径，发布 release epoch、清空 active epoch 并发出 futex wake，随后返回。`snx_ohos_code_publish()` 解锁并恢复信号状态之后才调用 `describe()` 或成功日志。新增 `snprintf` / `strerror` 没有移入线程暂停阶段。
6. `snx_ohos_code_publish_prepare()` 的 QUERY 日志在解锁后输出，新增字段直接打印目标 SDK 的 flags。下一份手机日志将能直接证明安装的构建使用 `task_open_flags=0x84000`、`status_open_flags=0x80000`、`O_DIRECTORY=0x4000`、`O_DIRECT=0x10000`。

“发布 release”不等于等待所有处理器完成恢复调度；审查确认的是格式化前已解除本轮停车条件，未在持有停车条件时调用新增格式化逻辑。

## 其他常量与边界

目标 SDK 编译断言已确认 `FUTEX_WAIT_PRIVATE=128`、`FUTEX_WAKE_PRIVATE=129`、`MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE=32`、`MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE=64`。它们没有发现这次 `O_DIRECTORY` 的跨架构错值问题。线程目录结构、signal ABI 和导入/导出通路由其他独立审计补充，不能仅凭本报告宣称全程序无 ABI 风险。

当前证据没有验证手机上是否允许后续 `/proc`、实时信号、可执行内存操作，也没有验证游戏真正运行。修复已消除已证明错误的 flags；实际设备后续失败应依新的 stage、path、flags、errno 继续定位。

## 归档证据

- `report.json`、`target-flags.c`、`target-flags.o`：真实 SDK 宏、静态断言、SDK 头文件 SHA-256。
- `legacy-negative-compile.json`：旧硬编码与目标目录宏不等的编译负例。
- `host-open-semantics.json`：宿主 flags 漏检原因的限定示例。
- `legacy-production-ir.json`、`legacy-backend.ll`：旧实际生产目标调用。
- `fixed-production-check.json`、`fixed-backend.ll`：修复后实际生产目标调用、完整命令和结果。
- `fixed-backend.o`、`fixed-backend.disassembly.txt`：优化目标对象和反汇编。
- `independent-review.json`：本次审查的简要机器可读结果。

## 一手来源

- [OpenHarmony musl 的 AArch64 fcntl 定义](https://github.com/openharmony/third_party_musl/blob/master/arch/aarch64/bits/fcntl.h)：已实际读取源码，与本地 SDK 一致。
- [Linux fs/open.c](https://github.com/torvalds/linux/blob/master/fs/open.c)：已实际读取，其中对象不支持 direct IO 时，`O_DIRECT` 导致 `-EINVAL`。这是公开参考实现及宿主语义的依据，不等同于直接审查手机上的 HongMeng 内核实现。
