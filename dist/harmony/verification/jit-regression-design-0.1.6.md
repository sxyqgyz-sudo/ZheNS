# 0.1.6 可执行内存适配：独立回归设计

审查范围：`ScarletNX` 当前 0.1.5 源码（生产提交 `4919e58`，文档归档 `fa36587`）、现有发布/loader 测试，以及 `ScarletNX-20261128T231722.txt` 当前会话。本文先完成只读测试设计，随后经主代理授权实现了文末列出的两个测试文件；未修改生产源码，未声称新方案已在手机执行。

## 当前证据

新日志明确记录 0.1.5 / `4919e58`，`task_open_flags=0x84000`，并选择 `backend=signal-rendezvous, signal=64`。当前失败为 `probe.execute-view / errno=13`。按实际 `snx_ohos_code_publish_probe()` 的顺序，这说明 memfd 创建、扩容和共享 RW 映射已经成功，而共享 RX 映射被拒绝；本次尚未调用实际 publish，也未执行探针函数。

不能由这一个失败推断所有匿名执行内存都被拒绝，也不能仅由 JIT 授权推断所有 backing/mapping 组合都会成功。文件 API、游戏导入和密钥路径不在当前失败点。

## 最重要的实现约束

1. **probe 与主模块/NRO/JIT 必须复用同一套可执行内存分配与封存实现。** 当前 probe 自己执行 memfd + 两次 mmap，loader 的 `map_views()` 则另写一遍相同机制。只修改 probe 会令预检成功后仍在实际 loader 出现同一拒绝。
2. **不能把正在使用的代码页切成 RW。** 现 `load()` 只按 `CODE_LINE` 对齐代码，相邻发布批次可共享页；旧函数可在别的线程持续运行。普通进程级 `mprotect(RW)` 会撤销整页 EXEC，即使只写“尚未发布字节”也会影响旧函数。
3. **只把 `start[CODE]` 改成页对齐还不够。** 现清零从 `next_free(loader, CODE)` 开始，旧 `region.used` 若仍落在已封存页内，清零依然写到旧 RX 页尾。单视图路线需同时调整提交后的 used/page 水位与所有写入、清零的起点。RODATA 也要按发布批次隔离，不能改写旧只读页。
4. **映射能力与指令同步是不同阶段。** 合法映射成功后仍必须走已有 cache maintenance + SYNC_CORE/rendezvous；不能把一次 mprotect 成功替代同步，也不能跳过探针执行。
5. **失败不发布地址。** 继续保证输出地址、symbols 和已用区域水位在完整封存与同步成功之前不提交。失败的新页必须能够回收/安全重试；不能留下旧代码失去执行权限的状态。

## 最小正确实现方向（取决于官方规则审查和真机能力）

若目标支持匿名 RW→RX，OHOS 可使用“每次批次独占新页面”的单视图路径：

- 在 loader 现有最多 2 GiB 的 arena 内保留固定地址，保持所有重定位地址和跨区可达性规则。
- 当前批次只把从未发布的新页变成 RW；代码和 RODATA 写入、重定位均完成后，分别封存为 RX / R。
- 只有封存和发布同步成功，才对外提交符号与地址；该批次页面此后不再修改权限或内容。
- 下个批次从新页开始。可让成功后的 CODE/RODATA `used` 包含页尾 padding；`snx_code_used()` 文档本来就包含 alignment padding。
- DATA 仍按既有 RW 增长策略处理，不误封为只读。
- probe 使用这套路径创建、写入、封存、发布并真实执行返回 42 的函数。
- 若系统拒绝匿名封存，保留明确错误及 GUI，不能再退成未经验证的 RWX 或吞掉失败。

这种路径会增加每个小 JIT 批次的页尾浪费。它是正确性代价，应记录实际已用/保留字节，不能宣称性能零影响。若官方支持另外的合法双映射接口，可保留紧凑布局，但必须由同样的共享 helper 和回归验证其语义；不要自行发明 MAP_JIT 数字。

如果只支持新匿名 backing 的独立 RW staging + 执行视图复制，也同样必须按发布页隔离，并在实际执行视图完成写入后维护该视图的指令缓存；不能仅 flush staging。

