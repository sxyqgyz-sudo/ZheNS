# ScarletNX 鸿蒙原生移植工程

这是原生 HarmonyOS HAP 工程：ArkTS 启动 `UIAbility`，官方 SDL OHOS 后端管理
XComponent、窗口、音频和触摸，`libmain.so` 包含 ScarletNX 启动器与 Switch runtime。
它沿用 ScarletNX 的游戏解包、重编译与运行流程。NSP/XCI 并不会被简单改名成 HAP；
安装一次启动器后，由启动器导入游戏文件并准备运行数据。

当前打包目标是 **ARM64 鸿蒙手机和平板**。项目最低版本沿用 SDL 上游的
HarmonyOS 5.0.4 / API 16；历史 0.1.7 编译使用 HarmonyOS 26.0.0 / SDK 26.0.0.105。
最低版本字段只是安装与编译配置，兼容范围仍需真机验证。

## 当前修订：0.1.14-diag（内存追踪兼容与崩溃现场）

两份 0.1.13 真机日志分别记录 PID 44058 和 45771 的 guest 线程发生
`SIGSEGV / SEGV_ACCERR`，故障地址均为 `0x3ebc27b7c0`，系统终止原因为 `CppCrash`。
异常紧邻首次开启写追踪；已有的普通 `sigaction` 回调在鸿蒙系统崩溃处理之后，不能作为
频繁触发保护异常的可靠恢复机制。旧日志未包含故障页权限和寄存器，不能据此认定具体游戏指令。

本版在鸿蒙停用依靠保护异常的写追踪及 GPU 内存陷阱，使用既有的内容比较和 fence 回写路径；
同时让缓冲区、纹理在新的命令流轮次检查完整内容，避免旧的延迟抽样策略漏掉 CPU 更新。
无陷阱时，已绘制的分块布局颜色和深度目标也在释放时调用既有读回流程，让 CPU 直接读取能得到结果。
普通内存映射、权限、别名共享和系统原生崩溃处理保持有效。这条兼容路径可能增加 CPU 和回写开销。

日志增加有界、完整 JSON 结构的关键事件字段，以及系统提供的本应用 APP_CRASH 报告中的
故障栈、寄存器和 Maps。原始内存转储不采集；读取失败、缺失、截断和归属信息明确记录。
线程快照在新运行开始时标记待采集，实际快照包含 PID、时间和构建号，避免继承上一轮内容。
BC 完成统计也修正了提交失败后主机补信号可能造成的误报；该统计问题未触发本次闪退。

已捕获的七类失败着色器仍涉及 LDG/IPA 动态纹理句柄，其中运行时句柄随像素变化。
在主机用实际输入重放得到相同失败；本版未把它替换为常量、空纹理或伪造的成功结果。
因此消除上述异常机制后，仍可能遇到黑屏或缺图，不能把本版视为游戏兼容性已通过。

包名 `org.scarletnx.harmony`，版本 `0.1.14-diag`、`versionCode=10015`、`buildVersion=16`。
原生 ARM64 库重新构建；ArkTS 字节码与资源沿用已核验的 0.1.13 包。交付未签名，未在手机运行验证。
使用原签名配置覆盖安装；保留现有密钥、游戏和编译结果即可。若仍退出，重开启动器后等约 30 秒，
先导出日志，再尝试下一次运行。验证范围与复现入口见 `verification/compat-0.1.14/README.md`。

## 历史修订：0.1.13-diag（黑屏与异常退出采集）

本次 0.1.12 真机日志已通过代码执行预检：RX 封页、线程同步完成，探针实际返回 42。
Maleoon 955 B312 的收敛兼容候选已生效；记录中的 151 次着色器/图形管线驱动调用全部返回成功，
本轮没有重现旧版 GPU 编译器的 SIGSEGV。日志在运行时约 35.06 秒突然结束，没有当前会话的
崩溃栈或系统终止原因。帧数从 26.30 秒的 58 帧到 31.31 秒的 59 帧，说明显示进度明显停滞；
该计数不能证明手机显示了正确画面。日志还确认部分 TEX.B 纹理句柄无法翻译，相关绘制被跳过。

本版补齐已确认的诊断缺口，不宣称黑屏或闪退已经修复：

- 原生侧订阅本应用的 HiAppEvent 崩溃、卡死、资源超限及 APP_KILLED 系统事件，跨重启保留有界记录，
  并纳入现有日志导出。记录订阅状态、接收进程和系统原始参数；未收到事件不等于没有异常。
- 每秒记录 GPU 请求提交、驱动已接受提交、最近观察到的时间线及观察时间，并记录提交/呈现的阶段。
  采样读取缓存的原子状态，不额外调用 Vulkan 或改变等待超时；出现失败/主机补信号后不把计数冒充 GPU 完成。
- 翻译失败时保留有限份实际着色器输入和已有的翻译上下文，避免成功管线很快覆盖这些证据。
  不能完整采集或无法离线重放的部分明确说明；尚未实现日志中的 LDG/IPA 动态纹理句柄路径。

包名 `org.scarletnx.harmony`，版本 `0.1.13-diag`、`versionCode=10014`、`buildVersion=15`。
交付为未签名诊断包，实际重新编译 ARM64 原生库；ArkTS 字节码和资源沿用已核验的 0.1.12 包。
此版仍需手机验证，保留现有 BC 格式回退、收敛兼容候选、执行预检及文件导入修复。

沿用已成功的签名配置覆盖安装，启动同一个游戏一次。若再次退出，重新打开 ScarletNX，
停留在游戏库约 30 秒，给系统异步投递上次退出事件的机会，然后先导出日志，再启动第二次游戏。
通常不需要重新导入密钥、重新编译游戏或清除数据。完整分析与验证范围见
`verification/diag-0.1.13/PHONE_LOG_ANALYSIS_ZH.md`。

## 历史修订：0.1.12-diag（代码执行预检诊断）

0.1.11 的当前真机会话在启动预检 `seal.mprotect` 返回 `EINVAL (22)`，耗时 2.488 ms，
还未进入游戏运行时。导出中后续 GPU 崩溃属于上一轮 0.1.10，不能用于判断 0.1.11 的图形兼容候选。
用户确认沿用同一侧载工具、签名配置覆盖安装，并且未开启坚盾守护模式。
已核对两个交付包的内存后端源码、实际 ARM64 调用和权限清单；没有发现该路径的改动或 ABI 回归。
现有证据仍不能确认本次 RX 封页失败的具体原因；旧日志没有区分本地参数校验与实际系统调用失败。

本版修复实际安装包的诊断缺口：历史 `ExecutionPolicy.ets` 源码没有编入复用的旧 ABC，
因此把关键只读采样接入实际重新编译的原生库。在原生初始化、每次启动预检和日志导出时，
记录公开 API 的自有权限查询结果、应用签名指纹和可查询的调试状态。权限布尔值不等于
内核 RX 决策或完整 Profile 核验；无法查询的状态明确标为 unknown。
当前 SDK 不含 DeviceSecurityKit 安全模式接口，程序不会把未采集当作“普通模式”。

