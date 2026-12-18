# 0.1.8 公开执行权限状态双时点采样

日期：2026-11-29。最小诊断模块已经实现并通过 host mocks；父任务负责启动/导出集成。没有 Harmony SDK 编译结果，没有真实手机执行结果。

## 目标与事实边界

恢复 0.1.7 的 `dist/harmony/entry/src/main/module.json5` 中 `requestPermissions` 是空数组。旧导出没有实际安装应用的权限声明或 AccessToken 状态，因此“源码未声明”还不能直接等同于用户最终安装状态，更不能直接等同于其侧载授权不存在。

只读采样记录两个独立问题：实际安装应用是否声明了指定权限，以及自身 token 在该时点对此命名权限的检查结果。模块不修改 manifest，不触发申请，不根据结果阻止启动。

三项准确观测名均有 `kernel` 前缀：

| 输出简称 | 实际公开权限名 |
| --- | --- |
| WC | `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` |
| FORT | `ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY` |
| JITFORT | `ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE` |

三个权限不是同义词。JITFORT 的查询结果也不能使非公开 JITFort 接口变成 SDK 公共可用接口。它们的官方场景与支持设备范围需在选择具体执行后端时另行核实。[官方受限权限表](https://developer.huawei.com/consumer/en/doc/doccenter-capabilities/restricted-permissions/)

## 1. 实际模块与集成点

新增文件：`dist/harmony/entry/src/main/ets/diagnostics/ExecutionPolicy.ets`。

唯一导出契约：

```typescript
export function collectExecutionPolicy(): string
```

返回单行、纯 ASCII、最长 600 characters，也就是最长 600 UTF-8 bytes。正常示例约 300–400 bytes；host mocks 中实际最长 404 bytes。它自身不保存状态，让调用方区分 startup 与 export 快照。

| 集成文件（由父任务处理） | 位置与行为 |
| --- | --- |
| `.../entryability/EntryAbility.ets` | onCreate 现有版本读取后、native.configure 前，独立获取启动快照存 AppStorage |
| `.../pages/Index.ets` | 导出 header 保留原启动快照；在真正导出前新调用 collector，标记为 export；不得覆盖 startup |

原有 SDL 五参数对象提供、生命周期替换、文件选择器与 native.configure 无需改变。诊断故障只产生 unknown/query-code，不能写为 scarletStartupError，不能使游戏原本可走的启动流程更早被拒绝。

## 2. 实际查询与错误隔离

模块使用 `@kit.AbilityKit` 的 `bundleManager`、`abilityAccessCtrl` 和 `Permissions`，对三组自身 BundleInfo 查询分别捕获异常：

1. `GET_BUNDLE_INFO_WITH_APPLICATION`：读取自身 token 供后续 API 使用，读取 targetVersion、appInfo.debug、appInfo.appProvisionType。token 只在内存中使用，不导出。非法或非正 token 不发起权限检查，状态维持 unknown。
2. `GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION`：从 reqPermissionDetails 精确匹配三个完整权限名。它失败不阻止 token 查询。完整空数组表示 declared=no；缺少数组、异常、无效记录或超出有界扫描范围时，未匹配项保持 unknown。
3. `GET_BUNDLE_INFO_WITH_SIGNATURE_INFO`：可选读取 signatureInfo.fingerprint。此调用失败不影响前两组结果。只接受完整 64 位十六进制，或完整的冒号分隔 SHA-256 并归一化；其余值为 unknown，绝不输出证书正文、appId 或其他替代标识。

随后对同一个有效自身 token，用 `checkAccessTokenSync` 分别检查三个名称；每一项独立捕获异常。模块仅使用 `abilityAccessCtrl.GrantStatus` 的 PERMISSION_GRANTED / PERMISSION_DENIED，输出 granted(0) / denied(-1)。未知原值为 unknown(raw=数值)，异常为 unknown(code=数值或unknown)。**它完全不读取 permissionGrantStates，因此不会把 BundleInfo.PermissionGrantState 与 AtManager.GrantStatus 的不同数值编码混用。**

应用元数据只输出 target 的安全整数、debug=yes/no/unknown、provision=debug/release/unknown。错误只输出受限数值 code，不输出 message、路径或错误对象。模块输出 scope=public-only、profile=not-inspected、security-mode=not-collected。

自身查询和同步 AccessToken 检查均有公开 API 文档；ApplicationInfo 公开了 debug 与 appProvisionType。模块没有因为查询权限而加入被查询权限声明，也没有 requestPermissionsFromUser 调用。[自身 BundleInfo 查询](https://developer.huawei.com/consumer/en/doc/harmonyos-references/js-apis-bundlemanager/)、[AccessToken 检查](https://developer.huawei.com/consumer/en/doc/doccenter-references/api/js-apis-abilityaccessctrl/)、[ApplicationInfo 字段](https://developer.huawei.com/consumer/en/doc/harmonyos-references/js-apis-bundlemanager-applicationinfo/)

## 3. 启动与导出时间语义

调用方应给启动记录初始化 not_sampled，然后在 onCreate 独立 try 中取样并保存。读取失败仍应继续配置 native。启动快照属于当前进程，不复用上个进程值。

导出时在用户选定目标之后、调用 native.exportLogs 前重新取样，标注 export。若新查询失败，保留 startup 的原始文本，同时记录 export 的 unknown，不能复用旧值冒充新查询成功。collector 的 host 测试证实它每次调用都会重新查询，没有缓存首次状态。

两个时点不是 mprotect 失败瞬间的原子快照。即使启动与导出结果一致，也只能作为旁证；需要严格时点归因时，应另行关联原生预检日志和取样时点。当前模块没有 SecurityMode C bridge，因此明确记录 not-collected，而不是假装处于普通模式。

## 4. Header 预算与输出边界

现有 `src/gui/harmony.c::export_logs` 的 NAPI 字符串缓冲区为 4096 bytes，校验要求编码后长度严格小于它，所以 ArkTS 参数的有效上限为 **4095 UTF-8 bytes**。

模块每次返回纯 ASCII、最多 600 bytes。两次快照至多 1200 bytes，启动/导出标签和换行必须另计。父任务集成应将这两段放在 header 首部，并用实际 UTF-8 预算裁剪后面的自由文本。没有必要扩大 native 缓冲区，也不要仅对整个 header 末尾 slice 后碰运气保留关键状态。

模块自身不输出用户可控自由文本。元数据分别白名单化；权限、状态、字段名全部是 ASCII 常量。最终仍检查长度和字符范围，异常扩展不会返回超长字符串，而返回清楚的 diagnostic-format unknown。现有测试所覆盖的最大安全整数、多个错误码、恶意长 metadata 和异常字符串都没有使结果超限或泄漏未请求信息。

调用方还需对设备型号、系统版本、导入摘要、startupError 等各自限制，并按 UTF-8 字节检查全部拼接结果。此前“1000 UTF-16 units”旧裁剪不能无条件沿用到新增两段之后。

## 5. 与 Profile、权限声明、实际执行的区分

| 字段/事实 | 能说明什么 | 不能说明什么 |
| --- | --- | --- |
| 源码 requestPermissions=[] | 源工程未声明这些名称 | 用户最终安装路径不存在额外能力 |
| BundleInfo declared=yes | 系统自身包信息包含该声明 | Profile、token、内核执行策略全部允许 |
| BundleInfo declared=no | 完整公开声明列表未出现该名称 | 用户侧载的所有授权都不存在 |
| AccessToken granted | 此命名权限检查在该时点获准 | 任何页均可改 RX、某个私有接口可用、模式允许执行 |
| AccessToken denied | 此命名权限检查在该时点拒绝 | 用户操作失误或所有其他受支持执行途径都不可用 |
| query error/unknown | 当前观测不足 | denied、granted 或授权丢失 |
| appProvisionType=debug/release | 公共元数据的签名配置类型 | Profile 中全部能力配置或内核授权内容 |
| 相同 fingerprint | 签名证书指纹相同 | Profile 内容、受限权限和安装策略均相同 |
| targetVersion | 应用声明的目标 API 版本 | 当前设备已支持任何特定授权协议 |
| RX 成功 | 当前该页的请求成功 | 发布同步、probe 执行、游戏首帧成功 |

是否为正式构建补某项声明，要结合应用实际采用且受设备支持的官方授权通路决定。只读采样无需先新增被查询权限；无条件加入三个名称不能代替审批、签名/Profile 验证、受支持 API 接入或真实执行验证。

## 6. 已执行与未执行的验证

已执行 Node v24.22.3 内置 stripTypeScriptTypes，针对 .ets 文件的标准 TypeScript 部分做 host mocks：**17 个场景、271 个断言，全部通过，最长快照 404 ASCII bytes**。

覆盖的实质风险包括：application/declaration/signature 失败互不掩盖；单个权限异常不吞掉后续检查；denied 与 unknown 区分；未声明与 token 获准可以同时如实记录；未知 raw=1 不误用 BundleInfo 枚举；异常字段不泄漏 token/appId/UDID/证书内容；超大或畸形声明列表不被误报为“未声明”；重复取样不是缓存；最长数值及多异常仍有界。

可重跑：

```text
node verification/execution-policy-host-checks-0.1.8.cjs ScarletNX/dist/harmony/entry/src/main/ets/diagnostics/ExecutionPolicy.ets verification/execution-policy-host-results-0.1.8.json
```

机器结果：`execution-policy-host-results-0.1.8.json`，同时包含源文件 SHA-256、Node 版本和每个场景结果。

**未执行** Harmony SDK 编译、ArkTS 类型检查、实际 BundleInfo / AccessToken 调用、设备安全模式查询、mprotect 重试、发布同步或游戏运行。本轮保留 native 0.1.7；新增模块用于补足当前真实设备证据，不是已验证启动修复。
