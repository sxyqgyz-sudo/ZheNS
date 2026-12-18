# 0.1.6 匿名代码页生命周期独立审查

审查方式：只读生产源码差异及关联调用链；没有重复运行测试，也没有修改生产代码。手机执行不在本次审查范围内。

## 初审发现及关闭条件

初始实现的 `begin` / `discard` 使用 `MAP_FIXED` 替换预留页，而 `load()` 仅在 `begin` 成功后设置回滚位。失败的固定地址替换不能被无条件视作原预留区间仍完整；失败区间不进入回滚、下一次允许再次固定映射，会破坏“调用者已独占整个预留区间”的前提。即便直接补一次固定地址 discard，也可能仍然依赖该失效前提。

建议修复为：保持私有匿名 reservation 不被替换，`begin` 仅 `mprotect(RW)`、`discard` 仅 `mprotect(NONE)`；在尝试 begin 前追踪整个区间；由现有 loader 完整初始化本批页。这样部分 mprotect 失败只影响本批权限，不会释放地址范围供其他线程复用；清理失败时禁用 loader 的后续加载，避免再次使用状态不明确的未发布页。

状态：**已关闭，修订版只读审查通过。** 已直接复核最终 helper：begin 为 `mprotect(RW)`，seal 为 `mprotect(RX/R)`，discard 为 `mprotect(NONE)`；helper 不再 unmap 或替换映射。`memory_begun` 在 begin 调用前登记。失败路径会处理整个尝试区间，discard 失败会设置 `memory_poisoned`。header 明确声明 begin 保留旧内容、调用者必须重新初始化；loader 的整批 memset 满足该要求。

本次没有发现其余阻断问题。该结论对应 `code-memory-independent-0.1.6.json` 中记录的六份源文件 SHA-256；代码继续变更后应按新增 diff 重新确认，不能把本结论无条件套用到其他版本。

## 其余路径初审

| 项目 | 只读审查结论 |
| --- | --- |
| 平台范围 | 新 arena 分支由 `__OHOS__ && __aarch64__` 启用；其他平台保留既有实现。 |
| 单映射 | OHOS 的 `region[i].write` 等于 arena 对应地址，没有另建 memfd 可写别名或可执行视图。 |
| 已发布页不再写入 | 每次成功提交将 CODE/RODATA 的 `used` 向上取整到页边界。下一批从该 `used` 对应的 `next_free` 开始申请和初始化，覆盖的是尚未发布页。 |
| 对齐与容量 | region 边界按整页划分；批次起点至少页对齐，另尊重对象更高对齐；本批映射长度向上取整。原始 end 不超过整页 region 末端时，其页向上取整仍在 region 内。 |
| 清零范围 | CODE/RODATA 的清零从本批 `next_free` 开始，长度是本批页数，不从旧的字节 used 写入上一页尾部；DATA 维持原逻辑。 |
| 主包与 runtime 预算 | `snx_code_need()` 对每个测量批次的 CODE/RODATA 各增加两页，覆盖页边界调整；`pack_loader` 分别测量 runtime 与主包再相加，涵盖两次加载各自的 padding。 |
| 空批次 | 空代码/rodata 长度为零时 helper 操作为 no-op；正常空 load 不消耗 region；`snx_code_publish` 对空代码范围直接返回，不把不存在的代码页当作执行发布。 |
| 只读数据批次 | 有 RODATA、无 CODE 时仅封存 RODATA 为 R；数据不需要指令缓存同步，符号仍在封存成功之后提交。 |
| 封存顺序 | 写入代码、常量、GOT、跳板和重定位后，CODE 封 RX，RODATA 封 R，再进入原有代码发布协议。未把 mprotect 成功等同于跨线程同步成功。 |
| 地址与符号提交 | 输出地址赋值和全局符号插入位于成功封存与 `snx_code_publish()` 之后；提前失败不会发布本批新地址。 |
| 回滚与禁用 | 尝试 begin 前登记区间，失败路径清理整个区间；清理失败置 `memory_poisoned`，后续 load 在写入之前拒绝，并保留旧批次代码。初审的 begin 区间登记及映射替换问题已关闭。 |
| 私有映射与 fork | arena 初始 reserve 和原实现 DATA 页均为 MAP_PRIVATE；因此 `snx_code_loader_unshare()` 在 OHOS 返回成功、不重建 live code，符合 COW 语义。 |
| 预检与正式加载一致性 | probe 改为匿名私有 reservation，并调用与 loader 相同的 begin/seal helper；封存后仍使用 `snx_ohos_code_publish`，最后才执行返回 42 的探针。 |

## 证据边界

上述结论是源码正确性审查，不证明手机允许匿名 RX、不证明 HongMeng 信号及指令缓存行为，也不证明游戏画面或运行正确。helper 的参数检查只能验证地址、页对齐和长度；区间专属所有权及“未发布”仍必须由 loader 的生命周期保障。
