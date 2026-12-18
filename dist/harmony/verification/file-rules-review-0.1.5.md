# HarmonyOS 文件访问与写入规则复核（0.1.5 修复审查）

复核日期：2026-11-28。范围：本次真机日志，以及现有 ArkTS 文件选择、Native 描述符交接、私有目录创建、导入提交、日志导出。此报告不替代 0.1.5 真机验收。

## 1. 本次失败的性质

输入日志：`upload/ScarletNX-20261128T224806.txt`。

- **当前会话**为 0.1.4、构建 `56448ab`，在 `preflight.failed` 报 `task.open`、`errno=22 (Invalid argument)`；此阶段是预检读取 `/proc/self/task`，不是导入文件写入或编译输出写入。
- 同一导出文件还包含 **上一会话** `bb73065` 的 `REGISTER_SYNC_CORE` 失败。两段日志不可混为同一次启动，也不可把历史错误当作本次预检之后发生的错误。
- 目标 aarch64 HarmonyOS SDK 的 `<fcntl.h>` 最终采用架构专用 `bits/fcntl.h`：`O_DIRECTORY=040000`（`0x4000`），`O_DIRECT=0200000`（`0x10000`）。上一版预检后端硬编码的 `O_DIRECTORY_VALUE=00200000` 等于 `0x10000`，在手机目标架构实际代表 `O_DIRECT`。这与打开 proc 目录时报 `EINVAL` 一致。
- 这是移植代码的跨架构参数错误；不能要求用户重新授权或修改文件路径解决。目标 SDK 宏值及修复构建的独立验证由此次 ARM64 标志复核记录提供。
- 当前导出注明没有记录到日志 I/O 错误。这只描述已记录的本进程日志操作，不证明所有文件功能都已经在真机验证通过。

## 2. 官方规则与现有实现的对应

| 范围 | 官方规则与代码事实 | 审查结果 |
|---|---|---|
| 用户选择密钥、游戏 | Picker 在系统界面获得所选文件 URI；接口本身无需广泛文件权限。通过 `fileIo.open(uri, READ_ONLY)` 取得文件描述符，是官方示例流程。[1][2] | `EntryAbility.ets` 使用 UIAbility context、`DocumentViewPicker.select`、`fileIo.open`，之后传 `file.fd` 给 Native；没有把 URI 字符串直接交给 POSIX `open`。 |
| 元数据与描述符寿命 | 官方说明，API 22 之前 `stat` 接受路径或 fd，而不是任意文档 URI。[3] | 代码使用 `fileIo.stat(file.fd)`；Native 入队前用 `F_DUPFD_CLOEXEC` 复制 fd，工作完成后关闭副本；ArkTS 在异步 Promise 完成后的 `finally` 关闭自己的 File。 |
| 后续读取已导入文件 | Picker URI 的读写授权具有临时性；持久访问外部文件另有授权机制。[2] | 本项目当次打开所选文件并复制到自己的私有目录；以后使用私有副本，而不是保存 URI 后在游戏启动时重开。无需为这种复制导入流程添加外部 URI 永久授权。 |
| 私有目录 | 沙箱 `filesDir` 是应用可长期保存私有文件的目录，应用卸载时清理。沙箱路径由系统映射到物理路径，不应自行猜测物理路径。[4] | `native.configure(this.context.filesDir, '')` 传入系统给出的路径；`harmony_storage.c` 创建 `.scarletnx`、`dumps`、`recompiled`、`keys`、`tmp` 和 XDG 目录。HOME 指向 filesDir，TMPDIR/XDG 指向其私有子目录。 |
| 导入写入与提交 | 官方开放的系统调用表包含 `openat`、`renameat2`；NDK 文档也说明这些接口仍受实际沙箱路径限制。[5][6] | `harmony_import.c` 使用私有目录 fd、`mkdirat`、独占暂存文件、短写/EINTR 处理、`fsync`、同目录 `renameat2(..., RENAME_NOREPLACE)` 提交。重名换名；失败不退化为可能覆盖已有文件的普通 rename，也没有使用 hard link 完成提交。 |
| 日志导出 | Picker 支持选择保存位置；返回 URI 仍应通过 FileIO 打开。[1] | `Index.ets` 使用 `DocumentViewPicker.save`、`fileIo.open(uri, WRITE_ONLY)`，把 fd 交给 Native。Native 复制 fd、检查导出目标与日志源不是同一文件，再截断/写入，并检查写入和同步错误。没有自行拼接公共目录路径写出。 |
| 目录打开标志 | 公共 `<fcntl.h>` 需按目标 ABI 解析；不能从宿主架构或通用内核头抄数值。 | `harmony.c`、`harmony_import.c`、`harmony_storage.c`、`harmony_log.c` 的目录访问使用 SDK `O_DIRECTORY`、`O_NOFOLLOW`、`O_CLOEXEC` 等宏；未发现它们复用预检后端的错误硬编码目录标志。 |
| `/proc` 读取 | 华为官方线程问题排查文档示例允许应用代码读取 `/proc/self/status`。这不能推导成所有设备对全部 proc 路径都开放。[7] | 本次失败的具体操作是 task 目录打开。必须先修复错误标志；不能仅因路径在 `/proc` 下就认定为文件授权问题。 |

