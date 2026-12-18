# 0.1.8-acl 权限清单修订 HAP

文件：`ScarletNX-Harmony-0.1.8-acl-arm64-unsigned.hap`

它是可以交给既有 HarmonyOS 签名流程处理的**未签名 HAP**。本轮修复原安装包缺失的 Native JIT 权限声明，
用于验证当前 `seal.mprotect / EINVAL` 是否由应用声明与实际授权配置不匹配引起。尚未在手机上通过预检，也未证明游戏启动成功。

## 与完整诊断工程的区别

| 内容 | 0.1.8-acl HAP | 0.1.8 完整诊断候选工程 |
| --- | --- | --- |
| 版本号 / build | `10008` / `9` | `10009` / `10` |
| Native JIT 权限声明 | 已补充 | 已补充 |
| 原生运行代码 | 原 0.1.7，`f5f2da5` | 预编译工程也复用同一原生库 |
| ArkTS 代码 | 原 0.1.7 已编译 ABC | 新增只读权限快照与 UTF-8 日志限额 |
| 日志导出 | 保留原有功能 | 新增权限、签名等辅助字段 |
| 已完成工作 | 官方工具重新打包和全条目比对 | 源码、宿主测试、独立审查 |
| 仍需完成 | 实际 Profile 签名、安装、手机运行验证 | 完整 SDK 编译，再签名和手机验证 |

**0.1.8-acl 没有编入新的权限快照模块。** 原有日志仍会显示应用版本与原生提交标记，足以识别本次测试包。
不能把候选工程的 17 场景诊断测试或新的日志字段当作这个 HAP 的运行结果。

## 打包方式与验证

原始输入为已交付的 0.1.7 unsigned HAP，SHA-256：

```text
479ff76cd5ce6e6673d88e1d7725e6f89a1b5561e5441c166686ab0c0fdf0c30
```

使用 [OpenHarmony 官方 developtools_packing_tool](https://github.com/openharmony/developtools_packing_tool/tree/b2aa3f6abcdb0f2d3a63f5220019465e412fe22a)
固定提交的未修改 Java 源码构建独立 `app_packing_tool.jar`，采用官方依赖版本。
先把原包全部输入原样重打，确认 46 个条目解压后内容全相同，再在独立副本仅改动：

1. `module.json` 中增加 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`。
2. `module.json` 的版本名、版本代码和 build 号设为 `0.1.8-acl`、`10008`、`9`。
3. 同步 `pack.info` 中对应的三个版本字段。

修改后再次使用官方打包工具生成 HAP。子代理与主代理分别检查确认：

- 条目名称和数量一致，无重复条目，ZIP CRC 校验通过。
- 44 个内容逐字节一致，包括 ABC、三份原生库、资源、许可证和包上下文。
- 只有两个 JSON 条目变化，语义差异只有上述七个字段。
- 没有重新编译、替换或修改任何运行代码。

它不需要重新编译 ABC，所以可以在完整 HarmonyOS SDK 缺失时完成这一小范围修补。
**重新打包不替代签名。** 后续应通过原有合法 HarmonyOS 签名流程完成 HAP 签名、代码签名和签名工具负责的对齐处理；不要直接编辑已签名包。
证据位于 `verification/acl-repack-0.1.8/` 以及 `verification/acl-hap-root-check-0.1.8.json`。
原 ABC 对应的两份 ArkTS 源文件及原工程配置已保存在 `verification/acl-repack-0.1.8/original-project-inputs/`；
完整原生源码与 0.1.7 一致，也包含在本次源代码归档中。

最终 HAP 大小：**74,521,046 字节**。SHA-256：

```text
7568a6416cc9eef03e503bab1ac44b009c8522b07f21c496daea665e347c69d0
```

## 安装测试

1. 用与手机现有应用一致的签名身份处理此 HAP，实际使用的 Profile 必须包含
   `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`。已有授权可复用，但要核对当前实际选用的 Profile。[1]
2. 用覆盖更新保留数据。包名仍是 `org.scarletnx.harmony`；无需为了这次预检故障卸载、清空或重新导入游戏。
3. 打开后确认版本为 `0.1.8-acl`，从游戏库启动已有编译产物。
4. 若失败，立即导出日志。若仍是 `seal.mprotect / 22`，继续核对当前安装授权与设备安全模式；
   若转为发布同步错误，就依据原生 0.1.7 已提供的详细线程诊断定位下一阶段。

声明本身不能保证授予，`0.1.8-acl` 也没有检查用户实际 Profile 的能力。只读辅助查询命令及调试自动签名步骤见
`JIT_PERMISSION_CONFIGURATION_ZH.md`。本项目不需要用户提交私钥、签名密码、设备 UDID 或游戏密钥。

参考：[1] [Huawei 管理 ACL 权限](https://developer.huawei.com/consumer/cn/doc/App/agc-help-apply-acl-0000002394212138/)。
