# 0.1.7 新日志诊断与 0.1.8 候选修复

核查日期：2026-11-29。输入日志：`1795928273689_1_ScarletNX-20261129T045741.txt`。

## 结论与当前状态

本次停在**一页匿名内存增加执行权限**的预检阶段。已有日志不支持继续修改游戏导入路径、重新导入密钥或重新编译整款游戏来解决这一步。
工程中确认存在一个应修正的配置缺口：原 `requestPermissions` 是空数组，未声明当前匿名 Native JIT 路径对应的
`ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`。候选 0.1.8 已补上声明，并增加实际安装权限状态的只读诊断。

**这是配置缺口修复与诊断改进，还不是“游戏已运行”的交付。** 声明是否配上有效 Profile、设备当前是否允许该执行路径、
后续线程同步与完整游戏运行，仍需设备证据。当前构建环境缺少已被临时工作区维护清理的 HarmonyOS SDK，官方重新下载入口需要登录。
因此包含新增 ArkTS 权限快照的完整诊断候选尚未完成 SDK 编译，也没有手机通过预检的结果。
为先验证配置修正，本轮另用独立构建的官方打包器产出 `0.1.8-acl` 未签名 HAP：原 0.1.7 的已编译代码不变，
只调整权限与版本元数据。该包的原有日志导出保留，尚不包含新增权限快照。详细区别见 `ACL_REPACK_0.1.8_ZH.md`。

## 当前会话与上一会话必须分开

同一导出文件包含两个会话：

| 会话 | 日志证据 | 能确定的阶段 |
| --- | --- | --- |
| 当前 0.1.7 / `f5f2da5` / PID 38398 | `seal.mprotect`、`errno=22`、约 7.630 ms | 已进入内存封页操作；未进入实际代码发布同步，未执行探针 |
| 历史 0.1.6 / `ba3ecf3` / PID 10272 | `proc.deadline`、`errno=110`、约 1007.666 ms | 根据对应源码控制流，当次 RW→RX 成功，随后发布同步超时；仍未执行探针 |

当前错误关键参数：

```text
backend=anonymous-wx
operation=seal.mprotect
address=0x5abd7e9000
bytes=4096
prot=0x5
errno=22 (Invalid argument)
```

`0x5` 为读与执行权限，地址、长度均按日志所示的 4096 字节页对齐。现有 helper 对本地范围校验错误与 libc 调用错误使用同一操作标签，
所以单凭标签不能绝对排除本地校验；但日志中的空指针、常见对齐或范围溢出条件均不成立。
Huawei 官方明确：将 `MAP_ANONYMOUS` 内存通过 `mprotect` 设置为可执行，被系统管控时可能返回 `-1 / EINVAL`。[1]
因此这次 22 具有可核实的鸿蒙策略解释，不能沿用“EINVAL 只能是参数不对”的判断。

`QUERY mask=0x19` 是 `membarrier` 能力查询，不是 JIT 权限查询；`register_errno=0` 也不能证明 Native JIT 授权成功。
该日志没有新证据证明当前进程崩溃。`last start ... did not end with an exit` 指向历史进程，不能用它断言当前 0.1.7 再次崩溃。
导出头的设备和系统版本属于当前进程，不能反向证明上一会话的签名、Profile 或系统条件完全相同。

## 源码对照结果

先按保留的 SHA-256 恢复 0.1.7 源码、DevEco 工程及验证包，再与随包的 0.1.6 证据比较。

| 对照项 | 结果 |
| --- | --- |
| `code_memory_ohos.c/.h` | 与 0.1.6 对应哈希完全一致 |
| `code_loader.c`、`code_loader_int.h`、`pack_loader.c` | 与 0.1.6 对应哈希完全一致 |
| `snx_ohos_code_publish_probe` | 两版逐字节一致，1,997 字节 |
| 0.1.7 `libmain.so` | 与原生构建证据哈希一致，仍动态导入常规 `mmap`、`mprotect` |
| 原工程权限声明 | 空数组；当前手机重签后的实际 manifest/Profile 没有包含在日志中 |

探针的顺序仍是：保留匿名页、设为 RW、写入少量代码、设为 RX、完成线程发布同步、调用探针并校验结果。
本次错误发生在设置 RX 时，尚不能评价 0.1.7 新增的线程身份适配是否在手机上生效。
完整机器可读对照见 `verification/memory-transition-audit-0.1.8.json`。

## 候选修复内容

### 1. 补齐正式 Native JIT 权限声明

`entry/src/main/module.json5` 现在仅增加当前路径所需的一项：

```json
"requestPermissions": [
  { "name": "ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY" }
]
```

该项属于系统授权，需软件包声明与实际签名 Profile 的 ACL 配套。[2][3] 官方自动签名清单包含此权限，并提供调试阶段生成匹配 Profile 的流程。[4]
用户已有的侧载 JIT 授权应落实到本次实际安装包，不需要重新争论是否允许侧载。
不能仅因为有泛称“JIT”的配置，就把 JSVM/Fort 授权与普通匿名内存授权视为同一项。
详细操作见 `JIT_PERMISSION_CONFIGURATION_ZH.md`。

### 2. 导出实际安装状态，保留未知与失败的区别

新增 `ExecutionPolicy.ets` 使用公开 `getBundleInfoForSelfSync` 和 `checkAccessTokenSync`：[5][6]

