# ScarletNX 0.1.8 调查：匿名代码内存、EINVAL 与鸿蒙授权边界

核查日期：2026-11-29。范围：Huawei 官方开发文档、固定版本 OpenHarmony 源码，以及本次用户导出日志。此文为研究与诊断建议，不代表已在真机修复或验证游戏执行。

## 1. 结论

本次失败发生在匿名代码页从可写变为可执行的 `seal.mprotect`，早于代码发布同步。Huawei 官方文档明确说明：匿名内存执行策略拦截 `mprotect(..., PROT_EXEC)` 时，可以返回 `-1 / EINVAL`。因此，错误 22 **不能只解释为地址或长度有误**，也不能据此认定普通文件读写权限不足。[S1]

用户已说明其侧载环境具备 JIT 授权；本调查不否定该前提。仍需辨别其授权对应的代码内存路径、实际安装包签名/Profile、当前设备安全模式。历史 0.1.6 会话已越过 seal，当前 0.1.7 却在 seal 失败；现有证据不足以宣布“手机不支持 JIT”或“授权已经丢失”。

## 2. 本次日志能直接证明什么

输入：`upload/1795928273689_1_ScarletNX-20261129T045741.txt`。

SHA-256：`cd46cc393009b3b657e71fd84bedadd27c2d74b41bc5e8604d402ceee56e9bfd`。

| 项目 | 当前会话 | 同文件内的历史会话 |
| --- | --- | --- |
| 本地版本标识 | 0.1.7 / `f5f2da5` / PID 38398 | `ba3ecf3` / PID 10272，团队对应 0.1.6 |
| 失败点 | `seal.mprotect` | `code publish proc.deadline` |
| 错误 | `EINVAL` 22 | `ETIMEDOUT` 110 |
| 预检耗时 | 7.630 ms | 1007.666 ms |
| 内存后端 | `anonymous-wx`，`file_backed=0` | 同样标记为 `anonymous-wx` |
| 当前页参数 | 地址 `0x5abd7e9000`，长度 4096，`prot=0x5` | 未在本日志列出同等参数 |

日志导出头部显示页大小 4096、API 26、OpenHarmony-7.0.0.115、HUAWEI Mate XT 2。地址和长度均按该页大小对齐；`0x5` 对应本构建中的读与执行位。

结合团队已核对的探针控制流，历史会话到达发布同步意味着当次 seal 成功；发布同步尚未成功，因此不意味着探针机器码已经执行，更不意味着游戏成功运行。当前会话在 seal 失败，发布同步尚未进入。两次错误须分别处理。

`No recorded log I/O errors` 只说明日志系统未记录自身 I/O 错误，不能扩大解释为全部游戏文件操作都正确。

## 3. 官方规则及适用边界

### 3.1 EINVAL 也可能是执行策略拒绝

Huawei 的匿名执行管控变更文档将匿名 `mmap` 请求执行权限、及已分配匿名页通过 `mprotect` 增加执行权限，分别列为受管控操作。后者的记录错误为 `EINVAL`。[S1]

该文档证明鸿蒙存在这种错误语义；它不是本机内核审计记录，不能单独证明此次 22 必定由哪条策略触发。该变更说明属于产品历史文档，不应把它扩写为 API 26 所有授权例外的完整说明。

### 3.2 三项相关权限不能相互替代

| 权限 | 官方说明对应的用途 | 对当前后端的含义 |
| --- | --- | --- |
| `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` | 应用自带引擎申请可写、可执行匿名代码内存；公开发布申请设备范围列为 Tablet、PC/2in1 | 应核查此安装环境的实际授权；不能仅根据可安装推定已生效，也不能用公开发布设备范围否定用户已有的调试授权 |
| `ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY` | 系统 JS 引擎使用带 `MAP_FORT` 标识的匿名执行内存 | 不等同于普通 `MAP_ANONYMOUS` 的直接 RW→RX 授权 |
| `ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE` | 应用通过 JITFort 接口更新 Fort 内存，自带脚本引擎场景 | 权限名称存在不等于当前公开应用 SDK 已提供可直接替换此后端的完整接口 |

以上属于 `system_basic` / `system_grant` 体系，而非通过文件选择器或普通用户权限弹窗取得的文件访问能力。[S2] 不应把任意数字映射标志、内部 `prctl`、私有设备接口当作公开受支持修复。

### 3.3 签名和 Profile 必须对应实际安装包

