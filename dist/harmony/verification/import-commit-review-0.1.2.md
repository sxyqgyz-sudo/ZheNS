# HarmonyOS 0.1.2 导入提交独立审查

日期：2026-11-29（Asia/Shanghai）。审查基线：`23d648d84f69691dd90d32703ac5c8606849c101`。导入、环境和共用复制的实现者与本审查者分开；本审查者另实现了两处运行期修复，随后由另一代理独立静审。本报告对应证据中记录的源文件哈希，不能代表后续未复核的变动。

## 结论与放行范围

**导入提交修复及下述限定范围的环境、文件复制、缓存、快照和日志修复通过审查，没有阻断完整 native/HAP 构建的问题。** 已定位的 `linkat` 提交依赖已被 `renameat2(..., RENAME_NOREPLACE)` 替换；没有为兼容性增加可能覆盖同名文件的普通 `rename` 回退。独立宿主回归为新版 88 项通过；同一故障注入条件下，旧实际源码 10 项检查复现用户的完整错误文本。修改后的实际导入源码也通过 HarmonyOS SDK 26 的 ARM64 编译、链接和未定义符号检查。

本结论放行的是代码及宿主故障回归，不是手机兼容性。扩展发现和已完成的对应修复见下文。此处没有手机运行、真实密钥解密、游戏启动、GPU 渲染或存档兼容性通过的结论；完整 native/HAP 构建由主代理在提交冻结后另行记录。

## 用户日志支持的定位

本地证据：`upload/ScarletNX-20261128T204211.txt` 与 `upload/ScarletNX-20261128T204532.txt`，均为用户提供的日志；后者应用版本明确为 0.1.1，包含 15,834 字节密钥导入开始、导入失败和最终安装失败记录。

两份日志的关键错误相同：

```text
Cannot commit the imported file: Permission denied
```

在基线 `src/gui/harmony_import.c` 中，该文本唯一来自复制后的 `linkat` 提交分支。到达这里之前，导入已完成源 FD 读取、私有目标临时文件写入、文件 `fsync` 和 `close`。因此现有证据支持“本次硬链接提交被拒绝”，不支持“文件选择器没有授权读取”或“整个应用私有目录不可写”。无需让用户手动猜测公共存储路径。

日志中没有 AVC 或其他足够的策略证据，不能断言具体 SELinux 规则是原因，也不能推断所有 HarmonyOS 设备都禁止硬链接。

## 实现审查

`gui_harmony_import_fd` 使用已有的私有目录 FD、同目录隐藏临时文件和逐块 `pread`/`write` 流程。文件完成并关闭后，只通过 SDK 声明的 `renameat2` 和 SDK 的 `RENAME_NOREPLACE` 标志提交。

| 要求 | 审查结果 |
|---|---|
| 已有文件不被覆盖 | `RENAME_NOREPLACE` 原子检查；仅 `EEXIST` 改为 `name (1).ext` 等名称重试，不做“检查存在后普通 rename” |
| 并发同名导入 | 两个真实线程由 barrier 强制同时进入同名提交，得到不同的完整结果文件 |
| 已有目录和符号链接 | 作为已占用名称跳过，目录、链接和链接目标内容均保留 |
| 目标目录保护 | root 和子目录用 `O_DIRECTORY | O_NOFOLLOW` 打开，提交相对于固定目录 FD 进行 |
| 源 FD 所有权与偏移 | 调用者持有源 FD；读取用 `pread`，成功、失败和并发导入后原偏移保留 |
| 复制成本 | 保留一次 64 KiB 分块复制；提交没有第二次文件内容复制，也没有零字节最终名占位文件 |
| 取消与失败 | 取消、ENOSPC、文件同步、目录同步和提交错误均返回失败；已覆盖的清理可正常执行时，不留下该次临时文件或半成品 |
| 不支持的提交操作 | ENOSYS、EOPNOTSUPP、EINVAL 和权限错误明确失败，错误包含 `renameat2/RENAME_NOREPLACE` 与数字 errno |
| 清理本身受拒绝 | 文件系统若也拒绝 `unlinkat`，无法保证物理清理；头文件已经准确限定“when filesystem cleanup succeeds” |

