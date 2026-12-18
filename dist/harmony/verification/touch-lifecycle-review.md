# OHOS touch and lifecycle source review

This is a source-path review, not a real-device pass. The ArkTS compile evidence
is separate in `arkts-compile.txt`; native component compilation is recorded by
the platform and import agents. No phone input, surface recovery or audio
recovery result has been observed in this environment.

## Touch path

The pinned SDL source's
`src/video/openharmony/SDL_openharmonyevents.c` translates XComponent finger
events into `SDL_AddTouch(... SDL_TOUCH_DEVICE_DIRECT ...)`, `SDL_SendTouch` and
`SDL_SendTouchMotion`. ScarletNX `src/gui/main.c` handles finger down/motion/up
and cancellation, calls its existing pointer/layout functions, and now includes
OHOS in `SNX_TOUCH_UI` and fullscreen phone initialization.

The generated layout had a separate omission: `tools/uigen/uigen.c` selected
phone metrics and geometry only for Android/iOS, while `src/gui/ui.txt` stores
the phone row heights under `android.*`. The generator now includes `__OHOS__`
in the phone metrics and layout branches and excludes OHOS from desktop-only
items. Android-only features were not enabled indiscriminately.

The Switch runtime's `platform/backend/sdl3.c` uses the shared finger/vpad path
and now enables `overlay_set_fingers(1)` on OHOS as well. In
`src/nx/runtime/settings.txt`, `controls` defaults to `2` (Auto) on all hosts.
`src/common/utilities/vpad_sdl.c` inspects direct-touch devices and updates the
Auto state after the first finger event. No OHOS-specific change to that shared
auto-detection function was needed. SDL's upstream OHOS support still lists
Haptic/HIDAPI/Joystick as incomplete, so vibration and physical controller
support have not been claimed.

## Foreground/background path

`sdl.provideArkTSObjects` installs SDL's lifecycle methods on the UIAbility
prototype. Those methods call `SDL_OnApplicationWillEnterBackground`,
`SDL_OnApplicationDidEnterBackground` and their foreground counterparts. SDL's
`SDL_SendAppEvent` delivers these through event watchers synchronously; it does
not queue these lifecycle event types for ordinary `SDL_PollEvent` handling.

The launcher's previous lifecycle watcher covered Android only. The OHOS
adaptation now has a separate watcher that stores atomic hidden/resumed flags
and pushes a custom wake event. The launcher thread consumes those flags,
marks its drawn content stale after resume, and suppresses background drawing.
It removes the watcher before freeing App. It does not execute Android intent
or activity handling. This prevents adding cross-thread writes to the old
Android-only boolean state.

The Switch backend already uses an atomic hidden flag in its generic lifecycle
watcher. Real foreground restoration, Vulkan surface generation handling and
audio resumption still need device evidence.

## Picker cancellation and teardown

ArkTS owns its `fileIo.File` until `importFd` settles and closes it in `finally`.
The native bridge duplicates the descriptor synchronously, performs import on
async work and owns that duplicate. The picker URI is not used as a POSIX path.
If ArkTS cannot obtain a size, native `fstat` still requires a regular file and
checks its actual length and the destination's free space.

An empty selection calls `cancelPicker(requestId, '')`. Other failures send a
bounded error message: at most 120 UTF-16 units plus an ellipsis, within the
native bridge's 512-byte UTF-8 buffer. This prevents a long provider exception
from making cancellation itself fail. Stale cancellation is a native no-op.

On UIAbility destruction, SDL sends quit and termination notifications. The
launcher exits its loop, stops the native picker and cancels any active copy.
The native environment cleanup hook also aborts the thread-safe picker function.
The review found that clearing a future callback alone did not protect a
callback already captured by `import_complete`/`cancel_pending`: its userdata
points into App. The native agent fixed this with an in-flight callback counter
and condition variable. Picker shutdown now waits for captured callbacks to
return before App can be freed. Native callbacks remain outside the bridge's
mutex to avoid calling SDL while holding that mutex.

The ArkTS entry does not replace SDL's `onDestroy` after SDL installs it. A late
picker result therefore meets the native stale-request check and still reaches
the ArkTS `finally` block while its environment remains available. Forced
process termination and interrupted-file cleanup require explicit device tests;
normal callback ownership is not evidence for those termination cases.

## Log export and recovery

The ArkTS start page deliberately does not create the SDL XComponent until the
user selects "进入游戏库". SDL's traditional main-thread path exits the process
when `SDL_main` returns, including early launcher initialization failure. Waiting
on the start page lets the next process export existing logs before retrying that
native initialization. `configure` binds existing logs read-only; log rotation
starts when `SDL_main` begins, so opening the recovery page does not replace the
failed session with a blank log.

The visible export button uses `DocumentViewPicker.save`, opens the returned URI
with `WRITE_ONLY`, and calls `exportLogs(fd, diagnostic)`. Native checks the target
against its input logs before truncating it; ArkTS must not use `TRUNC` first.
The bounded diagnostic contains startup errors and public device/system text,
not device/account identifiers. The caller closes its original descriptor in
`finally`, and native owns the duplicate throughout asynchronous work.

Native import/export jobs use asynchronous environment cleanup hooks. Import is
cancelled during teardown; export finishes its bounded work, closes its own fd,
and avoids resolving/rejecting a Promise into an environment being destroyed.
Forced process termination can still interrupt a file export; a successful UI
message and the actual saved text must be checked on the device.

## Packaging path

`prepare-prebuilt.py` creates a separate project with true inputs in
`entry/libs/arm64-v8a`; only the copied module profile loses
`externalNativeOptions`. It checks ELF metadata without running the binary,
checks required exported symbols and the NAPI registration import, verifies
unversioned SONAMEs and shared SDL linkage, and records source/library hashes.
With `--sdk-native`, it verifies that every direct dependency is supplied by a
packaged application library or the actual SDK's ARM64 system-library set.

The original project remains in native source-build mode. No test library is
substituted into the package. Hvigor can strip non-loaded symbol information even
in debug HAP builds, changing whole-library hashes. Archive verification therefore
records input and packaged hashes separately, matches packaged libraries to the
actual stripped intermediates, and compares every `SHF_ALLOC` section's metadata
and content against the original input. Actual packaging results are recorded
separately; this source review does not establish device execution.

## Primary documentation

- [Pinned SDL HarmonyOS guide](https://github.com/libsdl-org/SDL/blob/b21ee37bbb6eeb37b76202403b7515e787d3a24a/docs/README-harmonyos.md)
- [Huawei file picker API](https://developer.huawei.com/consumer/en/doc/harmonyos-references/js-apis-file-picker/)
- [Huawei native library packaging example](https://developer.huawei.com/consumer/en/doc/harmonyos-guides/openmp-guideline/)
- [Huawei module configuration](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/module-configuration-file/)
- [Huawei unsigned-HAP signing and device installation](https://developer.huawei.com/consumer/cn/doc/harmonyos-guides/ide-command-line-building-app/)
