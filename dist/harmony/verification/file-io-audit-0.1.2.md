# HarmonyOS 0.1.2 文件导入、写入与运行缓存审计

审计基线：`23d648d84f69691dd90d32703ac5c8606849c101`，以及本次 0.1.2 工作区修复。

本报告把证据分为三类：**真机已经发生**、**源码或故障注入能够确定**、**需要真机再验证**。这里的主机测试在 Linux 主机执行，OHOS 编译使用本项目实际 SDK；没有把主机通过或 SDK 符号存在等同于用户手机已经成功执行。

## 1. 用户两份日志确定了什么

用户日志 `ScarletNX-20261128T204211.txt`、`ScarletNX-20261128T204532.txt` 都记录了：

```text
HarmonyOS import begins: kind=keys, bytes=15834
HarmonyOS import failed: Cannot commit the imported file: Permission denied
```

后一份来自 0.1.1，私有目录为 `/data/storage/el2/base/haps/entry/files/.scarletnx`。这不是“文件没有选中”的证据。基线 `src/gui/harmony_import.c` 只在以下步骤已经通过后输出这条 commit 错误：取得输入 FD、检查输入、创建私有临时文件、完整复制、检查大小/末尾、`fsync` 临时文件、关闭临时文件。接着发布文件的 `linkat` 返回 EACCES。

因此已发生的问题定位到**导入发布阶段的硬链接操作**。日志不证明密钥内容正确，因为后续 `snx_keys_install` 尚未执行；也不证明所有 HarmonyOS 设备、所有目录都禁止硬链接。没有 AVC / SELinux 拒绝记录，不能把确切拒绝来源说成已经得到证明。

导入器的对应修复和更完整的导入器故障注入由 `harmony_import.c` / `tests/harmony_import.c` 的独立改动负责。本文重点覆盖它之后的文件操作。

## 2. 已核验的 SDK 与官方依据

实际 SDK 根目录：

```text
/workspace/scratch/2bcebaed64a4/tooling/command-line-tools/sdk/default/openharmony/native
```

| 核验项 | 实际证据 | 能证明的边界 |
| --- | --- | --- |
| `renameat` | `sysroot/usr/include/stdio.h` 声明，SDK libc 导出 | 本 SDK 可编译/链接这个接口 |
| `renameat2` / `RENAME_NOREPLACE` | 同一头文件声明/宏；SDK libc 导出；AArch64 syscall 号存在 | 本 SDK 可编译/链接原子不覆盖发布；不等于真机运行已通过 |
| `mkdirat` | `sysroot/usr/include/sys/stat.h` 声明、libc 导出 | 可使用独占目录与应用内 staging |
| `chmod` / `fsync` | 已在真实应用目标编译；原导入日志已越过文件 fsync 阶段 | 该设备这次临时文件 fsync 已成功；其他对象和模式仍依赖运行时权限 |

官方资料：

