# ScarletNX 鸿蒙移植版 0.1.5：预检失败诊断与修复说明

版本：0.1.5。原生构建与 HAP 打包验证已完成；本轮未在手机上执行。

| 发布信息 | 内容 |
|---|---|
| 实际 native 代码提交 | `4919e58a39abb2ab793b5ca2a9035752af1b35cf` |
| HAP 文件名 | `ScarletNX-Harmony-0.1.5-arm64-unsigned.hap` |
| HAP SHA-256 | `60f25de1e4473aeeb5c589c69711a0bb0806244c704110be8a92ac84e4000230` |

## 这次修复了什么

**本次已查明并修复上一版预检代码使用了错误架构的文件打开标志。** 0.1.4 在手机上打开 `/proc/self/task` 时，将 ARM64 的直接 I/O 标志误当作目录标志。这是移植实现错误，不需要用户重新选择密钥、调整游戏路径或增加存储授权来解决。

0.1.5 改为使用目标 HarmonyOS SDK 的公开宏，补充能够检查目标参数的回归测试，并在日志中记录实际文件打开参数。该修复解决的是已证明的预检参数错误；本轮没有在用户手机上执行 0.1.5，不能据此宣布游戏已经能够进入画面。

## 1. 当前日志说明了什么

最新导出中的当前会话来自 0.1.4，启动停在 `preflight.failed`，具体操作为 `task.open`，错误为 **`errno=22 / EINVAL / Invalid argument`**。当时仍在准备代码执行前的线程同步，尚未完成后续可执行内存验证，也未进入本次游戏运行。

导出文件同时保留上一会话日志。其中 `REGISTER_SYNC_CORE` 失败属于上一会话，不能与当前 `task.open` 失败拼成同一次启动过程。本说明只记录诊断结论和必要错误字段，不附原始用户日志、游戏内容或密钥。

`EINVAL` 表示参数不符合该调用要求。虽然鸿蒙确有文件访问规则，但仅凭这个错误不能推断为文件权限不足；本次还有目标 SDK 和实际生产代码的直接证据。

## 2. 为什么同一个数字在电脑和手机上含义不同

预检通过 `openat` 只读打开线程目录。它原本需要组合 `O_RDONLY | O_CLOEXEC | O_DIRECTORY`。上一版将部分宏替换为手写数字，遗漏了架构差异。

| 项目 | x86-64 Linux 宿主 | HarmonyOS ARM64 目标 |
|---|---:|---:|
| `O_RDONLY` | `0x0` | `0x0` |
| `O_CLOEXEC` | `0x80000` | `0x80000` |
| `O_DIRECTORY`，按目录打开 | `0x10000` | `0x4000` |
| `O_DIRECT`，直接 I/O | `0x4000` | `0x10000` |
| 正确的目录打开组合 | `0x90000` | `0x84000` |

旧代码传入 **`0x90000`**。它在 x86-64 上恰好是正确目录参数，在 ARM64 手机上却包含 `O_DIRECT`，缺少 `O_DIRECTORY`。修复后传入 **`0x84000`**，状态文件的只读打开仍为 `0x80000`。

这些值来自真实 HarmonyOS ARM64 SDK 的 `<fcntl.h>` 及其架构专用 `bits/fcntl.h`。独立审查还用该 SDK 编译了旧、新两份实际生产翻译单元，检查目标 LLVM IR 中 `openat` 的实参，分别确认 `0x90000` 和 `0x84000`，而非仅验证一个孤立的常量示例。OpenHarmony 的公开 musl 源码也采用对应的 ARM64 定义。[1]

公开 Linux 内核实现对不支持直接 I/O 的文件对象会因 `O_DIRECT` 返回 `EINVAL`，与此次现象相符。[2] 这是公开参考实现及宿主语义的佐证；本轮没有直接检查手机上的 HongMeng 内核实现。

## 3. 鸿蒙的文件导入和写入应当怎样做

鸿蒙区分应用自己的沙箱文件和用户选择的外部文件。应用私有工作目录应从系统 context 获取；外部文档则通过系统选择器取得授权，再用 FileIO 打开返回的 URI。Picker 接口本身无需申请广泛的存储权限。[3][4][5]

这次按实际实现复核了以下链路：

