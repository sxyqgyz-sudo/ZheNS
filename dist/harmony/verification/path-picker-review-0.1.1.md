# 鸿蒙 0.1.1 密钥、路径与选择器修复独立审查

审查日期：2026-11-29（北京时间）。审查者未修改功能实现，只独立阅读修复差异并执行回归检查。
本报告对应本文件末尾列出的源码 SHA256；签名、HAP 核包与真机执行由独立证据记录。

## 结论

**在本次审查范围内，未发现阻止打包的遗留代码问题。** 密钥安装与读取路径一致；
选择器失败和用户取消已分开；重复导入的 `prod.keys` 副本可以继续走安装流程，且没有因
放宽副本文件名而将 `title.keys` 自动覆盖到 `prod.keys`。

本结论属于源码审查、宿主机回归与合成数据检查，**不是鸿蒙手机上的 FilePicker、密钥安装、
游戏解密或游戏运行成功证据**。旧版将不同导入错误统一显示为“未选取文件”，截图未保留实际
错误，因此不能据此确定第一次失败发生在哪个系统调用，也不能宣称它已经被具体解决。

## 1. 密钥写入与读取路径

审查到的路径链路如下：

| 使用方 | 修复后规则 |
| --- | --- |
| ArkTS 启动 | 将 `UIAbilityContext.filesDir` 交给 native `configure()` |
| 默认数据根 | `filesDir/.scarletnx` |
| GUI 安装目标 | `device_keys_path()` → `snx_keys_dir(data)` → `data/keys/prod.keys` |
| 设置与准备检测 | `snx_keys_found(data, name)` 优先检查 `data/keys/name` |
| 容器读取 | `snx_find_keys(given, name, repo)` 没有显式参数时优先检查 `repo/keys/name` |
| 显式传入密钥 | 保留原有明确指定文件的优先级 |

`common.h` 在本构建中也会定义 `SNX_XDG`，因此 `snx_keys_dir()` 必须优先判断 `__OHOS__`。
最终代码已满足这一点。没有私有数据目录时，OHOS 安装函数返回空目标，不回退到系统公共
HOME 作为安装目的地。其余平台的原有路径逻辑保留。

`configure()` 在 SDL 应用线程启动前，将进程 HOME 设为系统提供的应用私有 filesDir，
以约束遗留读取与缓存回退。Switch 主安装路径不依赖该环境变量，仍明确使用 `data/keys`。

## 2. 初次运行目录

新增 `gui_harmony_prepare_storage()` 仅初始化默认私有根下的 `dumps`、`recompiled`、`keys`。
通过 `mkdirat()` 与 `openat(O_DIRECTORY | O_NOFOLLOW)` 检查现有目录；不清空已有密钥、
原始游戏副本、运行产物或上一会话日志。首次打开游戏列表前已有默认 `recompiled`，消除
“尚未创建默认目录”造成的 ENOENT。

审查期间发现过带末尾斜杠的 context 路径仍用原字符串 `open()` 的边界；最终代码已先去掉
末尾斜杠，再以规范化字符串进行 `O_NOFOLLOW` 打开。对应回归包括指向目录的符号链接后
追加斜杠，已执行并通过。该初始化不自动创建用户另行配置的外部游戏库路径。

## 3. 失败事件与取消

旧路径中 `folder_picked()` 已将错误放入 SDL 事件的 `code/data2`，但 `event_take()` 只传递
`data1`，造成任意失败被显示为“未选取文件”。最终代码将三者传给 `picked_answer()`：

- `failed=true`：显示具体原因；空原因时显示明确的回退文本；记录失败并呈现错误提示。
- `failed=false`、无路径：保留用户取消语义，不伪造成安装失败。
- 同时有错误与路径：错误优先，不进入安装。
- 正常路径：进入原有导入后处理。

SDL 拒绝排入回调事件时，会释放为该事件分配的路径和错误字符串。此检查验证内存所有权，
不等同于设备上事件队列必定成功的保证。

## 4. 重复导入与密钥类型隔离

native 文件复制器保留已有中转副本，重复名称可能变成 `prod (1).keys`。最终 OHOS 路由仅
认可原始已知文件名，或在扩展名前带“空格 + 括号内正整数”的同类副本名：

- `prod.keys`、`prod (1).keys`、`prod (9999).keys` → Switch prod.keys 安装流程。
- `aes_keys.txt`、`aes_keys (2).txt` → 3DS 对应流程。
- `title.keys`、`title (1).keys`、`prod.keys.txt` 和错误副本名不被当作 Switch prod.keys。

成功路由后仍调用既有内容读取与校验。回归中的 installer 录制器只证明路由与调用次数，
不证明任何真实密钥可解密游戏。独立的路径回归执行了真实文件写入和读取函数。

当前手机“安装密钥”页面仍没有独立的 `title.keys` 导入入口；不能引导用户将它改名成
`prod.keys`。对按规则误命名的内容，本修复不提供密码学上识别所有密钥类型的保证。

## 5. 日志与界面诊断

