/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _POSIX_C_SOURCE 200809L
#include "harmony_launch.h"
#include "harmony_diagnostics.h"
#include "harmony_execution.h"
#include "gui/i18n.h"
#include "common/cpu/recompiler/loader/code_publish_ohos.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static _Atomic int g_ohos_legacy_session = 0;

void snx_ohos_set_legacy_session(int enabled) {
    atomic_store_explicit(&g_ohos_legacy_session, enabled ? 1 : 0, memory_order_release);
}

int snx_ohos_is_legacy_session(void) {
    return atomic_load_explicit(&g_ohos_legacy_session, memory_order_acquire) != 0;
}

/* Only the menu's application thread selects a game. There is deliberately no reset: snx_main is not reentrant. */
static struct {
    char** argv;
    int argc;
    int cpu_mode; /* 0 = recompiler, 1 = interpreter (explicit), 2 = interpreter (auto fallback) */
    bool last_vulkan_blocked;
} launch;

static double milliseconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1000000.0;
}

static void arguments_free(char** argv, int argc) {
    for (int i = 0; i < argc; ++i) free(argv[i]);
    free(argv);
}

static int argv_cpu_backend_override(const char* const* argv, int argc, int fallback) {
    int mode = fallback;
    for (int i = 1; i < argc; ++i) {
        if (!argv[i] || !strcmp(argv[i], "--")) break;
        if (!strncmp(argv[i], "--cpu_backend=", 14)) {
            mode = atoi(argv[i] + 14);
        } else if (!strncmp(argv[i], "--cpu-backend=", 14)) {
            mode = atoi(argv[i] + 14);
        }
    }
    if (mode < 0 || mode > 2) mode = 0;
    return mode;
}

static bool argv_is_headless(const char* const* argv, int argc) {
    for (int i = 1; i < argc; ++i) {
        if (!argv[i] || !strcmp(argv[i], "--")) break;
        if (!strcmp(argv[i], "--headless")) return true;
    }
    return false;
}

