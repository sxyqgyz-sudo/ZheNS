# 0.1.8 内存权限切换独立审查

审查日期：2026-11-29。范围：用户提供的真实手机日志、已恢复的 0.1.7 源码、随源保留的 0.1.6 基线及 0.1.7 预编译库。此次内存源码审查没有修改原生生产代码，没有连接手机执行，也没有证实游戏能够运行。随后按新的实现分工，仅新增了独立的 ArkTS 只读诊断模块；模块验证范围见第 7 节。

## 结论

当前日志定位到一页匿名内存从可写状态转为可执行状态的预检失败。它发生在实际代码发布同步之前。**0.1.7 的内存 helper、游戏代码 loader 与 0.1.6 对应文件一致；两个版本的 probe 函数也逐字节一致。** 因而不能把这次新出现的 `seal.mprotect / EINVAL` 直接归咎于一次已发生的 helper/probe 实现变化，也不能直接推断用户的 JIT 授权丢失。

华为官方文档明确说明，匿名内存添加执行权限受到策略拦截时，`mprotect` 可以返回 `-1/EINVAL`。因此 `EINVAL` 不只意味着通常的参数错误。当前日志给出的地址、长度和保护位没有通常的对齐或保护位错误；但现有错误文案还混合了本地参数校验与 libc `mprotect` 的失败来源，需要在保留原始操作的前提下补足诊断。[官方匿名执行策略说明](https://developer.huawei.com/consumer/cn/doc/harmonyos-releases-V5/changelogs-for-all-apps-b031-V5)

恢复源码中的 `module.json5` 确实是 `requestPermissions: []`。这证明该源码没有声明所讨论的三项权限；它不证明实际已安装、经过用户签名或安装工具处理后的应用一定没有相关授权，也不证明向数组加入名称就会取得内核执行许可。声明、签名/Profile、运行时权限状态及实际执行策略应分别取证。

## 1. 本次输入和真实运行阶段

日志文件：`upload/1795928273689_1_ScarletNX-20261129T045741.txt`。

- 大小：25,816 bytes。
- SHA-256：`cd46cc393009b3b657e71fd84bedadd27c2d74b41bc5e8604d402ceee56e9bfd`。
- 当前应用版本：0.1.7；原生构建标识：`f5f2da5`；进程 PID：38398。
- 当前设备：LAP-AL10 / HUAWEI Mate XT 2，API 26，OpenHarmony-7.0.0.115，HongMeng Kernel 1.13.0 aarch64，页大小 4096。

| 日志会话 | 原生标识 | 最后确定到达的阶段 | 失败 | 能据此推断的事实 |
| --- | --- | --- | --- | --- |
| session-current，0.1.7 | f5f2da5 | probe 的 seal helper | `seal.mprotect`, errno 22，7.630 ms | 准备同步策略、保留匿名页、begin RW 和写入 probe 之后，seal 报错；实际 publish 未调用 |
| session-previous，0.1.6 | ba3ecf3 | `snx_ohos_code_publish` 内的线程同步 | `proc.deadline`, errno 110，1007.666 ms | 按对应源码控制流，seal 已返回成功，随后发布同步超时；probe 函数仍未被执行 |
| driver-previous | 历史编译记录 | 游戏编译输出 | 有编译完成记录 | 不能证明本次调用过游戏代码，也不能证明游戏首帧或渲染可用 |

导出头的 OS 和设备信息是当前进程采样，并不能单独证明历史 0.1.6 会话使用了完全相同的系统版本、签名/Profile 或设备安全模式。

日志中的 `last start ... did not end with an exit` 指向上一个进程，并且原文明确包含用户终止、系统终止和断电等可能性。当前 0.1.7 是已捕获的 `preflight.failed`；该行不是当前进程崩溃的证据。

`QUERY mask=0x19` 是 `membarrier` 同步能力查询，不是 JIT 授权查询。`register_errno=0` 也不能当作权限获准；没有所需 SYNC_CORE 位时，代码根本不会尝试该注册调用。

## 2. 实际源码哈希对照

对照依据：`dist/harmony/verification/code-memory-independent-0.1.6.json`。审查实际重算了恢复文件的哈希，而非只转述旧报告。

| 文件（共同目录 src/common/cpu/recompiler/loader） | 恢复 0.1.7 SHA-256 | 与 0.1.6 记录是否相同 |
| --- | --- | --- |
| code_memory_ohos.c | `6bb4954eb245023e03739d06f5ec4f710e8e867b104ca62485faeb1dad6c271f` | 是 |
| code_memory_ohos.h | `ccefa78474d8c96d6864bec1f7a30a1f17acf98ab8e242dd4ea0ac1abdb0a546` | 是 |
| code_loader.c | `b157a141ebfb191203b949bf7267e84be632d9c9663ff79913903d596bea8697` | 是 |
| code_loader_int.h | `3c3364bd6c8eacf2800c1200129b2ab302ffc645cc6d88868685e8914bcc9753` | 是 |
| pack_loader.c | `13cfbb11675b5c4b6d648ff9b951073df8a84b99414b7f31eae896839131fb79` | 是 |
| code_publish_ohos.c | `f2ea9d96f86d184dacf4b5de26bfeacee8ac7c06e8f1366ce1d30093ae028123` | 否，0.1.7 修改了身份归一化及发布诊断 |

0.1.6 publisher 的保留副本是 `dist/harmony/verification/baselines-0.1.7/baseline_code_publish_ohos_0.1.6.c`。实际 SHA-256 为 `74f2267ac6902dee965090f680a6258c86fa7a9cd3c243d5a589a0d1461c586b`，与 0.1.6 独立报告相符。

额外按函数对比：

- `snx_ohos_code_publish_probe` 到 EOF，包括尾随换行，两版均为 1997 bytes；SHA-256 均为 `cea981d9f26f2da9331ffb5e1c17728c5f7578f66b2ede53f11f66bd1cb23283`，逐字节相同。
- `snx_ohos_code_publish_prepare` 函数体逐字节相同；SHA-256 均为 `4b5d55bd9279e79ec9c7a73b818b21170d6c333896d3cc32eb357b6468279d80`。其被调用的 `choose_signal` 内确有新的身份读取/校验逻辑，不应因此声称整个准备路径完全没有变化。
- 0.1.7 现有日志显示策略已选为 `signal-rendezvous`，因此准备路径没有在新的身份检查处返回失败；这仍不证明后续实际全线程同步可以成功。

恢复 DevEco 包的 `entry/libs/arm64-v8a/libmain.so` 实测 84,574,504 bytes，SHA-256 为 `dab3b70899b2ad9c16286ada18df051cf8354a5a8dc058fbd72c231081ef2b04`，与 0.1.7 的 `native-elf-0.1.7.json` 记录一致。`readelf -Ws` 可见 `mmap`、`mprotect` 为普通动态导入，并有对应 probe/helper 的函数符号。没有手机上实际加载库的文件哈希，因此这不是手机库内容的独立远程校验。

所有重算值和比较布尔结果保存在同目录的 `memory-transition-audit-0.1.8.json`。

## 3. 参数与 helper 审查

当前失败参数：

| 参数 | 实际值 | 检查 |
| --- | --- | --- |
| address | 0x5abd7e9000 | 非空；对 4096 取余为 0 |
| bytes | 4096 | 对 4096 取余为 0 |
| end address | 0x5abd7ea000 | 无 64 位指针加法溢出 |
| prot | 0x5 | 按标准标志表示 READ | EXEC |
| flags | 0 | helper 诊断占位；mprotect 本身没有 mmap flags 参数 |
| errno | 22 | 现有错误文案未区分本地校验与 libc 调用失败 |

helper 的固定流程是：重新读取 `_SC_PAGESIZE`；检查空指针、页对齐和溢出；调用 `mprotect`；失败时立即以当时的 errno 格式化错误，并恢复该 errno。没有 MAP_FIXED、匿名页替换、RWX 映射或失败后执行路径。

存在一个诊断歧义：`memory_range` 与 `mprotect` 使用相同的 operation 名称。通常的地址和大小校验根据已记录的 4096 页大小均应通过；但当次 helper 的 `sysconf` 返回值未单独记录，故还不能只凭原有字符串严谨声称已直接证实 libc 调用返回了 -1。

probe 的执行顺序已从两版同一函数核对：prepare → mmap(PROT_NONE, PRIVATE|ANONYMOUS) → begin RW → memcpy 三条 A64 指令 → seal RX → publish → 调用返回 42 → munmap。C 的短路逻辑保证 seal 失败时不会进入 publish，publish 失败时不会调用 probe 代码。失败页也经过 munmap 路径清理。

0.1.6 到达发布超时只能证明对应会话的 seal 返回成功。它没有证明 probe 指令执行，更没有证明游戏兼容。另一方面，该历史记录足以说明不能把该机从来不允许这一转换当成已证事实。

## 4. 还不能确定的因果

当前输入支持“添加执行权限这一步失败”，不支持指定某一权限失效、某个签名操作有误、某个设备模式开启或某个内核实现分支已经被命中。

公开文档与当前形态相容的策略拒绝是需要核实的方向。与此同时，应记录实际调用来源和映射元数据来排除诊断误分类或状态不一致。版本间原生代码不同、启动线程和会话状态不同、实际签名与安装流程不同，都不能仅用上述来源文件一致性来完全排除；现有证据也不支持先把它们列为已确认原因。

应保留以下区分：

1. 已安装应用的权限声明；
2. AccessToken API 返回的命名权限状态；
3. 签名/Profile 中的能力配置及安装策略；
4. 当前设备安全模式；
5. 当前线程、当前映射的 RX 切换结果；
6. 发布同步结果；
7. probe 是否真实执行；
8. 游戏是否实际运行到首帧。

其中任何前一项都不自动保证后一项。

## 5. 最少且可区分的真实设备诊断

建议保留现有一次 `NONE → RW → RX` 请求，在失败点补证据，不改变内存后端或添加执行重试。

### A. 明确失败来自何处

为 helper 记录 `error_source=page-size-query|range-validation|libc-mprotect`，记录当次页大小、地址/长度余数、overflow 布尔、libc 返回值及立即保存的 errno。`begin` 和 `seal` 用同一 probe ID 关联，明确 begin 成功。`libc-mprotect` 只能表示观察到 libc 调用失败，不应在没有额外证据时把它命名为某个内核策略分支。

日志格式化、读取诊断元数据和清理都不得覆盖原始 errno 或把失败变成成功。对零长度 helper 原有行为也不应因日志而改变。

### B. 只读映射元数据

在 probe 写入后、seal 前读取 `/proc/self/maps`，失败后再次读取，只保留覆盖 probe 页的行和范围覆盖检查结果。可选读取该映射的 `/proc/self/smaps` `VmFlags` 行。保留读失败 errno、是否扫描截断及是否找到范围；读不到不得影响原始 probe。对 HongMeng 返回的文本做原样证据记录，不将 Linux 的某个字段语义直接当作本机内核证明。

这种采样回答“请求针对的页当时是否仍被映射、是否为可写匿名页、失败后是什么权限”，无需读取用户文件内容，也无需导出整个进程地址空间清单。

### C. 启动与导出各取一次权限状态

使用公开自身 BundleInfo 和 AccessToken 查询，分别记录声明与 token 状态，保留 `unknown`。详细位置、预算和错误行为见 `permission-sampling-design-0.1.8.md`。该只读诊断无需先把被查询的受限权限加入 manifest，也不弹出申请对话框。

### D. 设备安全模式作为独立只读项

Device Security Kit 的官方指南提供 `HMS_DSM_GetDeviceSecurityMode()`。指南说明坚盾守护模式会限制匿名内存执行，因此可将状态作为重要旁证。实际接入需以当前 SDK 支持和 API 可用性检查为准；不可用或未知值记录 unknown，不新增运行 gate，不擅自更改设备模式。[官方安全模式指南](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/devicesecurity-securitymode/)

### E. 最小 A/B 条件

如需要判断版本相关性，使用同一设备当前系统、同一明确的签名/Profile 配置和安装方式，分别运行保留 0.1.6 与新诊断版本的一页预检，记录两次模式、声明/token 和转换结果。保持数据目录和游戏编译产物不变；此诊断本身不需要重新导入游戏或 prod.keys。

若旧版也在 seal 失败，说明历史的 RX 成功不能复现到当前条件；若旧版通过而新版失败，则仍需进一步限定签名/Profile与构建差异。两种结果都不能只凭版本号自动归因。

## 6. 本轮未执行的事项

没有修改 publisher、没有构造 RWX fallback、没有尝试私有 prctl/映射位、没有模拟获权或伪造探针成功。没有在实际手机运行新 probe、检查 Profile 或读取实时 token。当前报告是原因收敛和最小诊断设计，不能标记为设备修复验证成功。

## 7. 后续授权的诊断实现（原生代码未变）

独立审查完成后，按新的任务分工新增 `dist/harmony/entry/src/main/ets/diagnostics/ExecutionPolicy.ets`，导出 `collectExecutionPolicy()`。它只查询自身 application/declaration/signature 及三种命名权限的 AccessToken 状态，不申请权限，不改变 manifest，不控制启动，不触碰任何 native publisher/helper。父任务负责接入启动与导出两个时点。

准确权限名均包含 `kernel`：`ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`、`ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY`、`ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE`。[官方受限权限表](https://developer.huawei.com/consumer/en/doc/doccenter-capabilities/restricted-permissions/)

新增模块通过 Node 24 的 TypeScript 类型擦除和模拟公开 API 进行 17 个场景、271 个断言检查；所有通过，观测到的最长快照 404 ASCII bytes，模块契约上限 600。验证覆盖异常隔离、未声明/denied/unknown 区分、可选签名失败、隐私字段不导出和有界信息。它不是 Harmony SDK 编译，不是 ArkTS 类型检查，不是实际设备 API 或游戏运行验证。可复查脚本与结果为 `execution-policy-host-checks-0.1.8.cjs`、`execution-policy-host-results-0.1.8.json`。