| 功能 | 当前实现与规则对应 |
|---|---|
| 导入 `prod.keys`、游戏容器 | `DocumentViewPicker.select` 返回 URI；`fileIo.open(uri, READ_ONLY)` 得到 fd；Native 接收 fd，不把 URI 当作普通 POSIX 路径。 |
| 文件大小与异步读取 | ArkTS 对 fd 调用 `stat`；Native 入队前复制 fd，工作完成后关闭自己的副本；ArkTS 在 Promise 完成后的 `finally` 关闭自己的 File。使用 fd 也避开旧 API 版本不接受文档 URI 的 `stat` 参数差异。[6] |
| 保存导入文件 | 从 `context.filesDir` 创建 `.scarletnx` 私有工作目录；导入时复制文件，后续读取私有副本。Picker URI 是临时授权，因此这种流程不会依赖以后重新打开旧 URI。[4][5] |
| 完整写入后提交 | 在目标私有目录内创建独占暂存文件，处理短写和中断；完成同步后用同目录 `renameat2(..., RENAME_NOREPLACE)` 提交；重名时换名，不覆盖已有文件，也不以 hard link 提交。 |
| 运行所需工作目录 | `HOME` 指向系统提供的 filesDir；`TMPDIR` 和 XDG 目录指向应用私有子目录。初始化时检查创建和打开结果。 |
| 导出日志 | 保存 Picker 返回目标 URI，经 `fileIo.open(uri, WRITE_ONLY)` 得到 fd，再由 Native 写出；写入前检查导出目标不是日志源本身，保留写入和同步错误。 |
| 目录访问标志 | 被审查的导入、私有存储和日志模块均使用目标 SDK 的 `O_DIRECTORY`、`O_NOFOLLOW`、`O_CLOEXEC` 等宏，未发现它们复用这次预检中的错误数字。 |

官方系统调用开放表包含 `openat`、`renameat2`，同时 NDK 文档明确这些接口仍可能受沙箱路径限制。[7][8] 因此“接口存在”不能解释为“任意公共路径都能写”。本项目已按所选文档 fd 和自己的私有目录工作，没有必要为当前错误扩大访问范围。

官方文档也以应用代码读取 `/proc/self/status` 为获取线程数量的方法。[9] 这支持按具体调用和错误码分析 proc 访问，不能扩展成所有设备上的所有 proc 路径均已获准。本次首先修复已确认错误的打开参数。

本次审查范围为 `EntryAbility.ets`、`Index.ets`、`harmony.c`、`harmony_import.c`、`harmony_storage.c`、`harmony_log.c` 及预检文件访问点；不据此宣称所有游戏、所有外部文件 provider 和所有存档行为都已通过真机验证。

## 4. 上一版测试为什么没有发现，以及这次怎样补上

之前的相关运行测试在 x86-64 Linux 上执行。旧字面量在宿主上恰好具有正确的目录语义，直接交给宿主内核能够成功打开目录，所以测试没有暴露 ARM64 参数错配。目标交叉编译本身也不会因为一个合法整数具有错误业务含义而报错。

这是验证覆盖缺口。本轮增加了从真实目标 SDK 提取参数、先检查目标参数再转成宿主参数的回归测试。适配层严格检查 `openat` 的目录 fd、路径、flags 和 mode；遇到旧错误参数直接拒绝，不会先“修正”参数而掩盖问题。

| 验证 | 本轮结果 | 能证明什么 |
|---|---|---|
| 真实 ARM64 SDK 预处理与布局编译 | 通过 | 取得真实目标文件宏，并检查相关目标布局；不依赖宿主宏猜测。 |
| 实际生产目标代码检查 | 通过 | 修复后的线程目录参数为 `0x84000`，状态文件参数为 `0x80000`。 |
| 旧版负基线 | 按预期失败 | 使用未修改的旧版后端时，新测试捕获 `0x90000` 与应有 `0x84000` 不符，并得到 `task.open / EINVAL`；证明测试可以抓住本次回归。 |
| 修复后目标参数回归 | **23 / 23 场景、578 项检查通过** | 在目标参数检查与宿主实际线程、信号、futex、proc 环境下验证正常与故障处理。 |

23 个场景包括正常同步、预检、线程阻塞与变化、目录打开拒绝、目录枚举和状态读取失败/中断、线程数量异常、信号发送与处理冲突、同步等待/唤醒错误、后端能力选择以及执行探针失败处理。故障注入场景的“通过”表示程序按预期拒绝或恢复，不表示注入的错误操作被强行放行。