代码页诊断区分本地参数校验和实际 `mprotect` 返回，保留原始 errno、运行时页大小、对齐信息，
失败时只读记录对应映射区间，并记录预检经过的步骤。读取诊断失败不改变执行预检的结果。
原来的匿名页写入、RX 封页、缓存维护和线程同步顺序保留；不会跳过失败继续执行。
已有 BC 纹理回退、Maleoon 收敛兼容候选、游戏/密钥导入及完整 GPU 日志导出继续保留。

包名 `org.scarletnx.harmony`，版本 `0.1.12-diag`、`versionCode=10013`、`buildVersion=14`。
本版是未签名诊断修订，尚未在手机上验证；不能据此宣称启动或 GPU 崩溃已经修复。
HAP 仍复用原 ArkTS 字节码和资源，新采样在原生库内实现，不依赖未编入的 ArkTS 源码。
沿用现有签名配置覆盖安装，启动同一游戏一次后导出日志；预检失败时可直接在当前进程导出。
通常不必重新导入密钥、重新编译游戏、卸载应用或删除已有数据。
详细证据见 `verification/diag-0.1.12/PHONE_LOG_ANALYSIS_ZH.md`。

## 历史修订：0.1.11-reconv（Maleoon B312 图形编译兼容候选）

0.1.10 的真机日志已确认 BC 改为 ETC2/EAC、BC6H 改为 RGBA16F，纹理转换管线返回成功，
其中一笔 BC4 转换已确认 GPU 完成。但相同 VS/FS 仍在系统 `libbishenggpucompiler_v500.so.15`
偏移 `0x1742d0c` 崩溃。此次完整捕获包含 41 次图形管线调用，其中 40 次返回、1 次未返回。
23 个实际 SPIR-V 模块通过离线 Vulkan 1.3 校验；这不替代真机 Vulkan 验证或驱动执行。

唯一未返回的管线使用 `MaximallyReconvergesKHR`；本次成功的 40 条管线都未使用该模式。
这提供了可验证的兼容性线索，但尚未证明该扩展是唯一原因。此版仅对日志中匹配的
OHOS / vendor `0x19e5` / device `0x20031000` / driver ID 9 / driver version `0xe0291276`
在默认 `auto` 设置下关闭该扩展，改由现有翻译器重新生成带收敛调度的控制流。
不会直接删掉已生成 SPIR-V 的执行模式。其他设备和驱动版本保持原有选择。
显式的 `on` 或 `vulkan_ban_ignore` 仍可覆盖默认规则；普通测试请保持该项为 `auto`。

同时修正着色器缓存键遗漏收敛特性开关的问题：同一构建切换设置时重新翻译，不复用另一模式的 SPIR-V。
本次 0.1.10 日志已因构建变化重建缓存，因此这个缓存缺口不是本次崩溃的已证实原因。
新增原生日志记录应用前后台、窗口焦点/大小、Surface 与 swapchain 创建和返回，以及与该管线
相关的 Vulkan 特性、已启用值和设备上限。提取器修正了把说明文字中的 `INCOMPLETE`
误算为采集缺项的问题。原有完整采集和导出功能、BC/SULD 修复、密钥和游戏导入修复均保留。

包名 `org.scarletnx.harmony`，版本 `0.1.11-reconv`、`versionCode=10012`、`buildVersion=13`。
仍保留 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`，沿用原 ArkTS ABC/资源，实际重编译原生库。
交付为未签名兼容候选，尚无此版本的手机执行结果。控制流回退可能增加着色器编译耗时和运行成本。

用原签名覆盖安装后，先启动同一游戏。版本/构建变化会使 GPU 着色器缓存重新生成，通常不必重新
导入密钥或重新编译游戏 `.snxobj`。如仍退出，重新打开后先导出日志，再尝试第二次启动。
重点检查 `VK_KHR_shader_maximal_reconvergence` 的实际设置、片元程序 `8cd5f52d490fec6e`
的控制流路径、对应管线的 BEGIN/COMPLETE 及实际崩溃位置，不能仅凭“未闪退”判断画面正确。
完整分析见 `verification/reconv-0.1.11/PHONE_LOG_ANALYSIS_ZH.md`。

## 历史修订：0.1.10-gpu（BC 纹理回退、SULD 与 GPU 现场采集）

本版基于已通过手机代码发布预检的 0.1.9。用户提供的新日志确认游戏主线程、Vulkan 和音频已启动，
约 29.35 秒在系统 GPU 编译器创建图形管线时发生 SIGSEGV。本版修复能从源码和测试确认的兼容性缺口，
同时保留实际编译输入；尚不能据上一份文本日志认定该 SIGSEGV 的唯一根因。

- 纹理目标按具体 Vulkan 格式的能力选择。鸿蒙设备不支持对应 BC 格式时，BC1/2/3/7 普通颜色贴图
  优先实时转为受支持的 ETC2，否则解码为 RGBA8；区分线性/sRGB 和透明度。
- BC4/5 有符号、双通道贴图及 BC6H HDR 使用保留对应数值语义的非 BC 目标，避免把负值或 HDR
  强行压成 8 位颜色。支持条件、选择结果、转换命令记录和 GPU 完成分别记入日志。
- 实现日志中出现的 2D/array/3D SULD raw64 读取变体，保留两个 32 位目标寄存器的原始位型。
  不支持的 buffer raw64 仍明确报告，不以伪成功掩盖缺口。
- 在驱动调用前保存实际 SPIR-V 字节、管线/布局状态、线程、序号及时间；返回后记录真实 VkResult。
  诊断在应用沙箱中保留当前及上一次运行，最多 64 个采集槽/次，每槽 512 KiB。
  在途槽不覆盖；未知状态、超限、写入或同步失败均标为 INCOMPLETE/失败。
- “导出日志”直接包含上述采集文件。普通日志上限从 1 MiB 增至 16 MiB，超限时保留启动段和末尾，
  标明省略字节、短读和导出时文件变化。默认每 5 秒记录宿主/GPU/游戏内存，未知值不写成成功的零值。

包名继续使用 `org.scarletnx.harmony`，版本 `0.1.10-gpu`、`versionCode=10011`、`buildVersion=12`。
保留 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` 和 0.1.9 的信号同步修复。
交付 HAP 沿用 0.1.9 的 ArkTS ABC/资源并更新实际编译的 ARM64 原生库；新增功能全部在原生侧。
源码内历史 ArkTS 权限快照代码不应被误认为重新编入了本次复用的 ABC。

### 安装和反馈

沿用上一次已成功的签名身份及 ACL/Profile，覆盖安装新的未签名 HAP。通常不需要重新导入密钥或重新
编译已经完成的游戏；先用原有游戏复现。运行后从现有“导出日志”按钮保存 `.txt`。如果应用退出，
重新打开后先导出日志，可保留上一轮的崩溃现场。采集会增加编译阶段的磁盘写入，本版不用于判断最终帧率。

