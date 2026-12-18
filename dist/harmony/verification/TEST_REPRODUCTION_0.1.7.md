# 0.1.7 定向验证说明

在解包后的完整源码根目录，使用 x86-64 Linux 宿主和 C 编译器运行。默认启用 ASan/UBSan，不启用 LSan。
这不会模拟真实 HongMeng 内核或执行 ARM64 指令；目标设备结论需要真实手机日志。

```sh
python3 tests/harmony_proc_identity.py --out /tmp/snx-proc-identity --baseline-source dist/harmony/verification/baselines-0.1.7/baseline_code_publish_ohos_0.1.6.c
python3 tests/harmony_publish_rendezvous.py --out /tmp/snx-rendezvous
python3 tests/harmony_file_abi.py --out /tmp/snx-file-abi --sdk /absolute/path/to/openharmony/native --baseline-source dist/harmony/verification/baselines-0.1.7/baseline_code_publish_ohos.c
```

最后一项需要真实 ARM64 OHOS native SDK。两个负向 baseline runner 都已使用 `--baseline-source` 实际通过，
所以纯源码归档不需要额外的历史 Git 提交。基线文件分别来自 0.1.6/ba3ecf3 与 0.1.4/56448ab，摘要记录在结果 JSON。

身份定向 18 场景属于完整 42 场景套件的一部分；不能把重复运行相加当成独立缺陷数量。
生产代码提交是 `f5f2da5268ce1ac9228bd891123eb23481cdf3d3`，之后的文档归档提交不改变已构建的二进制。