普通宿主回归也已重跑，23 个场景、555 项检查通过。两套回归使用 ASan/UBSan；LSan 因容器跟踪限制关闭，不宣称泄漏检查通过。宿主实际执行的是 x86-64 测试代码，ARM64 指令屏障在宿主测试中使用替代实现；因此 **23 / 23 不是 ARM64 游戏执行或 HongMeng 真机权限通过的证明**。

可溯源的本轮结果位于：

- `verification/file-abi-tests-0.1.5.json`：目标参数、旧版负基线、23 个场景结果与验证范围。
- `verification/file-abi-independent-0.1.5.md`：真实生产目标编译及独立审查。
- `verification/file-rules-review-0.1.5.md`：文件访问规则和实现对照。

## 5. 新日志增加了什么

0.1.5 将在代码发布预检日志中打印实际目录和状态文件参数，以及 `O_DIRECTORY`、`O_DIRECT` 的目标值。按已编译的 ARM64 代码，预期关键字段为：

```text
task_open_flags=0x84000
status_open_flags=0x80000
O_DIRECTORY=0x4000
O_DIRECT=0x10000
```

这些是修复构建的预期值，并非已经取得的 0.1.5 手机运行日志。若打开文件仍失败，错误说明将同时保留具体操作、内部 proc 路径、打开标志和 errno，便于区分参数错误、访问拒绝与文件不存在。新增路径只来自内部 proc 查询，不记录所选文件 URI 或密钥内容。

## 6. 手机上的下一步验证

使用原设备签名配置重新签名本次 unsigned HAP，覆盖更新同包名的 0.1.5，保留应用数据后，从游戏库再次启动已有游戏即可。此次修复不要求重新导入已成功保存的密钥和游戏，也不要求用户改动工作目录。

需要确认的是当前会话能否越过 `task.open`，接着完成预检并进入游戏运行阶段。若仍失败，继续导出日志，依据新的阶段、路径、flags 和 errno 定位后续问题。构建成功、导入成功、预检通过和游戏真正进入画面是不同结果；本说明仅对本轮已验证的范围负责。

## 最终构建与包内核验

原生完整构建与 `assembleHap` 均退出 0，HAP 的 34 个任务全部执行。已核对三份 ARM64 ELF 的目标 SDK 依赖和段权限、strip 后所有加载 section、clean commit 标记、ArkTS 日志导出入口、ZIP CRC 及 35 份许可证。HAP 大小为 **74,516,626 字节**。详细结果见 `verification/launch-release-0.1.5.json`。

构建日志保留 `entry` SemVer 警告（实际版本字段为 `0.1.5`）及无 `signingConfig` 警告；产物明确为 unsigned。本轮没有签名安装或手机实测。

## 官方和一手来源

[1] OpenHarmony musl，AArch64 的 `fcntl` 定义：  
https://github.com/openharmony/third_party_musl/blob/master/arch/aarch64/bits/fcntl.h

[2] Linux 内核文件打开实现，直接 I/O 支持检查：  
https://github.com/torvalds/linux/blob/master/fs/open.c

[3] 华为《@ohos.file.picker（选择器）》：  
https://developer.huawei.com/consumer/cn/doc/harmonyos-references/js-apis-file-picker/

[4] 华为《选择用户文件》：临时 URI 授权及用 FileIO 打开：  
https://developer.huawei.com/consumer/cn/doc/harmonyOS-guides/select-user-file/

[5] 华为《应用沙箱目录》：filesDir 用途、生命周期和路径映射：  
https://developer.huawei.com/consumer/cn/doc/harmonyos-Guides/app-sandbox-directory/

[6] 华为 Core File Kit FAQ：Picker URI、fd 与 stat 版本差异：  
https://developer.huawei.com/consumer/cn/doc/harmonyOS-faqs/core-file-kit-faq-0007/

[7] 华为 seccomp 开放系统调用列表：  
https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/seccomp-symbol/

[8] 华为《受权限影响的 NDK libc 接口指导》：  
https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/guidance-on-ndk-libc-interfaces-affected-by-permissions/

[9] 华为线程泄漏稳定性文档：在应用代码中读取 `/proc/self/status`：  
https://developer.huawei.com/consumer/cn/doc/doccenter-app-quality/bpta-stability-threadleak-fault-mode-overreview/
