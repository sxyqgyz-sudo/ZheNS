# 本轮验证记录

主结论和手机操作见 ../../LAUNCH_FAILURE_0.1.9_ZH.md。

- host-regression.json：本轮48场景、1139检查结果和准确源码哈希。
- zero-sender-before.json 与 code_publish_ohos.before.c：同一harness对原版的负向对照。
- abi-*：旧真实库与新目标对象的机器码审查；单元编译不是完整HAP验证。
- native-build/：真实完整native编译、工具来源和依赖/许可证核验。
- final-comparison.json：官方打包器结果、全部输出payload哈希与输入逐字节核对。
- final-hap-independent-review.json：独立直接读取最终HAP的108项核对。
- fix.patch：当前production变更和定向回归，可用于对照0.1.8源码。

宿主回归在完整源码目录运行：

```sh
python3 tests/harmony_publish_rendezvous.py --out /tmp/scarletnx-rendezvous-test --cc clang-19
```

负向对照使用上述baseline C文件作为publisher编译单元，其他测试文件保持相同，
运行proc_zero_pid场景；预期1个检查失败并出现sender/zero PID/ACK0。
绝对路径、工具恢复脚本和编译命令记录的是本次Linux构建环境；换机器时需调整实际SDK和编译器路径。
此目录不含SDK本体、游戏、密钥、签名Profile或设备证书。

诊断计数handler_zero_sender_seen表示观察到的零sender，可能包括后来被其他校验拒绝的信号；
它不是ACK或完整同步证明。主机测试、目标编译、打包检查均没有被表述为手机游戏已运行。
