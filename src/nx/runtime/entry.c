/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The program's entry: the MCP server (--mcp) and the host driver's commands (extract, recompile) first, and anything
   else is a game to run */
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/utilities/setup.h"
#include "nx/runtime/driver/driver.h"
#include "nx/runtime/driver/mcp.h"
#include "nx/runtime/entry.h"
#include "nx/runtime/main.h"
#include "nx/runtime/options.h" /* g_ini_sections, ini_list_text */
#if defined(__OHOS__)
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/run_mark.h"
#include <pthread.h>
#include <stdatomic.h>
#endif
#ifdef SNX_WITH_GUI
#include "gui/gui.h"
#include "gui/theme.h"
#if defined(__OHOS__)
#include "gui/harmony.h"
#include "gui/harmony_frontend.h"
#include <hilog/log.h>
#define SNX_MENU_THEN_GAME 1
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IOS
#include "gui/apple.h"
#define SNX_MENU_THEN_GAME 1
#endif
#endif
#endif
#ifdef SNX_WITH_GUI
/* the game's settings as scarletnx --settings prints them, for the menu built into this program (snx_menu_settings) */
static char* runtime_settings(void) {
    size_t n = ini_list_text(g_ini_sections, g_ini_sections_count, NULL, 0);
    char* text = (char*)malloc(n + 1);
    if (text) ini_list_text(g_ini_sections, g_ini_sections_count, text, n + 1);
    return text;
}
#endif
#if defined(__OHOS__)
static _Atomic int g_ohos_sdl_main_finished = 0;
static _Atomic int g_ohos_sdl_session_active = 0;

[[noreturn]] void ohos_finish_sdl_main(int exit_code) {
    if (atomic_exchange_explicit(&g_ohos_sdl_main_finished, 1, memory_order_acq_rel) == 0) {
        int ran_session = atomic_load_explicit(&g_ohos_sdl_session_active, memory_order_acquire);
        if (ran_session) {
            snx_run_mark_end();
        }
        fprintf(stderr, "HarmonyOS launch: stage=sdl_main.finish; exit_code=%d; session=%d\n",
                exit_code, ran_session);
        fflush(NULL);
#if defined(SNX_WITH_GUI)
        char next_folder[sizeof g_exedir] = {0};
        int next_index = 0;
        if (exit_code == 0 && g_exedir[0] && g_gamename[0]) {
            size_t dlen = strlen(g_exedir);
            while (dlen > 1 && (g_exedir[dlen - 1] == '/' || g_exedir[dlen - 1] == '\\')) --dlen;
            snprintf(next_folder, sizeof next_folder, "%.*s", (int)dlen, g_exedir);
            char* next_file = snx_next_path(next_folder, g_gamename);
            if (next_file && snx_is_file(next_file)) {
                SnxNext next = {0};
                char nwhy[256] = {0};
                if (snx_next_read(next_file, &next, nwhy, sizeof nwhy) == 0) {
                    next_index = next.index;
                    fprintf(stderr, "HarmonyOS launch: stage=handover.detected; folder=%s; next_index=%d; program=%s\n",
                            next_folder, next_index, next.program);
                } else {
                    next_folder[0] = '\0';
                }
                snx_next_free(&next);
            } else {
                next_folder[0] = '\0';
            }
            free(next_file);
        }
        hf_jobs_emit_game_exited_ex(exit_code, next_folder, next_index);
        if (ran_session) {
            struct timespec ts = {0, 600000000L};
            nanosleep(&ts, NULL);
        }
#endif
        fflush(NULL);
    }
    pthread_exit(NULL);
}
[[noreturn]] void snx_ohos_finish_sdl_main(int exit_code) {
    ohos_finish_sdl_main(exit_code);
}
#define SNX_ENTRY_RETURN(code) ohos_finish_sdl_main(code)
#else
#define SNX_ENTRY_RETURN(code) return (code)
#endif