int gui_harmony_play_ex(const char* const* argv, int cpu_backend, char* error, size_t size) {
    int argc = 0;
    launch.last_vulkan_blocked = false;
    if (launch.argv) {
        snprintf(error, size, "%s", snx_tr("A game has already been selected for this application session."));
        return 0;
    }
    if (!argv || !argv[0]) {
        snprintf(error, size, "%s", snx_tr("The game launch arguments are missing."));
        return 0;
    }
    while (argv[argc]) ++argc;

    /* Pre-launch read-only Vulkan 1.3 (or 1.2 + full 1.3 extensions/features) admission check.
       Intercepts unsupported GPUs (such as Maleoon 916B on Vulkan 1.2.309 without 1.3 extensions)
       with a clear Chinese message before entering landscape XComponent or the legacy fatal screen. */
    if (!argv_is_headless(argv, argc)) {
        double vk_begin = milliseconds();
        char vk_why[1024] = {0};
        if (!gui_harmony_probe_vulkan_render_ready(vk_why, sizeof vk_why)) {
            double vk_end = milliseconds();
            double vk_elapsed = (vk_begin >= 0 && vk_end >= vk_begin) ? (vk_end - vk_begin) : -1;
            launch.last_vulkan_blocked = true;
            snprintf(error, size, "%s",
                     vk_why[0] ? vk_why
                               : "当前设备图形驱动未满足 ScarletNX 所需的 Vulkan 1.3（或 1.2 全套 1.3 扩展）要求，暂无法运行游戏。");
            fprintf(stderr, "HarmonyOS launch: stage=preflight.vulkan_blocked; elapsed_ms=%.3f; reason=%s\n",
                    vk_elapsed, error && size ? error : vk_why);
            return 0;
        }
    }

    int effective_backend = (cpu_backend >= 0 && cpu_backend <= 2) ? cpu_backend : 0;
    if (effective_backend == 0) effective_backend = argv_cpu_backend_override(argv, argc, 0);

    int use_interp = 0;
    int cpu_mode = 0;

    if (effective_backend == 2) {
        /* Explicit software interpreter mode: skip executable-memory preflight entirely (zero PROT_EXEC). */
        fprintf(stderr, "HarmonyOS launch: stage=preflight.skipped_interpreter; cpu_backend=2\n");
        use_interp = 1;
        cpu_mode = 1;
    } else {
        char why[1024] = {0};
        /* Public-service sampling is separate from the execution probe's elapsed time. */
        gui_harmony_execution_log(GUI_HARMONY_EXECUTION_PREFLIGHT);
        double begin = milliseconds();
        fprintf(stderr, "HarmonyOS launch: stage=preflight.begin; cpu_backend=%d\n", effective_backend);
        int result = snx_ohos_code_publish_probe(why, sizeof why);
        double end = milliseconds(), elapsed = begin >= 0 && end >= begin ? end - begin : -1;
        if (result) {
            if (effective_backend == 0) {
                /* Auto mode: seamlessly fall back to pure-C software interpreter (Shield Mode / phone without ACL). */
                fprintf(stderr,
                        "HarmonyOS launch: stage=preflight.fallback_interpreter; elapsed_ms=%.3f; status=%d; reason=%s\n",
                        elapsed, result, why[0] ? why : "unknown");
                use_interp = 1;
                cpu_mode = 2;
            } else {
                if (!why[0])
                    snprintf(why, sizeof why,
                             snx_tr("The code execution check failed without a diagnostic (status %d)."), result);
                snprintf(error, size, "%s", why);
                fprintf(stderr, "HarmonyOS launch: stage=preflight.failed; elapsed_ms=%.3f; status=%d; reason=%s\n",
                        elapsed, result, why);
                goto failed;
            }
        } else {
            fprintf(stderr, "HarmonyOS launch: stage=preflight.complete; elapsed_ms=%.3f\n", elapsed);
            use_interp = 0;
            cpu_mode = 0;
        }
    }

    int extra = use_interp ? 1 : 0;
    char** copy = calloc((size_t)(argc + extra) + 1, sizeof *copy);
    if (!copy) {
        snprintf(error, size, "%s", snx_tr("Not enough memory to prepare the game launch."));
        goto failed;
    }
    int out_n = 0;
    int inserted = 0;
    for (int i = 0; i < argc; ++i) {
        if (use_interp && !inserted && !strcmp(argv[i], "--")) {
            copy[out_n] = strdup("--cpu_backend=2");
            if (!copy[out_n]) {
                arguments_free(copy, out_n);
                snprintf(error, size, "%s", snx_tr("Not enough memory to copy the game launch arguments."));
                goto failed;
            }
            ++out_n;
            inserted = 1;
        }
        copy[out_n] = strdup(argv[i]);
        if (!copy[out_n]) {
            arguments_free(copy, out_n);
            snprintf(error, size, "%s", snx_tr("Not enough memory to copy the game launch arguments."));
            goto failed;
        }
        ++out_n;
    }
    if (use_interp && !inserted) {
        copy[out_n] = strdup("--cpu_backend=2");
        if (!copy[out_n]) {
            arguments_free(copy, out_n);
            snprintf(error, size, "%s", snx_tr("Not enough memory to copy the game launch arguments."));
            goto failed;
        }
        ++out_n;
    }

    launch.argv = copy;
    launch.argc = out_n;
    launch.cpu_mode = cpu_mode;
    if (size) error[0] = 0;
    return 1;

failed:
#if defined(SNX_GUI_VULKAN)
    gui_harmony_take_vulkan_instance(NULL, NULL, 0);
#endif
    return 0;
}

int gui_harmony_play(const char* const* argv, char* error, size_t size) {
    return gui_harmony_play_ex(argv, 0, error, size);
}

char** gui_harmony_played(int* argc) {
    if (argc) *argc = launch.argc;
    return launch.argv;
}

int gui_harmony_launched_cpu_mode(void) { return launch.cpu_mode; }

bool gui_harmony_last_play_vulkan_blocked(void) { return launch.last_vulkan_blocked; }