- 对 WC、FORT、JITFORT 三项分别记录声明状态与系统查询状态；后两项仅查询，不在 manifest 中申请。
- 记录目标 API、调试/签名类型与签名证书指纹，便于比较不同重签安装包。
- 启动时和导出时分别取样，明确都属于当前进程，不冒充上一会话状态。
- 单个查询失败记 `unknown`，保留有界错误码；不把异常转换成“未授权”，不发起权限申请弹窗。
- 不输出访问令牌、完整 Profile、设备序列号、UDID、私钥或游戏密钥。

权限查询是辅助证据。原来的 RW→RX、发布同步、执行探针依旧决定是否继续启动游戏。
设备安全模式本候选尚未自动采集，日志明确写 `unknown (not collected by this build)`。
公开 Device Security Kit 有对应查询接口；官方说明坚盾守护模式会限制匿名可执行内存。[7] 不能把未采集的模式写成普通模式。

### 3. 限制导出诊断的 UTF-8 字节数

`DiagnosticText.ets` 按实际 UTF-8 宽度截取，移除 NUL，并保留完整代理对。
原生导出接口的 4095 字节参数限制不变，最终诊断头保留在 3900 字节以内。
权限与设备关键信息先写，长错误信息与导入说明分别受限。

### 4. 原生运行库保持可核对

这轮没有改动 C/C++ 或代码页权限策略。DevEco 候选工程使用原交付 0.1.7 的三份真实 ARM64 库及许可证。
完整候选应用版本为 `0.1.8` / `10009` / build `10`，权限清单修订包为 `0.1.8-acl` / `10008` / build `9`。
原生库标记仍为 `f5f2da5`，这是有意保留的来源信息，不是新原生编译结果。
后续在完整源代码工程重新编译时，应以真实构建的版本标记为准。

## 参考 NX2Harmony 后的判断

固定参考提交 `kongmuqiu/NX2Harmony@33837ad8cb2c68c9b079c8e768b97ed043889787` 采用电脑生成游戏 guest DSO、
把 DSO 放入 HAP 签名并安装、运行期 `dlopen` 已安装代码的路线，代码修补尽量提前在构建期完成。
它给出另一种架构选择，并不直接修复当前匿名代码页的权限。

把 ScarletNX 整体迁到该路线，需要对象包到 ELF 的输出、重定位、运行时 ABI、代码跳板及 NRO/动态代码路径处理。
不能把 `.snxobj` 改成 `.so` 扩展名完成转换，也不能把参考项目的固定游戏版本验证推定为《51 大全》已兼容。
本轮没有实现或宣称交付该新后端。固定源码对照见 `verification/nx2harmony-memory-reference-0.1.6.md`。

## 验证与下一步

本轮已检查权限配置、源码差异、原生库来源，并执行实际诊断模块的宿主 mock 检查和 Unicode/日志头边界检查。
另独立验证 `0.1.8-acl` HAP：46 个条目名称一致、无重复项、CRC 正常，44 个解压后内容逐字节不变；
只有 `module.json` 与 `pack.info` 变化，JSON 语义差异严格限定为一项权限声明和六个版本字段。
这些测试使用 Node 的 TypeScript 去类型功能，不是 ArkTS/HarmonyOS SDK 编译，也不模拟手机内核权限。
最终检查记录汇总在 `verification/launch-release-0.1.8.json`；0.1.6/0.1.7 历史测试不计入本轮重跑。

取得官方 Linux x64 Command Line Tools 26 归档或可用的官方授权下载地址后，可用配套 SDK 构建候选 DevEco 工程。
用户也可直接在已有 DevEco Studio 环境打开候选工程，用原签名身份和含所需 ACL 的 Profile 构建覆盖安装。
包名和数据格式没有改变，不需为这次预检故障清除应用数据或重新导入游戏。

测试时可先用原签名身份及配套 Profile 对 `0.1.8-acl` 重签、覆盖安装已有应用。安装后，优先检查：

1. 版本应为 `0.1.8-acl`；确认签名工具实际使用的 Profile 包含 Native JIT 的 WC 权限。完整诊断候选后续编译安装时，再查看自动采集的 `WC declared`、`at` 与签名指纹。
2. 若仍在 `seal.mprotect` 返回 22，结合实际签名授权与设备安全模式进一步定位。
3. 若进入 `proc.deadline`，再使用 0.1.7 已加入的线程身份、信号投递及确认诊断处理同步问题。
4. 只有原生探针、游戏入口和实际图形输出逐步通过，才能报告对应阶段已成功。

## 官方资料

1. [匿名内存执行权限管控策略变更](https://developer.huawei.com/consumer/cn/doc/harmonyos-releases-V5/changelogs-for-all-apps-b031-V5/)
2. [受限开放权限](https://developer.huawei.com/consumer/en/doc/doccenter-capabilities/restricted-permissions/)
3. [管理 ACL 权限：Profile 与软件包声明](https://developer.huawei.com/consumer/cn/doc/App/agc-help-apply-acl-0000002394212138/)
4. [DevEco 自动签名](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ide-signing-auto)
5. [abilityAccessCtrl](https://developer.huawei.com/consumer/en/doc/doccenter-references/api/js-apis-abilityaccessctrl/)
6. [BundleInfo 与 SignatureInfo](https://developer.huawei.com/consumer/en/doc/harmonyos-references-V14/js-apis-bundlemanager-bundleinfo-V14/)
7. [查询设备安全模式](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/devicesecurity-securitymode/)
