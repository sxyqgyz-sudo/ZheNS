# 0.1.14 验证范围

这次修改覆盖鸿蒙内存兼容路径、回退缓存一致性、系统崩溃报告导出和线程快照归属。
不包含商业游戏内容、密钥或用户日志；实际游戏输入仅用于本地离线分析。

关键复现入口：

- `tests/harmony_memory_no_fault.c`：执行实际平台实现的鸿蒙分支，检查页面仍可读写、扫描返回
  不支持、强制保护模式也不启用陷阱，以及真实保护异常仍交给原有处理器。
- `tests/vk_buffer_owned.c` 的鸿蒙目标：检查稳定缓存中的 CPU 修改；具体目标见 `tests/CMakeLists.txt`。
- `tests/harmony_texture_coherence.py`：完整内容检查跨命令流轮次及呈现的行为。
- `tests/harmony_rt_release.py`：分块布局目标在无陷阱释放路径进入现有发布／读回流程。
- `tests/bc_progress.c`：失败提交后的主机信号不能证明此前未确认的 GPU 工作已完成。
- `tests/harmony_system_events.py`：合成事件、超长参数和系统报告样本，不依赖手机。
- `tests/harmony_log.c`：导出与重新开始运行时的日志归属。

主机测试不能验证鸿蒙内核和 Maleoon 驱动行为。交付中的 `native-build` 记录实际 OHOS ARM64
编译、官方 HAP 打包、载入段一致性、动态符号、依赖和最终文件校验；`phone_execution=false`。
原有生成代码接口未修改，不要求重新编译手机已有游戏。

本轮两份手机日志能够确认 guest 线程访问异常和系统 `CppCrash`，尚缺原始寄存器与页映射，
不能确认具体游戏指令。动态纹理句柄的翻译缺口也仍存在，需要后续单独实现并验证。

平台依据：

- [Huawei C/C++ 崩溃说明](https://developer.huawei.com/consumer/en/doc/harmonyos-guides/cppcrash-guidelines/)
- [HiAppEvent 崩溃事件](https://developer.huawei.com/consumer/cn/doc/harmonyos-guides/hiappevent-watcher-crash-events/)
- [OpenHarmony 信号链源码](https://github.com/openharmony/third_party_musl/blob/07fa503bf652dcaad71e88c9c2bcb93bdc56efc2/src/sigchain/linux/sigchain.c)

OpenHarmony 源码用于解释处理顺序，不等同于手机商业系统的逐字源码；新包仍需本机回测。