## 现有测试的具体切入点

### `tests/harmony_publish_rendezvous.c`

已有 `__wrap_mmap()` 和 `probe_execute_denied`：当前故障拒绝所有带 PROT_EXEC 的 mmap，验证报告错误、FD 关闭和重试。

需要把两种情况明确拆开：

- `file_exec_denied`：仅拒绝 `fd >= 0 && (prot & PROT_EXEC)` 的映射，返回 EACCES；允许宿主真实匿名 mmap/mprotect 执行。验证共同映射实现完成合法替代路线，探针真实返回 42，失败旧 backing/alias 被释放。
- `all_exec_denied`：拒绝 mmap 和 mprotect 中一切 PROT_EXEC；必须最终明确拒绝，保留 errno 与具体阶段，不执行探针，也不误报成功。

新路线若包含 mprotect，需要加 `--wrap=mprotect`，不能让“拒绝所有执行映射”仅覆盖 mmap 而漏掉 mprotect。保留已有 23 个同步场景，新增映射场景只解决具体新风险。

### `tests/harmony_code_publish.c`

已有实际 loader + 小型 ELF fixture，测试生成函数真执行、符号/地址/used 事务、注入 mmap/mprotect/同步失败与回收。可直接扩展，不应复制一份简化 loader 来证明自己写的替身正确。

需要调整的旧测试假设：

- `__wrap_mmap()` 目前把所有 fd < 0 的映射都归类为 `RESERVE`；新匿名 RW 分配要与 PROT_NONE reservation 分开，否则注入会打错阶段。
- `__wrap_mprotect()` 目前把每次调用都当作 `DATA_PROTECT`；应按地址所属 CODE/RODATA/DATA、保护值和阶段区分，只注入目标阶段。
- mock `snx_ohos_code_publish()` 目前将 `writable == executable` 计为错误。合法单地址路径允许相等；应根据实际 backend 验证地址和 flush 次数，而不是保留双映射专属断言。
- 现 `alias[2]` / 单个 fd 的资源记录只适合旧双映射，需用有界记录跟踪新增映射区间、保护和生命周期，不把指针复用当作泄漏或重复释放。

## 必需场景矩阵

| 场景 | 有意义的断言 |
| --- | --- |
| 真实旧版负基线 | 在 file-backed RX 拒绝策略下，未修改的 0.1.5 probe 和实际 loader 都应失败在对应阶段，证明故障确实到达；不能只验证 wrapper 会返回 EACCES。 |
| 新 probe 正常及 file-backed RX 拒绝 | 探针调用实际共享 helper，真实机器函数返回 42；所有实际分配与封存事件都可记录；禁止 RWX。 |
| 实际 ELF load | 同一故障策略下加载并真实调用一个函数；再加载第二个引用前一符号/RODATA 的函数，证明执行地址与重定位仍正确。 |
| 旧函数并发执行 | worker 持续执行第一个小函数，主线程加载第二/第三批次；旧页从未被增加 WRITE、移除 EXEC、MAP_FIXED 覆盖或释放，worker 无错误/持续前进。仅最后再执行旧函数不足以抓短暂去 EXEC。 |
| 同页陷阱 | 第一个函数仅 6–16 字节；后续批次若采用单视图必须落在不同页面。专门覆盖清零从 next_free 开始的问题，不能只使用恰好整页大的 fixture。 |
| RX 封存拒绝 | 新批次失败；输出地址保持 sentinel，lookup 查不到新名字，used 不提交，旧函数仍执行；记录阶段/prot/flags/size/errno。 |
| RODATA 封存拒绝 | 不得发布依赖该数据的代码；已成功封存但未发布的新 CODE 页被清理或安全隔离，旧 CODE/RODATA 不变。 |
| 指令发布失败 | 映射和封存已成功后注入同步错误；仍不发布地址、symbols、used；回收新页后重试成功，旧函数和已有全局状态继续正常。 |
| 所有可执行路线拒绝 | bounded 次数后返回失败，不递归/无限重试，不转成 RWX、不跳过预检；不泄漏 backing fd 或新映射。 |
| 容量及边界 | 批次空代码/仅 RODATA、跨页函数、接近 CODE/RODATA 上限、对齐后超容量、非默认 page 参数均正确拒绝/执行；页面 padding 不跨入下一个 arena 区域。 |
| 释放与再次运行 | 整体 arena 释放后 reservation/所有 alias/未提交页和 fd 均归零；新建 loader 可再执行。 |

