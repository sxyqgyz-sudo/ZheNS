# 0.1.8 权限诊断接入独立审查

审查日期：2026-11-29。审查者职责：只读源码、验证接入与交付边界；未修改生产源码。

## 审查结论

**在已审查源码与宿主行为范围内，未发现阻止候选源码交付的生产逻辑问题。** 本结论允许交付待 SDK 构建验证的 0.1.8 工程；不代表 ArkTS 编译通过、生成新 HAP、授权在手机生效或游戏成功执行。

当前所有 tracked/untracked 改动均位于 `dist/harmony/`；原生 `.c/.h/.cpp/.cc/.cxx/.s/.asm` 改动列表为空。候选工程复用既有 `f5f2da5` 原生实现是与此次范围一致的选择，而不是重新编译 native 的证据。

## 1. 异常处理与启动路径

- `ExecutionPolicy.ets` 将本应用信息、权限声明、AccessToken 查询、签名信息查询分别隔离在 try/catch 内。声明或签名查询失败不妨碍其他分支取得可用结果。
- SDK 查询异常记录为 `unknown(code=...)`；不可取得有效 token 时保留 `at=unknown`，不会错误标记成 denied 或 granted。
- 没有调用 `requestPermissionsFromUser`，没有自行修改权限或系统模式。manifest 添加的是 WC 这一项正式声明；设备是否授予仍由实际签名/Profile 与平台决定。
- `EntryAbility.onCreate` 仅将查询快照保存到 AppStorage，后续仍执行 `native.configure` 和 SDL 初始化。`Index` 的进入游戏库按钮没有读取权限查询结果作为准入条件。
- 原生 RW→RX→发布同步→探针执行路径未被修改、跳过或替换。日志明确提示查询只是辅助证据。

以上对正常 SDK BusinessError、空值/原始值异常及已测试返回结构成立；不对操作系统服务永不返回、内存耗尽等运行时全局故障作出保证。查询是同步 API，本次没有真机耗时测量。

## 2. 字段语义及编码

### 权限状态

`declared=yes/no/unknown` 与 `at=granted/denied/unknown` 分开，避免把包内声明等同实际授权。声明列表有损坏项或超过扫描上限时，未匹配的权限保持 unknown；已匹配的名称仍可记 yes。

AccessToken 使用 `abilityAccessCtrl.GrantStatus` 的 `PERMISSION_GRANTED=0`、`PERMISSION_DENIED=-1`，没有误用 BundleInfo 的另外一组权限状态编码。未知原始数值记录为 `unknown(raw=...)`，不按布尔真假解释。[1]

### 版本与签名

`target` 是 BundleInfo.targetVersion 的原始安全整数，不自行把复合版本编码换算成 API 号。`debug` 与 `appProvisionType` 分开记录；后者只接受官方的 debug/release 类型。[2]

签名字段仅接受完整 64 位十六进制 SHA-256 或其冒号分隔表示，统一输出小写；其他字符串记 unknown，不会打印完整证书、Profile、帐号、UDID 或原始 token。官方 signatureInfo.fingerprint 对应签名证书 SHA-256；其是否变化有助于比较安装包身份，但不能证明 Profile ACL 相同。[3]

### BundleFlag 核查

公开枚举中 APPLICATION 为 `0x1`、REQUESTED_PERMISSION 为 `0x10`、SIGNATURE_INFO 为 `0x80`。[4] 生产代码使用枚举名，没有依赖测试中的数字。审查期间发现宿主测试曾将 SIGNATURE_INFO 写成 32；root 已修正为 128，并把 dispatch 改为引用命名 flags。最终测试文件与结果已核对，不再沿用错误枚举声明。

## 3. 日志头和 UTF-8 容量

原生桥 `src/gui/harmony.c` 的 `string_arg` 先取得 UTF-8 字节长度，要求小于 4096，并检查不存在嵌入 NUL；超过限制会拒绝导出参数。此次 ArkTS 处理与该边界对应：

- `limitDiagnosticUtf8` 按 UTF-8 字节计数，移除 NUL，保留完整的合法代理项对；孤立代理项按替换字符的三字节预算计入。
- 普通字段通过 `diagnosticLine` 去除 CR/LF，避免字段值伪造新日志行。
- 每个权限快照为封闭 ASCII 格式，最多 600 字节；超格式限制时回退成有界 unknown 记录。
- 启动与导出两份快照分别限额，整个 header 最终限制为 3900 字节，保留低于 NAPI 4095 字节上限的余量。
- 重要记录位于前部；设备信息、启动错误及导入情况各自有限额，不会因长中文/emoji 的导入错误把权限快照挤出。

独立运行真实 `DiagnosticText.ets` 函数与 `Index.diagnosticHeader` 提取方法的宿主测试：120 个 Unicode/预算组合通过，压力样本 header 为 3074 字节；两份快照、SDK/API、安全模式 unknown、启动错误与最后导入行均保留。

这些测试通过 Node 删除标准 TypeScript 类型后执行，验证的是对应字符串逻辑；不是 ArkTS 编译器或 NAPI 实机转换行为测试。