源码包内提供提取器，校验导出中的字节数和 FNV-1a 后还原 `.spv`，不会重新翻译游戏着色器：

```sh
python scripts/extract-harmony-gpu-captures.py ScarletNX-export.txt --out recovered-spv
```

`recovered-spv` 应为新目录。`index.json` 保留来源、捕获上下文、SHA-256、缺失信息和提取失败。
提取成功不等于 SPIR-V 语义或完整管线验证通过；原生结构中的旧进程指针不能直接重放。
实际构建、测试及包内校验记录随本版 verification 材料提供；没有把宿主测试当作手机游戏运行结果。

## 历史修订：0.1.9-signal（缺失发送者 PID 兼容）

2026-12-02 收到的 `ScarletNX-20261201T231325.txt` 显示：`0.1.8-acl` 已进入
可执行内存设置之后的发布同步阶段。当前会话 49 次信号投递均进入处理函数，也全部被拒绝；
首个记录的原因是 `reject_reason=sender / reject_pid=0`，最终 ACK 为 0 并超时。
上一会话同样为 47 次进入、47 次拒绝，首个记录的原因相同。
已核对上一版真实 ARM64 库，发送端在正确的 `siginfo_t` 偏移填写了 PID、UID、token，
接收端也使用相同偏移；具体为何投递后的 PID 为 0，尚无公开内核资料能够确认。

本版只兼容缺失的发送者元数据：PID 为 0 时额外验证接收线程的原始 `getpid()` 与本进程相同；
非零的错误 PID 继续拒绝。信号类型、当前 epoch、slot/token、实际线程 TID、ISB、CAS ACK、
停车等待和 `Threads == ACK + 1` 完整性检查全部保留。新增 `handler_zero_sender_seen`
只是诊断计数，不是 ACK，不参与成功判定；SIGINFO 尺寸和字段偏移增加编译期断言及一次启动记录。

包名仍为 `org.scarletnx.harmony`，版本 `0.1.9-signal`、`versionCode=10010`、`buildVersion=11`。
本次打包沿用已测试的原 ArkTS 字节码和资源，重新构建 ARM64 原生库，并保留
`ALLOW_WRITABLE_CODE_MEMORY` 声明。新增原生日志可由现有“导出日志”功能导出。
源码中保留的下述 ArkTS 权限快照仍属于完整诊断候选，不能把它视为已编入本次复用的 ABC。

本轮原生构建环境使用 OpenHarmony API 26 SDK `26.0.0.38-Beta` 与 Clang 19.1.7，
和历史 Huawei SDK `26.0.0.105` 分别记录；构建、测试和打包证据以本版 verification 记录为准。
宿主测试与打包通过不等于手机游戏已运行，仍须使用原签名身份及匹配 ACL 的 Profile 覆盖安装验证。

本版完整构建和打包已通过。48 个宿主场景、1139 项检查全部通过，旧版对照复现当前 sender 拒绝。
实际 HAP 为 74,521,051 字节，SHA256 为
`b1a9ce7aa7de36d02c45d1f9306ec3c0bdfc3169bf6e0ec4bcc381b698a0c9da`。
原生标记为 `4731d3e`；详细证据、安装方式和边界见
[LAUNCH_FAILURE_0.1.9_ZH.md](LAUNCH_FAILURE_0.1.9_ZH.md)。

## 历史修订：0.1.8-acl（权限清单修订）

另行交付 `ScarletNX-Harmony-0.1.8-acl-arm64-unsigned.hap`，版本 `0.1.8-acl`、
`versionCode=10008`、`buildVersion=9`。它用固定提交的 OpenHarmony 官方打包工具重新打包原 0.1.7：
只增加 Native JIT 权限声明并更新版本身份，46 个条目中的 44 个内容逐字节不变。
原 ABC、三个原生库、资源和日志导出功能都来自原 0.1.7，尚未加入下述新增 ArkTS 权限快照。
这是已打包、尚未签名和真机验证的修订 HAP，不是重新编译的运行内核。
说明和校验见 [ACL_REPACK_0.1.8_ZH.md](ACL_REPACK_0.1.8_ZH.md)。

## 历史完整诊断候选：0.1.8（Native JIT 权限声明与安装状态诊断）

最新 0.1.7 设备日志在 `seal.mprotect` 返回 `EINVAL (22)`，尚未进入代码发布同步。
已恢复并核对 0.1.7 交付源码：其匿名内存 helper、loader 和一页预检与 0.1.6 对应实现一致。
Huawei 官方说明匿名内存增加执行权限受策略限制时可返回该错误，不能仅按普通文件权限或页对齐问题处理。

工程原来的 `requestPermissions` 为空。本候选补充
`ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`，让当前匿名 Native JIT 后端有明确的权限声明。
实际安装包的签名 Profile 也需要包含相应 ACL；声明本身不授予权限。配置步骤见
[JIT_PERMISSION_CONFIGURATION_ZH.md](JIT_PERMISSION_CONFIGURATION_ZH.md)。

日志增加当前进程启动时和导出时的只读快照：WC/FORT/JITFORT 三项权限的声明、AccessToken 查询状态，
目标 API、调试/签名类型及签名证书指纹。未知、未声明和拒绝分别记录；查询结果不替代原生预检。
新增记录使用 UTF-8 字节上限，避免中文或 emoji 使导出参数超过原生 4095 字节限制。
设备安全模式本候选尚未自动采集，日志明确记为 `unknown`。

包名仍为 `org.scarletnx.harmony`，候选版本 `0.1.8`、`versionCode=10009`、`buildVersion=10`。
本轮没有修改原生 C/C++。配套 DevEco 候选工程复用按哈希校验的 0.1.7 三份真实原生库，
其 native 标记 `f5f2da5` 是预期结果。源代码归档仍包含完整原生实现，可在完整 SDK 环境重编译。

**完整诊断候选状态：源码和宿主测试已准备；尚无包含新增 ArkTS 诊断代码的 HAP、SDK 编译结果或手机成功运行结果。**
此前临时工具目录已被工作区维护清理；源码、原生库和历史验证证据已按交付哈希恢复，
官方 Command Line Tools 下载入口需要登录，当前尚未恢复可运行的 SDK。
上面的 0.1.8-acl 使用独立官方打包器处理已编译输入，不需要重编译 ABC；其结果不代表完整诊断候选已通过 SDK 编译。
不要把下文历史 HAP 的 SHA-256 或测试结果当作新增诊断代码的构建结果。
本次诊断和交付边界见 [LAUNCH_FAILURE_0.1.8_ZH.md](LAUNCH_FAILURE_0.1.8_ZH.md)。

## 历史修订：0.1.7（线程身份兼容与同步诊断）

以下为原 0.1.7 交付时的记录；最新设备结果已在上方说明。

