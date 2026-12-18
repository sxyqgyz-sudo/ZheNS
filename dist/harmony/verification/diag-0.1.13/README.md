# 0.1.13-diag 验证范围

本目录对应黑屏后退出的诊断修订。基线为 0.1.12 提交
`165cb8e24dfd937e466fd78eda81ee56b207ff13`。
当前日志的分析与会话隔离见 `PHONE_LOG_ANALYSIS_ZH.md`、`log-analysis.json`。

## 已执行的有针对性验证

| 验证 | 实际结果 | 材料 |
| --- | --- | --- |
| 当前会话 SPIR-V | 42 个不同模块通过 Vulkan 1.3 离线校验 | `gpu-capture-validation.json` |
| GPU 进度状态 | 23 项主机检查，0 失败；包含并发与无法信任的 counter | `gpu-progress/` |
| 失败着色器采集 | C 主机回归通过；ASan/UBSan 同一回归通过 | `shader/` |
| 提取器 | 13 个合成场景通过 | `shader/capture-extractor.stdout.txt` |
| 系统事件 | 13 个合成 SDK 回调、存储与导出场景通过 | `system-events/host-results.json` |
| 原有日志导出 | 113 项检查通过 | `system-events/export-host-results.json` |
| 新 watcher、原生接入、导出目标编译 | 三个 C 文件使用真实 OHOS SDK 编译通过，启用 API 可用性诊断 | `system-events/cross-build.json` |
| Vulkan 修改目标编译 | `pipeline.c` 编译、`cmd.c` / `record.c` 语法检查通过 | `shader/`、`gpu-progress/` |

系统事件主机测试明确使用合成 SDK 回调，真实 watcher 函数由 SDK 目标编译和最终 ELF 检查验证，
不把主机 mock 当作真机事件投递。所有五个引用的原生 watcher 函数从 API 12 引入；
APP_KILLED 事件名称从 API 20 支持，较新 payload 字段均视为可选。

失败着色器采集测试使用合成指令字节；本次商业游戏的真实 SPIR-V、指令和反汇编没有放入源码包。
ASan/UBSan 回归未启用 LeakSanitizer：容器报告 ptrace 与泄漏检测不兼容，因此没有声明通过泄漏检测。
离线 SPIR-V 校验不证明驱动执行或像素结果正确。

审查确认并修正了三处可能影响采集可信度的问题：UI 状态读取等待磁盘回调、重复注册等待事件锁、
开始日志 I/O 被误标为进入 Vulkan 驱动。最终状态采集使用有限次数的原子快照或 trylock，
系统注册在单独 worker 执行，驱动阶段只在实际调用前发布。普通日志 I/O 本身仍可能阻塞。

## 复现主机检查

从源码仓库根目录运行：

```sh
python3 tests/harmony_system_events.py --output /tmp/scarletnx-system-events
cc -std=c2x -Wall -Wextra -Werror -pthread -Isrc \
  tests/vk_progress_diagnostics.c -o /tmp/scarletnx-vk-progress
/tmp/scarletnx-vk-progress
python3 tests/harmony_capture_extract.py
```

`harmony_system_events.py` 自动生成只用于主机测试的 SDK 声明，并保留命令、源文件哈希及逐场景结果。
实际编译不会使用这些 mock 头文件。

## 整包构建与未验证事项

本目录提交前记录的是主机回归、实际 SDK 的目标文件检查及输入分析。
最终完整 OHOS ARM64 构建在干净提交上运行，再由官方 HAP 打包器打包。
提交后的构建、ELF 依赖/符号、诊断标记、版本、清单和逐文件 HAP 校验记录，
随 DevEco 交付包的 `verification/diag-0.1.13/native-build/` 提供。
`toolchain/` 保存本次实际使用的构建、打包和校验脚本；它们需要对应 SDK、上一版已核验的 HAP 及原生构建产物。

HAP 保留原有 ArkTS 字节码与资源，新增功能全部由重新编译的原生库实现。
安装包未签名，未在本设备执行；实际 HiAppEvent 投递、退出原因、GPU 完成进度和游戏兼容性仍需真机确认。
本版没有修改纹理句柄翻译语义、GPU 特性选择、等待超时或文件导入策略。
