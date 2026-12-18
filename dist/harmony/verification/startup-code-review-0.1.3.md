# 0.1.3 启动链与代码包加载独立审查

日期：2026-11-28。审查者：`commit_review` 子代理。

## 结论与范围

当前补丁可以进入完整 HAP 构建和真机验证。审查覆盖主程序与 NRO 的原生对象包加载、旧 `.so` 产物迁移、代码发布失败行为、启动内存诊断和菜单到运行时的交接。未发现本次改动的阻断问题。

本结论以源码检查、真实主机对象加载与执行、受控故障注入、SDK 编译为依据。尚未在用户手机上执行本次构建，未确认该游戏已能进入画面；最终 HAP 构建、签名和包内容验证由发布记录单独说明。

审查时的源码指纹见 `startup-review-sources-0.1.3.json`。本代理实现并自测 `code_loader.c` 的 OHOS 诊断和 `harmony_code_publish.c`；该部分另经主代理与 pack 实现代理审查。pack、NRO、迁移和内存诊断由其他代理实现，本代理进行交叉审查与独立测试重跑。

## 日志能够确定的失败阶段

依据用户提交的 `ScarletNX-20261128T213013.txt`，0.1.2 已完成密钥导入、NSZ 导入、主模块及 55 个 NRO 的编译。主模块报告约 261.7 MB。新一轮的失败发生在启动后的模块加载阶段：普通文件路径和 `/proc/self/fd/46` 的 `dlopen` 均报告 `Out of memory`，缓存副本的加载报告 `No such file or directory`，随后出现明确的 `FATAL`。

源码中的对应顺序为：

1. 菜单记录待启动参数，退出菜单循环，销毁自身的 SDL 窗口并调用 `SDL_Quit()`。
2. `snx_switch_main()` 在同一进程进入 `snx_main()`。
3. `mem_reserve()` 预留客户机虚拟地址空间。
4. `load_module()` 加载编译产物；0.1.2 的这一步调用系统动态加载器并失败。
5. `fatal_code()` 输出 `FATAL`，最终经 `plat_exit_now()` 调用 `_exit()`。

失败发生在 `game_dirs()`、客户机内存初始化以及游戏窗口初始化之前。因此，现有日志与“没有新游戏窗口、应用退出”的表现相符，无须假定发生了另一个 SDL 崩溃。没有每游戏日志也与失败阶段相符。SDL OHOS 后端的消息框接口尚未实现，不能依赖这个早期阶段出现可见的错误弹窗。

512 GiB、256 GiB 的预留失败和 128 GiB 的成功，描述的是 `PROT_NONE | MAP_NORESERVE` 的虚拟地址范围，不能解释为手机已分配 128 GiB 物理内存。当前日志不足以把后续 `dlopen` 的 `ENOMEM` 唯一归因于物理内存不足、虚拟地址压力或动态加载器策略。缓存路径出现 `ENOENT` 也不单独证明缓存复制没有发生；当前控制流只会在复制成功之后尝试该次加载。

## 加载设计审查

### 原生对象包

OHOS 输出改为 `_code.snxobj`，沿用已有对象打包、ELF 重定位和代码区加载器。`pack` 标志控制输出格式，原生编译仍使用本机目标；它没有借用 iOS 的 Darwin 交叉编译目标。原生 A64 模块包含对应 runtime 对象，32 位客户机的主模块包含 `armlib`。iOS 的薄包仍由调用者提供额外 runtime 对象，原有接口语义得到保留。

`pack_loader.c` 检查文件大小、魔数、对象数量、每条记录长度、尾随数据以及区域尺寸相加溢出，然后分配代码区、重定位并发布。失败会释放输入表、文件缓冲和已创建的代码区；调用者只在成功后取得导出地址。实际 I/O 错误带操作名和 `errno`，格式与重定位错误采用自己的原因文本，避免把先前残留的 `ENOMEM` 误当成新的失败原因。

该路径直接把本应用生成的对象交给已有代码加载器，不依赖把可写沙箱内的生成文件当成安装包动态库加载，也未引入私有 namespace 接口或放宽访问规则。正常内存分配、可执行映射与代码发布仍必须成功。

### NRO 与对象生命周期

OHOS NRO 使用 `.snxobj`，保留生产代码中的 ABI、构建 ID、基址、尺寸和代码范围校验。导入表仍绑定游戏入口、直接导入、hook 和 NVN 入口。已接受的 NRO 持有自己的代码区，在既有 remap 流程中继续保留；拒绝与失效路径释放代码区并清空模块、查询函数及导入指针。

主模块的代码区保留至进程结束，因此从其中取得的 descriptor、函数表、variants、routes 和 NRO 表不会因输入文件缓冲被释放而失效。包输入文件可在重定位完成后释放。

### 旧版本产物

GUI 和 driver 继续识别旧 `_code.so`，使已导入游戏仍然可见。GUI 的 `made_here()` 明确要求存在新 `.snxobj`；旧产物即使 ABI 与 mods stamp 相符也不能直接启动。driver 的完成检查同样要求新后缀，缺少新包时从已记录来源或保留的提取文件重编译。

两种格式并存时，列表优先显示新包并抑制重复条目。主程序、附加程序与 NRO 的后缀贯穿 writer、driver、browser、runtime；旧文件、原始导入文件、配置及存档不会因这次格式识别自动删除。若原始来源和可用提取文件均不存在，重编译会失败并保留已有文件。这需要用户补回游戏来源，不能通过把旧 `.so` 改名解决。