0.1.6 真机日志已经确认匿名代码页的 RW 写入和 RX 权限设置成功，当前失败移动到发布同步，
约一秒后报 `proc.deadline / errno=110`。旧诊断中的 `tid=0 / acknowledged=0 / Threads=49`
不足以确定是枚举不完整、线程编号不同、信号未到达还是处理器拒绝；不能据此宣称唯一根因已经查明。

0.1.7 核对 proc 目录身份与发送系统调用身份，按明确的 Pid/Tgid/NSpid 映射发送信号，
同时补齐扫描、投递、处理器拒绝、最新确认状态和具体超时操作的诊断。
代码发布仍要求全部其他线程真正确认并停驻，保留原来的期限、匿名页后端及失败回滚。

包名仍为 `org.scarletnx.harmony`，`versionCode=10007`、`buildVersion=8`。使用原设备签名覆盖更新，
保留现有密钥、游戏、存档及符合既有 ABI 的编译产物。详细说明见
[LAUNCH_FAILURE_0.1.7_ZH.md](LAUNCH_FAILURE_0.1.7_ZH.md)，实际结果见
[verification/launch-release-0.1.7.json](verification/launch-release-0.1.7.json)。本轮没有 0.1.7 手机执行结果。

### 0.1.7 实际交付验证

实际 native 代码提交为 `f5f2da5268ce1ac9228bd891123eb23481cdf3d3`，库中没有 `-dirty` 标记。
原生构建、ArkTS 编译和 HAP 打包通过，34 个 HAP 任务全部执行。

- 身份与诊断定向对照：18 个场景、435 项 C 检查通过，14 个失败场景另有完整 stderr 字段检查。
- 完整宿主回归：42 个场景、997 项 C 检查通过；SDK 参数适配回归：42 个场景、1,039 项 C 检查通过。
- 前述 18 个场景包含在两个 42 场景套件中，不能相加视为独立场景或缺陷数量。
- 旧 0.1.6 的 proc 身份负向基线和旧 0.1.4 的文件参数负向基线都复现预期失败；两个 runner
  已使用随包基线源码实测，可脱离 Git 历史运行。
- 生产源通过宿主和实际 AArch64 SDK 严格编译、独立源码审查；源码与测试记录哈希一致。
- HAP 三库全部加载 section、版本、clean commit、日志导出、新身份/诊断实现与 35 份许可证已核验。

Unsigned HAP 大小 **74,520,978 字节**，SHA-256：

```text
479ff76cd5ce6e6673d88e1d7725e6f89a1b5561e5441c166686ab0c0fdf0c30
```

构建保留 `entry` SemVer 警告（实际版本为 `0.1.7`）及未配置 signingConfig 警告。
当前环境没有连接可用的 HDC 手机，未完成 0.1.7 真机运行。匿名代码内存及旧 GUI/对象包测试的历史结果
没有计作本轮重跑。详见 [verification/launch-release-0.1.7.json](verification/launch-release-0.1.7.json)。

## 上一修订：0.1.6（匿名代码内存）

0.1.5 真机日志确认目录标志已修正，预检在 `memfd` 的共享可执行映射处返回 EACCES。
0.1.6 让预检、主对象包、NRO 和增量 JIT 共用匿名私有代码内存：新页 RW 写入、封为 RX/R，
完成既有跨线程发布同步后才提交地址。追加代码按页隔离，保持旧页权限；失败回滚只影响未发布页。

已同步核对 NX2Harmony 的电脑预制游戏 DSO、随 HAP 签名分发和运行期校验的实现。那是每个游戏版本
单独打包的流程，不等同于手机内动态加载对象包；不能将参考项目的验证状态冒充本版的手机结果。

包名仍为 `org.scarletnx.harmony`，`versionCode=10006`、`buildVersion=7`。用原设备签名覆盖更新，
保留现有密钥、游戏、存档及符合既有 ABI 的 `.snxobj`。详细说明见
[LAUNCH_FAILURE_0.1.6_ZH.md](LAUNCH_FAILURE_0.1.6_ZH.md)，最终证据见
[verification/launch-release-0.1.6.json](verification/launch-release-0.1.6.json)。本轮没有手机执行结果。

### 0.1.6 实际交付验证

实际 native 代码提交为 `ba3ecf382a0f25b5852961f489457f424bfb4867`，库中没有 `-dirty` 标记。
完整 native 构建、ArkTS 编译和 `assembleHap` 均通过，HAP 的 34 个任务全部执行。
三份 ARM64 ELF 的依赖、符号、段权限以及 HAP 中全部加载 section 与实际 native 构建一致；
版本、日志导出入口、匿名代码内存实现、ZIP CRC 与 35 份许可证均通过核验。

- 真实 loader 定向回归 685 项检查通过；旧 0.1.5 loader 的 6 项负向基线检查确认同策略下 EACCES。
- 普通宿主发布同步 24 个场景、562 项检查通过；目标 SDK 文件参数回归 24 个场景、586 项检查通过。
- 定向宿主测试启用 ASan / UBSan，未启用 LSan。新 helper 通过宿主和 AArch64 SDK 严格编译。
- 源码与验证记录的哈希一致性独立复核通过。这些结果均不等同于手机运行。

Unsigned HAP 大小 **74,516,882 字节**，SHA-256：

```text
f1eb68dfa0da96f1f403027565b1cbf61579e01aafa92ba1e557b1216d536b0e
```

构建保留 `entry` SemVer 警告（实际版本为 `0.1.6`）与未配置 signingConfig 警告。
参考架构详细对照见 [verification/nx2harmony-memory-reference-0.1.6.md](verification/nx2harmony-memory-reference-0.1.6.md)。

## 上一修订：0.1.5（ARM64 文件标志）

0.1.4 真机日志将本次失败定位到预检打开 `/proc/self/task`，返回 `EINVAL (22)`。
这是上一版后备发布代码的跨架构常量错误：硬编码的 `0x10000` 在 x86 上是
`O_DIRECTORY`，在真实鸿蒙 ARM64 SDK 上却是 `O_DIRECT`。正确的 ARM64
`O_DIRECTORY` 为 `0x4000`。这次失败无需通过重新导入密钥、改游戏路径或增加存储权限处理。

0.1.5 改用目标 SDK 的 `O_RDONLY`、`O_CLOEXEC`、`O_DIRECTORY`，实际 ARM64
生产代码打开线程目录的参数由 `0x90000` 修正为 `0x84000`。失败日志增加打开的路径和
实际 flags，QUERY 日志增加目标宏值；预检失败继续保留游戏库与导出日志入口。

已用真实 SDK 参数驱动的宿主回归拒绝旧版错误参数、复现 `task.open / EINVAL`，修复版
23 个场景、578 项检查通过；普通宿主回归 23 个场景、555 项检查通过。两套均启用
ASan / UBSan，LSan 关闭。实际生产翻译单元通过 AArch64 SDK 严格编译，并在 LLVM IR
中核对了 `openat` 的目录参数 `0x84000` 与 status 文件参数 `0x80000`。这不是手机实测。

