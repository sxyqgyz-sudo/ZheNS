/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Run OHOS discovery/readiness/migration decisions on host fixtures. This does NOT execute game code: the
   external Recompilation stage is an explicit synthetic boundary that creates (or withholds) a marker pack.
   Filesystem/path/stamp/source selection and the driver/GUI decisions are production code. */
#define _POSIX_C_SOURCE 200809L
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/mods.h"
#include "common/cpu/aarch64/cpu.h"
#include "gui/browser.h"
#include "nx/loader/loader.h"
#include "nx/runtime/driver/extract.h"
#include "nx/runtime/driver/recompile.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool harmony_test_made_here(const char* program);
char* harmony_test_program_base(const char* program);
int harmony_test_prepared(const char* input, char** folder, char** name);
int harmony_test_prepare(const char* input, const char* root);

static unsigned checks, stages;
static int compiler_mode;
static char expected_source[SNX_PATH_SIZE], expected_games[SNX_PATH_SIZE], compiled_base[SNX_PATH_SIZE];
static void check(bool good, const char* expression, int line) {
    ++checks;
    if (!good) {
        fprintf(stderr, "harmony_pack_migration.c:%d: FAIL %s\n", line, expression);
        exit(90);
    }
}
#define CHECK(x) check((x) != 0, #x, __LINE__)
static void put(const char* path, const char* text) { CHECK(!snx_write_file(path, text, strlen(text))); }
static void same(const char* path, const char* text) {
    size_t n = 0;
    unsigned char* found = snx_read_file(path, &n);
    CHECK(found && n == strlen(text) && !memcmp(found, text, n));
    free(found);
}
static void stamp(const char* base) {
    char *mods = snx_game_mods_stamp(base), *text = snx_game_stamp_for(SNX_ABI, mods);
    char* path = snx_format("%s.abi", base);
    put(path, text);
    free(path);
    free(text);
    free(mods);
}
static void source_record(const char* folder, const char* name, const char* source) {
    CHECK(!snx_record_source(folder, name, source));
}
/* The production ABI formatter is used. The recompiler entry point itself is deliberately not linked. */
char* snx_game_stamp(const char* mods) { return snx_game_stamp_for(SNX_ABI, mods); }
/* Translation is irrelevant to discovery; keep the production strings. */
const char* snx_tr(const char* text) { return text; }
/* No source extraction is part of migration discovery/preparation here. These retained, untaken driver branches
   must fail the test if reached; they do not fabricate metadata or claim extraction coverage. */
int snx_extract_title(const char* dump, const SnxPaths* paths, SnxU64* title, SnxU64* game, SnxU64* version,
                      int* programs) {
    (void)dump; (void)paths; (void)title; (void)game; (void)version; (void)programs;
    fputs("unexpected external extraction/title call\n", stderr);
    exit(91);
}
int snx_extract_icon(const char* dump, const SnxPaths* paths, const char* out) {
    (void)dump; (void)paths; (void)out;
    fputs("unexpected external extraction/icon call\n", stderr);
    exit(91);
}
/* The only permitted stage is the external compiler. A synthesized pack is not claimed to be executable. */
int snx_run_stage(const char* const* argv, const char* cwd, const char* stage) {
    size_t i;
    CHECK(!cwd && !strcmp(stage, "Recompilation"));
    CHECK(!strcmp(argv[0], "synthetic-scarletnx-driver"));
    CHECK(!strcmp(argv[5], "-r") && !strcmp(argv[6], "--outdir") && !strcmp(argv[7], expected_games));
    for (i = 8; argv[i] && strcmp(argv[i], "--"); ++i) {}
    CHECK(argv[i] && argv[i + 1] && !strcmp(argv[i + 1], expected_source));
    CHECK(snx_is_file(expected_source) || snx_is_dir(expected_source));
    ++stages;
    if (compiler_mode == 2) return 7;
    if (compiler_mode == 1) return 0; /* reports success but withholds the required new pack */
    char* pack = snx_format("%s_code.snxobj", compiled_base);
    put(pack, "synthetic pack marker\n");
    stamp(compiled_base);
    free(pack);
    return 0;
}