SDK 可用性证据：实际 SDK `sysroot/usr/include/stdio.h` 提供 `renameat2` 与 `RENAME_NOREPLACE`；AArch64 `libc.so` 链接桩导出该函数。华为官方 [Seccomp 符号允许列表](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/seccomp-symbol/) 同时列出 `linkat` 和 `renameat2` 为全平台允许项。允许列表不等于每次路径操作都获准，因此不能把原错误解释成“linkat 不在白名单”。官方 [受权限影响的 NDK libc 接口说明](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-references/guidance-on-ndk-libc-interfaces-affected-by-permissions/) 说明文件操作还受沙箱、权限及安全策略约束。

## 独立执行结果

审查者重新从 Git 取出旧源码，并重新编译两个测试二进制，没有仅采用实现者已有的测试结果。

| 检查 | 结果 |
|---|---|
| 新实际实现，所有 `linkat` 注入 EACCES | 88 项通过，编译及执行退出 0 |
| 基线实际实现，相同故障注入 | 10 项通过；精确复现 `Cannot commit the imported file: Permission denied`，并验证先前复制成功 |
| 新实现 ASan + UBSan | 通过；设置 `ASAN_OPTIONS=detect_leaks=0`，不声称 LeakSanitizer 通过 |
| 新实际 importer，SDK 26 ARM64 `.so`，`--no-undefined` | 编译、链接退出 0 |
| SDK 产物相关动态符号 | 导入 `renameat2`、`unlinkat`；没有导入 `linkat` |
| 三个导入相关文件 `git diff --check` | 退出 0 |

宿主编译器：`cc (Debian 14.2.0-19) 14.2.0`。核心命令：

```sh
cc -std=c11 -O1 -g -Wall -Wextra -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  -Isrc -Isrc/gui tests/harmony_import.c src/gui/harmony_import.c \
  -Wl,--wrap=write,--wrap=fsync,--wrap=linkat,--wrap=renameat2 \
  -pthread -o /workspace/scratch/2bcebaed64a4/verification/commit-review-0.1.2/fixed
ASAN_OPTIONS=detect_leaks=0 \
  /workspace/scratch/2bcebaed64a4/verification/commit-review-0.1.2/fixed
```

旧源码由 `git show 23d648d:src/gui/harmony_import.c` 提取，再与同一个测试文件链接并执行 `--expect-link-permission-failure`。宿主测试以合成容器头和合成文本作为输入，没有读取真实密钥或游戏内容。

独立完整命令、返回码与哈希记录已归档在本目录：

- `independent-import-tests-0.1.2.json`
- `independent-import-sdk-0.1.2.json`

| 源文件 | SHA-256 |
|---|---|
| `src/gui/harmony_import.c` | `b88e0dc94db03f755712e5244734f99b8734d195341e6bcdb16cb8012aac2835` |
| `src/gui/harmony_import.h` | `bd8a391f78eaa56e33fd4ab89d6f2320a76b379a719d8b96f6b84d261237ac17` |
| `tests/harmony_import.c` | `1fcd76f4656595c2208ce71afbf7ca95c19bf2796529977bfa5488cb6bcf925b` |

## 扩展运行期路径审查

以下为相关代码的路径审查结论。`R` 表示 `context.filesDir/.scarletnx`；默认导入后编译的游戏在 `R/recompiled/<游戏>/` 中。`.scarletnx` 被 `snx_app_dir` 识别为便携数据根，`snx_user_path` 将配置、状态和缓存分配到其下对应目录。

| 用途 | 默认落点或规则 | 主要源码 |
|---|---|---|
| 游戏输入与输出 | `R/dumps`、`R/recompiled` | `harmony_import.c`、`main.c`、driver |
| 每游戏配置 | `R/config/recompiled/<游戏>/` | `common.c:snx_user_path`、`runtime/main.c:game_dirs` |
| 每游戏日志 | `R/state/recompiled/<游戏>/<游戏>.log` | `runtime/platform/log.c` |
| GPU 缓存 | 每游戏 `g_cachedir/shader_cache` | `nx/gpu/vk/pipeline.c` |
| JIT 缓存 | 每游戏 `g_cachedir/<游戏>.jitcache` | `runtime/guest_jit.c` |
| 全局游戏存档 | `R/save`，再按用户、title ID 和存档类型细分 | `runtime/main.c`、`hle/filesystem/fs.c:fs_saves_init` |
| 游戏目录存档/SD 卡模拟目录 | 游戏数据目录的 `save`、`sdmc` | `hle/filesystem/fs.c` |
| 快照存档 | 游戏目录的 `states` | `runtime/state.c:state_path` |
| 导出日志 | 指定的私有日志白名单，经系统选择器提供的目标 FD 输出 | `gui/harmony_log.c` |