官方受限权限流程包含 Profile 与包内权限声明；没有相应证书却在包内声明受限权限可导致安装失败。官方也明确提供调试阶段取得相关 ACL 的路径，因此“调试侧载”与“已获得某项权限”应按实际配置判断。[S3][S4]

应核对 0.1.6 与 0.1.7 **实际签名安装的**产物，而非只比较发送给用户的 unsigned HAP。最低限度记录包名/版本/native build、debug/release、目标 API、相关权限声明与 Profile 是否一致；无需导出私钥、完整证书、设备标识或密钥内容。

### 3.4 设备安全模式可能覆盖已有授权

Huawei Device Security Kit 文档说明，坚盾守护模式会禁止匿名执行权限。JSVM 指导进一步说明该模式的 JIT 限制也覆盖已获 ACL 的应用。[S5][S6]

公开只读查询接口为 `HMS_DSM_GetDeviceSecurityMode()`；声明在 `DeviceSecurityKit/device_security_mode.h`，库为 `libdevice_security_mode.z.so`。`DSM_NORMAL_MODE` 为 0，`DSM_SECURE_SHIELD_MODE` 为 1；官方接口页明确 Phone 从 5.0.1/API 13 支持，系统能力为 `SystemCapability.Security.SafetyDetect`。[S5][S7]

只有本地 SDK 确有对应头文件、库和接口时才应接入。官方兼容性指南以此接口为例，使用 `APIAVAILABLE(13,0,0)` 做兼容保护。[S13] 接口不可用、符号解析失败或返回未识别值必须记录为 unknown；不得默认为普通模式，也不得由查询失败推断未授权。其公开接口页未列需要申请的权限或独立 errno 失败协议，因此不要为了采样添加文档未要求的权限，也不能把调用前后任意 errno 当作此查询的返回错误。无需为了诊断修改设备模式；诊断不可用不应额外阻断原有预检。

### 3.5 API 26 的独立 bin 权限继承变更不能误用

ROM 7.0、targetSdkVersion 至少 26 的独立 `execve` bin 需要主动声明并签名其 KernelPermission；官方适配范围先要求应用确实拉起独立 bin，并明确指出手机无此场景时不涉及。[S8]

若 ScarletNX 当前是在 HAP 原进程加载原生 `.so` 并执行客体代码，该规则不能用来解释本次进程内 `mprotect` 失败。只有代码路径实际引入独立 bin 时才应另行核查。

## 4. 为什么不能继续按文件路径问题处理

Picker 授予的文件 URI 访问、应用 `filesDir` 沙箱文件、匿名代码页执行分别是不同的资源边界。官方文件文档支持通过 Picker 获取临时访问，或使用受支持方式取得持久访问；沙箱目录应从 Context 获取。[S9][S10]

当前失败操作既不打开游戏文件，也不向 `/data/storage/...` 写数据；记录显示 `file_backed=0`。因此重新选择 prod.keys、修改 dumps/recompiled 目录、增加普通文件权限或 `chmod`，没有针对当前失败点的证据基础。文件导入和原子写入方面已有修复仍应保留，但不能把其成功当作代码页执行授权证据。

## 5. OpenHarmony 源码可提供的旁证

固定提交 `c334b466f75c021b9564ebc1cc371b4ae0b64092` 的 XPM 实现，将内存保护检查和文件代码签名检查接入 mmap/mprotect 安全钩子；匿名执行与文件代码映射具有不同分支。[S11]

该固定版本对普通模式匿名执行还有暂时放行逻辑，对安全模式则有拒绝逻辑，返回码也不必与 Huawei 产品文档完全一致。这恰好表明：不能拿 OpenHarmony 开源分支直接推断 Mate XT 2 的 HongMeng 1.13 内核决策，更不能据此断定某个内部标志在该真机有效。源码在此仅说明执行权限不等于文件读写权限的结构性区别。

## 6. 最少需要补充的验证

1. **划清错误来源。** 日志区分本地 range 验证失败与实际 `mprotect` 返回失败；保留调用后第一时间的 errno、原始返回值、地址、长度、运行时页大小、调用位及阶段。不要让诊断文件读取覆盖原始 errno。
2. **确认映射属性。** 在当前探针页上只读记录匹配的映射区间与权限；记录读取 `/proc/self/maps` 是否成功。读取失败只影响诊断，不应改变启动判定。无需导出整个进程地址空间。
3. **记录生效环境。** 只读记录设备模式、相关权限的 runtime 查询结果、包版本、target API 与 native build。权限查询错误独立记录为 unknown。官方 `checkAccessTokenSync` 可核对应用的权限状态，但其结果不能替代实际代码页探测。[S12]
4. **一次受控比较。** 若本次诊断仍不能定因，用同一签名/Profile、同一设备模式及启动方式比较已知 0.1.6 与修订版探针结果。先比较 seal；仅 seal 成功后才判断 publication。无需重新导入或重新编译完整游戏来验证这个一页探针。

