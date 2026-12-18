# 0.1.6 调查：鸿蒙代码映射与 JIT 路径

本报告为只读源码、真实 SDK 与官方资料核查。没有修改生产代码、系统策略或权限，没有在手机上执行新版本。日期：2026-11-29（北京时间）。

## 1. 这份日志实际证明了什么

用户最新日志为 `ScarletNX-20261128T231722.txt`。当前会话是应用 0.1.5、原生提交 `4919e58`；旧会话的 `task.open / EINVAL` 不是这次失败点。

当前日志已出现：

- `backend=signal-rendezvous, signal=64`；
- `task_open_flags=0x84000`、`O_DIRECTORY=0x4000`；
- `probe.execute-view failed: errno=13 (Permission denied)`。

结合实际 `snx_ohos_code_publish_probe()` 的顺序，可确定准备阶段已经成功选择后备同步策略，随后 `memfd_create`、`ftruncate` 和 `MAP_SHARED + PROT_READ|PROT_WRITE` 已返回成功，失败发生在同一 memfd 的 `MAP_SHARED + PROT_READ|PROT_EXEC` 视图创建。尚未调用预检小函数，也未执行本次预检的跨线程发布事务。不能把“选择了 signal-rendezvous”写成“跨线程同步已完成”。

错误来自可执行映射请求。它不证明导入文件或日志写入失败，也不证明该应用的每一种 JIT 内存请求均被禁止。

## 2. API 26 真实 SDK 所提供的接口

核对的 SDK：Native `26.0.0.105` / API 26，位置为 `tooling/command-line-tools/sdk/default/openharmony/native`。

`sysroot/usr/include/sys/mman.h` 提供标准 `mmap`、`mprotect`、`munmap`、`memfd_create` 以及以下目标宏：

| 宏 | 值 |
| --- | ---: |
| `MAP_SHARED` | `0x01` |
| `MAP_PRIVATE` | `0x02` |
| `MAP_ANONYMOUS` | `0x20` |
| `MAP_FIXED` | `0x10` |
| `MAP_EXECUTABLE` | `0x1000` |
| `PROT_READ` / `PROT_WRITE` / `PROT_EXEC` | `1` / `2` / `4` |
| `MFD_CLOEXEC` | `0x0001` |

在整个已安装 Native SDK 头文件目录中未检索到公开的 `MAP_JIT`、`MAP_FORT` 或 `MAP_JITFORT` 定义。不能为了尝试而把 SDK 的 `MAP_EXECUTABLE` 当作完整 JITFort 适配。

SDK `sys/mman.h` SHA-256：`92311b76f235b04277f474892636d856baac91d522a349472818266eeba9e5d1`。

## 3. 官方规则与公开实现支持哪些结论

### 3.1 鸿蒙对普通匿名可执行内存确实存在额外管控

华为《匿名内存执行权限管控策略变更说明》明确说明，普通应用请求匿名可执行 mmap 或通过 mprotect 增加执行权限可能被系统拦截；其适配指导针对通用应用建议关闭自带 JS 引擎 JIT 或使用系统 JSVM。[1] 新版 SIGSEGV 开发文档也明确提醒，不能把一般 Linux 上可行的 mmap 执行示例当成所有 HarmonyOS 应用都支持的方式。[2]

这些文档说明普通应用的默认规则；不能据此否定用户明确给出的“侧载环境具备 JIT 授权”。对于这个设备和已签名应用，最终能力必须按所需映射请求的实际返回值确认。

### 3.2 文件可执行映射与匿名内存执行走不同检查

OpenHarmony 的公开 SELinux policy `hap_domain.te` 中存在 `allow hap_domain self:process execmem`；文件的执行又受文件对象类型的 `execute` 权限约束。[3] 这是一套公开参考策略，不能断言它与用户设备上的策略逐字相同。

更直接的参考证据来自官方 `kernel_linux_common_modules/xpm/core/xpm_security_hooks.c`：[4]

- 非匿名的可执行文件映射会请求并验证文件代码签名信息；
- 匿名执行请求走单独的 `EXEC_ANON_MEM` 与安全模式检查；
- `mmap_region` 和 `file_mprotect` 都进入公共检查逻辑；
- 公开当前分支还明确对文件映射同时写和执行作拒绝处理。

因此，“memfd 文件的共享 RX 映射被拒绝”和“匿名私有内存完成 RW→RX 转换被拒绝”是不同的命题。当前手机日志只证明前一项失败。日志没有内核审计原因，不能进一步确定 EACCES 究竟由文件类型策略、代码签名策略或其他设备策略产生。

### 3.3 JITFort 不是一个可随意追加的 flags 位

官方受限权限说明将 `ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY` 定义为系统 JS 引擎申请 MAP_FORT 匿名执行内存的权限；另有 `ALLOW_USE_JITFORT_INTERFACE` 用于更新 MAP_FORT 内容。[5] 华为 JSVM 指导解释了前一个权限的用途及配置边界。[6]

OpenHarmony Ark 内部源码中的 `MAP_JITFORT` 为 `0x1000`，但实现还包括 `/dev/xpm` 初始化、JITFort 资源初始化、专用线程状态与代码签名复制。[7][8] 它的内部分配和签名测试代码使用整套协议，并非普通 memcpy 加一个映射位。[9]