包名仍为 `org.scarletnx.harmony`，`versionCode=10005`、`buildVersion=6`。
用原设备签名覆盖更新，保留已导入的密钥与游戏，符合既有 ABI 的 `.snxobj` 可继续复用。
详细文件规则、诊断与验证边界见 [LAUNCH_FAILURE_0.1.5_ZH.md](LAUNCH_FAILURE_0.1.5_ZH.md)。

### 0.1.5 实际交付验证

实际 native 代码提交为 `4919e58a39abb2ab793b5ca2a9035752af1b35cf`，库中没有 `-dirty` 标记。
完整 native 构建、ArkTS 编译和 `assembleHap` 均通过，HAP 的 34 个任务全部执行。
三份 ARM64 ELF 的依赖、符号、段权限和 HAP strip 后全部加载 section 已核对；包内
版本、日志导出入口、新诊断字符串、ZIP CRC 与 35 份许可证均通过检查。

Unsigned HAP 大小 **74,516,626 字节**，SHA-256：

```text
60f25de1e4473aeeb5c589c69711a0bb0806244c704110be8a92ac84e4000230
```

构建保留 `entry` SemVer 警告（实际版本为 `0.1.5`）与未配置 signingConfig 警告。
完整记录见 [verification/launch-release-0.1.5.json](verification/launch-release-0.1.5.json)。
未改动的 0.1.4 loader、GUI 和对象包测试保留历史结果，不计作本轮重跑；本轮没有手机执行。

## 上一修订：0.1.4（发布同步与预检）

最新 0.1.3 真机日志确认主 `.snxobj` 已成功读入和测量；当前内核的 membarrier QUERY 为
`0x19`，没有 `SYNC_CORE` 或其注册操作，加载器因此在窗口初始化之前主动退出。

0.1.4 为 OHOS AArch64 增加逐线程 `ISB`、确认及短暂停驻的发布后备路径，保留原有内核
同步方式作为优先选择。关闭游戏库之前新增一页 RW/RX 映射与小函数的实际执行预检；
预检返回错误时保留游戏库和日志导出入口，记录具体阶段、errno、线程确认信息及耗时。

详细说明、更新步骤和验证边界见 [LAUNCH_FAILURE_0.1.4_ZH.md](LAUNCH_FAILURE_0.1.4_ZH.md)。
本版仍使用 `org.scarletnx.harmony`，`versionCode=10004`、`buildVersion=5`。
用原签名覆盖更新；符合现有 ABI 的已编译 `.snxobj` 可复用，已导入的密钥与游戏无需再次导入。
主机验证及真实 SDK 构建不等于这台手机上的完整游戏运行通过。

最终构建、包内代码身份、许可证与哈希见
[verification/launch-release-0.1.4.json](verification/launch-release-0.1.4.json)。

### 0.1.4 实际交付验证

实际 native 代码提交为 `56448abece53c28ae38e94b4a53bc5f59955b5b0`；最终库包含 clean commit 标记。
完整 native 构建及 `assembleHap` 均退出 0，HAP 的 34 个任务全部执行。

- 发布后备协议：23 个宿主场景、554 项检查通过，包含真实信号、线程、futex、proc 和双映射；
  ARM64 ISB 在宿主测试中明确替换为 fence，内核能力返回受控注入。
- Loader 发布事务 101 项、GUI 预检交接 75 项、对象包集成 69 项检查通过。
- 定向主机测试启用 ASan / UBSan；LSan 因容器跟踪限制关闭，不宣称泄漏检查通过。
- SDK 严格编译与 AArch64 目标对象检查通过；后端有 SVC / ISB，无未公开取消 API 导入。
- 三份 ARM64 ELF 的 SDK 依赖、符号、段权限检查通过；HAP 的全部加载 section、
  版本、ArkTS、日志导出、资源、ZIP CRC 及 35 份许可证与实际构建匹配。

Unsigned HAP 大小为 **74,516,498 字节**，SHA-256：

```text
714211d9067a4c9b7b3697c5d06f1a9f98399bd2a5a5050d7117ee56307f178e
```

构建保留 `entry` 的 SemVer 警告（实际版本为 0.1.4）及未配置 signingConfig 的警告。
本版尚无该手机上的执行结果；请签名覆盖更新后验证预检、窗口和游戏画面。

## 上一修订：0.1.3（对象包加载）

最新真机日志已确认 0.1.2 成功导入密钥与游戏，并完成《世界游戏大全 51》的主模块和
55 个 NRO 编译。本次退出发生在游戏代码模块加载阶段，尚未创建游戏显示界面。

0.1.3 将 OHOS 生成的主模块和 NRO 改为 `.snxobj`，交给 ScarletNX 自带对象加载器执行；
继续使用本机 ABI、正常 JIT 映射和指令缓存同步。旧 `.so` 游戏条目仍可见，在已有源文件或
提取数据可用时重新编译。增加启动阶段、虚拟保留、进程限额及 resident memory 日志，
避免把系统 loader 的错误文本直接等同于实际 RAM 耗尽。

详细诊断、更新步骤及验证边界见 [LAUNCH_FAILURE_0.1.3_ZH.md](LAUNCH_FAILURE_0.1.3_ZH.md)。
本版包名仍为 `org.scarletnx.harmony`，`versionCode=10003`、`buildVersion=4`。
使用原签名覆盖更新，不需要删除已有密钥、游戏文件或存档。最终验证以本版记录为准，
不能据此宣称已经完成这台手机上的游戏运行测试。

### 0.1.3 交付时的验证记录

完整 native 候选编译链接成功，冻结代码后再次构建并核对最终二进制的 clean commit 标记：
`bb73065277491d890ae96a4cea4b81371da2761a`。`assembleHap` 退出 0，34 个任务全部执行。
后续源码归档只补充可复跑的迁移测试、验证记录和说明。

- 主模块、A32 描述符和 NRO 对象包：69 项实际主机执行检查通过，含独立重编与复跑。
- 映射和指令发布失败：105 项主机检查通过；AArch64 同步返回值受控注入，没有冒充设备实测。
- 有界内存诊断：47 项检查通过；旧格式迁移：126 项检查通过，外部编译器明确使用合成替身。
- 上述定向测试启用 ASan / UBSan；容器条件下关闭 LSan，不宣称泄漏检查通过。
- 三份 ARM64 ELF 的真实 SDK 依赖、符号、段权限与代码身份检查通过。
- HAP 内版本、ArkTS、资源、35 份许可证、ZIP CRC，以及 strip 后全部加载 section 与本次构建匹配。

HAP 为 **unsigned**，大小 **74,501,266 字节**，SHA-256：

```text
5547b23ab9d9488593ed6c1b99ab90421088b85795d606b50c2762f6792647d2
```

详见 [verification/launch-release-0.1.3.json](verification/launch-release-0.1.3.json) 与
[verification/startup-code-review-0.1.3.md](verification/startup-code-review-0.1.3.md)。Hvigor 的
`entry` SemVer 警告（实际版本字段为 `0.1.3`）及无 `signingConfig` 警告保留在原日志中。
本版尚未在用户手机上运行，主机检查数不是游戏兼容数量；应覆盖更新后再次验证实际画面。

