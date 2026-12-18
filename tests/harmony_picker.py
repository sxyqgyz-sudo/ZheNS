#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Execute the real picker callback/answer and key-name routing in a host harness.

The functions are extracted unchanged from main.c, with a fake SDL event queue
and recorded installer calls. This covers the lost-error and duplicate-key-name
regressions; it is not a renderer, ArkTS, device, or cryptographic validation test.
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/gui/main.c").read_text()


def block_after(marker: str) -> str:
    start = SOURCE.index(marker)
    opening = SOURCE.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        if SOURCE[end] == "{":
            depth += 1
        elif SOURCE[end] == "}":
            depth -= 1
        end += 1
    return SOURCE[start:end]


PREAMBLE = r'''
#define _POSIX_C_SOURCE 200809L
#define __OHOS__ 1
#define SDLCALL
#define SNX_TR_NOOP(x) (x)
#define snx_tr(x) (x)
#define SDL_zero(e) memset(&(e), 0, sizeof(e))
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t Uint32;
typedef struct { Uint32 type; struct { int code; void *data1, *data2; } user; } SDL_Event;
enum { GUI_LOAD_KEYS, GUI_LOAD_DROP, GUI_KEYS_SWITCH, GUI_KEYS_3DS, GUI_KEYS_NDS };
typedef struct {
    struct { int view; } menu;
    char message[1024];
    bool picking_folder;
    Uint32 picked;
    int keys_of, failures, alerts, installed, dropped;
} App;
static int checks, queued, freed, rejected;
static SDL_Event queue;
static char sdl_error[512];
static void check(bool ok, const char *why) {
    ++checks;
    if (!ok) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}
static char *SDL_strdup(const char *s) { return strdup(s); }
static void SDL_free(void *p) { if (p) ++freed; free(p); }
static const char *SDL_GetError(void) { return sdl_error; }
static bool SDL_PushEvent(SDL_Event *e) {
    if (rejected) return false;
    check(!queued, "one outstanding fake SDL event");
    queue = *e;
    queued = 1;
    return true;
}
static void keys_result(App *app, bool ok) { if (!ok) ++app->failures; }
static void say_failure(App *app, const char *text) {
    check(!strcmp(text, app->message), "the displayed error is also logged");
    ++app->alerts;
}
static const char *snx_path_leaf(const char *p) { const char *slash = strrchr(p, '/'); return slash ? slash + 1 : p; }
static char *gui_document_path(const char *p) { return strdup(p); }
static bool snx_is_file(const char *p) { return p && *p; }
static size_t snx_file_size(const char *p) { (void)p; return 64; }
#define SNX_GUI_KEYS_MAX (1 << 20)
#define NDS_BIOS7_SIZE 16384
#define NDS_BIOS7_FILE "bios7.bin"
#define SAY_PICK_UNREAD "Unreadable selection: %s"
static char *keys_read(const char *path, size_t *size) {
    (void)path; *size = 1; return strdup("x");
}
static void bios7_unread(App *app, const char *path) { (void)path; keys_result(app, false); }
static void bios7_write(App *app, const char *path, const char *data, size_t size) {
    (void)path; (void)data; (void)size; ++app->installed;
}
static void keys_write(App *app, const char *data, size_t size, int console) {
    (void)data; (void)size; app->keys_of = console; ++app->installed;
}
static void install_keys_document(App *app, const char *path) { (void)path; ++app->installed; }
'''

DROP = r'''
static void drop(App *app, const char *path, bool text) {
    (void)text;
    if (app->menu.view == GUI_LOAD_KEYS) install_keys(app, path);
    else ++app->dropped;
}
'''

