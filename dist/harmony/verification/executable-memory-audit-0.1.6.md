# 0.1.6 可执行内存路径审计与后端契约

审计基线：0.1.5 原生代码 `4919e58`，文档树 `fa36587`。本报告的旧代码行号基于该版本；随后 root 的集成会移动行号。本子代理先只读审计，后根据 root 的明确委派仅增加 `code_memory_ohos.h/.c` 两个生产文件。没有修改 loader、probe、hook 或构建配置。

## 本次真机证据

当前会话日志为 0.1.5 / 4919e58，QUERY 已选择 `signal-rendezvous`、signal 64，目录 flags 为正确的 `0x84000`。故障为 `probe.execute-view / EACCES (13)`，之前的 `task.open / EINVAL` 位于上一会话。

`snx_ohos_code_publish_probe()`（`code_publish_ohos.c:759`）顺序是 prepare → memfd_create → ftruncate → RW shared mmap → RX shared mmap → 写探针 → 发布同步 → 执行。新故障说明前四步已经返回成功，第五步建立 RX 视图失败；尚未执行本轮发布同步或小函数。日志只证明这次 memfd 可执行映射被拒绝，不足以推断所有匿名 JIT 内存也被拒绝，或归咎为游戏文件读写失败。

## 统一修复入口

| 实际路径 | 调用链及位置 | 结论 |
| --- | --- | --- |
| 预检 | `gui/harmony_launch.c` → `snx_ohos_code_publish_probe()` | 原先独立构造 memfd 双映射，应改为与 loader 相同匿名写入/封页后端。 |
| NX 主 `.snxobj` | `nx/runtime/main.c:load_pack()` → `snx_code_pack_load()` → `snx_code_loader_new_regions()` / `snx_code_load()` | OHOS 已走对象包加载器，避开系统 dlopen；但当前 arena 的 `map_views()` 仍要求 memfd RX，所以仅修 probe 必然遗漏真实启动。 |
| 预编译 NRO | `nx/runtime/guest_jit.c:nro_module_load()`（约 742）→ `snx_code_pack_load()` | 与主包共用 loader；应自动获得同一修复。 |
| 运行时增量 JIT | `common/cpu/recompiler/jit/jit_service.c` 的 loader 创建（约 1927）、rtlib 加载（1939）、缓存/编译单元加载（1021/1246） | 都使用同一 `SnxCodeLoader`，须保持旧代码执行时追加新批次的契约。 |

旧 `code_loader.c:map_views()` 先 memfd_create，再把 CODE 以 `MAP_SHARED|MAP_FIXED` RX 放入 arena，另建 RW alias；RODATA 同样双映射但只读。新方案应在 OHOS 条件下使用匿名单视图，保留所有地址布局与重定位逻辑。

### 不应全局替换的 memfd

- `common/memory/host.c:protection()` 明确将 guest EXEC 转换为 host READ；这些共享页只是被编译器读取的游戏数据，不直接执行。
- `nx/runtime/platform/plat_posix.c` 的 GPU buffer、alias pool 和普通 guest 内存是数据路径。其 `g_vm_exec` 只在 NCE identity mapping 时开启，而 `nx/runtime/nce/nce_host.h` 显式排除 `__OHOS__`，本版使用 AOT/JIT。
- 当前 CMakeCache 明确 NX=ON，Android/GNUABI/3DS/Vita=OFF。`common/cpu/recompiler/library.c:load_image()` 的 memfd/dlopen 属于独立 recompiler 库流程，仓库中的调用者是 Android bridge/GNUABI；不是本次 NX `.snxobj` 主流程。
- `plat_sdl.c` 的系统 DSO 与 cache/memfd fallback 仍可能服务其他插件库；不要因为主包已用对象加载器就称所有动态 DSO 都获得匿名后端。

## 单映射 W^X 的关键条件

1. **必须按页分离每个已发布批次。** 旧 `load()` 仅按 `CODE_LINE=64` 对齐，允许新旧代码在同一页。将整个共享页改 RW 会撤销其他线程正在执行的旧代码权限。新 CODE 和 RODATA 批次须按 runtime page size 与 section alignment 的较大值对齐。
2. **成功后的 used 必须推进到封页边界。** 旧代码从 `next_free()` 到本批 end 做 memset；若 used 留在旧 RX 页中间，即使新 start 按页对齐，下一次 memset 仍会触碰旧页。RODATA/GOT 同理。
3. **容量估算须覆盖新 padding。** `snx_code_need()` 原 CODE 只加 64 字节，RODATA 按 GOT/section 对齐。`pack_loader` 可先加载 rtlib 再 pack，JIT 也总先加载 rtlib；每批页舍入必须计入容量，防止合法包被错误判满或越界。
4. **只开启尚未发布的新页。** 先保证请求范围位于该 loader 的保留范围，且不覆盖任何旧 CODE/RODATA/GOT；再将已有匿名私有保留范围 mprotect 为 RW、初始化整批页、复制与重定位，然后封 CODE=RX、RODATA=R。DATA 独立保持 RW。
5. **mprotect 不能替代发布同步。** 封页后仍调用原 `snx_ohos_code_publish()`，执行 cache maintenance 和 SYNC_CORE/完整 signal rendezvous。只有这些都成功才能提交符号、函数地址和 used。
6. **失败必须能安全重试。** RX 封页成功而后续同步失败时，下一次不可直接 memcpy 到旧 RX 页。用 mprotect 将本次未发布范围恢复为 PROT_NONE；重试 begin 会重新开启 RW，调用者必须再次初始化整批页。若回滚无法确认成功，poison loader 并拒绝继续加载，不能默许继续使用未知权限页。
7. **旧地址保持稳定。** Relocations、ADRP/GOT/stub 和函数表均根据 `loader->base` 计算。单视图可让 `region.write = base + region.start`，无需更改对象格式；但不能用 malloc 的新地址替代执行地址而遗漏重新定位。
8. **清理与 fork 路径。** 现有 free 已用 `write != base+start` 判断 alias，不应重复 munmap 单视图。OHOS 的匿名私有映射具有 COW 语义，`snx_code_loader_unshare()` 不应再落入旧 `map_views()`；可以对该后端不做重新共享复制。