若 page 参数正确、映射确认为匿名 RW，而实际 `mprotect` 仍返回 22，可以如实显示“匿名代码页执行权限转换被拒绝；参数检查已通过，具体策略需结合设备状态确认”。不应直接显示“未开启文件权限”“编译错误”或“已确认缺少 JIT”。

## 7. 修复范围建议

当前有充分依据改进故障定位、只读环境采样和准确错误信息。没有足够证据要求切换私有 JIT 后端、绕过系统策略、修改签名声明来碰运气，或跳过 RX seal/publish 继续执行。

如果经核对确认安装包的授权配置与用户已有授权不一致，应使包声明与其有效 Profile 匹配，再验证同一探针。如果确认当前安全模式禁止所需路径，应保持明确的可导出失败状态，而不是崩溃或误报游戏编译失败。如果 seal 恢复成功，继续处理已有 publication 控制流问题；两个步骤都通过后才能宣称执行预检通过。

## 8. 一手资料

- **S1 — Huawei 匿名内存执行权限管控策略变更：** https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/changelogs-for-all-apps-b031/ 。可检索同内容入口：https://developer.huawei.com/consumer/cn/doc/doccenter-release-notes/changelogs-for-all-apps-b031/ 。明确包含匿名 `mprotect` 失败返回 `EINVAL` 的说明。
- **S2 — Huawei 受限开放权限：** https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/restricted-permissions/ 。核查三项代码内存/Fort 权限；英文设备范围：https://developer.huawei.com/consumer/en/doc/harmonyos-guides/restricted-permissions 。
- **S3 — Huawei 申请受限权限：** https://developer.huawei.com/consumer/cn/doc/harmonyOS-guides/declare-permissions-in-acl/ 。
- **S4 — Huawei 受限权限调试常见问题：** https://developer.huawei.com/consumer/cn/doc/harmonyOS-faqs/faqs-appgallery-78/ 。明确介绍调试 Profile 可提前取得相关受限权限。
- **S5 — Huawei 查询设备安全模式：** https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/devicesecurity-securitymode/ 。
- **S6 — Huawei JSVM JIT 权限指导：** https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/jsvm-apply-jit-profile/ 。
- **S7 — Huawei DeviceSecurityMode API：** https://developer.huawei.com/consumer/cn/doc/doccenter-capabilities/api/devicesecurity-capi-devicesecuritymode 。2026-08-29 更新的页面明确列出 Phone 支持范围。英文版本参考：https://developer.huawei.com/consumer/en/doc/harmonyos-references-V14/devicesecurity-capi-devicesecuritymode-V14/ 。
- **S8 — Huawei 7.0 权限策略变更：** https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/changelogs-for-all-apps-7001/ 。
- **S9 — Huawei 选择用户文件：** https://developer.huawei.com/consumer/cn/doc/harmonyOS-guides/select-user-file/ 。
- **S10 — Huawei 应用 Context 与沙箱路径：** https://developer.huawei.com/consumer/cn/doc/HarmonyOS-guides/application-context-stage/ 。
- **S11 — OpenHarmony 固定提交 XPM 检查源码：** https://github.com/openharmony/kernel_linux_common_modules/blob/c334b466f75c021b9564ebc1cc371b4ae0b64092/xpm/core/xpm_security_hooks.c 。
- **S12 — Huawei 权限状态查询 API：** https://developer.huawei.com/consumer/cn/doc/harmonyos-references/js-apis-abilityaccessctrl/ 。自有应用标识字段：https://developer.huawei.com/consumer/en/doc/harmonyos-references/js-apis-bundlemanager-applicationinfo/ 。
- **S13 — Huawei C API 兼容性：** https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/c-api-compatibility-warning/ 。使用 DeviceSecurityMode 查询作为 HarmonyOS 独有接口的兼容示例。

网页资料于本次调查检索；其发布申请规则、平台支持范围不能替代该手机的实际已签名 Profile 和运行时证据。本报告只引用与当前判断相关的事实，不要求用户提供 prod.keys、私钥或游戏原始内容。
