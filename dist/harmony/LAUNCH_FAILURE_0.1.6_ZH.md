# ScarletNX 鸿蒙移植版 0.1.6：匿名代码内存与启动预检

## 本次日志的确定结论

当前会话是 0.1.5、原生提交 `4919e58`。目录参数已经是正确的 `0x84000`，预检选择了
`signal-rendezvous` 和信号 64。它随后在 `probe.execute-view` 返回 `errno=13 (Permission denied)`。
这表示同步策略的准备已完成，不表示跨线程代码发布已经成功。

按该版本实际控制流，memfd 创建、调整长度和共享 RW 映射已成功，失败的是同一个 memfd 的
`mmap(PROT_READ | PROT_EXEC, MAP_SHARED)`。预检尚未写入或执行小函数，更未进入本次游戏窗口初始化。
导出中的旧会话 `task.open / EINVAL` 是上一版故障，不与当前会话混算。

本次没有发现普通日志 I/O 错误。无须重新配置私有目录、重新导入已安装的密钥或清空游戏数据。

## 0.1.6 的修复

预检和真实对象加载器共用 `code_memory_ohos`。主 `.snxobj`、NRO 及增量 JIT 的新代码均走该路径：

1. 在应用进程中保留匿名私有内存，初始为 `PROT_NONE`。
2. 只将本批尚未发布的页面设为 RW，完整初始化后写入代码、数据并完成重定位。
3. 将代码页面设为 RX、只读数据与 GOT 页面设为 R，始终不请求 RWX。
4. 保留原来的缓存维护和跨线程指令同步；全部成功后才发布入口、符号及已用空间。

每一批 CODE/RODATA 的开始和提交边界按设备实际页大小隔离。后续 JIT 不会写入上一批 RX 页的尾部，
也不会为了追加代码而撤销正在执行的旧代码的执行权限。独立测量 runtime 与主包时，各自包含页 padding。

begin、seal 和 discard 都使用标准 `mprotect`；它们不解除或替换原有内存保留。即使 begin 部分改保护后
失败，也会尝试将整个尝试范围恢复为 `PROT_NONE`。回滚失败则禁用该 loader 的后续加载，旧代码保持原权限。
失败不提交新地址、符号或已用空间。已有私有映射在 fork 后使用 COW，不会在 unshare 时退回 memfd 执行路径。

这与文件导入权限是两个层面。公开 OpenHarmony 实现对文件执行和匿名执行内存采用不同检查：
本次尊重已具备侧载 JIT 授权的前提，改用相应的匿名内存接口。全部内核返回值仍检查，拒绝时保留预检错误及
游戏库的导出日志入口。没有关闭系统策略、跳过同步或把失败当成功，也没有借用内部 JITFort 标志。

## 新日志

预检会记录：

```text
HarmonyOS code memory: probe backend=anonymous-wx, page=4096, file_backed=0
```

`page` 来自设备查询；4096 是本次手机日志所报告的值，不是写死的要求。内存操作失败会记录
`begin.mprotect` / `seal.mprotect` / `discard.mprotect`、地址、长度、prot、flags 和 errno。
`stage=preflight.complete` 只在封页、代码发布与实际调用返回 42 都成功后出现。

## NX2Harmony 的参考结论

已通过 GitHub 读取 `kongmuqiu/NX2Harmony` 的固定提交
`33837ad8cb2c68c9b079c8e768b97ed043889787`，并核对实际构建与 loader 代码。

它在电脑上为已适配的游戏版本处理代码，生成 `libtotk_guest.so`，把游戏 text 与补丁段作为 ELF 可执行段，
与 runtime 库一起放入 HAP 并签名。手机上 `dlopen` 包内库，验证布局和 SHA-256 后使用该映射；鸿蒙分支
不再把普通游戏文件映射为可执行。运行期数据重定位受数据区间约束，代码补丁预先完成。

这一经验说明了另一条可用架构：将游戏的可执行产物纳入安装包签名。它与当前“通用启动器在手机内编译
和加载 `.snxobj`”的分发流程不同，不能直接复制其 loader 来运行现有对象包，也不能把它的结果当作本次
匿名 JIT 路径已经在手机通过的证据。其 `games.tsv` 当前列出的三个特定游戏版本不包含《世界游戏大全 51》。

本次核对了代码/数据权限分离、构建产物身份和加载阶段错误的经验；没有照搬该项目固定的 16 KiB 布局，
继续使用设备实际页大小。针对任意游戏的“PC 生成签名游戏 HAP”流程尚未在 ScarletNX 实现。
参考项目中固定 native thunk 加可变目标表的设计，还可用于未来消除旧代码原地热补丁；本轮没有冒充完成这项工作。

具体来源和对照见 `verification/nx2harmony-memory-reference-0.1.6.md`。

## 验证及边界

定向测试使用真实宿主 mmap/mprotect、ELF 重定位和小函数执行，注入文件执行映射拒绝、匿名执行拒绝、
部分权限修改失败和回滚失败，并让旧函数在另一个线程持续执行。旧 0.1.5 loader 在相同文件执行拒绝策略下
复现 EACCES；修复版须通过。另覆盖主包与 runtime 分别测量后连续加载、RODATA-only 与空加载。

发布后备同步与目标 SDK 文件参数回归继续保留。ASan/UBSan 用于定向宿主测试；LSan 未启用。
这些宿主执行与 SDK 交叉编译均不是 HarmonyOS 手机实测。具体次数、实际构建提交和 HAP 核验记录见
`verification/launch-release-0.1.6.json`。

一页预检不能证明完整游戏的分配、重定位、GPU 和首帧一定成功。条件性的 `hook_invalidate` 旧 native
代码改写是独立路径，本次未改造；新 loader 的发布协议仅负责尚不可达的新代码，不能用于并发修改旧指令。

## 更新与再次验证

用原设备签名配置签名 0.1.6 的 unsigned HAP，覆盖更新 `org.scarletnx.harmony`，保留数据。
版本号为 `0.1.6`、versionCode 10006、buildVersion 7。已有符合对象 ABI 的 `.snxobj` 可复用。

从现有游戏库启动，先确认 `backend=anonymous-wx` 和 `stage=preflight.complete`。
若停留在游戏库，直接导出；若进入 runtime 后退出，重新打开应用后优先在欢迎页导出，再进行下一次启动。
本版没有实际手机执行结果，不能据构建成功宣称游戏已启动。

## 一手来源

- OpenHarmony XPM：文件执行与匿名执行的检查分支：
  https://github.com/openharmony/kernel_linux_common_modules/blob/c334b466f75c021b9564ebc1cc371b4ae0b64092/xpm/core/xpm_security_hooks.c
- 华为受限权限说明：
  https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/restricted-permissions/
- NX2Harmony 的 ELF 游戏代码生成器：
  https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/gen_embed_ohos.py
- NX2Harmony 的原生库构建与 HAP 打包：
  https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/build_ohos.py
  https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/build_hap.ps1
- NX2Harmony 的实际鸿蒙 loader：
  https://github.com/kongmuqiu/NX2Harmony/blob/33837ad8cb2c68c9b079c8e768b97ed043889787/backends/NativeGames-harmonyos/native-harmonyos/overlay/runtime/loader.c

公开 OpenHarmony/Linux 实现用于核对设计，不冒充本机 HongMeng 内核的源码或策略配置。