## 上一修订：0.1.2（导入与文件操作）

用户的两份真机日志把失败定位到旧导入器的 `linkat` 最终提交：源文件已经读取、完整复制、
同步并关闭，建立硬链接时返回 `Permission denied`。0.1.1 修复了路径和错误显示，仍保留了
这个提交操作；0.1.2 改为 `renameat2(..., RENAME_NOREPLACE)`，完整文件原子改名、同名不覆盖，
只复制一次。SDK 中存在此接口，最终是否在本机成功仍需更新后验证。

本次同时检查游戏处理和运行中的写入：大文件复制及动态模块缓存改为 staging 完整写入后替换；
JIT 缓存不再先删除旧文件；快照关闭失败阻止发布；`TMPDIR` 和 XDG 目录统一到应用私有根下。
日志新增有效目录、操作名称和 errno；日志文件自身的写入错误可在当前进程的内存诊断区保留，
导出时无法读取的日志有明确标记。该区有大小限制，进程退出后不保留；不收集密钥或游戏文件内容。

保留 0.1.1 的私有密钥路径、默认目录初始化、选择器错误交接及数字副本文件名识别。

**无需手动填写截图里的系统路径。** 各路径用途、更新后操作与问题排查见
[PATHS_AND_KEYS_ZH.md](PATHS_AND_KEYS_ZH.md)。文件操作审计见
[verification/file-io-audit-0.1.2.md](verification/file-io-audit-0.1.2.md)，导入及运行时审查见
[verification/import-commit-review-0.1.2.md](verification/import-commit-review-0.1.2.md)。
完整构建、版本和包内文件核验以 `verification/` 中带 `0.1.2` 的记录为准。
单文件失败保留不等于整个游戏目录回滚；主机测试和 HAP 构建不能证明某个游戏已经在手机上运行。

### 0.1.2 实际交付验证

本次完整 native 构建和 `assembleHap` 均退出 0，HAP 的 34 个任务全部执行。
实际编译代码提交为 `5a7bce2f1e676fa6f3f8b1ae1980bb0d17fad3c5`；二进制包含此提交标记，
没有 `-dirty`。之后的源码归档提交仅补充文档和验证记录。

- 包内 `versionName=0.1.2`、`versionCode=10002`、`buildVersion=3`；包名仍为 `org.scarletnx.harmony`。
- 实际三份 ARM64 ELF 的 SDK 依赖与强符号检查通过；HAP strip 后全部加载 section 与本次构建一致。
- ArkTS 字节码、导入与日志导出标记、资源、ZIP CRC 及 35 份许可证内容核对通过。
- 新版导入 88 项、私有目录/环境 239 项、事务复制 102 项、JIT 缓存 62 项、快照 44 项、
  Harmony 日志 71 项和 runtime 日志 47 项主机检查通过。这些是断言与 fixture 检查数，非真实游戏数。

HAP 为 **unsigned**，大小 **74,492,988 字节**，SHA-256：

```text
155b52c4668450a6b5022cdb37d25d7fe498c392972824accbb7ad7cc66f0750
```

使用原设备已用过的签名配置重新签名并更新安装，保留原应用数据。附带 DevEco 工程已经包含本次
实际 native 库。Hvigor 仍输出 `entry` SemVer 警告（文件实际为 `0.1.2`）和无 `signingConfig`
警告；完整构建成功，不将这些警告隐藏为“零警告”。汇总见
[verification/file-io-release-0.1.2.json](verification/file-io-release-0.1.2.json)。

## 0.1.0 基线验证记录

本节保留初次交付的构建证据和哈希；它们对应 **0.1.0**，不作为 0.1.2 新包的文件校验值。

| 环节 | 当前证据 |
| --- | --- |
| ArkTS、NAPI 类型声明、清单及资源编译 | 最终完整 `assembleHap` 已实际编译通过，包含欢迎页与日志导出 UI；见 [verification/arkts-compile.txt](verification/arkts-compile.txt) |
| 导入器及 native runtime | 完整 OHOS ARM64 native 编译、链接与三库 ELF 核对已通过；代码冻结提交为 `b31160c2bfcf05568a795b83b202ac9b6d4900db` |
| 预编译库 staging 脚本 | 已用最终真实三库检查 AArch64 ELF、SONAME、必要符号、SDK 依赖闭包和复制哈希；没有占位库 |
| 完整 HAP 打包 | `assembleHap` 退出码 0，34 个任务全部执行；产出 unsigned HAP，核对了三库、ArkTS 字节码、资源及 35 个许可证文件 |
| 手机授权签名、安装、触控、画面、声音及游戏运行 | 尚无真机执行记录，不能据此声称游戏已能运行 |

最终产物为 `entry/build/default/outputs/default/entry-default-unsigned.hap`，
大小 **74,473,013 字节（约 71.02 MiB）**，SHA256：

```text
b6f0f95449dc2b18590773556357c9116d79888d9f1c9319b975682d45747f47
```

完整核包结果见 [verification/hap-package-check.json](verification/hap-package-check.json)，
真实构建日志见 [verification/hap-build.txt](verification/hap-build.txt)。Hvigor 对 `libmain.so`
和 SDL 去除了非加载符号信息，因此包内整库哈希与原始库不同；已确认包内库匹配实际 strip
中间产物，全部加载 section 的内容、地址、尺寸和属性保持一致。C++ runtime 哈希未变化。
包内 35 个许可证文件逐一匹配收集目录的 SHA256。

工具发出了 `entry` 版本 SemVer 警告（该文件实际声明为 `0.1.0`），但打包正常退出；
另一个 `No signingConfig found for product default` 警告对应本次刻意保持未签名的产物。
没有使用 OpenHarmony 测试证书冒充手机授权。打包成功不等于游戏运行通过。

## 在电脑上准备 HAP

如果已经取得附带真实 ARM64 native 库的 **预编译工程 ZIP**，解压后可直接用 Windows 或
macOS 上的 DevEco Studio 打开工程，完成下面的签名与打包步骤。该模式打包
`entry/libs/arm64-v8a/` 中已有的库，不需要在这台电脑安装 WSL、Clang 或重新编译 native。
下面第 1、2 节用于从源码重建这些库与独立工程。

### 1. 准备真实 native 库

native 构建脚本为仓库根目录的 `scripts/build-harmony-native.py`。此配方支持 Linux
或 Windows 的 WSL2，使用相应的 Linux HarmonyOS SDK。需要 Clang/Clang++ 19 或更高版本、
CMake 3.28 或更高版本、Ninja、Meson、make、Perl、Git、Python，以及能编译宿主工具的
C/C++ 工具链。源码、SDK 与构建目录路径请避免空格。