没有发现上述默认游戏流把游戏存档硬编码写向公共 `/storage` 或 `/sdcard` 的情况。HLE 文件树重命名和游戏原生存档提交不使用 `linkat`。HLE 存档使用工作副本与目录 rename，并检查复制、关闭及提交结果；源码明确说明它没有为断电提交实现全部同步保证，不能从本次导入修复扩展出断电安全结论。

### 扩展发现及最终处理

| 发现 | 观察与影响 | 本次处理及边界 |
|---|---|---|
| 私有环境变量不完整 | `configure` 原只改 `HOME`。OHOS 符合 `common.h` 中 `SNX_XDG` 条件；绝对 `XDG_*` 可优先于 HOME；`snx_temp_root` 未设 TMPDIR 时默认 `/tmp`。recompiler library 的临时 `.so` fallback 会使用该路径 | 已设置 HOME=filesDir、TMPDIR=`R/tmp`，四个 XDG 路径=`R/xdg/{data,config,state,cache}`；目录逐层 no-follow；失败恢复原环境，恢复本身失败明确报错并停止启动 |
| 桌面配置中指定的路径 | `app.ini` 的 state/cache 允许任意绝对路径；`.folders` 的 recorded 路径仅检查目录存在，没有证明可写。默认手机流程正确，但旧配置仍可能指向不可写目录 | 新日志记录最终生效 config/state/cache/data；没有静默改写用户的旧配置 |
| 游戏数据复制、模块缓存直接截断 | 旧 `copy_data` 和 `dl_open_from_cache` 直接写最终文件，失败可能损坏已有副本 | 新共用函数在同父目录独占临时目录内复制，检查 flush/fsync/close 后替换；模块 chmod 也在临时文件上完成。无硬链接和跨卷复制回退，单个文件事务，不承诺整个多文件游戏目录的事务或断电目录持久性 |
| JIT 缓存先删后改名 | `jit_service.c:cache_open` 原先 `remove(old)` 再 `rename(new, old)`；后者失败会丢旧缓存 | 已改 `plat_replace_file`，临时文件 close 成功后才发布，失败保留旧缓存、清理临时文件，并报告阶段/errno；已有缓存追加策略未改写 |
| 快照关闭错误 | `state_file.c:sw_finish` 原忽略最终 `fclose` 结果后进行 replace | 已检查 close；失败保留旧快照、清理 `.part`、返回失败并报告/保留 errno；不改变快照格式或原生游戏存档协议 |
| 运行日志的失败诊断 | 创建、写入、同步和 manifest 失败原来可能静默 | 新 runtime 日志失败只报告一次，切到 console；Harmony 额外保存有界内存错误记录。manifest 使用同目录独占临时文件，write/fsync/close 成功后 rename，失败保留旧 manifest |
| 导出源缺失的可见性 | 原来打开源日志失败直接跳过 | 非 ENOENT 的 open/read/fstat 错误写入导出报告；继续导出仍可读的日志。明确未产生的日志仍可省略；不读取或导出密钥内容 |
| HLE 普通文件关闭 | `fs_file_write`/flush 返回失败，close 忽略返回；多数 host 写失败映射到 guest“空间不足”且缺原始 errno | 只读记录；没有改写游戏文件系统语义 |

这些发现来自代码审查与宿主故障注入；用户现有日志只证明导入阶段的硬链接失败，并未证明以上每条都已在手机发生。不能把发现列表写成用户设备上已重现的故障列表。

## 扩展修复验证

