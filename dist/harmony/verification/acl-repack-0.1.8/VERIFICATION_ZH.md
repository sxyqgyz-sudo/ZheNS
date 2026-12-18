# 0.1.8-acl 元数据修订包验证

日期：2026-11-29。

## 产物身份

产物：`deliverables/ScarletNX-Harmony-0.1.8-acl-arm64-unsigned.hap`

- 字节数：74,521,046。
- SHA-256：`7568a6416cc9eef03e503bab1ac44b009c8522b07f21c496daea665e347c69d0`。
- 来源：原 0.1.7 unsigned HAP，74,520,978 字节，SHA-256 `479ff76cd5ce6e6673d88e1d7725e6f89a1b5561e5441c166686ab0c0fdf0c30`。
- 这是原 0.1.7 ArkTS 字节码、原生库和资源的权限/版本元数据修订包。
- 没有重新编译 ArkTS 或 Native；没有包含后来在源码工程中新增的 ExecutionPolicy 诊断模块。
- 没有设备签名、安装、RX 预检或游戏执行验证。

## 打包工具来源与构建

使用 [OpenHarmony developtools_packing_tool](https://github.com/openharmony/developtools_packing_tool/tree/b2aa3f6abcdb0f2d3a63f5220019465e412fe22a) 固定提交 `b2aa3f6abcdb0f2d3a63f5220019465e412fe22a`，下载 GitHub 官方仓库源码归档，源码没有修改。

工具的 45 个 Java 源文件取自官方 `build.py` 中 `compile_packing_tool` 的源码清单。依赖使用该提交声明的同版本 Maven Central 发布：Fastjson 2.0.57、Fastjson2 2.0.57、Fastjson2-extension 2.0.57、Commons Compress 1.27.1、Commons IO 2.21.0。每项已与 Maven 发布的 SHA-1 比较，并另外保存本地 SHA-256。详见 `download-provenance.json`。

环境现有 Java 21.0.13.1 包含 `jdk.compiler` 和 `jdk.jartool`。通过 Java 模块入口调用编译器/归档工具，没有安装替代 HarmonyOS SDK。最初 `--release 8` 因环境缺少相应 release 数据而失败；随后使用官方 `packingTool.sh` 相同的 `-source 1.8 -target 1.8` 参数编译成功。保留了 bootstrap class path、obsolete source/target、deprecated/unchecked 警告。此验证不声称运行过 Java 8。

JAR 按官方脚本相同的依赖合并顺序和原始 Main-Class 清单组装，未修改 class 字节。结果为：

- `app_packing_tool.jar`：4,333,627 字节。
- SHA-256：`7271ee65679fd5cb6d063a119f8c82b3d4c8bb18be1f31f5d45232a26ad95289`。

这是从官方源码本地独立构建的工具，不冒称 Huawei SDK 内预编译 JAR。未运行完整 OpenHarmony GN/HB 构建，也未构建或修改 C++ 打包器。

## 验证顺序和结果

首先校验原 HAP 的来源 SHA-256，再在独立工作目录提取全部 46 个条目。检查条目无重名、绝对路径或父目录跳转。

以原 manifest 和全部原始输入运行官方 Java 工具的 HAP 模式：

```text
--mode hap
--json-path module.json
--resources-path resources/
--ets-path ets/
--index-path resources.index
--pack-info-path pack.info
--lib-path libs/
--pkg-context-path pkgContextInfo.json
```

原样回环结果：打包工具退出码 0；条目集合一致；46 个条目的解压后内容全部逐字节一致；没有重名条目或 CRC 错误。整个 ZIP 的时间戳、顺序等容器元数据可变化，所以整个 HAP 的哈希不同不等于代码变化。逐条比较见 `roundtrip-comparison.json`。

回环通过后，另建副本修改 manifest 与 pack.info，并使用同一个工具和完整输入重新打包。只有全部下述检查通过后，才复制到 deliverables。

| 检查 | 结果 |
|---|---|
| 官方源码打包工具退出码 | 0 |
| 原包和修订包条目数 | 各 46 |
| 条目名集合 | 完全一致 |
| 重名条目 | 无 |
| CRC 检查 | 通过 |
| 完全相同的解压后 payload | 44 项 |
| 有变化的条目 | 仅 module.json、pack.info |
| ABC、全部原生库、资源、资源索引、源映射、许可证、pkgContextInfo | 全部逐字节一致 |
| JSON 语义变化 | 严格限定下表 7 个路径 |

| 条目/JSON 路径 | 原值 | 修订值 |
|---|---|---|
| module.json `/app/buildVersion` | `8` | `9` |
| module.json `/app/versionCode` | 10007 | 10008 |
| module.json `/app/versionName` | `0.1.7` | `0.1.8-acl` |
| module.json `/module/requestPermissions` | 空数组 | 一项 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` |
| pack.info `/summary/app/version/build` | `8` | `9` |
| pack.info `/summary/app/version/code` | 10007 | 10008 |
| pack.info `/summary/app/version/name` | `0.1.7` | `0.1.8-acl` |

全量条目长度与 SHA-256、JSON 变化值记录在 `acl-comparison.json`。

## 格式与签名边界

原包没有 `buildHash` / `generateBuildHash` 字段，pack.info 也没有权限或资源哈希字段。本次添加的是不引用新资源的 system_grant 权限声明；无需伪造资源 ID 或重编译资源索引。版本字段在 module.json 与 pack.info 同步更新。

原 unsigned HAP 的原生库 ZIP 数据偏移本身未按 4 KB 对齐。官方 [hapsigner SignProvider](https://github.com/openharmony/developtools_hapsigner/blob/24ef0c843d94f68d16975cac42e377f31def48c6/hapsigntool/hap_sign_tool_lib/src/main/java/com/ohos/hapsigntool/hap/provider/SignProvider.java) 在签名阶段执行 ZIP 对齐，并按启用的签名配置生成页信息和代码签名。本次没有替代这些步骤。应由用户原有正规签名流程使用匹配的开发者证书/Profile 完成签名；不能将 unsigned 产物直接当作已获设备安装或执行授权。

该包只补齐明确缺失的声明。实际 Profile 是否包含该 ACL、设备是否允许匿名 RX、后续跨线程代码发布是否成功以及游戏是否兼容，均仍需实际签名后的手机日志判断。它不保证修复 0.1.6 历史 publication 超时，也不包含新源码候选中的增强诊断代码。

## 可复核证据

- `download-provenance.json`：源码与依赖来源、校验值。
- `build-command.json`、`build.log`：编译命令与警告。
- `jar-command.json`、`jar-build.log`：JAR 组装命令和结果。
- `roundtrip-command.json`、`roundtrip-build.log`、`roundtrip-comparison.json`：原样回环。
- `acl-command.json`、`acl-build.log`、`acl-comparison.json`：修订包与逐条比对。
- Huawei [打包工具](https://developer.huawei.com/consumer/en/doc/harmonyos-guides/packing-tool/) 文档确认独立 JAR 可以打包既有编译产物；它没有把普通 ZIP 可读性当作应用安装或执行成功。
