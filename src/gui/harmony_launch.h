/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_LAUNCH_H
#define SNX_GUI_HARMONY_LAUNCH_H
#include <stdbool.h>
#include <stddef.h>

/* Check Vulkan 1.3 rendering admission and code execution before committing the one-way
   hand-off from the menu. Every attempt probes again; a failure leaves no selected arguments
   and may be retried while the menu and log export remain available.
   cpu_backend: 0 = Auto (probe and auto-fallback to software interpreter on failure),
                1 = Force Recompiler (AOT+JIT, fail if probe fails),
                2 = Force Software interpreter (skip probe, zero PROT_EXEC).
   1 on success, 0 with a reason in error. The successful argument copy lives until the process ends. */
int gui_harmony_play_ex(const char* const* argv, int cpu_backend, char* error, size_t size);
int gui_harmony_play(const char* const* argv, char* error, size_t size);
char** gui_harmony_played(int* argc);
/* 0 = Recompiler (AOT+JIT), 1 = Software interpreter (explicit), 2 = Software interpreter (auto fallback). */
int gui_harmony_launched_cpu_mode(void);
/* True when the most recent failed gui_harmony_play_ex() call was blocked by the Vulkan 1.3 admission gate. */
bool gui_harmony_last_play_vulkan_blocked(void);

/* Session-level legacy YoRHa pixel UI gate: 0 during all modern HarmonyOS game sessions,
   1 ONLY when explicitly unlocked via the 7-tap developer Easter egg (prepareLegacyUi). */
void snx_ohos_set_legacy_session(int enabled);
int snx_ohos_is_legacy_session(void);
#endif
