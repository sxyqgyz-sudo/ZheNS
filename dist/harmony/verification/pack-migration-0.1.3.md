# HarmonyOS 0.1.3 旧编译产物迁移回归

本回归在 Linux 主机上定义 `__OHOS__`，实际执行生产代码中的文件发现、就绪判定与驱动准备路径。测试采用应用的标准目录布局：`recompiled/<name>/<name>_code.so` 和 `<name>_code.snxobj`。它用于验证升级后能从已经导入的源文件重新生成新格式，并保留现有用户数据。

## 执行方法

在已配置过 `build-harmony` 的源码目录执行：

```sh
python3 tests/harmony_pack_migration.py --jobs 4
```

脚本使用配置目录生成的头文件、缓存的 SDL/libdeflate 头文件，以及主机 C 编译器和 libdeflate。它通过函数/数据分段与链接器垃圾收集，只保留本次需要的生产路径，全部编译命令、输入文件 SHA-256、退出码和测试边界写入相邻 JSON。测试运行采用 AddressSanitizer 与 UndefinedBehaviorSanitizer；关闭 LeakSanitizer，因此不声称完成泄漏检查。

## 已执行的验证

- 旧 `.so` 即使持有当前 ABI 的 `.abi` 文件，GUI `made_here` 仍拒绝将它视为新格式已就绪；旧游戏仍能在列表中被发现。
- 已记录的源 dump 存在时，真实驱动选择该文件进行准备，无需再次导入。测试记录并检查外部编译调用的源路径和输出目录。
- 旧 `.so` 与新 `.snxobj` 同时存在时，父 `recompiled` 目录只列出一个游戏并优先选择新产物。就绪路径也指向新产物。
- 新产物与匹配的 ABI/mods 标记存在时，旧入口路径和新入口路径都不会重复调用编译器；新产物标记过期时会重新编译。
- 编译器返回成功却没有新产物时，驱动明确返回失败；编译器返回错误码时，驱动保留错误码。
- 源 dump 丢失且没有可用 ExeFS 时，驱动在调用编译器前返回可解释错误。测试逐字节核对旧 `.so`、密钥哨兵、存档哨兵、`.ini` 与 `.abi` 均保留，游戏仍在列表中。
- 已保留的 `main.nro` 可以作为驱动准备输入，即使原 dump 已不存在；源文件、密钥哨兵与存档哨兵仍保留。

`made_here`、`program_base`、`prepared_game` 和 `play_dump_at` 均通过 source-include shim 调用实际源函数；browser、路径、INI、mods、标记以及 NPDM/ExeFS 辅助函数也使用实际生产代码。未以文本搜索替代运行验证。

## 注入范围与限制

外部 `snx_run_stage` 编译阶段是显式替身：只接受 `Recompilation`，核对参数，然后生成“合成 pack 标记文件”及 ABI 标记，或返回错误，或模拟成功但缺少产物。总计 5 次替身编译调用。测试没有执行真正的重编译器，也没有把该标记文件交给运行时。

另外仅注入翻译恒等函数，以及将 `SNX_ABI` 传入真实 `snx_game_stamp_for` 的 ABI 适配函数。`snx_extract_title` 和 `snx_extract_icon` 被设置为一旦调用就立即使测试失败；所有检查中都未触发。NPDM 和 ExeFS 判定没有使用替身。

驱动在已有的 `PLAY_PREPARE` 边界结束；这份证据不覆盖完整 GUI 点击流程、真实游戏解包/编译、pack 内容校验、JIT 发布、图形渲染或手机运行。pack 加载和 JIT 发布另有专项测试。升级后的实际游戏启动仍需真机日志确认。

最终运行结果与断言数量见 `pack-migration-summary-0.1.3.json` 和 `pack-migration-tests-0.1.3.txt`。独立审查者另外复跑了首轮二进制，证据在 `pack-migration-independent-0.1.3.json`，其中明确区分“复跑”与“独立重新编译”。所有输入均为合成夹具，不含真实密钥、游戏内容或用户原始日志。