当前公开 NDK 未提供这一整套内部协议作为通用 Native JIT API。除非工程明确引入且验证了完整受支持接口与对应授权，否则不应手写内部 prctl/ioctl、只加 `0x1000`，也不应把符号存在解释为第三方应用可用。

## 4. 对本项目可实施的修复建议

在用户已确认的侧载 JIT 授权前提下，推荐把 OHOS 的代码内存后端调整为标准的匿名私有 W^X 生命周期，并由同一套后端服务预检、对象包加载和后续 JIT：

1. 对尚未发布的新代码页申请 `MAP_PRIVATE | MAP_ANONYMOUS`、`PROT_READ | PROT_WRITE`。
2. 在 RW 状态完成所有代码、重定位、跳板和只读常量写入，记录实际尺寸及页边界。
3. 用 `mprotect(..., PROT_READ | PROT_EXEC)` 封存整页，检查返回值。保持可写数据与代码页分离。
4. 使用项目既有缓存维护和跨线程发布同步；只有封存和同步全部成功后才提交可执行地址、符号或 arena 使用量。
5. 已发布代码页不再改回 RW，不与新的待写代码共用一页。追加批次应从新页开始，必要时填充页尾。失败只回收尚未发布的页。
6. 预检使用实际同一个后端完成“小函数返回 42”检查。不能只把预检改成匿名映射，却让真正对象加载继续依赖被拒绝的 memfd RX。

这个方案改变的是合法代码内存分配方式；不修改设备权限或策略。系统如仍拒绝匿名 RX，必须保留真实 errno、明确停止启动、保留 GUI 和日志导出。不能把 mprotect 失败当成成功，也不能转而跳进 RW 内存或强行使用持续 RWX。

这里的“推荐”基于已确认的映射路径差异与用户给出的授权条件，不是宣称该设备必然允许匿名 RX。仍需新版实际返回值确认。

## 5. 建议同步补充的诊断与回归

日志应标明后端、具体操作、地址区间/长度、prot、flags、是否匿名、返回值与保存的 errno。清理 fd/mapping 前保存 errno，避免后续调用覆盖失败原因。内部路径和 memfd 名称可记录，不需要收集密钥或游戏内容。

定向回归应覆盖：

- 注入 memfd 共享 RX 的 EACCES，同时允许匿名 RW→RX，确认新真实加载路径可完成而非只绕过预检；
- 注入匿名 mprotect RX 拒绝，确认不执行、不提交符号、不卡住 UI；
- 两次代码发布的页隔离，保证第二次写入不会撤销第一次已发布页的执行权限；
- 执行页没有 W+X 同时权限，可写数据仍可写；
- 出错的分配/封存/同步步骤全部保留准确阶段和 errno；
- AArch64 SDK 实际编译及参数检查，宿主测试明确不冒充 HongMeng 内核或 ARM64 指令缓存实测。

## 来源

[1] 华为：针对所有应用的变更，匿名内存执行权限管控。  
https://developer.huawei.com/consumer/cn/doc/harmonyos-releases-V5/changelogs-for-all-apps-b031-V5/

[2] 华为：C++ SIGSEGV 故障模式，JIT/mmap 示例及 HarmonyOS 限制说明。  
https://developer.huawei.com/consumer/cn/doc/doccenter-app-quality/bpta-stability-cppcrash-sigsegv-fault-mode/

[3] OpenHarmony SELinux `hap_domain.te`，读取时分支提交 `b8cc1cb5ab75f246b7ec0d8a5ef047b7c69e8c65`。  
https://github.com/openharmony/security_selinux_adapter/blob/b8cc1cb5ab75f246b7ec0d8a5ef047b7c69e8c65/sepolicy/base/public/hap_domain.te

[4] OpenHarmony XPM 安全 hook，读取时提交 `c334b466f75c021b9564ebc1cc371b4ae0b64092`。  
https://github.com/openharmony/kernel_linux_common_modules/blob/c334b466f75c021b9564ebc1cc371b4ae0b64092/xpm/core/xpm_security_hooks.c

[5] OpenHarmony 官方受限权限说明。  
https://github.com/openharmony/docs/blob/f41b9345badd47c7ab0c263344cd7f4b5a549afb/en/application-dev/security/AccessToken/restricted-permissions.md

[6] 华为 JSVM 申请 JIT 权限指导。  
https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/jsvm-apply-jit-profile/

[7] OpenHarmony Ark JitFort 定义。  
https://github.com/openharmony/arkcompiler_ets_runtime/blob/edc5231fdbc81d0d7477d03347c0ea44408f6726/ecmascript/mem/jit_fort.h

[8] OpenHarmony Ark JitFort 初始化与映射。  
https://github.com/openharmony/arkcompiler_ets_runtime/blob/edc5231fdbc81d0d7477d03347c0ea44408f6726/ecmascript/mem/jit_fort.cpp

[9] OpenHarmony code-sign JIT 集成测试。  
https://github.com/openharmony/security_code_signature/blob/f41e32b1beca7913bd2c5d888a6ec74dfb5ffe20/test/unittest/jit_code_sign_test.cpp

以上公开 Linux/OpenHarmony 实现用于解释各路径的差异，不等同于用户手机 HongMeng Kernel 1.13.0 的完整实现或权限状态。
