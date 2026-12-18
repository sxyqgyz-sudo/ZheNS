# Native JIT 声明与签名 Profile 配置

本修订为 ScarletNX 的匿名代码内存后端补上一个缺失的正式权限声明：

```text
ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY
```

本次同时提供权限清单修订包 `0.1.8-acl` 和完整诊断候选工程 `0.1.8`。前者使用官方独立打包工具重新打包原 0.1.7 的已编译代码，仅修正权限与版本元数据；后者包含新增 ArkTS 权限快照，当前环境没有完整 HarmonyOS SDK，尚未编译成 HAP。两者都没有手机启动成功的实测结果。详见 `ACL_REPACK_0.1.8_ZH.md`。

## 本次修复的范围

`entry/src/main/module.json5` 原来的 `requestPermissions` 是空数组，现在明确申请普通 Native 引擎使用匿名可执行内存所对应的权限。该项是 `system_grant`，正式使用时需要**软件包声明与实际签名 Profile 中的 ACL 一致**。[1][2]

应用当前的 Native 后端通过匿名内存写入代码，再将该页改为 RX。它没有使用 JSVM 或 JITFort 协议，因此本次只增加上述一个权限。文件选择器给文档的读写授权，与代码内存执行授权分别生效。

0.1.7 的已知失败是 `seal.mprotect` 返回 `EINVAL`。Huawei 文档明确列出匿名内存添加执行权限受限制时可能出现这一结果。[3] 补齐声明能够修复工程的权限配置缺口；是否消除本次设备错误，仍需以实际签名安装后的预检日志为准。

0.1.6 曾在另一会话通过 RW→RX，随后在 `proc.deadline` 代码发布阶段超时。本次声明变更**不代表已经修复这个历史线程同步问题**，也不代表完整游戏已经兼容。

## 已有授权怎样用于当前包

先保留当前应用的包名 `org.scarletnx.harmony` 和原签名身份，用覆盖更新的方式继续验证。现有密钥、游戏和存档不需要因为本次声明变更而清除。

### 使用 DevEco 调试自动签名

1. 在 DevEco Studio 打开本工程目录，确认 `entry/src/main/module.json5` 包含上面的完整权限名。
2. 连接已用于调试的手机，或使用已在开发者中心注册的调试设备。进入 `File > Project Structure > Project > Signing Configs`，使用你已有的开发者帐号和签名配置。
3. 运行自动签名更新流程，让工具为当前声明生成或更新匹配的 Profile。不要仅拿旧 Profile 重新签一个已增加权限的包。
4. 在 `Provisioning Profile` 信息中核对 ACL 列表确实包含 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`；核对包名、有效期与目标设备仍匹配。再用该配置构建并签名当前候选工程。
5. 安装后核对实际应用版本，启动已有游戏并导出本次日志。关注 `seal.mprotect`、代码发布和实际执行三个阶段各自的结果；权限声明/查询快照仅存在于完整诊断候选工程，`0.1.8-acl` 仍使用原 0.1.7 的日志代码。

Huawei 当前自动签名文档把该权限列入 DevEco Studio 5.0.3 Release 起支持的 ACL 清单，并说明未关联注册应用的调试自动签名可以读取模块声明、申请相应 Profile。[4] 因此，调试包并非必然不能声明此权限；最终应以你的工具版本、实际生成的 Profile 和设备结果为准。

### 使用既有手动签名或重签工具

继续使用原签名身份，确认工具本次实际选用的 Profile 含有这项 ACL，再签名本次构建得到的包。已有权限若已写入有效 Profile，可以直接核对并复用；若 ACL 有变化，则通过原有正规授权渠道更新 Profile。[2]

**仅勾选工具中的“JIT”选项、仅修改 manifest 或仅生成一个新的签名，都不足以证明 Profile 与声明已经匹配。** 若安装器明确报权限授予失败，应核对这两处，而不是修改应用数据目录的权限。不要直接编辑已签名 `.p7b` 的内容。

本项目没有你的开发者证书或设备 Profile，无法替你确认某个外部重签工具最终生成了哪些 ACL。

## 手机调试与公开发布的边界

Huawei 当前公开权限申请说明将 `ALLOW_WRITABLE_CODE_MEMORY` 的正式设备范围列为 PC/2in1 和 Tablet，并对包含手机分发的发布包给出限制。[1] 本工程为你已有授权的手机侧载调试补齐声明，不能据此推定手机应用商店发布申请会获准，也不把“某次调试可执行”外推到所有手机和固件。

同样，Profile 中的 ACL、系统报告的权限状态和一次成功的内存预检属于不同层次的证据。即使权限记录为 granted，也必须检查真正的 RX 转换和后续执行；坚盾守护模式等系统条件可能影响匿名代码内存。[1] 本次改动不自动更改这些设备设置。

## 可选：只读核对实际安装包

已连接手机且 `hdc` 可用时，在电脑终端运行：

```sh
hdc shell bm dump -n org.scarletnx.harmony
```

这是查询指定应用包详情的官方命令。[5] 在本地查看包名、版本、调试/签名类型，以及输出中实际存在的权限声明或授权状态字段。字段随系统版本可能有差异；未输出某个字段应记录为“未知”。`bm dump` 不能替代实际 Native 执行预检，也不保证展示 Profile 的全部 ACL。

如需反馈，只提供与本应用版本、该权限状态、安装错误或启动失败阶段相关的几行。私钥、`.p12`、签名密码、完整 Profile、设备 UDID 和游戏密钥继续保存在你自己的设备上，无需上传。优先使用应用内“导出日志”获得程序运行证据。

## 官方参考

1. [受限开放权限：三种代码内存权限的适用范围](https://developer.huawei.com/consumer/cn/doc/doccenter-capabilities/restricted-permissions/)
2. [管理 ACL 权限：Profile 与软件包声明配套](https://developer.huawei.com/consumer/cn/doc/App/agc-help-apply-acl-0000002394212138/)
3. [匿名内存执行权限管控策略变更](https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/changelogs-for-all-apps-b031/)
4. [DevEco 自动签名与支持的 ACL 权限清单](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ide-signing-auto)
5. [Bundle Manager：dump 查询应用信息](https://developer.huawei.com/consumer/cn/doc/doccenter-capabilities/bm-tool/)

资料核查日期：2026-11-29。
