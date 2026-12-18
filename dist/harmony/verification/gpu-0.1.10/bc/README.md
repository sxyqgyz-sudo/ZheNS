# BC 兼容修复：最终验证

**本目录全部为真实执行的 host 检查，没有连接鸿蒙真机，也没有在 GPU 上执行 shader。** 它验证实现、格式边界、CPU 上执行的实际 GLSL 函数体和生成的 SPIR-V，不能证明游戏已经在手机上正常运行，也不能证明前次驱动编译器崩溃由 BC 纹理导致。

## 结果

| 检查 | 最终结果 | 范围 |
| --- | --- | --- |
| 格式选择 host / OHOS 编译分支 | 102 / 81 checks，通过 | 生产 format.c，模拟 VkFormat 和 image 能力；不是 Maleoon 实测能力 |
| BC 完成统计 | 85 checks，通过 | 记录与完成分开、部分完成、失败 host-signal、overflow、reset |
| 日志尾批输出 | 15 checks，通过 | 原样提取生产函数编译；假时钟验证无新 BC 时后续提交仍补出被限频的累计日志 |
| texconv GLSL CPU 执行 | 通过 | 131,072 个 normalized16→half 输入，-1/0/+1、符号、双通道、插值及边界尺寸 |
| BC1..BC7 参考块 | 通过 | alpha、signed、HDR、保留模式等 |
| BC→ETC2/EAC GLSL CPU 执行 | 通过 | 模式、布局、BC1 透明位及既定 PSNR 门槛 |
| 上传行/块布局 | 38,799,480 checks，通过 | 主机布局回归，不是真 GPU 上传 |
| plain / ETC2 / ETC2+BC7_DOT | 三份均通过 | glslang 生成 SPIR-V，spirv-val --target-env vulkan1.3 返回 0 |

half 最大观察绝对误差 **0.0002441369**，阈值 1/4096。保持 signed/HDR 的数值语义不等于无损；half 与 ETC2/EAC 再编码都可能有量化误差。

29 条实际编译、执行和验证命令及返回码保存在 `rerun/results.json`，最终日志在 `rerun/`。复现入口：

```sh
python3 /workspace/scratch/2bcebaed64a4/verification010/bc/run_host_tests.py
```

主机工具：Clang 19.1.7、SPIRV-Tools 2026.4。OHOS 81 项指 host 加 `__OHOS__=1` 编译分支，不能称鸿蒙设备执行。R16F/RG16F 等新增能力用例是 synthetic fixtures，运行 HAP 时仍须查询真实设备。

## 实现与范围

0.1.9 已有 BC 解码及 ETC2/EAC 转码器。本次补齐具体格式的 sampled/transfer/linear 能力与真实 image type、flags、usage、mip、layers、extent 检查；OHOS 对不支持的 BC 优先 ETC2/EAC，否则解码；真实可用的 native BC 保留。sRGB TIC 可由 sampler 关闭 sRGB，所以 sRGB 候选的 linear twin 也须可过滤；否则继续退路。不能仅根据 GPU 品牌选择。

BC1/2/3/7 保留 sRGB/alpha 后用 ETC2 或 RGBA8；BC4/5 保持 UNORM/SNORM，用 EAC、R/RG16，normalized 目标不可线性过滤时数值转换到可过滤 R/RG16F；BC6H 保留 HDR 到 RGBA16F。没有支持目标时明确拒绝，不伪成功。形状查询采用项目现有 legacy image-format API，并非未来所有 pNext 扩展场景的通用保证。

日志分别记录 capability selection、command recorded、GPU completed、completion unknown；提交失败会在 host signal 前标记，避免把解除等待误记为 GPU 完成。有界队列不阻塞渲染。转换 compute module/pipeline 有 begin/return、真实 VkResult、mode、format、build/pass 与线程 crash note。

`changed-files.json` 是 13 个涉及文件的 SHA-256 清单；`baseline/` 是改动前备份；`bc-owned-source.diff` 排除了多人共享的 vk.h 与 tests/CMakeLists.txt。原 0.1.9 format.c 的能力回归记录在 `baseline-capability-repro.log`，92 检查失败 13 项（含新增策略/日志要求，不能说都是用户设备实测故障）。