## 4. 历史会话与当前快照不会混同

两个新增标题明确标注 current process startup 与 export；历史 native 会话仍独立导出。它们不宣称是旧会话当时的授权状态，也不宣称记录了本次 native 预检瞬间的全部内核策略。

当前没有接入 DeviceSecurityMode C API，源码和日志均明确 `security-mode=not-collected` / unknown。不得在最终解释中将其说成“已检测坚盾关闭”。公开模式查询接口虽已在研究阶段核实，但未编译或调用是本轮真实限制。

## 5. 宿主检查记录

| 检查 | 观察结果 | 能证明的范围 |
| --- | --- | --- |
| `tests/diagnostic_text.mjs` | 本审查者运行通过，120 个组合，header 压力样本 3074 字节 | 当前字符串截断与 header 组织行为 |
| 独立控制流模拟 | 本审查者 20 个场景通过，样本快照最大 395 ASCII 字节 | 公开查询抛出多类异常、损坏/截断声明、未知状态、无效指纹等情况下返回有界结果 |
| `tests/execution_policy.cjs` 最终版 | root 修正 mock 枚举后重跑：17 场景、271 断言、最大 404 字节；本审查者核对最终文件与结果 | 记录中的 host mock 行为；mock 不能证明真机 API 返回字段或 Profile |
| 改动范围 | native changes 为空，全部变更位于 dist/harmony | 本轮不改变原生执行实现 |

最终宿主结果明示 `sdk_compiled=false`、`phone_executed=false`。未将宿主 PASS 扩写为 SDK 构建或设备通过。

## 6. 交付边界与后续必要验证

1. 当前没有可运行的 HarmonyOS CLT/SDK；只能交付候选源码/DevEco 工程及既有可核实的原生库，不能交付声称新编译成功的 0.1.8 HAP。工具恢复阻点见 `tooling/toolchain-recovery-0.1.8.md`。
2. 新 WC 声明需要实际使用的 Profile 支持；文档清楚说明声明本身不授权、安装失败时应核对声明与 Profile。手机调试授权与公开商店发布设备范围没有混为一谈。
3. 公共 API 名称、字段及主要枚举已对照官方文档；SDK 26 的 ArkTS 类型检查、编译器限制、模块打包和真机权限行为仍待实际构建验证。
4. 此次不宣称已经修复 0.1.6 的 publication timeout，也不宣称 WC 声明必定消除当前 EINVAL。安装后的 native seal、publication 和执行结果仍是必要证据。
5. 对源码候选的最终说明必须保留上述限制；不能引用历史 0.1.7 HAP 的哈希或成功构建记录证明 0.1.8 已构建。

## 7. 审查时生产输入 SHA-256

以下路径相对于 `ScarletNX/`：

| 文件 | SHA-256 |
| --- | --- |
| dist/harmony/entry/src/main/ets/diagnostics/ExecutionPolicy.ets | `8c04cf4d840aa274d31f29130f7ecd5b9e92ba7779b6f72477975fd5c447620b` |
| dist/harmony/entry/src/main/ets/diagnostics/DiagnosticText.ets | `93c2153dd691b8ea4184c82b1b2439240eeccd371cb032ba4e14bf1c2dddda59` |
| dist/harmony/entry/src/main/ets/entryability/EntryAbility.ets | `0845a1b07b5d8e3640995465de5c7a2cd04644c1b38b7efd65ba037cc00458dd` |
| dist/harmony/entry/src/main/ets/pages/Index.ets | `05b18f6f054a246310f35b4e4f2c175766100bc50020da4a5f88c2abea378638` |
| dist/harmony/entry/src/main/module.json5 | `11203a200a22417d75e322a8b0db80a0994ddaf20d0af3cffa13bafd8e484fac` |
| dist/harmony/AppScope/app.json5 | `84914221996dbc458ae52cc0a0311fe88d0f02b5f610bc1fd7f7d513fe329805` |

## 8. 官方资料

1. AccessToken 查询与 GrantStatus： https://developer.huawei.com/consumer/cn/doc/harmonyos-references/js-apis-abilityaccessctrl/
2. ApplicationInfo 字段： https://developer.huawei.com/consumer/en/doc/harmonyos-references/js-apis-bundlemanager-applicationinfo/
3. 签名证书 SHA-256 字段： https://developer.huawei.com/consumer/cn/doc/harmonyos-faqs-V5/faqs-crypto-architecture-2-V5
4. BundleManager 同步自有包查询和 BundleFlag： https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/js-apis-bundlemanager/ ，英文枚举表 https://developer.huawei.com/consumer/en/doc/harmonyos-references/js-apis-bundlemanager/
5. BundleInfo 的权限详情与签名分支： https://developer.huawei.com/consumer/cn/doc/harmonyos-references-V2/js-apis-bundlemanager-bundleinfo-0000001478341337-V2/

网页 API 文档与宿主模拟不能代替本机 SDK 的真实编译；本报告有意不将两者混用。
