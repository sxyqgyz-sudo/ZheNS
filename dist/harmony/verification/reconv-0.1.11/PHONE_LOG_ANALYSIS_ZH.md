# 0.1.10 真机日志分析与 0.1.11 验证目标

## 输入与证据边界

输入：`ScarletNX-20261202T234047.txt`，5,657,758 字节，75,030 行。
SHA-256：`27cd1b9aed58590b35542650b5566fb73c5c4b01a29518e7a87e6aa7ad0eeb20`。
日志对应 `0.1.10-gpu` / `c047290`，LAP-AL10 / Maleoon 955 B312，API 26。
本次 PID 56661；导出进程 PID 56725。当前与上一会话分开分析，同一会话的 session/runtime
重复事件不重复计数。以下结论来自用户提供的真实手机日志和离线分析；没有声称在本环境复现了手机崩溃。

## 已确认的事件

| 阶段 | 证据与含义 |
| --- | --- |
| 预检 | 10.698 ms 完成，46 个目标线程同步；本次没有 EACCES。 |
| 原生游戏代码发布 | 242,513,344 字节，33 个目标线程同步完成。 |
| Vulkan | +12.37 s 完成初始化。 |
| 窗口 | +14.29 s swapchain 从 2442×939 更新为 2442×1140；此后继续执行。 |
| 游戏 / 音频 | +14.90 s 进入 guest main；+15.95 s 打开 OHAudio。 |
| 显示流程 | +18.59 s first present；+24.92 s 计数 65。只证明经过显示流程，不证明像素内容正确。 |
| BC 纹理 | BC1/2/3/7 选择 ETC2，BC4/5 选择 EAC，BC6H 选择 RGBA16F。 |
| BC 执行 | EAC/RGBA16F 转换 compute pipeline 返回成功；BC4 UNORM 的 1 dispatch / 1 block 在 +20.43 s 确认 GPU 完成，其他批次仍是 recorded/pending。 |
| 崩溃 | +26.20 s，SIGSEGV，访问 0x10，系统 `libbishenggpucompiler_v500.so.15 +0x1742d0c`，线程 `Vulkan pipeline`。 |

失败管线 `aa86350225dde607`：VS `383af8c6c53a7766`，FS `8cd5f52d490fec6e`。
驱动偏移及 VS/FS 标识与 0.1.9 相同。失败调用是游戏 graphics pipeline 创建，
不是前述纹理转换 compute pipeline 创建。驱动库内崩溃本身仍不能排除应用输入或其他驱动状态因素。

崩溃前 footprint 3534 MiB，系统 free 3938 MiB，GPU 分配块 592 MiB。
`guest 3283 of 3285 MiB` 表示游戏预算，不能据此判为手机 OOM。
本次没有 device lost / surface lost 返回记录；旧版未采集完整生命周期事件，不能据此证明切屏绝无影响。
旧的三个 raw64 SULD 拒绝未再出现。另有两个预翻译 TEX.B 句柄问题仍存在，与失败 FS 不同，尚未修正。

## 实际 GPU 捕获分析

64 个完整输入捕获中包含 23 次 shader module 创建和 41 次 graphics pipeline 创建。
63 次调用有返回记录。唯一未返回的是 `capture-005` / sequence 70 / TID 57304，正对应失败管线。
所有源文件 omitted/short_read 为 0；无实际 INCOMPLETE 输入记录。原提取器误把两行说明文字计为
incomplete marker，此版已修正，并以本份原始导出确认 105 个 blob、23 个去重模块的字节完全未变。

23 个去重模块通过 `spirv-val --target-env vulkan1.3`。失败 VS 为 11,520 字节，
SHA-256 `f3fffc2c7fbf92051a3c42f1f8994ee5f1cc94cfb97b9ebe323499189ef4f26b`；
失败 FS 为 26,672 字节，SHA-256 `ca144d758b8e693fb55f01371c75ec802e073677ce83de1dab26dee5a166815c`。
逐项审查了捕获的 VS/FS location、描述符 set/binding/stage、push constant 范围以及动态态：
这些项目未找到足以解释崩溃的明显不匹配。旧日志没有完整原始 device feature/limit 快照，
离线 SPIR-V 校验也不等于完整 Vulkan 调用验证或真实驱动执行。

40 个成功的 graphics captures 都未使用 `MaximallyReconvergesKHR`。
唯一失败管线的 FS 使用了该执行模式。另一个包含该模式的模块只完成了 shader module 创建，
尚未出现在 graphics pipeline 调用中。该差异支持做受限的 A/B 验证，尚非唯一根因证明。

## 0.1.11 的范围

默认 auto 模式下，只对本日志的 OHOS + vendor/device + driver ID/version 组合避开该扩展；
用翻译器既有的最低 PC 收敛调度路径重新生成程序，而不是删除 SPIR-V 执行模式或跳过绘制。
显式 on/ignore 覆盖保持；其他 GPU、驱动版本、操作系统不受该新规则影响。
记录实际能力/启用状态、窗口和 Surface 生命周期，使下一份日志能检验假设。

另确认原 `pf_key()` 未纳入 `maximal_reconvergence`：同一构建改动此设置时，旧 SPIR-V 缓存可能被错误复用。
将该字段加入编译结果的缓存键部分，保留 guest 源记录的兼容性并要求重新翻译。
0.1.10 本次启动已因 build key 变化重建缓存，因此不能反过来认定此遗漏造成了本次崩溃。

下一份手机日志应确认：新版本和提交、默认规则是否匹配、FS 是否走 dispatch loop、
原失败管线是否返回；如果仍崩溃，要比较真实 VS/FS 二进制、驱动偏移与调用阶段。
若运行继续，还要检查画面内容和后续错误。候选可能增加 GPU 编译时间及执行成本。

### 外部规范

- [Khronos maximal reconvergence 特性](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR.html)：必须查询并在建 device 时启用对应 feature，才可使用该执行模式。
- [Khronos 控制流扩展说明](https://docs.vulkan.org/features/latest/features/proposals/VK_KHR_shader_maximal_reconvergence.html)：该模式涉及跨 invocation 的收敛语义，不能把直接删除标记等同于语义保持的兼容转换。
- [Khronos Vulkan validation overview](https://docs.vulkan.org/guide/latest/validation_overview.html)：完整有效使用还包括运行时 API、对象和状态条件，不能由单个模块的离线校验替代。

原始游戏着色器只用于用户日志的离线诊断；本源码的测试材料使用合成程序，未将捕获的游戏着色器作为分发测试数据。
