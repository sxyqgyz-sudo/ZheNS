# NX2Harmony 可执行内存与 JIT 路径参考审查

审查日期：2026-11-29（Asia/Shanghai）。只读研究；未修改 ScarletNX 生产代码，未编译或运行 NX2Harmony，未验证任何手机上的执行结果。

## 1. 固定来源与结论

通过用户指定的 GitHub 插件读取仓库、固定提交、完整树目录及具体源码。审查固定在 [kongmuqiu/NX2Harmony@33837ad8cb2c68c9b079c8e768b97ed043889787](https://github.com/kongmuqiu/NX2Harmony/tree/33837ad8cb2c68c9b079c8e768b97ed043889787)。该提交时间为 2026-11-19T12:22:00Z；树为 `e96e5249d1212c9d30ff6b0b28a4452e7da2b6ec`，GitHub 返回的递归树没有截断。本次只读取相关文件，并未完成整个仓库或其全部上游依赖的安全审计。

**它可借鉴的执行架构是：在电脑上预先改写、修补游戏 ARM64 指令，将模块打入 `libtotk_guest.so`，把该动态库随应用签名和安装，再由手机系统动态加载器映射。** 三份游戏后端的 OHOS loader 都采用这一结构。当前查到的代码没有提供“运行时 memfd RX 如何获批”或者“匿名 RW→RX 已在该手机上成功”的证据。具体实现如下。

源码注释声称 HarmonyOS 只执行签名文件，这是项目作者对其方案的解释。本报告不把该注释提升为官方权限规范，也不由此断言用户已经具备的 JIT 权限无效。

## 2. 实际执行路径

### 电脑构建：代码已经成为 ELF 的可执行节

[`gen_embed_ohos.py`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/gen_embed_ohos.py) 的实际操作：

- 第 23、31–42 行读取改写验证结果，核对模块完整 SHA-256、模块布局以及导出的 text 长度；非 main 模块要求 text 没有额外补丁。
- 第 47–57 行生成 ELF 汇编节：原 text 为 `ax`，rodata/data/bss/key 区为 `aw`，改写器的 patch 区为 `ax`；main 的运行参数 tail 为 `aw`。
- 第 58–62 行生成链接脚本，使各部分仍处于原模块内部偏移；使用 16 KiB 对齐，并将模块起点对齐到 64 KiB。
- 第 63–77 行生成模块表和各段摘要，输出 `guest_images.S`、`guest_layout.ld`、`guest_modules.c`、`guest-manifest.json`。

[`build_ohos.py`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/build_ohos.py) 第 99–109 行明确以 `-DTOTK_OHOS=1`、`--target=aarch64-linux-ohos` 和真实 ELF TLS 选项构建。第 200–212 行把生成文件链接为 `libtotk_guest.so`，使用上述链接脚本、`-nostdlib`、`--no-undefined`、`-z,max-page-size=16384`。运行支持代码另成 `libtotk_ohos.so`。因此，不能把文件中 Android/其他平台分支的匿名映射代码当成 OHOS 实际启用的分支。

[`tools/export_text.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/tools/export_text.c) 第 71–96 行在电脑主机上用普通 RW 匿名内存装载图像，调用游戏补丁代码，并导出 main text。它检查补丁没有改写 text 以外的原图像区域。该主机内存并不承担手机上的代码执行测试。

### 手机加载：系统加载已生成的动态库

[`NativeGames loader.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/overlay/runtime/loader.c) 第 267–304 行为 OHOS 专用 `map_module()`：

1. `dlopen("libtotk_guest.so", RTLD_NOW | RTLD_LOCAL)`，通过 `dlsym()` 取得 `totk_guest_modules`。环境变量允许改变库名，但这不等于获得了对任意未签名库的执行许可。
2. 校验库内模块和 `runtime-tables.bin` 的改写摘要一致。
3. 校验 text、data、patch、tail 的长度、地址、16 KiB 对齐及原模块偏移；逐段核对 SHA-256。
4. 直接把 DSO 已映射的模块起点赋给 `m->base`，填写可写 key 页的线程槽位偏移；此分支没有重新 mmap 游戏代码。

相同的选择出现在 [`OOT loader.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/OOT/native-harmonyos/overlay/runtime/loader.c) 第 279–316 行和 [`LZA loader.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/LZA/native-harmonyos/overlay/runtime/loader.c) 第 277–314 行。

NativeGames 的 `relocate()` 第 341–359 行要求每个重定位写入点处于 data 起点和 key 页之前，写入的是数据区。`seal()` 第 372–385 行在 OHOS 下只把 rodata 和 key 页保护为 R，随后返回；非 OHOS 分支中的 text/patch `mprotect(RX)` 和缓存刷新不在这一 OHOS 分支执行。

### 运行期补丁：校验预制指令，修改数据参数

虽然 loader 第 809 行仍然调用 `runtime_game_patches()`，[`game_patches.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/overlay/runtime/game_patches.c) 第 108–124 行把 OHOS 的 `CODE_PATCHED_AT_BUILD` 设为 1。对应 `put_word()` 读取并校验已经嵌入的指令；不会把 replacement 写进 text。

第 556–577 行的 OHOS 路径核对实时步进、分辨率、跳板和 FPS 补丁后返回。可调整的分辨率数值等写入预留 tail 数据页。第 392–414 行、462–470 行中的其他 text 写入分别受 `CODE_PATCHED_AT_BUILD` 的提前返回保护。只搜索 `memcpy`、`mprotect` 而忽略这些条件，会误判为 OHOS 在运行时修改签名代码。

## 3. HLE 适配器也使用预编译代码

NX2Harmony 的 [UPSTREAM_PIN](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/UPSTREAM_PIN) 固定公共上游 `AurelioB/totk-android@e3c915fc1bb684fae5140c540dc69e44cfb14e77`。构建脚本先取此上游，再覆盖本仓 OHOS 文件。

进一步只读核对这个固定上游：

- [`runtime/hle_stack.S`](https://github.com/AurelioB/totk-android/blob/e3c915fc1bb684fae5140c540dc69e44cfb14e77/games/totk/runtime/hle_stack.S) 第 101–111 行在 `.text` 中预编译 4096 个固定大小 thunk。
- [`runtime/hle_stack.c`](https://github.com/AurelioB/totk-android/blob/e3c915fc1bb684fae5140c540dc69e44cfb14e77/games/totk/runtime/hle_stack.c) 第 33–48 行的 `runtime_hle_wrap_named()` 用锁分配目标表项，返回现成 thunk 地址。它没有生成或重新封页新的指令。
- [`runtime/mprotect_stats.h`](https://github.com/AurelioB/totk-android/blob/e3c915fc1bb684fae5140c540dc69e44cfb14e77/games/totk/runtime/mprotect_stats.h) 是统计封装选择，不是公开可见的 JIT 权限申请实现。

**可借鉴之处：** 为 ScarletNX 后续需要重定向的 hook 设计不可变入口与可变数据目标表，可减少运行中改写 text 的需要。但必须覆盖所有已经外泄的函数入口、直接调用和 NRO 导入，并验证并发与内存顺序；这不是本次 `code_memory_ohos` helper 可以直接处理的操作。

## 4. 线程 TLS 是另一个独立的执行前提

[`host_tp.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/overlay/runtime/host_tp.c) 第 8–40 行使用真实 `__thread` 数组，读取 `TPIDR_EL0`，在第一个运行线程上测量数组相对 TP 的偏移，并在每个执行 guest 的线程上重新核验。偏移不同会明确拒绝运行。注释解释了库加载前已存在的线程可能有不同 TLS 布局。

对应 [`totk_napi.c`](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/ohos/totk_napi.c) 第 104–113、483–490 行由 N-API 启动新 pthread 执行 runtime，设置 64 MiB 线程栈。该实现在检查“真正执行游戏之后”的问题时有参考价值；它不能解释 ScarletNX 当前发生在 RX 映射之前的 EACCES。

## 5. 权限、预检和成功日志的证据边界

| 项目 | 读到的实际内容 | 能支持的结论 |
| --- | --- | --- |
| 模块权限 | [module.json5](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/entry/src/main/module.json5) 的 requestPermissions 为振动、加速度计、陀螺仪 | 此文件没有声明 JIT 特权；不能据此推出 HarmonyOS 全部签名/配置机制的能力边界 |
| 数据页探针 | `totk_napi.c` 第 70–96 行测试 RW 匿名数据页的 mremap/alias，以及单独的 memfd_create | 不测试 memfd RX，也不测试匿名 RW→RX，不构成当前 ScarletNX 后端的执行证据 |
| 原生跨模块探针 | `loader.c` 第 679–692 行的 probe 创建 4 个线程，总共调用计时 gate 4000 次 | 真正运行并输出成功时，证明该构建中这条已嵌入代码调用链；其输出明确排除构造器和游戏入口 |
| 初始化 checkpoint | `loader.c` 第 727–731 行核对构造器状态和 nnMain 的指定调用点，然后输出并退出 | 真正观测到该输出，只支持到 focus setup 的初始化进度，不等同于完成游戏或持续渲染 |
| 故障探针 | `loader.c` 第 492–528 行分别读取 unmapped / PROT_NONE 数据页 | 验证故障处理路径，与生成代码授权无关 |
| 日志路径 | `totk_napi.c` 第 279–288 行在 filesDir/android 建目录，打开 totk-native.log，并重定向 stdout/stderr | 可借鉴日志覆盖位置，但打开文件和线程启动的成功不代表游戏进入画面 |

本仓 [NativeGames CHANGELOG](https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/CHANGELOG.md) 第 11 行是**作者的真机测试声明**：一次约 8 分钟游玩、24.5–30 FPS；同时明确使用另一打包工具及另一个包名，本仓自己的完整 `build_hap.ps1` 到安装推送链尚未从头实机走过。第 28 行也保留了两帧模式偶发世界停住问题的不确定性。这里没有把声明冒充成本次实际复测，也没有把源码里的成功输出模板当作已收集到的手机日志。

仓库树中本次按日志/验证结果等名称检索，没有找到可用于独立重放上述测试的完整原始设备日志附件；这只是本次检索范围的结论。可能存在其他命名的证据或外部附件。`SOURCES.tsv` 还明确记录了部分后端来源为工作目录快照，以及维护者电脑上保留的补丁。它应当连同固定公共上游一起理解，不能视为全部历史来源都已公开、全部构建结果都已重复验证。

## 6. 对 ScarletNX 0.1.6 的直接判断

当前 ScarletNX 0.1.5 设备日志已经定位到 memfd 的 RW 视图创建成功，随后共享 RX 视图 `EACCES`。NX2Harmony 没有提供能修正这次 syscall 参数或为该映射授予权限的现成补丁。

当前拟修复的 anonymous-wx 路径应继续保持这些约束：

1. 对调用者拥有、尚未发布、独占的匿名私有页执行 RW→RX/R；旧已发布代码页保持不变。新增代码、rtlib、main、NRO 和增量 JIT 统一走同一后端。
2. 预检必须真实执行该后端写入并封页的测试函数，完整记录 begin、seal、缓存/跨线程同步、执行各阶段。NX2Harmony 的预编译 DSO 成功不替代这个预检。
3. `mprotect` 失败时保留真实 errno 和 operation；清理失败使 loader 不可复用。不得把 grant/同步失败降格为成功。
4. 需要对真实目标手机验证匿名 RX 授权。即使本机单元测试、SDK 编译和签名打包均通过，也不能宣称游戏已运行。

如果真实设备仍拒绝匿名页执行，NX2Harmony 提供了一个值得评估的**独立分发架构**：在电脑完成 game-code 构建，把可执行内容放入 HAP 内的 DSO，然后签名安装。对于 ScarletNX，这需要额外设计 `.snxobj` 到 ELF 的封装、重定位/外部符号 ABI、代码/数据布局、rtlib 和 NRO/动态发现代码处理、应用构建与签名流程。当前函数包装和运行时增量 JIT 不能仅靠把文件改名为 `.so` 获得这种行为。用户安装后直接导入任意游戏的目标，也不能由一个已签名固定游戏 DSO 自动满足。

当前最适合借鉴的实现细节是：严格校验代码产物与元数据的一致性，固定模块布局，保护代码与可变数据的边界，逐阶段日志，针对真实执行线程验证 TLS，以及把需要动态控制的状态放在数据表。以上不要求降低 ScarletNX 的代码发布同步要求。

## 7. 关键 blob 身份

以下均来自上述固定 NX2Harmony 提交，便于后续比对文件是否变化：

| 文件（相对后端 native-harmonyos，另有说明） | Git blob SHA |
| --- | --- |
| NativeGames `overlay/runtime/loader.c` | `88f294944822a24c64fb0cee109bebb2ec903bf3` |
| NativeGames `gen_embed_ohos.py` | `a9b5be7616aa50100d3f5be91869bc33fdfdbb7b` |
| NativeGames `tools/export_text.c` | `42418980f1ce08a9c090f9dd6b9b07c10c27a605` |
| NativeGames `overlay/runtime/game_patches.c` | `98a011013674a182bd80c415fa964c4c15031c0c` |
| NativeGames `overlay/runtime/host_tp.c` | `79f6d95de388282315332cb79111e356f443e1d3` |
| NativeGames `ohos/totk_napi.c` | `40c59eeef5ff4d4fe9810f58eb45dab96f87c908` |
| NativeGames `entry/src/main/module.json5`（相对后端根目录） | `b83fa9c94e3357c5eedd2ccdab38e4a9922728d9` |
| OOT `overlay/runtime/loader.c` | `19919caaae7f90f1a56d8782a9170f2c85f92929` |
| LZA `overlay/runtime/loader.c` | `d1edcec3c53c0c62668a6c09316cc40ada814fd9` |

最终范围：源码审查与方案比较完成；NX2Harmony 的全链构建、签名安装、真机运行及 ScarletNX anonymous-wx 的目标手机验证均不在本报告已完成事项中。
