# 0.1.9-signal：兼容同步信号中缺失的发送者 PID

日期：2026-12-02（北京时间）。

## 本次日志确认了什么

输入是 `ScarletNX-20261201T231325.txt`，27,483 字节，SHA256：
`c9066a90a9870d437474c90a8ef52224cfaaa6b8080ab091299a84740ff65b83`。
版本为 `0.1.8-acl`，旧 native 标记 `f5f2da5`；手机为 Mate XT2，系统运行 API 26。

当前会话已经进入匿名代码页 RW→RX 设置之后的线程同步步骤。记录为：

```text
queue_ok=49
handler_entered=49
handler_rejected=49
acknowledged=0
Threads=49
reject_reason=sender
reject_pid=0
reject_code=-1
reject_token=0x1000
```

所有 49 次投递都进入了处理函数，也全部被拒绝。日志保存的首个拒绝原因为发送者 PID 为零；
上一会话也有 47 次进入、47 次拒绝，并记录同样的首个原因。
这定位到现有应用的发送者校验。当前会话尚未执行探针或游戏代码，不能把编译成功当作启动成功。

已核对旧源码和实际交付的 ARM64 `libmain.so`：发送端确实填写本进程 PID，且发送和接收端
使用的 `siginfo_t` 偏移都是 PID=16、UID=20、value=24。排除了漏填字段和错用结构布局。
公开资料没有解释这台 HongMeng 1.13 设备为何在投递后呈现 PID=0，因此不把具体内核原因写成定论。

## 修复边界

生产逻辑只改动 `src/common/cpu/recompiler/loader/code_publish_ohos.c`：

- 发送者 PID 等于本进程时，沿用正常路径。
- PID 为零时，额外要求接收线程的原始 `getpid()` 等于本进程。
- 其他非零 PID 继续拒绝。
- 信号号、`SI_QUEUE`、当前 epoch、精确 slot/token、接收线程实际 TID、ISB、CAS ACK 和停车等待全部保留。
- 发布者仍先统计真正的 ACK，再读取新的线程数，只在 `Threads == ACK + 1` 时接受。

零 PID 本身不会产生 ACK。处理函数必须在对应线程上真正执行同步指令并停车。
`rt_tgsigqueueinfo` 的发送者 PID 原本是调用者填写的元数据，完整同步证明不能依赖该字段作为认证凭据。
参考 [Linux man-pages 的接口说明](https://www.man7.org/linux/man-pages/man2/rt_sigqueueinfo.2.html)。

新增 `handler_zero_sender_seen` 仅表示观察到零 PID 的次数，包含被其他条件拒绝的信号，
不等于 ACK 数量，也不参与成功判据。保留原一秒超时、失败释放、匿名内存回滚和日志导出流程。
新增 `siginfo_t` 大小/字段偏移的静态断言及每进程一次的 ABI 日志。

本版没有修改导入路径、密钥、游戏对象包格式、图形或窗口交接代码，也没有更换为 NX2Harmony 的逐游戏 DSO 后端。

## 实际构建和验证

原生代码提交：`4731d3ec8079d9d2548816bee76758b80b0f2f91`，构建时工作树 clean。
修复文件 SHA256：`66a7fee773d2865f0add40f16e9a3b3ad89b08af8b86abf5bd3de4535221ab85`。

1. **旧版负向对照**：同一份定稿测试代码对原 publisher 复现零 PID 被拒绝、ACK=0、超时；
   25 项检查仅预期的“应成功”检查失败，无 sanitizer 报错。
2. **修复后宿主回归**：48 个场景、1139 项检查全部通过。包含零 PID 有效同步、错误类型/token/epoch/TID/进程身份拒绝，
   以及原有正常 PID、旧信号、失败释放和重试场景。使用真实 Linux 线程、信号、futex 和生成的 x86 代码；
   ARM64 ISB 在宿主测试中用 fence 代替，不能据此声称手机执行过。
3. **目标代码复核**：实际 OHOS ARM64 SDK 严格编译通过；机器码确认当前线程 ISB 在 ACK CAS 前执行，
   停车逻辑保留，处理函数没有新增外部原子库调用。
4. **完整原生构建**：`scripts/build-harmony-native.py` 编译、链接和安装收集成功，退出码 0。
   三库都是 ARM64 ET_DYN，SONAME 正确，动态依赖来自配套库或 SDK；没有可写可执行 LOAD 段，栈不可执行。
5. **打包**：使用 SDK 官方 `app_packing_tool.jar`。先对原包回环验证 46/46 项内容一致；
   新包的全部 46 项再与实际待打包输入逐字节比较，CRC 通过。

工具链为 Debian Clang 19.1.7 与 OpenHarmony API 26 SDK `26.0.0.38-Beta`。
SDK 从开源镜像取得，按发布的 SHA256 校验；来源、恢复脚本和哈希随验证记录保存。
它与旧版的 Huawei SDK `26.0.0.105` 分别记录。本次三份 native 采用匹配的 SDK 运行库；
对应 C++ NOTICE 也同步更新。

## 安装包身份

```text
ScarletNX-Harmony-0.1.9-signal-arm64-unsigned.hap
bundleName: org.scarletnx.harmony
versionName: 0.1.9-signal
versionCode: 10010
buildVersion: 11
bytes: 74521051
SHA256: b1a9ce7aa7de36d02c45d1f9306ec3c0bdfc3169bf6e0ec4bcc381b698a0c9da
native marker: 4731d3e
```

HAP 的 46 项中，40 项内容与 `0.1.8-acl` 一致。6 项变化是 `libmain.so`、`libSDL3.so`、
`libc++_shared.so`、对应 C++ NOTICE，以及 `module.json` / `pack.info` 的版本字段。
`ALLOW_WRITABLE_CODE_MEMORY` 声明保留。

ArkTS 字节码、资源索引和其余资源沿用已交付版本；新增诊断来自本次重新编译的 C 代码。
源码内原先准备的 `ExecutionPolicy.ets` 权限快照没有被编入本包的 ABC。
配套 DevEco 工程使用与既有 ABC 对应的启动界面源码及本次新原生库；完整源代码归档同时保留诊断候选。

这是未签名 HAP；已完成编译和包内容验证，未完成手机签名、安装或游戏执行验证。

## 手机验证

沿用上次成功到达 RX 之后的签名身份及 ACL Profile，覆盖安装，保留应用数据。
直接启动现有已编译游戏即可。导出日志应显示 `0.1.9-signal` 和 native `4731d3e`。

重点查看：

```text
HarmonyOS code publish: ... complete ... handler_zero_sender_seen=...
HarmonyOS launch: stage=preflight.complete
HarmonyOS launch: stage=runtime.takeover
```

`preflight.complete` 表示预检实际调用生成代码并取得期望返回值；`runtime.takeover` 表示开始进入游戏运行内核。
这些标志仍不等于游戏画面已正常呈现。若继续失败，使用现有“导出日志”，本版会保留同步失败原因和后续启动阶段。

证据位于 `verification/signal-0.1.9/`，含原版对照、修复后测试、目标机器码审查、完整构建和最终包检查。