SDK 自带的 Clang 15 不足以编译当前 ScarletNX 的 C23 源码。脚本使用现代 Clang 前端和它
匹配的 intrinsic 头文件，同时使用真实 OHOS SDK 的 sysroot、链接器、C++ runtime 与
compiler-rt。组合只发生在构建目录内的独立工具链目录，不修改 SDK 原文件。

在仓库根目录运行：

```bash
python3 scripts/build-harmony-native.py \
  --sdk-native /absolute/path/command-line-tools/sdk/default/openharmony/native \
  --clang clang-19 --clangxx clang++-19 \
  --build-dir build-harmony --jobs 3
```

脚本按仓库 `cpmfile.json` 下载固定版本依赖，OHOS 分支包含对应的 SDL commit；无需额外的
`SDL_CUSTOM` 路径。只检查工具链可加 `--check-toolchain-only`，只配置可加 `--configure-only`。
**脚本的工具链探针已经真实编译并链接 ARM64 C23/C++23 共享库，完整脚本流程尚未从头
重跑；本次已通过的完整 native 构建使用的是等价手工配置。** 工具链探针与完整 runtime
构建是两个分别记录的验证环节。

完整 native 构建成功后，收集下列真实产物到一个目录，例如 `native-arm64/`
（脚本完成完整构建时会准备该目录）：

| 文件 | 来源与要求 |
| --- | --- |
| `libmain.so` | ScarletNX 的 OHOS `scarletnx` shared target；导出 `SDL_main`，包含 `main` NAPI 模块 |
| `libSDL3.so` | 与工程模板匹配的官方 SDL OHOS 构建；必须是共享 SDL |
| `libc++_shared.so` | 与 native 构建相匹配的 OHOS SDK ARM64 C++ runtime |

此工具链的 ARM64 C++ runtime 位于
`sdk/default/openharmony/native/llvm/lib/aarch64-linux-ohos/libc++_shared.so`。
如果构建采用其他 SDK 或 C++ runtime，必须使用实际匹配的版本。
不要放入 Android NDK、普通 Linux、x86_64 或空壳库。

SDL 固定版本、归档地址、SHA512 和模板修改记录见 [UPSTREAM.md](UPSTREAM.md)。
OHOS 构建自动对该固定版本应用 `.patch/sdl3-ohos/0001-window-handoff.patch`，
处理 SDL 窗口交接时 XComponent 触控回调的空窗口与生命周期竞态，并关闭逐次鼠标事件的
调试输出。补丁由 CPM 正常下载依赖后自动应用，不依赖本地 SDL 源码替换路径。
`CMAKE_PLATFORM_NO_VERSIONED_SONAME=1` 必须在 native 构建时生效，确保 SDL 不因
版本化 SONAME 加载成两个独立实例。

### 2. 创建独立的预编译库工程

使用 Python 3.10 或更高版本。在仓库根目录运行，替换为自己的真实路径：

```bash
python3 dist/harmony/tools/prepare-prebuilt.py \
  --native-dir /absolute/path/native-arm64 \
  --sdk-native /absolute/path/command-line-tools/sdk/default/openharmony/native \
  --licenses-dir /absolute/path/collected-licenses \
  --out /absolute/path/ScarletNX-Harmony-prebuilt
```

输出目录必须尚不存在。脚本会先检查所有库，再复制此工程，将真实库放入
`entry/libs/arm64-v8a/`，并仅在副本中删除 `externalNativeOptions`。这样 Hvigor
会打包已有 native 库，不会再次启动仓库根目录的 CMake 构建。原始 `dist/harmony/`
仍保留 native 源码构建模式。

脚本生成 `prebuilt-manifest.json`，记录库的 SHA256、ELF 架构、SONAME、依赖、build ID，
以及 UI 工程源文件与副本的 SHA256。提供 `--sdk-native` 后，还会检查每个 `DT_NEEDED`
是否来自已打包库或该 SDK。额外的应用共享库可通过重复 `--extra-lib libNAME.so` 指定。
这些检查能发现错架构、错依赖、损坏库及复制变化，不能代替设备上的加载与执行测试。

`--licenses-dir` 接收实际构建收集的许可证、NOTICE 与依赖修改补丁，将其复制到 HAP 的
`resources/rawfile/licenses/` 并逐文件记录 SHA256。目录必须含真实普通文件；脚本不生成
替代许可证，也不跟随符号链接。可先用 `cmake --install build-harmony --prefix
/absolute/path/install --component Unspecified` 收集上游安装规则的许可证，再汇总实际使用的
SDL、SDK C++ runtime 等补充声明与补丁。正式提供 HAP 时应带齐实际依赖要求的这些文件。

### 3. 使用真实 HarmonyOS 工具链打包

安装完整的 Huawei Command Line Tools / DevEco SDK，并使用其匹配的 Node、ohpm、
Hvigor 与 Java。此工程已验证的工具版本为 Hvigor 6.26.4 和 ohpm 26.0.0.630。
从社区镜像取得工具包时，应按实际来源记录镜像与哈希，不将镜像称为官方首发下载地址。

```bash
export SCARLET_CLT=/absolute/path/command-line-tools
export DEVECO_SDK_HOME="$SCARLET_CLT/sdk"
export PATH="$SCARLET_CLT/bin:$SCARLET_CLT/tool/node/bin:$PATH"
cd /absolute/path/ScarletNX-Harmony-prebuilt
ohpm install
hvigorw --mode module -p product=default -p module=entry@default \
  -p buildMode=debug assembleHap --no-daemon
```

请检查命令退出码与完整日志，再检查 `entry/build/default/outputs/default/`。
没有配置签名时，预期的交付物是 **unsigned HAP**。它可以用于核对包内清单、ArkTS、
资源和真实 native 库；它不是已经获准安装到手机的 signed HAP。

本工程没有填写任何虚构签名信息。源工程中 `entry/build-profile.json5` 使用 JSON5 的
严格 JSON 子集，使 Python 准备脚本不需要额外下载解析器；请保留这种格式。

## 给自己的手机签名和安装

华为官方的真机调试流程要求有效的应用签名。最方便的方式是在 DevEco Studio 打开
准备好的工程根目录（包含 `build-profile.json5`、`AppScope/` 和 `entry/`），连接手机，
为 `default` 产品配置自己的自动调试签名。Windows/macOS 的入口是
**File → Project Structure → Project → Signing Configs**，选择
**Automatically generate signature**，按 IDE 提示登录开发者账户并完成设备授权。
这里应使用 HarmonyOS 应用签名。签名配置正确后，在 IDE 中构建 HAP 或运行到已连接手机；
预编译工程会沿用所附 native 库，不会启动 ScarletNX 的 native 全量构建。手动签名需要
匹配的私钥库、应用调试证书与调试 Profile，且 Profile 授权目标设备。

这里需要明确区分三件事：

- **unsigned HAP**：打包产物，没有手机安装授权。
- **带任意测试签名的 HAP**：只能说明签名工具运行过，不能证明零售鸿蒙手机会信任它。
- **自己的有效调试签名 HAP**：证书、Profile、bundleName 和设备授权匹配，才进入真机安装测试。

