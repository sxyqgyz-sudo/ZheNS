# 0.1.6 定向验证说明

这些脚本运行于 x86-64 Linux 宿主，使用 ASan/UBSan；不会代替 HarmonyOS 手机运行。
在源码根目录执行：

```sh
python3 tests/harmony_code_memory.py --out /tmp/snx-code-memory --baseline-source dist/harmony/verification/baselines-0.1.6/legacy_code_loader.c
python3 tests/harmony_publish_rendezvous.py --out /tmp/snx-rendezvous
```

`harmony_file_abi.py --out ... --sdk /absolute/path/to/openharmony/native` 另外需要真实 ARM64 OHOS SDK，以及带 `56448ab` 提交的本项目 Git 历史。纯 `git archive` 不包含历史，不能直接通过其负向基线提取步骤。该轮实际基线源码另附 `baselines-0.1.6/baseline_code_publish_ohos.c`，摘要和完整输出见 `file-abi-0.1.6.json`；不把缺少历史时的失败解释为手机结果。

本轮没有重新运行未改动的 GUI / native-pack 历史测试。实际 HAP 内 native commit 为 `ba3ecf382a0f25b5852961f489457f424bfb4867`，之后的文档归档提交不改变这份二进制。
