# HarmonyOS 0.1.3：原生对象包加载验证

本记录对应 0.1.3 的主游戏/NRO 加载改造。主模块和 NRO 改用项目既有 JIT 对象加载器，文件扩展名为 `.snxobj`。没有调用私有动态链接命名空间接口，没有取消可执行映射或指令同步检查。

## 日志已经证明的情况

用户提供的 `ScarletNX-20261128T213013.txt` 记录了 0.1.2 完成密钥导入、游戏导入和主模块/NRO 编译。主模块约 261.7 MB；失败发生在系统动态加载阶段。直接加载、memfd 加载显示 `Out of memory`，应用缓存副本加载显示 `No such file or directory`。该缓存路径的复制没有记录写入失败；这些字符串本身不足以证明手机物理内存不足，也不足以证明缓存文件没有写成功。

官方 OpenHarmony musl 的 `ldso/linux/dynlink.c` 中，绝对路径的命名空间可访问性检查失败会令 fd 为 -1，部分分支没有重新设置 errno；后续错误使用 `%m` 格式化当时 errno。官方 `namespace.c` 的 `is_accessible` 拒绝分支也不设置 errno。针对原函数的控制流探针将入口 errno 分别设置为 12、2、0，三个拒绝结果分别保留 12、2、0，且没有尝试打开文件。这证明残留错误码机制存在，不等同于已经复现用户设备的动态链接器失败。

一手源码：

- <https://github.com/openharmony/third_party_musl/blob/master/ldso/linux/dynlink.c>
- <https://github.com/openharmony/third_party_musl/blob/master/ldso/linux/namespace.c>
- <https://developer.huawei.com/consumer/cn/doc/harmonyos-faqs/faqs-ndk-development-20/>
- <https://developer.huawei.com/consumer/cn/doc/harmonyos-guides/integrate-third-party-dlls/>

下载的官方源码 SHA-256：`dynlink.c` 为 `bd1cc2654e3c9dac8d1b940a5b08c086493ba1cdbcd45beb7337093f266bcba6`，`namespace.c` 为 `952717116214b58ad5791b8f8c0a6029a7088e1e59cd97c4441f82ddf9d26a66`。这是公开源代码的固定快照；未取得该手机系统动态链接器的精确构建或其 namespace hilog，不能把公开源码分支当作真机已确认根因。

## 改造的具体范围

| 路径 | 0.1.3 行为 |
| --- | --- |
| `SnxModuleBuild.pack` | 明确选择原生对象包，不借用 Apple target triple；原生后端和 ABI 保持原平台设置。 |
| A64 主模块和 NRO | 包含原本链接 DSO 的 rtlib、描述符和代码对象；OHOS 加载时不再额外加载第二份 rtlib。 |
| 32 位 guest 主模块 | 包含 armlib，并保留 `snx_module_arm` 导出和原有 ARM ABI 检查。 |
| Apple 跨目标包 | 仍由原 target triple 决定 ABI，仍不包含构建主机的 rtlib，加载端单独提供其 runtime 对象。 |
| `pack_loader.c` | 检查文件尺寸、对象数量、每条记录、尾部字节和区域求和，测量所需 arena 后走正常 JIT 分配、重定位与发布。 |
| NRO 导入绑定 | 仍由现有 dispatch/hook/NVN 逻辑填写 `snx_imports`；没有让两个模块的同名 `snx_module` 共享一个符号表。 |
| NRO 生命周期 | 成功加载的 arena 在 NRO unmap 时保留，因为线程仍可能执行旧代码；ABI、地址或 ID 验证失败则释放。 |
| 旧 `.so` | GUI 保留发现能力，判定为需要重编译；driver 只把新 `.snxobj` 与 ABI/mod stamp 作为完成状态。保留已有源文件、配置和存档。 |
| 日志 | read、reserve、load、complete 阶段包含输入字节数、对象数量、三区域需求和使用量。失败返回具体阶段；文件系统 errno 仅在对应调用失败时采集。 |