TESTS = r'''
static void dispatch(App *app) {
    check(queued, "picker has supplied a result");
    SDL_Event event = queue;
    queued = 0;
    consume(app, &event);
}
int main(void) {
    App app = {.menu.view = GUI_LOAD_KEYS, .keys_of = GUI_KEYS_SWITCH, .picked = 101};
    strcpy(sdl_error, "Open URI failed: synthetic permission denied");
    folder_picked(&app.picked, NULL, -1);
    dispatch(&app);
    check(strstr(app.message, "synthetic permission denied") && !strstr(app.message, "No file"),
          "preserve provider failure across callback and GUI event");
    check(app.failures == 1 && app.alerts == 1 && !app.installed && freed == 1,
          "failed selection reports failure and frees owned error");

    const char *cancel[] = {NULL};
    folder_picked(&app.picked, cancel, -1);
    dispatch(&app);
    check(!strcmp(app.message, "No file was picked.") && app.failures == 1 && app.alerts == 1,
          "user cancellation is distinct from failure");
    const char *empty[] = {"", NULL};
    folder_picked(&app.picked, empty, -1);
    dispatch(&app);
    check(!strcmp(app.message, "No file was picked."), "empty-string cancellation is preserved");

    SDL_Event mixed = {.type = 101, .user = {.code = 1, .data1 = strdup("/private/prod.keys"),
                                             .data2 = strdup("synthetic copy failure")}};
    consume(&app, &mixed);
    check(!app.installed && app.failures == 2 && strstr(app.message, "synthetic copy failure"),
          "an error takes priority even when a path accompanies it");
    check(freed == 3, "both error event allocations are freed");

    picked_answer(&app, NULL, "", true);
    check(strstr(app.message, "no reason given"), "empty native failure has an explicit fallback");
    const char *good[] = {"prod.keys", "prod (1).keys", "prod (9999).keys"};
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        app.keys_of = GUI_KEYS_3DS;
        int installed = app.installed;
        const char *paths[] = {good[i], NULL};
        folder_picked(&app.picked, paths, -1);
        dispatch(&app);
        check(app.installed == installed + 1 && app.keys_of == GUI_KEYS_SWITCH,
              "first and repeated prod.keys imports retain their Switch purpose");
    }
    const char *bad[] = {"title.keys", "title (1).keys", "prod.keys.txt", "prod (0).keys",
                         "prod ().keys", "prod (1a).keys", "prod (1).keys.extra", "prod"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        int installed = app.installed, failures = app.failures;
        picked_answer(&app, bad[i], NULL, false);
        check(app.installed == installed && app.failures == failures + 1,
              "unknown/title key files cannot overwrite prod.keys");
    }
    picked_answer(&app, "/private/aes_keys (2).txt", NULL, false);
    check(app.keys_of == GUI_KEYS_3DS, "3DS copied keys do not overwrite Switch keys");
    app.menu.view = GUI_LOAD_DROP;
    picked_answer(&app, "/private/game.nsp", NULL, false);
    check(app.dropped == 1, "successful game selection still reaches its loader");
    app.picking_folder = true;
    picked_answer(&app, NULL, NULL, false);
    check(!strcmp(app.message, "No folder was picked."), "folder cancellation remains distinct");
    rejected = 1;
    int before = freed;
    folder_picked(&app.picked, NULL, -1);
    check(freed == before + 1 && !queued, "rejected SDL event releases its allocated error");
    const char *selected[] = {"/private/prod.keys", NULL};
    folder_picked(&app.picked, selected, -1);
    check(freed == before + 2 && !queued, "rejected SDL event releases its allocated path");
    printf("PASS: %d picker callback/error/key-copy checks (isolated real-source host harness)\n", checks);
    return 0;
}
'''

source = "\n".join([
    PREAMBLE,
    block_after("static void SDLCALL folder_picked(void* userdata, const char* const* files, int filter) {"),
    block_after("static void install_keys(App* app, const char* source) {"),
    DROP,
    block_after("static bool picked_key_copy(const char* leaf, const char* original) {"),
    block_after("static void picked(App* app, const char* uri) {"),
    block_after("static void picked_answer(App* app, const char* uri, const char* error, bool failed) {"),
    "static void consume(App *app, SDL_Event *e) {\n" +
    block_after("if (app->picked && e->type == app->picked) {") + "\n}",
    TESTS,
])
with tempfile.TemporaryDirectory(prefix="snx-picker-regression-") as temporary:
    src = Path(temporary) / "picker.c"
    binary = Path(temporary) / "picker"
    src.write_text(source)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer", str(src), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
