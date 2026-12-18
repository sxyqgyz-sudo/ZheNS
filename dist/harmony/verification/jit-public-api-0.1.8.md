# HarmonyOS API 26：Native JIT 公共接口与签名 DSO 路径核查

核查时间：2026-11-29。核查范围：Huawei 官方当前公开文档、OpenHarmony 官方公开源码，以及 NX2Harmony 固定提交。此报告只读分析，不修改启动器，不表示已在用户手机执行过测试。

## 1. 结论与当前日志的关系

**当前可证实的故障在 anonymous RW→RX 的 `mprotect` 阶段；不能把它当成文件读写失败，也不能用 JSVM JIT 授权来证明这一条 Native 内存路径必定可用。**

本地日志 `upload/1795928273689_1_ScarletNX-20261129T045741.txt` 当前会话记录：

```text
Application version: 0.1.7
page=4096
backend=anonymous-wx
operation=seal.mprotect
address=0x5abd7e9000, bytes=4096, prot=0x5, flags=0
errno=22 (Invalid argument)
```

该页地址对齐、长度为一页、目标权限为 READ|EXEC。Huawei 的匿名可执行内存策略变更文档明确把匿名页 `mprotect(PROT_EXEC)` 被限制时的返回描述为 `-1/EINVAL`。因此，`EINVAL` 在此平台**不能仅解释为开发者传入了未对齐地址**。这份文档与当前失败形态一致，但仅凭 errno 不能独立确认本次究竟由哪项授权、安全模式或内核策略引发。[S2]

同一导出文件的上一会话是 0.1.6：失败在约一秒后的 `proc.deadline`，并记录 Threads=49。结合既有预检调用顺序，这表明那一次已经经过 RW→RX 阶段；它仍不证明代码发布成功或执行成功。0.1.7 的 `QUERY mask=0x19; backend=signal-rendezvous` 是发布策略准备信息，不是已进入/完成发布的证据。

应保留这项历史差异并核对真实安装包/签名/会话状态；不应直接断言用户没有 JIT 授权，也不应断言某个版本修改了手机安全设置。

## 2. 三项名称相近的授权不等价

| 权限 | 官方描述的适用对象 | 对本项目的准确解释 |
|---|---|---|
| `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` | 自带 V8、LuaJIT 等引擎申请匿名可写可执行内存；公开申请设备范围为 PC/2in1、Tablet | 这是普通 Native 引擎匿名执行内存相关权限。公开市场申请范围不是对用户已有调试/侧载授权的逐机判决。 |
| `ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY` | 系统 JS 引擎申请带 MAP_FORT 标识的可执行匿名内存 | JSVM JIT Profile 指导使用这一项；不能把它视为任意 Native 缓冲区 RW→RX 的承诺。 |
| `ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE` | 自有脚本引擎调用 JITFort 接口更新 MAP_FORT 内容，起始 API 16 | 这一权限确实公开列出，不能说“没有自有引擎的 JITFort 权限”。但权限条目本身未给出应用 SDK 函数、头文件和内存发布合约。 |

以上均属于 system_grant 的受限权限。另有 `DISABLE_CODE_MEMORY_PROTECTION`，其语义是关闭应用代码运行时完整性保护，与创建新的匿名执行内存不同，不应作为试错权限加入。[S1]

JSVM 官方要求权限证书和声明一致；未获得相应证书却只增加 manifest 声明会导致安装失败。文档也要求适配坚盾守护模式：该模式可以禁用 JIT，即使应用已有对应 ACL。因此，下一轮诊断可只读记录安全模式及现有权限状态；不要自动修改系统设置，不要先加三种权限再期待其中一个起效。[S3]

## 3. 当前查到的公共 API 能做什么

### JSVM：有正式接口，但输入不是 ARM64 机器码

Huawei 的 `jsvm.h` 公共接口明确提供 `OH_JSVM_CompileScript`、`OH_JSVM_RunScript`、`OH_JSVM_CompileWasmModule`、`OH_JSVM_CompileWasmFunction` 等。Wasm 接口接受 WebAssembly 字节码，输出 JSVM 管理的对象，并可返回 `JSVM_JIT_MODE_EXPECTED`。[S4]