| 验证 | 结果及范围 |
|---|---|
| 私有目录和环境 | 审查者重新编译并运行，239 项通过，ASan/UBSan；变更环境只在 fork 子进程执行，父环境保持。包含继承公共路径、setenv ENOMEM 回滚、恢复失败和目录/链接冲突 |
| 事务复制与可执行缓存 | 审查者重新 Clang 编译并运行，102 项通过。包含 read/write/flush/fsync/两侧 close/rename/chmod 失败、旧内容保留、src=dst、软硬链接 inode 保留、64 KiB 有界复制和大于 4 GiB 的稀疏源偏移 |
| Harmony 日志 | 审查者重新编译并运行，71 项通过，ASan/UBSan。包含有界导出、源 alias 保护、目录 no-follow、源 open/read 错误、内存诊断、manifest 同步失败保留和不导出密钥 |
| JIT 缓存发布 | 62 项通过，ASan/UBSan；测试编译实际 `jit_service.c`，只有 native compiler key 使用合成值，未执行客体代码。write/flush/close/rename EACCES、EXDEV 均保留旧缓存，成功发布后下一次打开仍读到完整 header |
| JIT 基线负对照 | 从 Git 取出未修改的实际源码；6 项检查复现 rename EACCES 时旧缓存已先被删除 |
| 快照关闭 | 44 项通过，ASan/UBSan，包含既有状态文件读写回归与最终 close EIO/ENOSPC 注入。实际 state writer 不发布失败快照、无二次 close，成功后的快照可重新读取 |
| 快照基线负对照 | 35 项检查复现旧实际实现即使 close EIO/ENOSPC 仍报告成功并替换旧快照 |
| 两处 runtime 修复 SDK 编译 | 从真实 `build-harmony/compile_commands.json` 取出命令，编译 `jit_service.c` 与 `state_file.c` 至独立临时对象，均退出 0，无编译诊断 |
| runtime 日志外部复核 | 另一代理运行 `tests/platform_log.c`，47 项通过，包含宿主 `/dev/full` 与 ENOTDIR；本审查者静审新增失败路径和锁顺序 |

上述“项”包含断言和 fixture 检查，不能相加后称为同等数量的真实游戏场景。没有开启 LeakSanitizer。GCC 对既有通用代码和旧测试路径格式有格式警告，相关宿主命令使用 `-Wno-error=format`、`-Wno-error=format-truncation`，证据保留诊断；没有掩盖实际 SDK 编译错误。Clang 的宿主事务复制检查使用 `-Wall -Wextra -Werror`。

本审查者新增 `tests/harmony_jit_cache_io.c` 与 `tests/harmony_state_close.c`。前者直接编译实际 JIT 源码，通过函数 section 清理移除无关执行路径；后者复用旧 state 测试的 pthread 适配，实际 `state_file.c` 和 `file_replace.c` 单独链接。两项修复由另一代理独立检查关闭顺序、错误发布、缓存状态及既有链接依赖，未发现阻断。

日志锁审查：runtime 的日志 mutex 可调用 Harmony 的内存诊断 mutex；导出和 manifest 注册在复制状态后即释放 Harmony mutex，再做文件 I/O，没有反向调用 runtime logger 的路径。崩溃日志继续使用原有低层 FD 路径，不调用新增内存诊断 mutex。该结论是静态锁顺序审查，不是手机并发压力测试。

相关小证据归档：

- `independent-expanded-tests-0.1.2.json`：审查者独立执行的环境、事务复制和日志结果、命令与源哈希。
- `runtime-file-io-tests-0.1.2.json`：两处运行期修复的正负对照及完整输出。
- `runtime-file-io-sdk-0.1.2.json`：实际 SDK 对象编译命令、结果和源哈希。
- `runtime-file-io-reproduce-0.1.2.json`：新宿主测试的完整复现命令及测试文件哈希。

两处运行期源文件 SHA-256：`jit_service.c` 为 `e09e741f7e4650a35a259a4bf00a3ae7daefd0bb731c5a5f02f38af89e07fe2b`，`state_file.c` 为 `f1d051517b3952d61920442f73bc6940f82cdc3545ba26a268be0fdb360ac0d0`。

## 真机验收边界

后续手机验证应首先确认新版日志版本与提交操作，再依次验证密钥导入、同名导入、游戏导入、提取/编译、游戏启动、存档和导出日志。当前宿主 88 项使用约 192 KiB 合成文件；单次复制由字节计数及代码结构证明，不等同于多 GiB 真机吞吐实测。SDK 链接桩和 syscall 文档证明构建接口可用，不证明目标手机对该具体路径与 flag 的运行结果。

没有证据支持要求用户关闭安全机制、扩大文件权限或重新安装游戏来解决本次失败。若目标手机仍拒绝 `renameat2`，新版应输出具体操作与 errno，按新日志继续定位；不能隐藏错误而退回可覆盖用户已有文件的提交方式。