- [权限管控影响的 NDK musl libc 接口](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/guidance-on-ndk-libc-interfaces-affected-by-permissions/)：说明 EACCES 可能涉及 SELinux，`link/linkat`、`rename/renameat/renameat2` 都可能受对象和目录权限影响。不能把“接口存在”理解为任意路径都可使用。
- [系统调用允许清单](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/seccomp-symbol/)：列出 `renameat2` 支持平台/架构；其允许与对象访问权限属于不同层面。
- [OpenHarmony musl 说明](https://github.com/openharmony/docs/blob/master/en/application-dev/reference/native-lib/musl.md)：OpenHarmony 提供 C/POSIX 接口支持，但不是对所有 POSIX 行为的无条件保证。

`posix-rename-sdk-probe-0.1.2.json` 保留了 SDK 编译/链接命令。探针 `.so` 的 SHA-256 为 `3edd52d42880a63d70b3c2d8b6a39c2bc9e2fac20ed26e51c274218321a3038c`。它只是编译/链接探针，没有在手机上执行。

## 3. 路径及硬链接排查清单

| 路径/模块 | 审查结果 | 处理 |
| --- | --- | --- |
| 原生选择器 → 私有导入临时文件 → 发布 | 真机在 `linkat` 发布失败 | 导入器改为原子不覆盖的 rename 提交；不使用可能覆盖同名文件的“先查后普通 rename” |
| `setup.c::snx_keys_put` | `snx_temp_dir(目的目录)` → 写入 → `chmod(0600)` → `plat_replace_file`；没有硬链接 | 保留；写入/模式/rename 失败都会报错并保留旧安装文件 |
| `file_replace.c::plat_replace_file` | POSIX 为 `rename`，不先删除目标，不做失败后覆盖复制 | 保留；源与目标按调用合同位于同一文件系统；EXDEV 返回失败 |
| `common.c::snx_link_file` | 唯一通用硬链接封装 | 不全局删除；其调用方已有复制 fallback |
| `common.c::copy_beside` | Vulkan 随包驱动：`link` 失败后 `copy`；实际部署分支主要用于 Apple | 不是 OHOS Switch 热路径，不据此扩大修改 |
| `game_ini.c::snx_copy_dlls` | `_WIN32` 分支；硬链接失败也复制 | 不属于 OHOS 二进制路径 |
| Android ABI 桥 / GNU ABI hostfs 的直接 `link` | 与本 HAP 的 Switch 运行路径不同 | 不根据本设备日志改变其它客体 ABI 的系统调用语义 |
| `snx_link` / `snx_link_to_file` | 编译器的对象链接器，不是文件硬链接 API | 不混淆两者 |

HarmonyOS 的启动路径把应用 `filesDir` 下的 `.scarletnx` 作为根目录，`harmony_storage.c` 为 `dumps/recompiled/keys` 创建目录并使用 `O_NOFOLLOW` 打开它们。后续默认设置、缓存、存档由根目录和应用设置推导。新的复制 helper 的临时目录始终在目标父目录下，不退回系统 `/tmp`。

这不意味着通用文件工具自动限制所有调用者的任意路径。桌面/CLI 和显式用户配置仍可给出其他路径；它们会受到系统权限检查。主 HAP 文件选择器的导入使用授权 FD 和应用私有目标，不靠猜测共享存储绝对路径访问用户选择的文件。路径初始化和导出日志模块的具体修复由主任务维护。

## 4. 本审计新增的确定缺陷修复

### 4.1 重编译数据复制失败会截断旧文件

原 `snx_copy_file` / `snx_copy_file_range` 检查了读、写和 `fclose` 返回值，但直接 `fopen(dst, "wb")`。如果 `dst` 已存在，在后续读失败、短写、空间不足或 close 失败以前，旧内容已经被截断。`recompile.c::copy_data` 直接用这些函数更新 `exefs/main.nro`、ExeFS 文件和 `romfs.bin`，所以这是能触及游戏数据的确定问题。

使用未改动的旧 range helper、完全合成的 3 字节输入和 23 字节旧目标复现：

```text
unmodified snx_copy_file_range: rc=1, target_size=0, old_size=23
```

这份主机证据在 `legacy-copy-proof-0.1.2.json`。没有把真实游戏、密钥或存档用于测试。

为了保留原有通用函数的其它平台语义，本次没有全局重写旧 helper，而是新增：

```c
int snx_copy_file_atomic(const char* src, const char* dst);
int snx_copy_file_range_atomic(const char* src, SnxU64 offset, SnxU64 size, const char* dst);
int snx_copy_executable_atomic(const char* src, const char* dst);
```

并只把 `copy_data` 的三个直接大文件写入点切换为前两者。内部顺序如下：

1. 打开源；范围复制使用 64 位 seek。
2. 在目标父目录内创建独占临时目录，在其中新建 staging 文件。
3. 使用 64 KiB 缓冲区逐块复制，检查源错误、范围截断、短写。
4. 可执行版本先把所需模式设到 staging 文件上。
5. 检查 `fflush`、文件 `fsync`（Windows 为 `_commit`）、输出 `fclose`、输入 `fclose`。
6. 所有步骤成功后才使用现有 `plat_replace_file` 发布。
7. 失败保留旧目标；保留首个 errno；清理 staging。若清理本身失败，记录该问题。

错误日志标明操作阶段、源路径、目标路径、errno；不记录文件内容。`EXDEV`、EACCES 或其它 rename 错误不会触发“删除旧目标再复制”。新函数也不调用 `link` 或 `linkat`。

### 4.2 运行模块缓存同名文件被提前截断

`plat_sdl.c::dl_open_from_cache` 原先直接以 `wb` 打开同名缓存，然后逐块复制。这有相同的旧缓存损坏问题。它还会在复制、close 或 chmod 失败时直接返回 NULL，只在后续 dlopen 失败时给出具体诊断。

本次改成 `snx_copy_executable_atomic`。`chmod(0755)` 在 staging 上执行，模式被拒绝也不会替换旧缓存。复制失败后追加明确的缓存安装错误日志；底层 helper 同时记录真实失败阶段。`plat_dl_open` 仍保存初次加载原路径的 loader 错误，这是原有合同；新增的 stderr 日志确保 fallback 的文件错误也能进入会话日志。

### 4.3 语义边界

- 成功是**单文件的完整替换**。它不把整个重编译目录变为全有或全无的事务，也不回滚此前已完成的其他文件。
- 普通数据版本产生新文件 inode，模式采用新建文件受 umask 限制后的模式；不会保持旧目标的特殊 mode、ACL 或 xattr。可执行缓存版本明确保持原代码要求的 0755 行为。这些新函数未用于密钥或用户存档的通用重写。
- 目标是符号链接或硬链接时，替换目标目录项，不写穿旧链接到原 inode。父目录的信任来自调用者的路径设置，helper 不是一个通用 sandbox 安全边界。
- 文件内容在 rename 前 fsync；未增加父目录 fsync，因此不宣称突然断电后的目录项持久性。
- 复制不为正在被其它线程/进程改写的源生成文件系统快照；调用者仍应给出稳定输入。
- 同文件 `src == dst`、范围切片回写到源、空范围和超过 4 GiB 的源偏移已通过本次主机回归。

## 5. 其它解包与写入路径

| 路径 | 已检查的行为 | 结论与限制 |
| --- | --- | --- |
| `base.c::snx_write_file` | 检查 `fwrite` 和 `fclose`；即使写失败也关闭文件 | 已有正确的流错误返回；它本身仍是原位写，不宣称原子 |
| 设置/用户配置/密钥安装 | 调用方通常使用 `.tmp/.new` 或独占临时目录，再 replace | 不需要硬链接；失败可以报告，旧最终文件通常仍在 |
| 初次 dump 解包 | `extract.c::prepare_paths` 拒绝已有 ExeFS；失败清理本次新建输出目录 | 不把不完整输出报告为成功；已有外层目录的所有历史内容不会作为“回滚”删除 |
| hactool 文件输出 | `snx_io.h` 将 fopen/fwrite/fclose 路由到 guard；短写/写 close 错误退出本次提取并向上返回 | 已有故障封装，不沿用上游“写失败继续成功”的行为；无密钥原文日志 |
| DLC RomFS | 4 MiB 逐块写 `.tmp`，检查读写及 close，最后 rename | 无硬链接；不保证整个目录断电恢复 |
| `copy_data` 的 RomFS 目录 | `.copying` 目录完整复制后 rename；不会把半个目录当完成缓存 | 本次未更改目录事务；旧 `.copying` 会在下次复制前处理 |
| 重编译模块 | A64/ARM 输出先写临时文件，检查代码生成/写入，必要时 chmod，再 replace | 无硬链接；失败阻止发布 |
| 完成标记 | 重编译触碰既有数据前撤销 ABI 完成戳 | 失败不能继续信任旧的“已完整编译”标记；不等于旧游戏全部回滚 |
| GPU 驱动安装与 staging | 包先解到旁边目录再 rename；库 staging 检查写、时间、fsync、close、rename | 不是此次已发生的硬链接故障；保留其原有路径和错误处理 |
| 显式 CLI `copy_extracted` | 复制前主动删除目标 ExeFS/RomFS 子树 | 仍是该命令原有替换语义，不能宣传为旧目录保留；当前 HAP 文件选择器不选择目录走此分支 |
| icon、NACP、工具输出等派生元数据 | 部分直接 `snx_write_file`，错误返回/诊断已经存在 | 未对所有可再生文件引入额外事务；本次重点是游戏大文件、缓存和已有数据保留 |

运行时存档、JIT 缓存和快照由另一名审查者独立检查。其发现及修复应结合本次版本的运行时审查报告：不能仅凭本报告推断任何存档/JIT 路径已经在真机运行成功。

## 6. 可重复执行的验证证据

### 主机故障注入：102 项检查通过

源文件：`tests/harmony_file_io.c`。它链接本次真实 `common.c` / `base.c` / `file_replace.c`，不是仅测试独立模拟实现。通过 linker wrapping 注入操作失败；`link/linkat` 被设置为一旦调用就拒绝。

覆盖：第二块读取失败、短写/ENOSPC、fflush 失败、fsync 失败、输入/输出 fclose 失败、rename 的 EACCES 与 EXDEV；检查旧字节、错误 errno、日志阶段、staging 清理、源未损坏；附带执行模式 EACCES 保留旧内容及原 mode、成功 0755、链接 inode 保护、范围边界和大于 4 GiB 的稀疏源偏移。

```text
harmony_file_io: 102 checks passed; fault injection, prior-data preservation, same-file/range and >4 GiB offsets
```

可在有 Clang 19 的 Linux 开发主机从仓库根目录执行：

```sh
clang-19 -std=gnu23 -O1 -g -Isrc -I.cache/cpm/libdeflate/v1.26 \
  -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
  tests/harmony_file_io.c src/common/utilities/base.c \
  src/common/utilities/common.c src/common/platform/file_replace.c \
  -Wl,--gc-sections \
  -Wl,--wrap=fopen,--wrap=fread,--wrap=ferror,--wrap=fwrite,--wrap=fflush,--wrap=fsync,--wrap=fclose,--wrap=rename,--wrap=link,--wrap=linkat,--wrap=chmod \
  -o /tmp/scarletnx-file-io-test
/tmp/scarletnx-file-io-test
```

### 实际 OHOS 目标编译：3 个源文件通过

重用当前 `build-harmony/compile_commands.json` 的真实目标命令，单独编译：

- `src/common/utilities/common.c`
- `src/nx/runtime/driver/recompile.c`
- `src/nx/runtime/platform/plat_sdl.c`

三个编译均 exit 0。`file-io-ohos-compile-0.1.2.json` 保存所有完整参数和输出。它证明目标 SDK 能编译本次新增代码，完整 HAP 重新链接/打包与手机复测由主任务报告。

### 运行时日志回归：47 项检查，0 失败

另外独立编译并运行主任务更新后的 `tests/platform_log.c`。测试直接 include 真实 `src/nx/runtime/platform/log.c`，链接实际文件/线程层及生成的设置定义，得到 `47 checks, 0 failed`。除原有轮转、截断、early log、crash 等用例，新增用真实 `/dev/full` 触发 fflush 的 ENOSPC，验证错误只报告一次、后续 verbose 仍进入 console；用普通文件充当父目录触发 ENOTDIR，验证 fopen 失败保持 console 路径。该次未修改日志代码或该测试文件。

完整编译、运行参数与结果在 `platform-log-host-tests-0.1.2.json`。这仍是 Linux 主机运行；OHOS hilog 支路由目标构建和真机日志另行确认。

### 本报告附带的记录

- `file-io-host-tests-0.1.2.json`：主机编译/运行命令、退出码、102 项结果。
- `file-io-ohos-compile-0.1.2.json`：三个真实 OHOS 目标编译命令和结果。
- `platform-log-host-tests-0.1.2.json`：47 项运行时日志回归，包含真实设备文件触发的 ENOSPC/ENOTDIR。
- `legacy-copy-proof-0.1.2.json` 与 `legacy-copy-probe-0.1.2.c`：旧 range copy 截断旧目标的最小合成复现。
- `posix-rename-sdk-probe-0.1.2.json` 与 `posix-rename-sdk-probe-0.1.2.c`：SDK 接口编译/链接探针。

## 7. 真机复测还需观察什么

本次改动消除已定位的硬链接发布依赖，并给几个确定的文件完整性缺陷增加失败保留和诊断。仍需使用新 HAP 在该设备确认：选择器 FD 导入最终提交成功、密钥文本校验和安装成功、大游戏复制和解包、AOT/JIT 模块加载、实际游戏存档与日志导出。

若某一步仍返回 EACCES，新增日志应能区分创建、读取、写入、flush、fsync、close、模式修改和最终 replace，继续根据**具体操作及对象**定位。不能承诺所有将来的 Permission denied 都不会发生，也不能用本次文件系统修复证明 GPU、动态加载或 JIT 执行权限已经验证。
