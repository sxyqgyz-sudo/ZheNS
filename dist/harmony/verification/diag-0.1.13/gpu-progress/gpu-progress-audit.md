# 0.1.13 GPU capture audit and progress diagnostics

## Input and scope

- Audited log: `upload/ScarletNX-20261203T002540.txt?source=broker`.
- SHA256: `550b77f52d146ad416efc5a5bbaf143329726eba631ddd7f566c4dc8e1b1cff2`.
- Size: 11,262,571 bytes; 130,312 lines.
- Source baseline: `165cb8e24dfd937e466fd78eda81ee56b207ff13` (0.1.12-diag).
- Current game PID: 39192. Export PID: 40346. Historical crash PID: 56661.
- These changes add evidence collection; no confirmed synchronization/rendering defect was established by this log.

## Confirmed findings

1. Current runtime records 151 GPU diagnostic call beginnings and 151 completions, all with `result=0`; no unmatched beginning remains.
2. Current retained capture slots contain sequences 88–151: 28 graphics pipeline creations and 36 shader module creations. All 64 have complete inputs and successful driver return records.
3. Extraction found 197 SPIR-V blobs / 63 unique modules across current and historical sessions, with zero extraction errors or incomplete markers. Current PID 39192 accounts for 92 blobs / 42 unique modules.
4. All 42 current unique modules pass `spirv-val --target-env vulkan1.3`. None contains `MaximallyReconvergesKHR`; 19 contain `OpGroupNonUniformUMin`. This is offline validation, not driver replay or proof of shader behavior on the phone.
5. FS `8cd5f52d490fec6e` is explicitly retranslated with the dispatch-loop fallback at 27.76s. Sequence 70 begins at 27.86s and returns successfully at 27.94s. The retained slot was later overwritten by sequence 134, so the exact current SPIR-V blob and capture note of sequence 70 cannot be recovered. Do not claim a retained binary-to-shader mapping for this call.
6. The current log contains no new `libbishenggpucompiler` SIGSEGV, explicit fatal exit, or `VK_ERROR_DEVICE_LOST`; it ends at 35.06s with ordinary HID IPC. Historical 0.1.10 crash evidence is not evidence of the current exit cause.
7. The frame counter progresses from 2 shown at 21.29s to 58 at 26.30s and 59 at 31.31s. A counter increment does not prove the displayed pixels were correct.
8. BC completion was last explicitly reported through submission 5 at 21.97s, while later BC commands were recorded in submissions 124–243. At 32.21s the bounded BC diagnostic queue reports overflow at submission 188. Its capacity is **64 distinct submission buckets**. Overflow changes diagnostic counts to unknown; it does not block conversion dispatch or rendering.
9. BC completion accounting advances in `cmd.c:land_through()`, after host retirement callbacks, rather than directly at every GPU signal. Texture splitting/background submissions can use `land=0`; the current log cannot distinguish delayed host retirement from delayed GPU work. No synchronization fix is justified solely by the BC overflow text.

## Changes

- `src/nx/gpu/vk/progress_diagnostics.h`: bounded coherent atomic snapshots for host calls and cached graphics timeline observations. Multiple timeline observers use a try-only writer guard; readers make at most three attempts. No waiting for a diagnostic writer.
- `src/nx/gpu/vk/cmd.c`: exposes `vk_diag_progress_log(void)` after Vulkan command initialization. Reads only cached observations/atomic counters; makes no new Vulkan query and takes no renderer or queue lock. Records existing semaphore reads, completed host retirement, and active graphics wait count.
- `src/nx/gpu/vk/record.c`: records submission and presentation phases, operation counts, driver results/durations, last-return identifiers, recorder backlog and current packet. Immediate begin/return text covers the first eight calls, calls taking at least 50ms, and non-success results; periodic snapshots retain later blocked operations.
- `src/nx/gpu/vk/vk.h`: OHOS-only hooks. Root integration calls the hook once per second through the optional renderer callback.
- `tests/vk_progress_diagnostics.c` and its CMake target: 23 focused checks, including concurrent snapshots, absent observations, impossible successful counter values, host-signaled failure, nonblocking transitions, and saturating backlog.

Trust rules are explicit: `timeline_observed` is an aged observation, not a new sample made by the frontend. A successful but implausible counter is untrusted. Any failed graphics submission permanently invalidates completion trust before the fallback host signal can occur; a later host signal must not be interpreted as GPU completion of earlier commands. The driver phase begins after the begin-log write, with an explicit `logging-call-begin` phase beforehand. Ordinary logging I/O can still block; the hook is not advertised as universally lock-free.

No Vulkan wait timeout, queue synchronization rule, shader fallback, game format, or renderer behavior was changed by this patch.

## Verification

Host check, from the repository root:

```sh
cc -std=c2x -Wall -Wextra -Werror -pthread -Isrc \
  tests/vk_progress_diagnostics.c -o /tmp/test-vk-progress-diagnostics
/tmp/test-vk-progress-diagnostics
```

Result: **23 checks, 0 failures**. Final host log: `verification013/vk-progress-test.log`.

Cross checks reused the exact `cmd.c` and `record.c` entries from `build-harmony/compile_commands.json`, removed `-o <object>` and `-c`, and appended `-fsyntax-only`. Both passed with the actual OHOS compiler, target, SDK, include paths, and production warning flags. Final log: `verification013/vk-progress-ohos-syntax.log`. `git diff --check` passed for all owned files. Full link/HAP packaging and phone validation remain root-owned steps.

Independent read-only review by the shader audit agent found the begin-log phase attribution issue; it was corrected and re-reviewed with no additional actionable issue.

## Scratch evidence, excluded from source/release payloads

- `verification013/gpu-audit/current-capture-report.json`: current/historical split and actual call completion counts.
- `verification013/gpu-audit/current-spirv-validation.json`: all 42 current validation results and execution-mode/dispatch-operation observations.
- `verification013/gpu-audit/runtime-current.txt`: isolated current runtime log section.
- `verification013/captured/index.json`: extractor index.

Actual commercial shader `.spv` binaries/disassemblies remain scratch analysis inputs only. Do not commit or package them as test fixtures or release contents.