包名当前为 `org.scarletnx.harmony`。若因签名账户要求更改包名，应同步修改工程并重新打包，
不要只改 HAP 文件名。不要把 SDK 中的 OpenHarmony 测试证书或测试 Profile 当作
Huawei Mate 等零售设备的授权证据。

配置真实签名并重新构建后，可以按设备连接状态安装实际的 signed HAP：

```bash
hdc list targets -v
hdc install /absolute/path/entry-default-signed.hap
```

安装失败时保留 `hdc` 的实际错误信息。未签名、Profile 不包含当前设备、证书与包名不匹配、
系统版本不符合要求，分别需要处理对应问题。这里没有以跳过签名检查代替正常授权的步骤。

官方说明：

- [配置自动调试签名（Windows/macOS，区分 HarmonyOS 与 OpenHarmony）](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ide-signing-auto)
- [调试准备：证书、设备与 Profile](https://developer.huawei.com/consumer/cn/doc/app/agc-help-debug-overview-0000001955332054/)
- [命令行构建、为 unsigned HAP 签名与真机安装](https://developer.huawei.com/consumer/cn/doc/harmonyos-guides/ide-command-line-building-app/)

## 在手机上导入与运行

以下是已接入源码的操作流程，需在签名安装后的真实设备上逐步验收。界面沿用现有
ScarletNX launcher；下面同时给出英文按钮名，便于在不同语言配置中定位。

1. **启动 ScarletNX。** 先显示简洁启动页。若上次异常退出，可先点“导出日志”；
   然后点击 **“进入游戏库”** 打开横屏 SDL 菜单。若首次启动出现设置向导，先完成向导。
2. **导入密钥。** 进入 `Install Keys`，选择 Switch 对应项，通过系统文件选择器选择自己的
   `prod.keys`。程序会先把所选文件复制到应用私有目录，再交给密钥校验和安装逻辑。
   0.1.1 的目标是数据目录下的 `keys/prod.keys`，由程序管理，无需手填路径。
   当前手机专用页面没有独立的 `title.keys` 导入入口；不要在 `prod.keys` 行选择它。
   驱动可以读取已有的 `keys/title.keys`，这不代表手机 UI 已支持导入该文件。软件包不附带密钥。
3. **导入游戏。** 点击 `Load Switch NSP/XCI/NRO`，通过系统文件选择器选取自己的游戏文件。
   当前选择器也允许 NSZ、XCZ、dNSP、dXCI。界面显示导入状态；大文件的复制期间保持应用打开，
   并留出原文件、准备数据与运行缓存所需的空间。
4. **等待准备。** 新游戏沿用启动器的 `Compile`/重编译队列与驱动流程，完成解包、内容识别和
   运行数据准备。导入完成仅表示文件已经复制，不能作为解包或代码准备完成的判断。
   以队列的完成状态、日志和游戏进入可运行列表为准。
5. **运行。** 准备完成后，从 `Games` 中选择游戏并点击 `Play`。启动器原有流程也可能在新游戏
   准备成功后自动继续运行。需要检查实际画面、声音、按键与日志，才能判断该游戏在当前设备可运行。
6. **更换游戏。** 当前 OHOS 路径每次应用进程只接管一款游戏：进入游戏时先结束启动器，再在同一
   进程中运行 runtime。退出游戏后重新打开应用，再选择其他游戏。不要期待游戏退出后在同一
   session 中恢复 launcher，或同时运行两款游戏；无需清除已经导入的私有数据。

系统文件选择器返回的是 URI。工程使用官方 `fileIo.open` 获取文件描述符，再由 native
导入器复制，既不猜测公共目录路径，也不要求授予整个存储区的访问权限。

## 触屏、虚拟按键和切到后台

菜单触屏采用现有 SDL finger 事件处理，OHOS 被纳入手机布局和较大的触摸行高。
游戏内虚拟按键设置 `Show controls` 默认是 `Auto`：有直接触屏、没有手柄时显示。
如果尚未显示，可先轻触画面让 SDL 识别触屏，或在设置中将它改为 `On`。

SDL 的 OHOS XComponent 将多点触摸转换成 SDL finger 事件，runtime 继续使用已有虚拟按键、
摇杆与游戏触摸逻辑。按键 `Home` 可以进入游戏内菜单；布局编辑与显示选项沿用已有 runtime。
本次没有补充 SDL 上游尚未实现的 OHOS 振动或手柄后端，不能据源码推断蓝牙手柄与震动已经可用。

SDL 从 `UIAbility` 前后台回调产生生命周期通知。launcher 通过专门的 OHOS 线程安全通知
停止后台绘制、回前台后重绘；runtime 原有事件 watcher 使用原子状态暂停后台呈现。
按住虚拟按钮切后台、锁屏后恢复、系统回收 surface、前台音频恢复等仍需要设备测试。
不要仅凭这些回调存在就宣称恢复流程已经通过。

## 给测试者保留的证据

### 在手机上导出日志

画面上有一个小型 **“导出日志”** 按钮，在启动页、launcher、游戏画面和启动错误页均可访问。
点击后通过系统文件保存对话框选择位置，等待“日志已导出”的提示；随后可以把生成的
`ScarletNX-时间.txt` 文件交给测试或排错人员。按钮避开左右两侧的主要虚拟按键。
导出状态文字可复制，点击该文字可收起提示。不同布局下按钮位置以实际画面为准。

日志包含当前会话和上一次会话的有界日志尾部、构建与系统信息，以及 ArkTS 记录的启动错误。
启动页在点击“进入游戏库”前不会启动 SDL 画面，因此游戏库初始化反复退出时，可以重新打开
应用并先导出上一次会话留下的诊断，再尝试进入游戏库。应用进程本身
无法启动、尚未产生日志或被系统清除私有数据时，按钮无法恢复不存在的日志。
日志功能不导出密钥文件或游戏内容，也不采集序列号、UDID 或账户标识。错误信息可能包含
游戏文件名与应用内部路径，分享前可以查看文本中是否有自己不想公开的信息。

导出使用系统授权的文件描述符，由 native 工作线程写入，完成后关闭描述符。它不会要求
整个存储区权限。用户取消保存时返回原画面；导出失败时显示实际错误，可再次尝试。

### 完整验收记录

一次完整验收至少应记录真实 SDK/库版本、`prebuilt-manifest.json`、打包日志、签名方式、
设备型号/系统版本、安装结果、游戏格式、解包/准备日志，以及进入游戏后的画面与输入结果。
密钥内容和私钥不应放进这些公开记录。JIT 按本次任务给定的可用前提集成；实际运行仍需记录
代码映射、Vulkan 初始化以及游戏启动成功或失败的真实结果。

若只有 unsigned HAP，请按“待手机签名与验证的完整包”描述；若尚未得到真实 native 库，
请按“源码与已编译 ArkTS 的移植工程”描述。二者都不等于已经验证可玩的鸿蒙 Switch 模拟器。
