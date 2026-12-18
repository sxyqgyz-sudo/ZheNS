# 0.1.3：游戏已编译、启动时退出的修订

## 本次日志已经确认的进展

依据 `ScarletNX-20261128T213013.txt` 中的 **session-current.log** 与
**driver-current.log**，0.1.2 在设备上成功安装 `prod.keys`，成功导入
1,910,350,379 字节的游戏文件，并完成《世界游戏大全 51》的重编译。
86/86 个编译块及 55 个 NRO 模块都有完成记录；主代码模块约 261.7 MB。
同一导出文件里的旧 `Permission denied` 属于 **session-previous.log**，
不是本次导入再次失败。

当前失败发生在原生代码加载阶段：原模块路径和 `/proc/self/fd/46` 的
`dlopen` 报 `Out of memory`，cache 路径尝试报 `No such file or directory`，
随后 runtime 记录 `FATAL` 并主动退出。执行顺序表明它还没有到 GPU 初始化或
`video_init`，所以这份日志没有证明窗口创建或显卡驱动失败。

鸿蒙版从游戏库启动时，会结束菜单的 SDL 资源，再由同一进程接管游戏界面。
原来的 FATAL 正发生在这个交接之后、游戏显示界面创建之前。

## 为什么不能据此认定手机实际内存不足

`512 / 256 / 128 GiB` 是游戏虚拟地址空间的保留尝试。
源码使用 `PROT_NONE | MAP_NORESERVE`，成功保留 128 GiB 不代表已占用 128 GiB RAM。
这次失败发生在 `mem_init()` 之前，后续的页状态表等结构尚未初始化。

另一个需要区分的因素是系统动态库命名空间。华为官方说明，普通应用的 `dlopen`
可加载范围通常是安装包目录和公开的系统库；可写的游戏目录与普通应用库目录具有
不同用途。OpenHarmony musl 的相关源代码中，绝对路径被命名空间拒绝的分支可不设置
新的 `errno`，而上层错误文本使用 `%m`。因此，先前保留地址空间失败留下的 `ENOMEM`，
以及探测目录留下的 `ENOENT`，都可能混入后一次库加载错误的文本。

这是与日志相容的源码证据，**不是对这台手机具体 libc 分支的实测定性**。
本次导出没有系统加载器的完整 `MUSL-LDSO` 拒绝记录，也没有当时的 RLIMIT、VSS、RSS。
0.1.3 保留原有虚拟地址空间布局，增加这些只读诊断，不凭这行错误缩减 guest 布局。

## 代码调整

### 1. 游戏代码使用现有对象加载器

OHOS 生成 `_code.snxobj`，复用 ScarletNX 已有的原生对象重定位和代码 arena。
本机编译的 pack 包含对应 runtime 对象：AArch64 为 rtlib，AArch32 为 armlib；
不会把 OHOS 当作 iOS 交叉编译目标，也不会混入 Darwin ABI。

加载器先检查文件大小、对象数量、对象边界与尾部，再计算 code / read-only / data 三个
区域，进行正常的 JIT 映射、重定位和指令缓存同步后才交出可执行地址。
读文件、分配、区域保留、重定位、发布失败都带阶段名称；失败释放临时数据和 arena。
成功后临时文件字节会释放，运行代码的 arena 保留到进程结束。

### 2. 主模块与 NRO 使用一致的路径

主模块解析 `snx_module` 或 `snx_module_arm`，保留原 ABI 检查，并读取 variants、routes
与 `snx_nros`。NRO 同样生成和加载 `.snxobj`，其导入函数仍按既有 dispatch / hook
规则绑定。NRO 验证失败沿用原有 JIT 回退，日志写出具体原因。

成功加载的 NRO 不会在 guest 解除映射时立即释放 native arena，因为其他线程可能仍持有
其中的函数地址。这与原来保留 DSO 的生命周期要求相同。

### 3. 旧产物重新编译

0.1.2 的 `_code.so` 不能直接改名为 `.snxobj`。新版仍识别旧游戏目录，但不把旧 `.so`
当作已就绪的新代码；有内部 dump 或可用提取数据时重新编译。新 pack 与完成 stamp
都存在且相符才直接运行。

升级不会依靠 HAP 版本号使 `.abi` stamp 自动失效：原 stamp 只包含 runtime ABI 和 mods，
所以 GUI 与 driver 都需要显式检查产物格式。缺少可重新编译的源文件时提示恢复源文件，
保留已有目录、密钥、设置和存档。

### 4. 启动日志

日志新增菜单清理、runtime 接管、模块加载、guest 内存、文件系统、GPU、窗口初始化、
准备阶段与 guest 主线程的前后标记。即使尚未生成游戏专用 log，早期标记也写入会话日志。

内存诊断只读以下内容，不改变限额：

- 实际已保留的 guest virtual base / span。
- `RLIMIT_AS`、`RLIMIT_RSS`、`RLIMIT_DATA` 的 soft / hard 值。
- `/proc/self/status` 的 `VmSize`、`VmRSS`、`VmPeak`、`VmHWM`。

单份报告上限 2,048 字节，proc 读取上限 16 KiB；读取失败标明 unavailable 与 errno，
不会使游戏启动失败，也不导出任意 maps、游戏内容、密钥内容或存档。

原有正常执行保护继续生效。映射失败会区分 memfd、ftruncate、执行映射、可写别名及 data
保护；AArch64 的 membarrier QUERY、REGISTER 与 SYNC_CORE 有独立诊断，发布失败时不执行代码。

## 在手机上更新和验证

1. 用原来的设备签名配置签名 **0.1.3**，覆盖更新同一应用，保留应用数据。
2. 打开应用，在日志导出页确认版本为 `0.1.3`，再进入游戏库打开已有游戏。
3. 等待新版重新编译完成。目标记录应出现 `_code.snxobj`；无需重新选择已经成功安装的密钥。
4. 若源文件确实被移动或删除，按界面提示重新定位或导入自己的原游戏文件。
5. 若再次退出，重新打开应用，优先在欢迎页导出日志，再尝试下一次运行。

下一份日志应能区分以下进度：

| 日志标记 | 说明 |
| --- | --- |
| `menu_cleanup.done` / `runtime.takeover` | 菜单清理和同进程交接完成 |
| `loading native object pack` | 已进入新 pack 加载路径 |
| `module_load.done` | 主代码载入并返回描述符；之后仍会检查 ABI |
| `guest_memory.done` | guest 内存初始化已返回 |
| `gpu_init.done` | GPU 初始化已返回 |
| `video_init.done` | 游戏显示初始化已返回 |
| `guest_main.started` | guest 主线程已启动，不等同于游戏已渲染首帧 |

HAP 构建、主机合成代码执行与 SDK 检查的具体结果见本版 `verification/` 文件。
这些验证不能替代这台手机上的 JIT 发布、完整游戏画面、音频、触控与存档验证。
交付包若标为 `unsigned`，须按原流程完成自己的设备签名后安装。

## 依据

- 用户提供的 `ScarletNX-20261128T213013.txt` 当前会话和当前编译记录。
- 本仓库 `main.c`、`entry.c`、`mem.c`、`plat_posix.c`、`plat_sdl.c` 与代码加载器。
- [华为：集成三方动态库，dlopen 与命名空间限制](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/integrate-third-party-dlls/)。
- [华为：NDK 自定义沙箱路径动态库加载 FAQ](https://developer.huawei.com/consumer/cn/doc/harmonyos-faqs/faqs-ndk-development-20/)。
- [OpenHarmony musl 动态加载器源码](https://gitee.com/openharmony/third_party_musl/blob/master/ldso/linux/dynlink.c)。
