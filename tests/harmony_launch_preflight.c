/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The real GUI hand-off/error decisions and argument owner run on the host. Publication is explicitly injected;
   this test says nothing about AArch64 instruction-cache synchronization or rendering on a phone. */
#define SNX_GUI_NO_MAIN
#include "gui/main.c"
#include "common/cpu/recompiler/loader/code_publish_ohos.h"
#include "gui/harmony_execution.h"

static unsigned preflight_checks, preflight_calls, preflight_logs;
static unsigned preflight_live_allocations;
static int preflight_result = -1, preflight_allocation = -1;
static const char* preflight_reason = "reserve-arena: executable view denied; errno=13 (Permission denied)";
static char preflight_last_log[4400];
static void* preflight_allocations[64];

static void preflight_check(bool good, const char* expression, int line) {
    ++preflight_checks;
    if (!good) {
        fprintf(stderr, "harmony_launch_preflight.c:%d: FAIL %s\n", line, expression);
        exit(90);
    }
}
#define CHECK(x) preflight_check((x) != 0, #x, __LINE__)

/* The read-only public permission query is independent of the execution outcome injected by this fixture. */
void gui_harmony_execution_log(GuiHarmonyExecutionStage stage) {
    CHECK(stage == GUI_HARMONY_EXECUTION_PREFLIGHT);
}

/* Keep the production UI's logging call observable without initializing the application's private log folder. */
void gui_log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(preflight_last_log, sizeof preflight_last_log, format, args);
    va_end(args);
    ++preflight_logs;
}
int snx_ohos_code_publish_probe(char* error, size_t size) {
    int argc = 77;
    ++preflight_calls;
    CHECK(gui_harmony_played(&argc) == NULL && argc == 0);
    snprintf(error, size, "%s", preflight_reason);
    return preflight_result;
}

void* __real_calloc(size_t count, size_t size);
char* __real_strdup(const char* string);
void __real_free(void* memory);
static bool preflight_allocation_fails(void) {
    if (preflight_allocation < 0) return false;
    if (preflight_allocation-- == 0) {
        preflight_allocation = -1;
        return true;
    }
    return false;
}
static void* preflight_track(void* memory) {
    if (!memory) return NULL;
    for (size_t i = 0; i < sizeof preflight_allocations / sizeof preflight_allocations[0]; ++i)
        if (!preflight_allocations[i]) {
            preflight_allocations[i] = memory;
            ++preflight_live_allocations;
            return memory;
        }
    abort();
}
void* __wrap_calloc(size_t count, size_t size) {
    return preflight_allocation_fails() ? NULL : preflight_track(__real_calloc(count, size));
}
char* __wrap_strdup(const char* string) {
    return preflight_allocation_fails() ? NULL : preflight_track(__real_strdup(string));
}
void __wrap_free(void* memory) {
    if (memory)
        for (size_t i = 0; i < sizeof preflight_allocations / sizeof preflight_allocations[0]; ++i)
            if (preflight_allocations[i] == memory) {
                preflight_allocations[i] = NULL;
                --preflight_live_allocations;
                break;
            }
    __real_free(memory);
}
static void preflight_ui_reset(App* app) {
    app->menu.quit = app->menu.running = app->finished = app->confirm.shown = app->log_due = false;
    app->message[0] = app->error_line[0] = 0;
}
static void preflight_not_selected(void) {
    int argc = -1;
    CHECK(gui_harmony_played(&argc) == NULL && argc == 0);
    CHECK(preflight_live_allocations == 1); /* only App: every failed attempt freed its full or partial argv */
}