## 已执行的验证

### 主机真实执行：69 项检查通过

测试文件为 `tests/harmony_native_pack.c` 与 `tests/harmony_pack_fixture.c`。它们使用合成对象，不需要密钥、固件或游戏内容。fixture 由 Clang 19 生成普通 PIC ELF 对象，测试和实际加载器由 GCC 14 使用 ASan/UBSan 构建。

检查实际调用了 `snx_code_loader_new_regions`、真实重定位和可执行内存中的函数，包括：

- 自包含主模块：读取描述符并执行 native 函数，结果符合预期；读取 routes、variants 和 NRO 表的导出。
- 分离 runtime 的薄包：先加载单独提供的 rtlib，再加载对象包，保留原 Apple 分支的结构。
- A32 guest：真实加载 armlib 包并调用 `snx_module_arm`，验证 ARM ABI 和描述符。此项不是完整 32 位游戏执行测试。
- 真实 `guest_jit.c` 的 OHOS NRO 路径：代码执行，主模块函数直接导入、hook 与 NVN 替换、NRO remap 保留 arena、代码变更后的 stale 状态重置。
- 失败边界：缺文件、错误 magic、异常 count/length、截断、未知 machine、缺必需导出、错误 ABI/模块 ID；验证不发布可调用地址、dispatch 不接收错误模块、拒绝模块会释放 arena。

ASan 和 UBSan 设置为遇错终止。容器追踪机制阻止 LeakSanitizer 的线程枚举，因此只关闭了 LSan；不能将结果称为泄漏检测通过。另一个子代理独立重新编译并重复执行同一 69 项，结果通过。

复跑方式（在已配置并生成依赖头文件的仓库中）：

```bash
python3 tests/harmony_native_pack.py \
  --cc /path/to/clang-19 \
  --harness-cc cc \
  --generated-dir build-harmony \
  --out /tmp/scarletnx-native-pack-test
```

该脚本仅在 `--out` 指定的独立目录写入测试对象、可执行文件和 `results.json`。需要 Linux 原生主机及项目已获取的依赖；`cc` 需要支持 C23 和 ASan/UBSan。

### 实际 OHOS SDK 编译

下列 10 个生产编译单元使用项目真实 OHOS ARM64 compiler/sysroot/编译参数分别编译，退出码均为 0：`module_a64.c`、`module_arm.c`、`driver/recompile.c`、`driver/nros.c`、`driver/driver.c`、`guest_jit.c`、`game_ini.c`、`gui/browser.c`、`gui/main.c`、`pack_loader.c`。协调代理另外完成整个 `scarletnx` 目标的编译链接，候选构建退出码为 0。

独立的旧缓存迁移回归、membarrier/映射错误注入和最终发布构建，由其他代理保存各自证据，本记录不把它们混算进 69 项。

## 证据位置与验证边界

工作区的 `verification/elf-loader-0.1.3/` 保存 host 命令/输出、SDK 命令/输出、官方源代码快照和残留 errno 控制流探针。独立复跑证据在 `verification/commit-review-0.1.3/native-pack-independent-tests.json`。

没有在用户手机上执行新 HAP，没有取得该游戏实际生成的 `_code.so` 来核对其真实 program headers，也没有取得私有游戏数据。项目 ELF 生成器的静审显示 AArch64 使用 64 KiB LOAD 对齐、offset/vaddr 同余、内部符号和 relative relocations；该设计本身不能从文件大小或错误字符串被认定为无效。

对象包读取时仍暂存整个输入文件，加载时同时需要 arena 和链接元数据。新路径解决系统 DSO 加载方式的兼容性问题；不意味着已经证明手机峰值内存足够，也不保证所有游戏可运行。设备必须实际允许普通 JIT 的映射和指令同步；如果拒绝，0.1.3 会停在具体阶段并输出原因，继续保留错误边界。
