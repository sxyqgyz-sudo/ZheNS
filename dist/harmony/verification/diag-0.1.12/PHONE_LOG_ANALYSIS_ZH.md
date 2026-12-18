# ScarletNX 0.1.12：启动预检失败分析与诊断修订

核查日期：2026-12-03。输入是用户提供的 `ScarletNX-20261203T000139.txt`，
4,982,601 字节、63,480 行，SHA-256：
`bd70ee16fe9305aa8aabad828b88f542b9cf7f570d1637a4710976394d3d2588`。

## 结论

这次 0.1.11 在启动预检中申请代码页执行权限时失败，没有进入游戏运行时。
当前可确认的失败阶段是匿名内存 RX 封页，操作标签为 `seal.mprotect`，错误为 `EINVAL (22)`。
旧版把本地参数/页大小校验与实际系统调用失败写成同一标签，尚缺少直接区分二者的字段。
为什么同一设备上此前成功、这次失败，现有日志还不能定因。
0.1.12-diag 修复实际安装包缺少执行环境采样的问题，并补充系统调用与映射诊断；
它是诊断修订，不是已经在手机上验证的启动修复。

用户已明确确认：沿用同一侧载工具和签名配置覆盖安装，没有开启坚盾守护模式。
本分析以此为已知条件，不把签名配置变更或开启该模式当作原因。

## 1. 当前会话与历史会话

| 项目 | 当前会话 | 导出中的上一会话 |
| --- | --- | --- |
| 版本 / 构建 | 0.1.11-reconv / a49bbc0 | 0.1.10-gpu / c047290 |
| 进程 | PID 12229 | PID 56661 |
| 执行预检 | 2.488 ms 后失败 | 10.698 ms 后通过 |
| 当前失败点 | seal.mprotect，errno 22 | 游戏启动后系统 GPU 编译器 SIGSEGV |
| 是否进入游戏运行时 | 没有 | 已进入 |

当前 `session-current.log` 只有 2,510 字节。关键记录为：

```text
HarmonyOS launch: stage=preflight.begin
HarmonyOS code memory: probe backend=anonymous-wx, page=4096, file_backed=0
HarmonyOS launch: stage=preflight.failed; elapsed_ms=2.488; status=-1;
reason=OHOS code memory failed: backend=anonymous-wx, operation=seal.mprotect,
address=0x5b13ba7000, bytes=4096, prot=0x5, flags=0,
errno=22 (Invalid argument)
```

上面为按原始字段换行的摘录。地址与 4096 字节长度均按日志报告的页大小对齐。
`prot=0x5` 在实际 ARM64 构建中对应读与执行。常见的地址/长度未对齐不符合这条记录，
但旧日志尚不能完全排除封页前的本地校验失败。此前准备阶段选择了信号同步后端，
但当前失败发生在真正发布、执行探针代码之前；同步能力查询成功不能证明执行授权已经成功。

后面的 `libbishenggpucompiler_v500.so.15` 崩溃、图形管线捕获和纹理转换记录属于旧进程。
本次没有新的 Vulkan 初始化，因此尚未测试到 0.1.11 的 Maleoon 收敛兼容候选。
重复的会话/运行日志也不代表发生了多次相同故障。

## 2. 已经排查的内容

- 两版 `code_memory_ohos.c`、`code_publish_ohos.c`、`code_loader.c`、`harmony_launch.c`
  源码内容一致。对应哈希保存在 `log-analysis.json`。
- 两个实际交付 HAP 的内存探针、保护调用与动态导入已核对。
  目标函数的控制流与参数一致，差别是链接地址和重定位；未发现把保护位或调用 ABI 编错。
- 两包实际 `module.json` 的差别只有版本信息；包名、调试标记、目标/最低 API 和
  `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY` 声明一致。
- 两包交付时均未签名，不能用这两个文件直接推断用户安装后的签名或内核权限状态。
- 当前失败不涉及选择游戏文件、打开密钥或写入沙箱文件。

华为官方文档明确记载，系统限制匿名内存增加执行权限时，`mprotect` 可以返回
`-1 / EINVAL`。这说明不能只把错误 22 解释成指针或长度错误；这份历史规则说明也不能
单独证明 API 26 / HongMeng 1.13 在这次调用中采用了哪项策略。[1]

## 3. 本轮确认并修正的诊断缺口

### 实际 HAP 没有执行权限快照