真实并发用宿主 pthread 和实际 x86-64 函数，wrapper 的保护记录用来发现极短的危险窗口。该记录只观察/拒绝错误请求，不暗中调整 flags 或给错误代码补足权限。

## 发布流程观察顺序

对一次成功加载记录事件：`reserve/begin writable → copy/relocate → seal rodata/code → cache/sync → output/symbol/used commit`。当故障落在任何中间阶段，后续 commit 事件必须为空。

对成功前已发布区间记录只读快照/哈希与权限，后续失败/重试后均一致。既检查映射元数据，也让 worker 实际执行旧函数。强制把 `PROT_WRITE | PROT_EXEC` 的请求记为失败，使实现无法靠放宽保护通过测试。

## 证据边界

- 宿主真实 mmap/mprotect、线程和函数执行能验证内存生命周期、旧代码不受影响、失败事务及共享路径；它不能证明 HongMeng 接受匿名 RX，也不能验证 ARM64 I-cache 行为。
- 新共享 helper、loader 和 probe 都需真实 OHOS ARM64 SDK 编译；继续核对使用目标 SDK 的 PROT/MAP 常量，保留 0.1.5 的 file ABI 回归。
- 最终真机日志必须报告实际映射后端、page size、prot/flags、失败 errno、探针真实执行结果和后续模块加载阶段。没有新手机日志前，不能称“游戏已运行”。

## 实施时确定的改进与回归实现

独立审查后，最终共同 helper 不使用 MAP_FIXED 替换。arena 的匿名 reservation 生命周期保持不变；begin 用 mprotect(RW)，seal 用 mprotect(RX/R)，discard 用 mprotect(NONE)。这避免 MAP_FIXED 失败时可能损坏 reservation 所有权。begin 不承诺零填充，loader 在写入前明确清零本批次。尝试 begin 前即记录需要恢复的 unpublished 范围；即使保护部分改变后返回错误，也会恢复该范围。恢复失败则禁用该 loader 的后续加载，保留旧已发布代码。

已实现 `tests/harmony_code_publish.c` 和 `tests/harmony_code_memory.py`，未改动其他测试。实际 0.1.5 `code_loader.c` 从 Git 提取作为负基线，完整重现 file-backed RX EACCES；修复版同一策略下运行实际匿名映射、ELF 重定位、小函数、前一符号调用与只读数据访问。并发 worker 在后续加载/故障/回滚/重试期间持续执行旧函数；所有保护调用都检查旧页不得加 WRITE 或去 EXEC，并拒绝任何 RWX 请求。begin 故障会先真实修改一个新页的保护，再返回错误，以验证尝试失败的范围也被恢复。另覆盖完全执行权限拒绝、回滚失败禁用后续加载、arena 容量上限与资源释放。

可复跑：

```bash
python3 tests/harmony_code_memory.py --out /absolute/report/directory
```

默认负基线需要 `4919e58` Git 历史；无历史的源码归档可传 `--baseline-source` 指向结果目录保存的 `legacy_code_loader.c`。报告为 `verification/code-memory-0.1.6/results.json`，包含实际编译命令、运行输出、源文件 SHA 和验证边界。ASan/UBSan 开启，LSan 因环境跟踪限制关闭。

最终本轮回归：未修改的 0.1.5 loader 负基线 6 项断言通过（确认实际加载被 file-backed RX EACCES 拒绝）；修复版 685 项检查通过，含分别测量 runtime/main 后合并分配及两次加载、实际占用越过 64 KiB 的页尾开销边界、RODATA-only 和空 load。所有报告 source SHA 与当前文件一致；未进行手机运行。