这是一条正式的 JS/Wasm 执行路径，但没有证据说明这些接口接受 ScarletNX 已生成的 ARM64 `.snxobj` 或任意指令数组。要通过 JSVM 运行现有游戏执行逻辑，需要新增受 JS/Wasm 语义约束的后端及运行时绑定，不能把当前 Native 输出换一个 API 参数就完成。

### Native JITFort：权限公开，实现源码公开，但本次未核实应用级 SDK 合约

OpenHarmony `security_code_signature@f41e32b1beca7913bd2c5d888a6ec74dfb5ffe20` 可查到：

- `JitCodeSigner`、`jit_buffer_integrity.h`、`jit_fort_helper.h` 位于 `interfaces/inner_api/jit_code_sign`。
- 仓库 `bundle.json` 把对应 `libjit_code_sign` 明确列为 `inner_kits`。
- 代码具有指令/数据签名、受控代码复制、JITFort 进入/退出和 CPU 特性检查，并非单一 `mprotect` 替代函数。[S5]

OpenHarmony Ark Runtime `edc5231fdbc81d0d7477d03347c0ea44408f6726` 的 `JitFort` 还涉及资源初始化、专用映射及其生命周期；`machine_code.cpp` 经 `CopyToJitCode` 复制代码。这说明内部实现包含一组配套协议。[S6]

**准确的核查结果是：在此次可获取的 Huawei 公共 API 文档及上述公开源码中，未核实到面向普通应用、可直接用于任意 Native 重编译代码的稳定“分配—写入/签名—发布”API 合约。** 这不是“证明平台绝无这种能力”，也不是“证明用户授权无效”。如果开发者授权渠道另有正式接口资料，应依据该资料的 SDK/header/链接库/支持设备/线程要求接入。

这里也没有依据把 OpenHarmony Linux 内部 ABI 当成当前手机 HongMeng Kernel 1.13.0 的 ABI。不能把内部源码中的 magic number 复制进项目、盲试自定义 mmap/prctl 标识，或以源码存在为由假定任意应用均可调用系统内部库。

本轮清理后，原 SDK 26.0.0.105 安装目录尚未恢复；本报告没有把“曾经审计过 SDK”冒充本次完整 SDK 二进制/头文件扫描。SDK 实际头文件扫描由主任务在恢复后补充。

## 4. API 26 的权限继承变更：避免误修

Huawei ROM 7.0/API 26 的新规则涉及应用通过 `execve` 拉起的 **bin 独立进程**：当 targetSdkVersion >=26 时，bin 不再自动继承应用的 KernelPermission，需要 bin 自身声明权限并纳入签名。官方适配步骤同时说明：不拉起独立 bin 的应用不涉及，且手机应用没有该 bin 场景。[S7]

因此，若 ScarletNX 预检运行于 HAP 原应用进程中的 native pthread，这份规则不能作为“线程没继承权限”的证据。给普通 `.so` 盲加 bin 权限段也不是针对性修复。应先记录并确认真实进程/线程身份、targetSdk 和签名产物，而不是由版本号猜测继承故障。

普通匿名内存授权是否已对本次进程有效，不能仅由 manifest 中出现了字符串证明；有效 Profile、安装时权限结果、安全模式和真实内存操作结果属于不同证据层。已有公开权限查询的结果适合记录为诊断，不应替代实际预检，也不应单凭查询失败阻断原本可运行的调试环境。

### 4.1 补充核查：当前 manifest 确实缺少声明，但调试签名并非不支持此权限

源码恢复后，已实际读取 `ScarletNX/dist/harmony/entry/src/main/module.json5`：`requestPermissions` 是空数组。对于依赖正式 ACL 授权的 anonymous Native JIT 产品，这是明确的配置缺口。官方流程同时要求 Profile 覆盖权限与软件包声明权限；只在 Profile 获准不替代模块的使用声明。[S11]

**不能把“声明受限权限”写成“普通 debug 必然安装失败”。** 当前 DevEco 自动签名文档已将 `ALLOW_WRITABLE_CODE_MEMORY` 列为从 DevEco 5.0.3 Release 起支持的 ACL 项；未关联注册应用的调试自动签名流程允许在 module.json5 添加支持的 ACL，并由工具申请对应 Profile。当前文档还说明调试签名时不会强制校验所加 ACL，而上架会审核使用场景。此处是调试流程描述，不等于任意手机/固件会允许任意执行映射。[S12]