void snx_switch_menu_hooks(void) {
#ifdef SNX_WITH_GUI
    snx_menu = snx_gui_main;
    snx_menu_run_theme = gui_run_theme;
    snx_menu_settings = runtime_settings;
#endif
}
int snx_switch_main(int argc, char** argv) {
    int result;
    char why[160];
#if defined(SNX_MENU_THEN_GAME) && !defined(__OHOS__)
    gui_apple_log_start(); /* before anything prints: a phone has no console */
#endif
    /* a launcher reads our progress through pipes: lines as they end, errors at once */
    setvbuf(stdout, NULL, _IOLBF, BUFSIZ);
    setvbuf(stderr, NULL, _IONBF, 0);
#if defined(__OHOS__) && defined(SNX_WITH_GUI)
    /* Before a driver job borrows stdout/stderr for its pipe: it restores these persistent log descriptors. */
    if (gui_harmony_log_start()) {
        int error = errno;
        fprintf(stderr, "scarletnx: cannot open the application console log: %s\n", strerror(error));
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "ScarletNX", "Cannot open the application console log: %{public}s",
                     strerror(error));
        SNX_ENTRY_RETURN(1);
    }
#endif
    /* the setup's own options, for the driver and the menu, before anything reads the rest */
    argc = snx_setup_options(argc, argv, why, sizeof why);
    if (argc < 0) {
        fprintf(stderr, "scarletnx: %s\n", why);
        SNX_ENTRY_RETURN(2);
    }
    snx_switch_menu_hooks();
    if (argc > 1 && !strcmp(argv[1], "--mcp")) {
        int mcp_rc = snx_mcp(argc, argv);
        SNX_ENTRY_RETURN(mcp_rc);
    }
#if defined(SNX_WITH_GUI) && !defined(__ANDROID__) && !defined(SNX_MENU_THEN_GAME)
    if (argc > 1 && !strncmp(argv[1], "--migrate", 9) && (!argv[1][9] || argv[1][9] == '=')) {
        if (argc > 2) {
            fprintf(stderr, "scarletnx: %s takes nothing after it: %s\n", argv[1], argv[2]);
            return 2;
        }
        return snx_gui_migrate(argv[0], argv[1]);
    }
#endif
    result = snx_driver(argc, argv);
    if (result >= 0) SNX_ENTRY_RETURN(result);
#ifdef SNX_MENU_THEN_GAME
    /* Mobile apps have one process: close the menu's SDL resources before the selected game starts.
       The runtime is not reentrant: after this game ends the app session ends too. */
    if (argc <= 1) {
        char** played;
        int played_argc = 0;
#if defined(__OHOS__)
        atomic_store_explicit(&g_ohos_sdl_session_active, 1, memory_order_release);
        played = gui_harmony_played(&played_argc);
        if (played) {
            fprintf(stderr, "HarmonyOS launch: stage=frontend.direct; argc=%d\n", played_argc);
            result = snx_main(played_argc, played);
            fprintf(stderr, "HarmonyOS launch: stage=runtime.returned; result=%d\n", result);
            SNX_ENTRY_RETURN(result);
        }
        fprintf(stderr, "HarmonyOS launch: stage=menu.enter\n");
#endif
        result = snx_gui_main(argv[0]);
#if defined(__OHOS__)
        played = gui_harmony_played(&played_argc);
        fprintf(stderr, "HarmonyOS launch: stage=menu.returned; result=%d; game_selected=%d\n", result, played != NULL);
#else
        played = gui_apple_played(&played_argc);
#endif
        if (!played) SNX_ENTRY_RETURN(result);
#if defined(__OHOS__)
        fprintf(stderr, "HarmonyOS launch: stage=runtime.takeover; argc=%d\n", played_argc);
#endif
        result = snx_main(played_argc, played);
#if defined(__OHOS__)
        fprintf(stderr, "HarmonyOS launch: stage=runtime.returned; result=%d\n", result);
#endif
        SNX_ENTRY_RETURN(result);
    }
#endif
#if defined(__OHOS__)
    atomic_store_explicit(&g_ohos_sdl_session_active, 1, memory_order_release);
#endif
    result = snx_main(argc, argv);
#if defined(__OHOS__)
    fprintf(stderr, "HarmonyOS launch: stage=runtime.returned; result=%d\n", result);
#endif
    SNX_ENTRY_RETURN(result);
}