## 可执行代码发布与故障行为

OHOS/AArch64 保留原有的缓存刷新和跨核心同步要求。新增 `MEMBARRIER_CMD_QUERY` 只记录内核支持掩码；它没有增加新的权限要求，也没有取消后续注册与同步。`REGISTER_PRIVATE_EXPEDITED_SYNC_CORE` 或 `PRIVATE_EXPEDITED_SYNC_CORE` 被拒绝时继续返回失败。

映射错误现在区分虚拟区域预留、memfd 创建、`ftruncate`、RX/RO 视图、RW 别名和数据 `mprotect`，并记录字节数、保护标志、原始数字 `errno` 及文本。错误清理前保存 `errno`，避免 `close()` 或错误文本格式化掩盖真正原因。

审查确认：代码区只有在重定位和代码发布成功之后才提交导出地址、符号表及已用空间。同步失败不对调用者发布新函数地址；已有函数仍可用。新增诊断没有跳过同步、改变原有映射顺序或使失败路径假装成功。

SDK 检查确认目标定义 `__OHOS__`、`__linux__`、`__aarch64__`，公开头文件与 libc stub 含相关 syscall/接口。现有 ARM64 产物中可见真实缓存维护指令和同步调用。这些检查证明编译与链接路径存在，不能替代对用户手机内核的执行验证。

## 内存与阶段诊断审查

新增快照保留调用入口的 `errno`，只读 `RLIMIT_AS/RSS/DATA` 和 `/proc/self/status` 的四个内存字段。输出缓冲有界；状态文件最多读取 16 KiB、64 次 read，连续 EINTR 也有上限。无权限、缺少字段或读取失败只产生不可用标记，不改变原有 reserve tier、地址布局或启动控制流。

新增阶段日志能够区分菜单清理、运行时接管、模块读取/预留/加载、文件目录、客户机内存、图形与窗口初始化。下一轮真机日志可以显示代码包是否通过，以及失败发生于文件读取、映射、代码同步还是后续游戏初始化。

## 实际验证

| 验证 | 结果 | 能支持的结论 |
| --- | --- | --- |
| 代码发布故障测试 | 105 checks；ASan + UBSan，退出 0 | 注入注册/同步拒绝、映射与保护失败时，不发布指针或符号，清理映射与 FD，已有函数保持可执行 |
| 独立重编并重跑对象包测试 | 69 checks；ASan + UBSan，退出 0 | 真实 host ELF 主模块、32 位客户机 descriptor 和 NRO 包被加载、重定位并执行；导入绑定、保留与拒绝清理有效 |
| 独立内存诊断测试 | 47 checks；ASan + UBSan，退出 0 | 有界读取、格式校验、错误处理与 errno 保留有效 |
| `code_loader.c` 实际 OHOS 编译命令 | 退出 0，无诊断 | 修改可使用本项目真实 SDK/宏/选项编译为 ARM64 目标对象 |
| `code_loader.c` 普通 host 分支编译 | 退出 0，无诊断 | 新 OHOS 诊断没有破坏普通 host 分支编译 |
| 迁移控制流 | 源码交叉审查通过 | 旧 `.so` 无法仅凭相同 ABI stamp 绕过新包重编译；实际迁移 harness 另有验证记录 |

对象包测试执行的是 Linux host 指令。代码发布测试在 host 上注入 OHOS/AArch64 同步返回值，并使用真实 host 映射和机器代码检查状态提交。这两类测试均不声称已在 HarmonyOS ARM64 手机执行。容器环境下关闭 LeakSanitizer；ASan 与 UBSan 仍启用。测试编译中的既有通用源文件警告保留在 JSON 输出中，没有把有警告的编译描述成无警告。

可复核记录：

- `code-publish-tests-0.1.3.json`
- `code-publish-sdk-0.1.3.json`
- `code-publish-host-compile-0.1.3.json`
- `native-pack-independent-0.1.3.json`
- `memory-startup-independent-0.1.3.json`
- `startup-review-sources-0.1.3.json`

## 实际边界

对象包路径仍会消耗文件缓冲、代码区、符号与重定位表所需的内存，并受现有代码区容量限制。它不会自动消除虚拟地址或物理内存压力。读写别名共享底层页，但各占用地址空间。

本次尚未实测用户手机上 memfd/RX 映射、AArch64 同步命令和游戏后续 GPU/窗口行为，也未取得失败的完整游戏 ELF 来测量其真实 `PT_LOAD` 跨度。此前的 FATAL 已定位到加载阶段；现有证据不支持为该错误指定唯一的内核或 SELinux 根因。

主包及各 NRO 分别落盘，不是所有游戏产物组成的一个目录级事务。旧 `.so` 保留可能暂时占用额外存储。此次更改保留现有失败停止行为；当必要权限、内存或同步操作不满足时，仍会报告失败。

## 公开接口依据

- Huawei HarmonyOS 动态库集成与 namespace 规则：<https://developer.huawei.com/consumer/en/doc/HarmonyOS-Guides/integrate-third-party-dlls/>
- Huawei HarmonyOS seccomp 符号清单：<https://developer.huawei.com/consumer/en/doc/harmonyos-references/seccomp-symbol/>
- Linux `membarrier(2)` 接口说明：<https://man7.org/linux/man-pages/man2/membarrier.2.html>

公开允许清单只支持接口层面的判断，不能证明所有具体命令、映射或设备配置均可成功；设备执行结果仍以新的真机日志为准。
