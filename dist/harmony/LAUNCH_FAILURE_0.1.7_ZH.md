# ScarletNX 鸿蒙移植版 0.1.7：线程身份兼容与发布同步诊断

## 新日志已经证明什么

本次输入为 `ScarletNX-20261129T000224.txt`。当前会话是 **0.1.6 / ba3ecf3**，
设备仍为 Mate XT2、API 26、HongMeng Kernel 1.13.0。

```text
HarmonyOS code memory: probe backend=anonymous-wx, page=4096, file_backed=0
HarmonyOS launch: stage=preflight.failed; elapsed_ms=1007.666; status=-1;
reason=OHOS code publish proc.deadline failed: errno=110 (Operation timed out),
signal=64, tid=0, acknowledged=0, Threads=49; code is not published
```

按 0.1.6 的实际控制流，进入发布同步前，匿名私有页面的保留、RW 权限设置、代码写入和 RX 权限设置
已经成功。因此，上次 `memfd` 共享可执行映射的 `EACCES` 已不再出现在当前预检路径。
这里还不能证明动态生成的小函数已经执行：只有代码发布成功后才会调用它。

`Threads=49` 说明至少一轮已经读到了进程线程数。本次发生的是后续发布同步超时，
不是普通密钥、游戏或日志文件的读写拒绝，也没有证据要求重新导入现有文件。
旧会话里的 `probe.execute-view / errno=13` 属于 0.1.5，不能与当前会话混在一起判断。

## 原诊断缺少的关键信息

旧版 `proc.deadline` 由目录枚举和 status 读取共用，会把此前的 TID 改为 0；ACK 与 Threads
也只是上一次完成统计时的值。因此，不能根据这条错误断言“没有发出任何信号”，更不能直接断言
“系统禁止信号”或“线程数太多”。

旧日志无法区分以下情况：

- 线程目录为空或只暴露部分线程。
- 目录里的线程编号与发送系统调用所需的编号不同，导致投递返回 ESRCH。
- 投递返回成功，但信号尚未到达，或者处理器因身份、token 等校验不匹配而拒绝确认。
- 某一次 proc 读取消耗了剩余时间。

0.1.7 因而同时处理线程身份兼容性和证据缺口；不能在取得新手机日志前把其中一种假设描述为已确认根因。

## 线程身份的兼容修订

公开 OpenHarmony musl 明确区分系统调用身份与 proc 身份：`getprocpid()` 读取
`/proc/self/status` 的 Tgid，`getproctid()` 读取 `/proc/thread-self/status` 的 Pid。
faultloggerd 也提供 Pid/NSpid 转换工具，但它的远程与本地调用方式并不相同。
这些实现支持显式核对两组身份，不能证明每个 HAP 或本次手机一定存在编号差异。

本版保留目录编号用于打开对应 status，将经过严格核对的系统调用编号用于发送信号和匹配 ACK。
映射由当前进程的 Pid/Tgid/NSpid 与真实 getpid/gettid 确定，核对当前执行线程、命名空间层级和
每个目标线程的归属；不根据猜测选取某个数值。无法建立明确映射、字段不一致或身份重复时拒绝发布。
同一身份空间且没有 NSpid 字段的情况保留受校验的正常路径。

代码发布的完成条件保持不变：正确 epoch 和 token 的处理器执行指令同步并停驻；先统计确认线程数，
再重新读取进程 Threads；只有 `Threads == acknowledged + 1` 才完成，其中 1 是发布者自身。
发现的线程全部确认，不能代替“进程中的所有其他线程都已经确认”。

## 日志与失败处理

诊断记录线程扫描、两组身份、实际投递成功/ESRCH、未确认线程、处理器进入和拒绝分类，以及超时发生的
具体 proc 操作和路径。解除停驻后、解锁前重新记录所观察到的 ACK，避免只保留旧一轮的零确认。
Threads 和 live_pending 仍可能来自最后完成的一轮观察，日志同时记录对应轮次；不能把这些诊断值
重新拼成成功发布证明，真正的成功判定仍在解除停驻之前完成。

信号处理器只写无锁计数；停驻期间只使用固定存储和原始系统调用。详细记录在解除停驻后输出，
不在信号处理器内调用日志、分配内存或获取应用锁。诊断快照与本次发布关联，避免下一次发布重置计数后
混入同一条错误。失败继续保留游戏库和导出日志入口。

本轮保持 0.1.6 的匿名私有代码内存、按页隔离、失败回滚和原有发布期限。
没有借超时放行未同步的代码，也没有假设一个成功的系统调用就等于成功收到确认。

## 更新与真机验证

本版包名仍为 `org.scarletnx.harmony`，版本 0.1.7、versionCode 10007、buildVersion 8。
使用原设备签名配置签名后覆盖更新，保留现有密钥、游戏、存档及符合现有对象 ABI 的编译产物。

从现有游戏库启动一次后导出日志。如果预检完成，会出现 `stage=preflight.complete`；如果失败，
新日志应能把目录可见性、线程编号、信号投递、处理器拒绝和实际超时操作区分开。
若进入 runtime 后退出，重开应用后先导出，再进行下一次尝试。

本次设备日志验证的是 0.1.6 的匿名 RW→RX 成功和后续同步超时。0.1.7 的宿主回归、SDK 编译和 HAP
核验不代表已经在这台手机通过发布同步、生成代码调用、窗口初始化或游戏首帧。
最终构建与验证记录见 `verification/launch-release-0.1.7.json`。

### 新诊断如何解读

| 观察 | 可以支持的判断 |
| --- | --- |
| task_count 为 0，或明显少于 Threads，queue_ok 为 0 | 需要检查线程枚举可见性；不能据此将缺失线程视为已同步 |
| queue_esrch 增长而 queue_ok 为 0 | 实际发送目标不存在或身份不匹配；结合两组 ID 和 namespace 字段判断，不能直接等同于权限拒绝 |
| queue_ok 大于 0，handler_entered 为 0 | 发送接口返回成功，但本次尚未观察到处理器进入；仍不能发布代码 |
| handler_rejected 大于 0 | 查看 reject_reason 及实际/预期身份、code、token，区分具体校验失败 |
| acknowledged 大于 0，但预检失败 | 已观察到部分处理器确认，不等于全部线程完成；结合 pending_tid、未确认 slot 和轮次查看 |
| stage=preflight.complete | 本次预检已经通过权限切换、发布同步，并实际调用小函数得到预期结果；不等同于完整游戏首帧 |

## 一手依据

- OpenHarmony musl 的 proc 身份函数：
  https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/linux/linux/getprocpid.c
- faultloggerd 的 Pid/NSpid 解析与转换：
  https://github.com/openharmony/hiviewdfx_faultloggerd/blob/4f45c60ad9e7feb4485c6f70beaee0974967ea6c/interfaces/innerkits/procinfo/procinfo.cpp
- faultloggerd 本地线程栈采集：
  https://github.com/openharmony/hiviewdfx_faultloggerd/blob/4f45c60ad9e7feb4485c6f70beaee0974967ea6c/interfaces/innerkits/backtrace/backtrace_local.cpp
- 华为系统调用支持表：
  https://developer.huawei.com/consumer/en/doc/harmonyos-references/seccomp-symbol/

公开 OpenHarmony/Linux 源码用于核对设计与接口，不冒充目标手机专有 HongMeng 内核的源码或运行证据。
