# 0.1.4 启动预检二次审查与对象包集成回归

## 结果

本次独立运行的 `tests/harmony_native_pack.py` 通过 **69 项检查**。5 种对象 fixture 的编译、测试程序构建与执行全部退出码为 0。ASan 和 UBSan 未报告运行时问题。

GUI 生产差异二次审查未发现阻断发布的问题。此前专用 GUI 回归的 75 项检查见相邻 `launch-preflight/report.json`；本次主要复核调用顺序及错误消息生命周期，并重新运行现有对象包集成测试。

## GUI 审查

1. **预检失败保持界面。** `gui_harmony_play` 失败时不修改保存的 argv；`play_harmony` 根据已提交 argv 设置 `menu.quit`。没有提交过参数时失败保持菜单打开。第二次点击发生于首次成功之后时，不会撤销已经接受的一次性交接。正常用户退出或系统生命周期事件仍由原有路径处理。
2. **参数所有权明确。** probe 前逐一深拷贝参数；数组分配失败、部分字符串复制失败和 probe 失败均回收临时所有权。只有成功才保存参数，生命周期持续至进程结束。`play` 释放本地设置、路径和临时数组以及后续 GUI cleanup 不会造成运行参数悬空。
3. **自动播放错误不会被完成提示覆盖。** 普通编译队列先写入编译结果，再调用 `job_play` / `launch`。probe 自动播放在 `finished` 状态下先取得错误，随后跨 `leave_run` / `probe_back` 保存并恢复消息，再调用正常错误弹框逻辑。相同错误的重复弹框仍按既有去重规则处理，状态文本和原生日志保留。
4. **失败不触发成功后的文件操作。** OHOS 的程序选择阶段保留旧 `.next` 文件；仅成功提交后执行原有旧交接文件清理和 `run_keep`。游戏文件和编译缓存没有增加失败时清理操作。
5. **没有 runtime 重入。** 未修改 `snx_main` 的入口、fatal 或信号处理流程；预检之后才退出 GUI。预检无法保证后续完整游戏、图形或驱动初始化一定成功，这些错误仍由实际运行阶段报告。

## 测试命令

```bash
python3 tests/harmony_native_pack.py \
  --cc /workspace/scratch/2bcebaed64a4/tooling/clang19/usr/lib/llvm-19/bin/clang \
  --harness-cc cc \
  --generated-dir build-harmony \
  --out /workspace/scratch/2bcebaed64a4/verification/native-pack-0.1.4-independent
```

## 证据及边界

- `results.json` 保存全部真实命令、退出码和输出。
- `summary.json` 保存结论、哈希、审查内容和限制。
- `build-output.txt` 保留编译器输出；已有的格式检查与 Clang pragma 警告没有被隐藏。
- `run.txt` 保留完整执行输出和 69 项通过结果。
- 此测试实际执行宿主机器上的 main、A32 描述符和 NRO 对象包，覆盖 imports、arena 保留及错误输入拒绝。A32 表示访客模块类型；本次 fixture 本机机器码是 x86_64。
- 测试期间父任务并行修改了 `code_publish_ohos.c`。该文件不在本次 x86_64 harness 的编译或执行路径；已编译的 loader 和已审查 GUI 源文件哈希未变化。此结果不能替代 ARM64 rendezvous 验证。
- 没有鸿蒙手机、ArkTS 窗口或 GPU 真机执行。LeakSanitizer 因宿主跟踪子进程的限制关闭，ASan/UBSan 启用；原测试另观察 loader free。