ArkTS 保存最近一次文件选择阶段、公开错误码/错误信息和应用版本；导出日志头包含最近
一次导入诊断。复制成功的文字明确说明“已交给启动器处理”，没有将复制完成称为安装完成。
最终 `keys_result()` 另将真实安装成功或失败结果写入持久会话 stderr 并 flush；仅记录文件
用途名和已有状态/错误文字，不打印密钥字节。

最后一次 ArkTS 状态属于进程内状态，重启后会重新初始化；上次 native 会话日志的恢复机制
继续保留。因此应在错误后尽快导出，异常退出则重新打开后先导出，再进入游戏库。

## 6. 审查者亲自执行的检查

| 检查 | 执行结果 | 证据边界 |
| --- | --- | --- |
| OHOS 路径与安装 | 33 项通过，退出码 0 | 执行真实 setup/container/base/file_replace 函数，合成文本 |
| 桌面路径兼容 | 31 项通过，退出码 0 | 原有桌面 HOME 和数据目录优先级回归 |
| picker 回调与路由 | 38 项通过，退出码 0 | 从最终 main.c 提取未改写函数及事件分支，SDL 队列和 installer 使用录制 harness |
| 私有目录初始化 | 46 项通过，退出码 0 | 编译并执行真实 harmony_storage.c，合成文件和冲突目录 |

路径测试的源码、编译命令和输入哈希见 `keys-paths-0.1.1.txt`。
审查者重新运行了该记录对应的两个测试二进制。

picker 独立复验命令：

```bash
ASAN_OPTIONS=detect_leaks=0 CC=cc python3 tests/harmony_picker.py
```

storage 独立复验使用 Debian GCC 14.2.0，将下列文件编译到临时目录后执行：

```bash
cc -std=c11 -O1 -Wall -Wextra -Werror   -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc   tests/harmony_storage.c src/gui/harmony_storage.c -o <temporary>/storage-test
ASAN_OPTIONS=detect_leaks=0 <temporary>/storage-test
```

两个检查的 AddressSanitizer 与 UndefinedBehaviorSanitizer 均未报错。容器环境没有启用
LeakSanitizer，因此不将本结果描述为完整内存泄漏检查。首次尝试以下载的 Clang 19 配方
构建这两个宿主机 sanitizer 检查时，链接器报告该工具包没有 x86_64 ASan runtime；随后
使用已安装的 Debian GCC 14.2.0 编译并成功执行，未因此修改被测源码。

新增 `tests/gui_sdl.c` 也含真实 GUI 错误/取消回归用例；本独立审查没有声称运行了整套 SDL
GUI 渲染测试。完整 OHOS 编译、ArkTS 编译和最终 HAP 检查以本次交付的其它记录为准。

## 7. 剩余验证边界

1. 需用同包名、同签名的更新包在用户设备上重新尝试选择 prod.keys，确认真实文件提供方返回。
2. 若仍失败，新版应展示和导出实际错误。不能根据旧截图猜测是 `fileIo.open`、`fstatvfs`、
   `linkat`、`fsync` 或其它具体操作；本次未凭猜测绕过这些检查。
3. 需确认界面“安装到”位于 `filesDir/.scarletnx/keys/prod.keys`，并在重新打开密钥页后显示
   已安装；随后才验证解包和游戏运行。
4. 外部文件夹授权、其它设备的文件提供方行为、签名安装和游戏兼容性未在本报告中验收。

## 审查源码快照

审查时 HEAD：`593b8e9b455f2313d60df452cba010b228cbf8b3`。本次修复尚在工作区，以下内容哈希标识实际审查的版本；
最终提交可能另外加入说明和构建记录。

| 文件 | SHA256 |
| --- | --- |
| `src/common/utilities/setup.c` | `605f1ca5c7ec74538ca83ef812ca3ac2f24a0de3a8bc775d8b69eefce0c4e04d` |
| `src/nx/runtime/driver/container.c` | `23fda5c0d7793de8571f09d4672362a27d7ae3ca5c3128d355ebd31ab09fc254` |
| `src/gui/harmony.c` | `d371f34f37ce44b3e4d2c65c3e05aa3a692f22207be88de3374a49390b27a18c` |
| `src/gui/harmony_storage.c` | `2922ef84eed50e68c141f1875c917021e5f9b034ba25559519022a726858d82f` |
| `src/gui/main.c` | `85776e420acc207a3c8d6ce5cfa1b571b3f99b6d59f31e238e5bf185f8c8b004` |
| `dist/harmony/entry/src/main/ets/entryability/EntryAbility.ets` | `8e76e5f11cd3b09337e2cc931661f5a04b92b0727c24730c7de57077ecb1deda` |
| `dist/harmony/entry/src/main/ets/pages/Index.ets` | `0c6ace15ec76848305bb36829f1f1427f5ae26d17fe8e6e0755f74efafebb51b` |
| `tests/harmony_keys.c` | `db3bde8d86268bcb95cc8c36a1b762bbbc438e193635543ac0ae8a39465dd86a` |
| `tests/harmony_storage.c` | `c05a21b1b8ad9ec08e3fb7fadd08321d0851ccc055150eecf926f3161e276166` |
| `tests/harmony_picker.py` | `3f0f9618ef414db030a7f14ed906b6a9e92db3c01d950a1ec6c206745ea0e8bd` |