int main(void) {
    App* app = calloc(1, sizeof *app);
    CHECK(app != NULL);
    app->menu.selected = GUI_SWITCH;
    app->menu.view = GUI_LOAD_GAMES;
    app->browser.selected = 3;
    char program[] = "scarletnx", game[] = "--game=/private/recompiled/title/code.snxobj", setting[] = "--vsync=1";
    const char* argv[] = {program, game, setting, NULL};
    char error[1024];
    snx_tr_languages(snx_gui_languages, snx_gui_language_count);
    CHECK(snx_gui_language_count == 2);
    snx_tr_use(1); /* the generated Simplified Chinese catalog, with the production .mo reader */

    CHECK(!gui_harmony_play(NULL, error, sizeof error));
    CHECK(strstr(error, "arguments are missing") != NULL && preflight_calls == 0);
    preflight_not_selected();

    CHECK(!play_harmony(app, argv));
    CHECK(preflight_calls == 1 && !app->menu.quit && app->log_due);
    CHECK(app->confirm.shown && app->confirm.ask == GUI_ASK_ERROR);
    CHECK(strstr(app->error_line, "无法启动游戏") != NULL);
    CHECK(strstr(app->error_line, "errno=13") != NULL);
    CHECK(strstr(app->error_line, "请导出日志以便排查") != NULL);
    CHECK(strstr(preflight_last_log, preflight_reason) != NULL);
    CHECK(app->menu.view == GUI_LOAD_GAMES && app->browser.selected == 3);
    preflight_not_selected();

    /* A repeated failure is rechecked, with the persistent status even when the already-seen box is suppressed. */
    preflight_ui_reset(app);
    unsigned logged = preflight_logs;
    CHECK(!play_harmony(app, argv));
    CHECK(preflight_calls == 2 && !app->menu.quit && app->log_due);
    CHECK(strstr(app->message, "errno=13") != NULL && !app->confirm.shown);
    CHECK(preflight_logs == logged);
    preflight_not_selected();

    preflight_reason = "publish: thread acknowledgement timed out; errno=110 (Connection timed out)";
    preflight_ui_reset(app);
    CHECK(!play_harmony(app, argv));
    CHECK(preflight_calls == 3 && !app->menu.quit && app->confirm.shown);
    CHECK(strstr(app->error_line, "publish: thread acknowledgement timed out") != NULL);
    preflight_not_selected();

    /* A compile-finished screen suppresses a modal. Restore the same message after leaving that screen. */
    preflight_reason = "publish: reserved signal is blocked on another thread";
    preflight_ui_reset(app);
    app->finished = true;
    CHECK(!play_harmony(app, argv));
    CHECK(preflight_calls == 4 && !app->menu.quit && !app->confirm.shown);
    char kept[4400];
    snprintf(kept, sizeof kept, "%s", app->message);
    app->finished = false;
    app->message[0] = 0; /* the leave_run/probe_back transition clears the old run's status */
    play_harmony_error(app, kept);
    CHECK(app->confirm.shown && app->confirm.ask == GUI_ASK_ERROR && app->log_due);
    CHECK(!strcmp(app->message, kept) && !strcmp(app->error_line, kept));
    preflight_not_selected();

    /* Failed argument allocation, including a partially copied argv, cannot consume the launch or call the probe. */
    unsigned calls = preflight_calls;
    for (int allocation = 0; allocation < 3; ++allocation) {
        preflight_ui_reset(app);
        preflight_allocation = allocation;
        CHECK(!play_harmony(app, argv));
        CHECK(!app->menu.quit && app->log_due && preflight_calls == calls);
        CHECK(strstr(app->message, "memory") != NULL);
        preflight_not_selected();
    }

    /* A failed probe with no reason is still a failure, with its status retained; a small output stays bounded. */
    preflight_reason = "";
    preflight_result = -7;
    preflight_ui_reset(app);
    CHECK(!play_harmony(app, argv));
    CHECK(strstr(app->error_line, "without a diagnostic (status -7)") != NULL);
    preflight_not_selected();
    preflight_reason = "publish: bounded-error-buffer";
    char tiny[5] = {'X', 'X', 'X', 'X', 'X'};
    CHECK(!gui_harmony_play(argv, tiny, 4));
    CHECK(tiny[3] == 0 && tiny[4] == 'X');
    preflight_not_selected();

    /* A successful retry alone commits a deep copy, and a second queued click cannot undo it or probe again. */
    preflight_result = 0;
    preflight_reason = "";
    preflight_ui_reset(app);
    calls = preflight_calls;
    CHECK(play_harmony(app, argv));
    CHECK(preflight_calls == calls + 1 && app->menu.quit && !app->confirm.shown && !app->log_due);
    int argc = 0;
    char** selected = gui_harmony_played(&argc);
    CHECK(selected && argc == 3 && selected[3] == NULL);
    CHECK(selected[0] != program && selected[1] != game && selected[2] != setting);
    CHECK(!strcmp(selected[1], game));
    program[0] = 'X';
    game[0] = 'X';
    setting[0] = 'X';
    CHECK(!strcmp(selected[0], "scarletnx"));
    CHECK(!strcmp(selected[1], "--game=/private/recompiled/title/code.snxobj"));
    CHECK(!strcmp(selected[2], "--vsync=1"));
    calls = preflight_calls;
    CHECK(!play_harmony(app, argv));
    CHECK(app->menu.quit && preflight_calls == calls && gui_harmony_played(NULL) == selected);
    CHECK(!app->confirm.shown);

    free(app);
    CHECK(preflight_live_allocations == 4); /* the accepted three arguments and their array live for this process */
    printf("PASS %u checks; %u synthetic publication probes\n", preflight_checks, preflight_calls);
    return 0;
}