两个交付包的 `ets/modules.abc` 完全相同，均为 36,604 字节，SHA-256 为：

`d8cc82439d8fec90e3b339c1a9ed92a3be420c45b98fb0ed2bb267f8ece165d8`

其来源可追溯至 0.1.7 字节码。后续源码中的 `ExecutionPolicy.ets` 没有编入这些复用的 ABC，
所以本次实际日志没有启动/导出时的权限快照。此前交付说明记录过复用范围；这仍然是
这次故障定位所需信息的缺口，不能把源码里有采样函数当作安装包里已经存在。

0.1.12 将关键只读采样接入实际重新编译的 `libmain.so`，在原生初始化、每次启动预检
和导出时记录：

- `OH_AT_CheckSelfPermission` 对 WC、FORT、JITFORT 的原始布尔结果。
- 当前应用包名、规范化的 SHA-256 签名指纹；不导出证书正文或私钥。
- 可用时查询实际应用调试状态；API 不存在或查询失败时明确标为 unknown。
- 采样阶段、进程号和单调时钟时间。

这些公开查询不申请新权限，也不决定是否允许启动。[2][3]
原始布尔结果不等于内核 RX 决策或完整 Profile 核验；日志明确记录这个边界。
当前 SDK 没有 DeviceSecurityKit 安全模式接口，因此程序采样仍写作 unknown，
不会把“没有采集”伪装成“已确认普通模式”。用户已报告未开启，二者分别记录。

### 原始系统错误和代码页状态不足

新版明确区分页大小查询失败、本地范围校验失败与实际 `mprotect` 失败。
记录调用返回值、errno、地址、长度、保护位、页大小及对齐结果。
一页预检在封页前采样对应映射；保护调用失败时记录之后的映射。
只读取包含目标地址的区间与权限，不导出整个映射表及文件路径。
读取有上限；无法取得映射时记录 unknown，不会用“0”假装已经核实不存在。

正常运行中的代码保护调用不为这项诊断额外扫描映射表。
所有诊断均保留原始 errno，也不改变保护调用的结果。
预检增加 reserved / writable / sealed / published / executed 分阶段记录。

## 4. 修改边界和验证

匿名页写入、RX 封页、缓存维护、线程同步和失败处理顺序保留。
封页失败继续留在启动器内并允许导出日志，不会绕过预检去执行未发布代码。
原有 BC 纹理回退、着色器缓存修复及 Maleoon 收敛兼容候选保持。

测试针对真实生产辅助函数和启动控制流，覆盖系统返回 EINVAL/EACCES、映射读取被拒绝/中断/超限、
错误码保留、正常保护转换以及权限诊断中的未知值。权限 API 的宿主测试使用模拟返回，
不能证明手机上的权限状态。实际 ARM64 构建和包内容校验由本版 native-build 记录说明。

交付版本为 `0.1.12-diag` / versionCode 10013 / buildVersion 14。
原生库实际重新编译；ArkTS 字节码与资源复用。HAP 尚未签名、未进行真机游戏验证。

## 5. 下一次如何验证

沿用当前工具和签名配置覆盖安装，直接启动已有游戏一次。
如果仍在启动器内报错，马上点“导出日志”；这次不需要等待闪退或重新打开应用。
如果进入游戏后退出，重新打开后先导出日志，再尝试第二次启动。

下一份日志优先比较 `stage=startup/preflight/export` 的执行环境快照，以及
`source=mprotect`、页映射权限和阶段标记。如果权限查询返回 true 而系统仍拒绝 RX，
应该继续定位实际内核执行策略；如果查询为 false，应结合其布尔接口局限进一步核实，
不能仅凭单个 false 宣布用户的侧载授权不存在。
只有预检真正通过后，后续新一轮 GPU 捕获才能用来判断先前图形编译崩溃是否改善。

## 官方资料

1. [华为：匿名内存执行权限管控策略变更](https://developer.huawei.com/consumer/cn/doc/harmonyos-releases/changelogs-for-all-apps-b031/)
2. [华为：OH_AT_CheckSelfPermission](https://developer.huawei.com/consumer/cn/doc/harmonyos-references-V13/_ability_access_control-V13/)
3. [华为：Native Bundle 接口](https://developer.huawei.com/consumer/en/doc/harmonyos-references/capi-native-interface-bundle-h/)

这些资料用于说明接口和错误语义，不替代本机运行时证据。
