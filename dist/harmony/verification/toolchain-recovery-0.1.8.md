# 官方 CLT 26 构建工具恢复可行性

日期：2026-11-29。仅恢复可行性调查；未修改生产源码。

## 结论

**当前无法从无登录的官方公开入口取得完整 CLT/SDK 归档，尚未恢复可构建环境。**

官方专用下载页面 `https://developer.huawei.com/consumer/cn/download/command-line-tools-for-hmos` 经公开网页读取显示华为账号登录页。容器对官方通用下载入口进行一次带 15 秒超时的 HEAD 请求，返回 HTTP 403。该结果证明当前请求未获访问；不进一步猜测是网站、防护层还是工作区网络限制导致。

没有访问或探测用户账户、没有启动浏览器尝试获取登录会话，没有绕过登录/网络限制，也没有采用第三方镜像。未下载 ZIP，因此不存在可报告的归档 SHA-256 或“已校验 SDK”。本目录不包含伪造 SDK 占位物。

## 已核实的版本

| 项目 | 已恢复交付物/官方资料中的证据 |
| --- | --- |
| 旧 native / ArkTS SDK | `26.0.0.105`，由恢复的 file-abi、hap-package、构建日志确认 |
| 旧 CLT 精确版本 | 恢复的工程未保存可核实的 CLT 包版本、官方 ZIP URL 或归档 SHA；不能单凭 SDK 版本断言是 `26.0.0.851` |
| 历史构建便笺 | `ScarletNX/dist/harmony/verification/arkts-compile.txt` 写有 Hvigor `6.26.4`；该便笺不证明 0.1.7 构建使用了某个具体 CLT 版本 |
| 官方 CLT `26.0.0.851` | 对应 Hvigor `6.26.8`、ohpm `26.0.0.630`、Node `24.14.1`、HarmonyOS 26 Release SDK |
| 官方 CLT `26.0.0.865` | 对应 Hvigor `6.26.9`，其余上列版本相同；当前官方 26 Release 更新 |
| 26 Release SDK 基础版本 | 官方版本概览列为 OpenHarmony SDK `26.0.0.105` |

完整 CLT 包含配套 SDK。取得 851 或官方当前 865 都具有恢复 API 26 构建环境的依据，但改用新 CLT 必须重新核实实际版本和构建结果，不能把原来的验证报告沿用为新构建通过。

## 本机情况

- Linux x86_64。
- `/usr/bin/java` 可用，OpenJDK `21.0.13.1`；满足官方 CLT 26 建议 JDK 21 的版本要求。
- 基础 Node 与 unzip 已存在；CMake 未在 PATH。
- 已恢复源码和 DevEco 工程，但旧 tooling 中的 CLT、SDK、构建用 CMake 安装未随交付源码归档恢复。

## 可继续构建所需的最少材料

需要一份来自官方、可合法访问的 **Linux x64 CLT 26 归档**，或该官方归档中完整的配套工具目录；优先使用已知版本 `26.0.0.851`，也可使用当前官方 `26.0.0.865`，并明确记录版本变化。

如果用户提供其从官方登录后下载的归档或公开可访问的官方临时下载地址，后续可以在本目录保存、计算 SHA-256、与官方公布的校验值比较、检查 ZIP 完整性，并核对 `sdk-pkg.json`、clang、Hvigor、ohpm 版本。未获得官方校验值时，应清楚区分“记录本地哈希”和“验证官方哈希”，不能把前者表述为后者。

当前不能出具新 native 编译或 HAP 构建通过结论；源码修改、host 测试与真实 SDK 编译验证必须分别报告。

## 官方来源

1. 专用下载入口： https://developer.huawei.com/consumer/cn/download/command-line-tools-for-hmos
2. CLT/DevEco 26 版本配套： https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/deveco-studio-new-features-2600/
3. SDK 26.0.0.105 版本概览： https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/overview-2600/
4. 官方获取工具及完整性验证说明： https://developer.huawei.com/consumer/en/doc/HarmonyOS-Guides/ide-commandline-get/
5. 官方命令行构建环境、JDK 21 建议： https://developer.huawei.com/consumer/en/doc/doccenter-deveco-studio/ide-command-line-building-app

结构化记录见同目录 `toolchain-recovery-0.1.8.json`。