## 新增的底层 API（已实现）

文件：

- `src/common/cpu/recompiler/loader/code_memory_ohos.h`
- `src/common/cpu/recompiler/loader/code_memory_ohos.c`

API：

```c
int snx_ohos_code_memory_begin(void *at, size_t bytes, char *error, size_t cap);
int snx_ohos_code_memory_seal(void *at, size_t bytes, int executable, char *error, size_t cap);
int snx_ohos_code_memory_discard(void *at, size_t bytes, char *error, size_t cap);
```

begin 对已有匿名私有保留范围调用 mprotect(RW)；seal 调用 mprotect(RX/R)；discard 调用 mprotect(PROT_NONE)，始终保留映射所有权。没有 mmap、munmap、MAP_FIXED 替换、RWX、私有系统 API或文件后备。保护常量均来自目标 SDK，诊断 flags=0。begin/discard 不会清零，调用者负责整批初始化。operation 依次为 begin.mprotect / seal.mprotect / discard.mprotect。size 0 是 no-op；非零检查空地址、页对齐、长度对齐和 uintptr 范围溢出。每次失败保留 errno，并输出 backend、operation、address、bytes、prot、flags、errno；成功不擦除原错误缓冲，便于清理保留原故障。

**私有保留范围的所有权无法由底层函数自行证明。** Header 明确要求调用方已经独占并保留匿名私有范围，而且范围完全未发布；必须由 loader 的分页状态与范围检查落实，不能把这个 API 用到任意已有进程映射。独立复核指出 MAP_FIXED 替换失败可能破坏保留范围所有权，故最终实现只改变保护，不替换或解除映射。mprotect 失败也可能已修改部分范围权限，所以调用者必须在 begin 尝试前登记全部 cleanup 范围，失败后同样 discard；若 discard 失败则 poison loader。

这些函数可调用普通 libc，不能在 peer threads 被 parked 的期间使用；应在发布 rendezvous 前，或其返回、全部 peers 释放后调用。真正的 cache 和跨核发布仍由现有发布后端负责。

本子代理已用宿主 cc 与真实 OHOS/AArch64 SDK，以 `-O2 -Wall -Wextra -Werror` 编译该实现，均零诊断通过。命令、结果及源哈希在 `verification/code-memory-0.1.6/compile.json`。这只证明编译结果，不证明手机允许匿名 RX；本轮设备结果仍需新版实测。

## 另一个应明确记录的条件路径：hook code rewriting

`nx/nn/hook.c:hook_invalidate()`（约 706）在游戏或 mod 改写已 hook 的 guest 首指令时，调用 `snx_hook_jump_patch()`；`nx/nn/jump.c:code_write()`（约 242–280）将已经打包在 native 库中的 hook adapter text 暂时设置为 RWX，memcpy 新跳转，然后恢复 RX，只执行普通 cache flush。

这不是本次 `probe.execute-view` 的原因，也不通过 code_loader；匿名新页后端不覆盖它。它还涉及已可达代码并发改写，不能直接套用现有“仅发布新地址”的 ISB barrier，因为那一协议显式禁止修改旧可达指令。

**本轮建议：不要为绕过此潜在错误而给现有 native text 添加可写权限或默默跳过失效逻辑。** 把它列为已识别的独立条件风险；若要本轮消除，需要在生成的 hook adapter 或统一包装器加入原子失效/目标间接调用，使旧入口始终保持只读可执行、通过数据状态转交 `hook_invalidated()`。单纯改 g_disp 还不充分，因为旧 NRO import、JIT direct call 可保留 adapter 地址。此修复需要覆盖 generated adapters、相同 adapter 的多个 sites、verify/lib hooks 和 mod trampoline 行为，不能用一个 mprotect fallback 解决。

## 必要验证建议（交给集成者）

- 使用同一实际 API 验证 probe 和 loader，拒绝 memfd RX 的注入环境中仍必须成功创建匿名后端。
- 连续两批 code/RODATA，断言不同页；让线程继续运行第一批代码时加载第二批，检查旧页始终 RX、数据页始终 R。
- 封 code 成功、封 rodata 失败、publication 失败及 discard 失败等场景；检查函数地址/符号/used 不提交，成功 rollback 后能重试，失败 rollback 后拒绝复用。
- main pack、带 runtime 的两阶段 pack、NRO、rtlib+增量 JIT 的真实 loader 测试，验证 relocation 和 GOT 正确。
- 目标 SDK 严格编译；完整 HAP 中确认为新后端及当前代码身份。

本报告未在手机执行任何新增代码，也未声称匿名 JIT 映射或游戏显示已经成功。