准确的失败边界是：**仅改 manifest，却复用不含所需 ACL 的旧 Profile**，会产生权限/签名不匹配风险，官方 ACL 文档说明可能安装失败；签名文件中支持哪些权限应看实际 Profile。不能仅凭导出日志推断用户的重签工具做了哪些改动。[S11][S13]

工程选择：正式 anonymous JIT 构建应显式声明 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`，并配套包含该 ACL 的调试签名；如果暂不改变现有安装条件，可另交付只读诊断构建或明确命名的 JIT ACL 构建变体。无声明诊断包不应被描述为已完成 Native JIT 授权配置。不要同时加另外两项 Fort 权限，当前后端并未使用对应协议。

空数组在两个版本中都可能存在，因此它仍不足以单独解释为何 0.1.6 一次通过 seal、0.1.7 本次失败。必须把“正式配置缺口”与“本次回归的已证实根因”分开。

只读诊断可用当前公共 API：

- `getBundleInfoForSelfSync(GET_BUNDLE_INFO_WITH_APPLICATION | GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION)` 获取自己应用信息和声明列表。
- `appInfo.accessTokenId` 配 `checkAccessTokenSync` 查询相应权限，分别记录 granted/denied/unknown。异常记录 code，不把异常当成确定 denied。
- `reqPermissionDetails` 与 `permissionGrantStates` 同下标，可用于记录已声明项的状态。

这些查询不需要为被查询的每一个权限增加 manifest 申请；不要用 `requestPermissionsFromUser` 请求 system_grant 内核权限。查询状态不是对匿名 RX 操作的全量政策判定。[S14]

## 5. NX2Harmony：当前可直接参考的 Native 分发路径

核对提交 `kongmuqiu/NX2Harmony@33837ad8cb2c68c9b079c8e768b97ed043889787` 后，OHOS 分支的实际链路是：

1. PC 侧完成固定游戏版本的重写和指令补丁。
2. `build_ohos.py` 生成带确定布局的 `libtotk_guest.so`，并生成运行时 `libtotk_ohos.so`。
3. `build_hap.ps1` 将两个库放入 HAP 的 `libs/arm64-v8a`，使用开发者签名配置生成 signed HAP。
4. OHOS loader 使用 `dlopen` / `dlsym` 加载 guest 库模块表，校验布局和摘要，直接以已安装 DSO 的映射为 guest 模块。
5. `CODE_PATCHED_AT_BUILD=1` 下，运行期代码补丁函数检查预制指令是否正确，而不改写 text。[S8][S9][S10]

这条路径的关键是 **可执行内容在构建/签名时已固定，运行期可变内容留在数据区**。它能避免把“手机先导入任意新游戏，再把新机器码所在匿名页提升为 RX”作为每次启动的必经步骤。

对 ScarletNX 的可实施下一步：先以无游戏资产、正常构建的一个微小 guest DSO 验证 HAP 打包、签名、`dlopen`、函数调用返回值及日志。该测试只证明签名 DSO 的安装加载路径，不证明完整游戏可运行。随后如要做真正的 AOT 后端，必须设计 `.snxobj` 到 ELF 的转换、运行时导入/重定位、host 调用 ABI、分支距离和跳板、动态 NRO、未知代码路径和每游戏版本元数据校验。

现有 `.snxobj` 不是只需改名即可成为系统 ELF 动态库。已经“编译成功”的游戏也可能仍依赖运行期生成或回填代码。NX2Harmony 的固定版本支持范围不能外推到 Clubhouse Games: 51 Worldwide Classics；本报告没有声称它能编译任意 Switch 游戏，也没有把作者实测描述当作本项目实测。

## 6. 对 0.1.8 的工程建议

- 保持当前错误阶段与 errno 精确可见，继续避免启动失败时退出整个应用。
- 补充分开的只读诊断：已有权限查询、安全模式查询、HAP/Native 构建标识、实际 targetSdk、所选后端；保存返回值和错误码，未知就记录未知。
- 对当前 anonymous 后端，在实际内存操作失败后立即停止该次启动，不继续 signal rendezvous，不尝试执行失败页。
- 不把 `mprotect` EINVAL 换成通用“文件无权限”；用户不需要再次选择密钥、修改游戏目录或执行 chmod 来处理这一阶段。
- 把支持正常签名 DSO 的微型用例作为独立验证，不自动假装它是完整游戏启动替代后端。
- 如获得官方自有引擎 JITFort 接口资料，再明确适配它的初始化、写入域、签名和发布约定；目前不要投放硬编码私有 ABI 的试验性安装包并宣称已修复。

## 来源

[S1] Huawei，受限开放权限，当前条目同时包含三种代码内存权限及适用范围：
https://developer.huawei.com/consumer/cn/doc/doccenter-capabilities/restricted-permissions/

[S2] Huawei，针对所有应用的变更，匿名内存执行权限管控策略变更（明确 mprotect 返回 EINVAL）：
https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/changelogs-for-all-apps-b031/

[S3] Huawei，JSVM-API 申请 JIT 权限指导：
https://developer.huawei.com/consumer/cn/doc/harmonyos-Guides/jsvm-apply-jit-profile/

[S4] Huawei，jsvm.h 公共 API 参考：
https://developer.huawei.com/consumer/cn/doc/harmonyOS-references/capi-jsvm-h/

[S5] OpenHarmony，security_code_signature 固定提交：
https://github.com/openharmony/security_code_signature/blob/f41e32b1beca7913bd2c5d888a6ec74dfb5ffe20/bundle.json
https://github.com/openharmony/security_code_signature/blob/f41e32b1beca7913bd2c5d888a6ec74dfb5ffe20/interfaces/inner_api/jit_code_sign/include/jit_buffer_integrity.h
https://github.com/openharmony/security_code_signature/blob/f41e32b1beca7913bd2c5d888a6ec74dfb5ffe20/interfaces/inner_api/jit_code_sign/include/jit_fort_helper.h

[S6] OpenHarmony，Ark Runtime 固定提交：
https://github.com/openharmony/arkcompiler_ets_runtime/blob/edc5231fdbc81d0d7477d03347c0ea44408f6726/ecmascript/mem/jit_fort.cpp
https://github.com/openharmony/arkcompiler_ets_runtime/blob/edc5231fdbc81d0d7477d03347c0ea44408f6726/ecmascript/mem/machine_code.cpp

[S7] Huawei，7.0 针对所有应用的变更，权限策略变更说明：
https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/changelogs-for-all-apps-7001/

[S8] NX2Harmony，PC 构建脚本：
https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/build_ohos.py
https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/build_hap.ps1

[S9] NX2Harmony，OHOS loader：
https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/overlay/runtime/loader.c

[S10] NX2Harmony，构建期代码补丁与运行期校验：
https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/overlay/runtime/game_patches.c

[S11] Huawei，管理 ACL 权限：Profile 覆盖声明权限，修改 ACL 后更新 Profile：
https://developer.huawei.com/consumer/cn/doc/App/agc-help-apply-acl-0000002394212138/

[S12] Huawei，自动签名：未关联注册应用流程、自动签名支持的 ACL 清单：
https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ide-signing-auto

[S13] Huawei，ACL 与 Profile 配置 FAQ（无对应证书却声明受限权限会安装失败）：
https://developer.huawei.com/consumer/cn/doc/harmonyOS-faqs/faqs-appgallery-25/

[S14] Huawei，公共自应用包信息/授权状态查询：
https://developer.huawei.com/consumer/en/doc/doccenter-references/api/js-apis-abilityaccessctrl/
https://developer.huawei.com/consumer/en/doc/doccenter-references/api/js-apis-bundlemanager/
https://developer.huawei.com/consumer/en/doc/doccenter-references/api/js-apis-bundlemanager-bundleinfo

可供主回复重新 open/find 后引用的本轮网页 refs：`turn622831373view0`、`turn622831373view2`（权限）；`turn888707885search0`（EINVAL）；`turn288400412view0`（JSVM Profile）；`turn288400412view2`（JSVM API）；`turn888707885search3`（API26 bin 权限继承）。

补充 refs：`turn150248090view0`（自动签名支持 WRITABLE_CODE）；`turn150248090view3`（ACL 和声明流程）；`turn429237722search4`（安装失败与 Profile FAQ）；`turn813931797view0`、`turn813931797view1`、`turn813931797view2`（只读查询 API）。