相关实现路径（相对于 `ScarletNX/`）：

- `dist/harmony/entry/src/main/ets/entryability/EntryAbility.ets`
- `dist/harmony/entry/src/main/ets/pages/Index.ets`
- `dist/harmony/entry/src/main/module.json5`
- `src/gui/harmony.c`
- `src/gui/harmony_import.c`
- `src/gui/harmony_storage.c`
- `src/gui/harmony_log.c`
- `src/common/cpu/recompiler/loader/code_publish_ohos.c`

## 3. 权限诊断与证据边界

鸿蒙确实具有沙箱与安全策略。官方 NDK 文档将 SELinux、沙箱、Capabilities 分别列出，并指出 `EACCES`、`ENOENT`、`EPERM` 可以帮助识别相应问题；这些是排查线索，不是所有同类错误的充分判据。[6] 本次实际收到的是 `EINVAL`，且有目标架构标志错配的直接证据，因此不新增存储权限、不更改用户配置、不扩大公共目录访问范围。

本报告确认的是：现有被审查链路采用了正确的 URI→FileIO→fd 导入、私有 filesDir 存储和保存选择器导出方式；没有在这些模块中发现同类目录标志硬编码。源码审查、目标 SDK 预处理和宿主测试能分别验证设计、ABI 常量及逻辑，**不能声称已替用户手机验证所有 provider、所有文件大小、所有游戏运行与存档路径**。系统调用列在官方开放表内，也不等于任意路径上的调用都必然获准。

0.1.5 的后续真机检查应看当前会话：预检是否越过 `task.open`，接着是否完成其同步步骤并进入运行阶段。导入和日志导出若另有失败，应保留具体操作、errno 与对应当前会话阶段进行判断。

## 4. 官方来源

1. 华为《@ohos.file.picker（选择器）》：系统选择/保存界面、接口无需申请权限、URI 返回值及 UIAbility 调用要求。  
   https://developer.huawei.com/consumer/cn/doc/harmonyos-references/js-apis-file-picker/
2. 华为《选择用户文件》：临时授权、持久授权区别、返回后用 URI 调用 `fileIo.openSync(..., READ_ONLY)` 获取 fd。  
   https://developer.huawei.com/consumer/cn/doc/harmonyOS-guides/select-user-file/
3. 华为 Core File Kit FAQ：Picker URI 与 `openSync`、fd，以及 API 22 以前 `statSync` 参数区别。  
   https://developer.huawei.com/consumer/cn/doc/harmonyOS-faqs/core-file-kit-faq-0007/
4. 华为《应用沙箱目录》：filesDir 用途、生命周期、沙箱与物理路径映射。  
   https://developer.huawei.com/consumer/cn/doc/harmonyos-Guides/app-sandbox-directory/
5. 华为《seccomp 开放系统调用》：`openat` 和 `renameat2` 的开放条目。  
   https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/seccomp-symbol/
6. 华为《受权限影响的 NDK libc 接口指导》：SELinux、沙箱与 Capabilities 影响及错误码排查；`open/openat/rename/renameat/renameat2` 在沙箱影响表内。  
   https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/guidance-on-ndk-libc-interfaces-affected-by-permissions/
7. 华为线程泄漏稳定性文档：应用代码读取 `/proc/self/status` 获取 Threads。  
   https://developer.huawei.com/consumer/cn/doc/doccenter-app-quality/bpta-stability-threadleak-fault-mode-overreview/