static void listed(const char* directory, const char* expected) {
    GuiGames games = {0};
    char error[512];
    CHECK(gui_games_add(&games, directory, GUI_GAMES_RUN, error, sizeof error));
    CHECK(!error[0]);
    CHECK(games.count == 1);
    CHECK(!strcmp(games.paths[0], expected));
    gui_games_free(&games);
}
static void recognized(const char* input, const char* folder, const char* name) {
    char *got_folder = NULL, *got_name = NULL;
    CHECK(harmony_test_prepared(input, &got_folder, &got_name));
    CHECK(got_folder && !strcmp(got_folder, folder));
    CHECK(got_name && !strcmp(got_name, name));
    free(got_name);
    free(got_folder);
}
int main(void) {
    char root[] = "/tmp/scarletnx-pack-migration-XXXXXX";
    char* tmp = mkdtemp(root);
    CHECK(tmp != NULL);
    /* These values only affect this test process, never the invoking shell. */
    CHECK(!setenv("HOME", root, 1));
    CHECK(!setenv("XDG_CONFIG_HOME", root, 1));
    CHECK(!setenv("XDG_DATA_HOME", root, 1));
    CHECK(!setenv("XDG_STATE_HOME", root, 1));
    CHECK(!setenv("XDG_CACHE_HOME", root, 1));
    char *games = snx_path_join(root, "recompiled"), *folder = snx_path_join(games, "Legacy Game"),
         *base = snx_path_join(folder, "Legacy Game"), *data = snx_format("%s_data", base),
         *legacy = snx_format("%s_code.so", base), *pack = snx_format("%s_code.snxobj", base),
         *ini = snx_format("%s.ini", base), *abi = snx_format("%s.abi", base),
         *dump = snx_path_join(root, "Already imported.nsz"), *keys = snx_path_join(root, "prod.keys"),
         *save = snx_path_join(data, "save.dat"), *icon = snx_path_join(data, "icon.jpg");
    CHECK(!snx_mkdirs(data));
    put(legacy, "legacy library sentinel\n");
    put(dump, "synthetic already imported dump\n");
    put(keys, "key sentinel: no real keys\n");
    put(save, "save sentinel\n");
    put(icon, "icon sentinel\n"); /* avoid unrelated extraction of optional artwork */
    source_record(folder, "Legacy Game", dump);
    stamp(base);
    snprintf(expected_games, sizeof expected_games, "%s", games);
    snprintf(expected_source, sizeof expected_source, "%s", dump);
    snprintf(compiled_base, sizeof compiled_base, "%s", base);

    CHECK(gui_game_folder(legacy) && gui_game_program(legacy));
    recognized(legacy, folder, "Legacy Game");
    recognized(folder, folder, "Legacy Game");
    listed(games, legacy);
    char* selected = gui_folder_game(games, "Legacy Game");
    CHECK(selected && !strcmp(selected, legacy));
    free(selected);
    char* cut = harmony_test_program_base(legacy);
    CHECK(!strcmp(cut, base));
    free(cut);
    CHECK(!harmony_test_made_here(legacy)); /* today's ABI stamp still cannot make a DSO current */
    CHECK(!harmony_test_made_here(pack));
    char missing[SNX_PATH_SIZE];
    CHECK(!gui_game_source_missing(legacy, NULL, missing, sizeof missing));
    CHECK(!harmony_test_prepare(legacy, root));
    CHECK(stages == 1 && snx_is_file(pack));
    CHECK(harmony_test_made_here(pack));
    CHECK(!harmony_test_made_here(legacy));
    same(legacy, "legacy library sentinel\n");
    same(dump, "synthetic already imported dump\n");
    same(keys, "key sentinel: no real keys\n");
    same(save, "save sentinel\n");

    /* Both formats are present: discovery must select the pack once, and the driver must not compile again. */
    CHECK(gui_game_folder(pack) && gui_game_program(pack));
    recognized(pack, folder, "Legacy Game");
    listed(games, pack);
    selected = gui_folder_game(games, "Legacy Game");
    CHECK(selected && !strcmp(selected, pack));
    free(selected);
    cut = harmony_test_program_base(pack);
    CHECK(!strcmp(cut, base));
    free(cut);
    CHECK(!harmony_test_prepare(legacy, root));
    CHECK(!harmony_test_prepare(pack, root));
    CHECK(stages == 1);
    char* ready = gui_ready_game(legacy, games, "Legacy Game");
    CHECK(ready && !strcmp(ready, pack));
    free(ready);
    char* code = snx_program_code(folder, "Legacy Game");
    CHECK(code && !strcmp(code, pack));
    free(code);

    /* A success exit from the synthetic compiler without the new format is not a ready game. */
    CHECK(!unlink(pack));
    compiler_mode = 1;
    CHECK(harmony_test_prepare(legacy, root) != 0);
    CHECK(stages == 2 && !snx_is_file(pack));
    CHECK(!harmony_test_made_here(legacy));
    compiler_mode = 2;
    CHECK(harmony_test_prepare(legacy, root) == 7);
    CHECK(stages == 3 && !snx_is_file(pack));
    same(legacy, "legacy library sentinel\n");

    /* Missing source with no usable extraction: no compiler call, no data, key, save, stamp or ini deletion. */
    CHECK(!unlink(dump));
    CHECK(gui_game_source_missing(legacy, NULL, missing, sizeof missing));
    CHECK(!strcmp(missing, dump));
    size_t ini_size = 0, abi_size = 0;
    unsigned char *ini_before = snx_read_file(ini, &ini_size), *abi_before = snx_read_file(abi, &abi_size);
    CHECK(ini_before && abi_before);
    CHECK(harmony_test_prepare(legacy, root) != 0);
    CHECK(stages == 3 && !snx_is_file(pack));
    same(legacy, "legacy library sentinel\n");
    same(keys, "key sentinel: no real keys\n");
    same(save, "save sentinel\n");
    size_t size = 0;
    unsigned char* after = snx_read_file(ini, &size);
    CHECK(after && size == ini_size && !memcmp(after, ini_before, size));
    free(after);
    after = snx_read_file(abi, &size);
    CHECK(after && size == abi_size && !memcmp(after, abi_before, size));
    free(after);
    free(ini_before);
    free(abi_before);
    listed(games, legacy); /* failed migration does not hide or delete the existing entry */

    /* The extraction already kept inside the game is another valid migration source; no import needed. */
    char* exefs = snx_path_join(data, "exefs");
    char* nro = snx_path_join(exefs, "main.nro");
    CHECK(!snx_mkdirs(exefs));
    put(nro, "synthetic retained NRO\n");
    snprintf(expected_source, sizeof expected_source, "%s", nro);
    compiler_mode = 0;
    CHECK(!harmony_test_prepare(legacy, root));
    CHECK(stages == 4 && harmony_test_made_here(pack));
    same(nro, "synthetic retained NRO\n");
    same(keys, "key sentinel: no real keys\n");
    same(save, "save sentinel\n");

    /* A new pack still needs a matching stamp; current format alone is insufficient. */
    put(abi, "0\n");
    CHECK(!harmony_test_made_here(pack));
    CHECK(!harmony_test_prepare(pack, root));
    CHECK(stages == 5 && harmony_test_made_here(pack));
    CHECK(!unlink(legacy));
    listed(games, pack);
    recognized(pack, folder, "Legacy Game");

    CHECK(!snx_remove_tree(root));
    free(exefs); free(nro); free(games); free(folder); free(base); free(data); free(legacy); free(pack);
    free(ini); free(abi); free(dump); free(keys); free(save); free(icon);
    printf("harmony_pack_migration: PASS %u checks; %u explicitly synthetic compiler calls; no game execution\n",
           checks, stages);
    return 0;
}
