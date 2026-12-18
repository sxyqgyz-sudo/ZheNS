/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _POSIX_C_SOURCE 200809L
#include "gui/launcher_core.h"
#include "common/cpu/aarch64/cpu.h"
#include "common/utilities/cheat_list.h"
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/mods.h"
#include "common/utilities/state_header.h"
#include "gui/aot.h"
#include "gui/browser.h"
#include "gui/gpu_driver.h"
#include <miniz.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define LAUNCHER_ZIP_DEFAULT_MAX_BYTES (256ull * 1024ull * 1024ull)
#define LAUNCHER_ZIP_DEFAULT_MAX_FILES 4096u

static void set_error(char* error, size_t error_size, const char* msg) {
    if (error && error_size) snprintf(error, error_size, "%s", msg ? msg : "");
}

static bool stat_path_info(const char* path, bool* is_file, uint64_t* size, int64_t* mtime_ns) {
    if (!path || !*path) return false;
#ifdef _WIN32
    int wide_len = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wide_len <= 0) return false;
    wchar_t* wide = (wchar_t*)malloc((size_t)wide_len * sizeof *wide);
    if (!wide) return false;
    WIN32_FILE_ATTRIBUTE_DATA data;
    BOOL ok = MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, wide_len) > 0 &&
              GetFileAttributesExW(wide, GetFileExInfoStandard, &data);
    free(wide);
    if (!ok) return false;
    bool is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    *is_file = !is_dir;
    *size = is_dir ? 0 : (((uint64_t)data.nFileSizeHigh << 32) | (uint64_t)data.nFileSizeLow);
    uint64_t ft = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)data.ftLastWriteTime.dwLowDateTime;
    /* Windows FILETIME (100 ns since 1601-01-01) to Unix epoch nanoseconds, matching SDL_TimeFromWindows. */
    *mtime_ns = (int64_t)((ft - 116444736000000000ull) * 100ull);
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    *is_file = S_ISREG(st.st_mode);
    *size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
#if defined(__APPLE__)
    *mtime_ns = (int64_t)st.st_mtimespec.tv_sec * 1000000000ll + (int64_t)st.st_mtimespec.tv_nsec;
#else
    *mtime_ns = (int64_t)st.st_mtim.tv_sec * 1000000000ll + (int64_t)st.st_mtim.tv_nsec;
#endif
    return true;
#endif
}

static char* game_ini_of(const char* program) {
    char *folder, *ini;
    const char* leaf;
    if (!program) return NULL;
    folder = snx_dirname(program);
    if (!folder) return NULL;
    for (leaf = folder + strlen(folder); leaf > folder && leaf[-1] != '/' && leaf[-1] != '\\'; --leaf) continue;
    ini = snx_game_ini(folder, leaf);
    free(folder);
    return ini;
}

static void game_where(const char* game, char** folder, char** name) {
    const char* leaf;
    *folder = snx_dirname(game);
    if (!*folder) {
        *name = NULL;
        return;
    }
    for (leaf = *folder + strlen(*folder); leaf > *folder && leaf[-1] != '/' && leaf[-1] != '\\'; --leaf) continue;
    *name = snx_strdup(leaf);
}

static const char* addon_entry_of(const char* name) {
    const char* under = strchr(name, '_');
    return under ? under + 1 : name;
}

static int addon_kind_of(const char* name) {
    char game[17];
    SnxU64 own = 0, id = 0;
    snprintf(game, sizeof game, "%s", name);
    if (!snx_title_parse(game, &own) || !snx_addon_entry_id(own, addon_entry_of(name), &id)) return SNX_ADDON_NONE;
    return snx_addon_kind(own, id);
}

static bool addon_own_program(const char* name) {
    char game[17];
    SnxU64 own = 0, id = 0;
    snprintf(game, sizeof game, "%s", name);
    return snx_title_parse(game, &own) && snx_addon_entry_id(own, addon_entry_of(name), &id) &&
           snx_addon_own_program(own, id);
}

static char** clone_argv(const char* const* raw, size_t n, int* out_argc) {
    char** owned = (char**)calloc(n + 1, sizeof *owned);
    if (!owned) return NULL;
    for (size_t i = 0; i < n; ++i) {
        owned[i] = snx_strdup(raw[i]);
        if (!owned[i]) {
            snx_launcher_play_argv_free(owned);
            return NULL;
        }
    }
    if (out_argc) *out_argc = (int)n;
    return owned;
}

char* snx_launcher_program_base(const char* program) {
    if (!program) return NULL;
    char* base = snx_strdup(program);
#ifdef _WIN32
    if (snx_ends_with_nocase(base, ".exe")) base[strlen(base) - 4] = 0;
#elif defined(__OHOS__)
    if (snx_ends_with_nocase(base, "_code.snxobj")) base[strlen(base) - 12] = 0;
    else if (snx_ends_with_nocase(base, ".sparse-base")) base[strlen(base) - 12] = 0;
    else if (snx_ends_with_nocase(base, "_code.so")) base[strlen(base) - 8] = 0;
#endif
    return base;
}

bool snx_launcher_made_here(const char* program) {
    if (!program) return false;
#ifdef __OHOS__
    if (snx_ends_with_nocase(program, ".sparse-base")) {
        char* played = snx_launcher_played_program(program);
        bool ok = played && strcmp(played, program) && snx_launcher_made_here(played);
        free(played);
        return ok;
    }
    /* A 0.1.2 DSO can have today's ABI stamp; only a complete native pack is ready for the app's loader. */
    if (!snx_ends_with_nocase(program, "_code.snxobj") || !snx_is_file(program)) return false;
#endif
    char *base = snx_launcher_program_base(program), *made, *expected;
    bool here;
    made = snx_game_mods_stamp(base);
    expected = snx_game_stamp_for(SNX_ABI, made);
    here = snx_game_stamp_is(base, expected);
    free(expected);
    free(made);
    free(base);
    return here;
}

char* snx_launcher_dump_icon_dir(const char* cache_dir, const char* keys_path, const char* dump) {
    bool is_file = false, keys_is_file = false;
    uint64_t dump_size = 0, keys_size = 0;
    int64_t dump_mtime = 0, keys_mtime = 0;
    /* Keep the exact initial basis from main.c dump_icon_dir() so cache directories match byte for byte. */
    uint64_t h = 1469598103934665603ull;
    const char* c;
    char *icons, name[17], *dir;
    if (!cache_dir || !dump) return NULL;
    if (!stat_path_info(dump, &is_file, &dump_size, &dump_mtime) || !is_file) return NULL;
    for (c = dump; *c; ++c) h = (h ^ (unsigned char)*c) * 1099511628211ull;
    h = (h ^ dump_size) * 1099511628211ull;
    h = (h ^ (uint64_t)dump_mtime) * 1099511628211ull;
    if (keys_path && !stat_path_info(keys_path, &keys_is_file, &keys_size, &keys_mtime)) {
        keys_size = 0;
        keys_mtime = 0;
    }
    h = (h ^ keys_size) * 1099511628211ull;
    h = (h ^ (uint64_t)keys_mtime) * 1099511628211ull;
    snprintf(name, sizeof name, "%016llx", (unsigned long long)h);
    icons = snx_path_join(cache_dir, "icons");
    dir = icons ? snx_path_join(icons, name) : NULL;
    free(icons);
    return dir;
}

char* snx_launcher_played_program(const char* game) {
    GuiGames addons = {0};
    char* program = NULL;
    if (!game) return NULL;
    if (gui_game_addons(game, &addons)) {
        char *folder = NULL, *name = NULL;
        game_where(game, &folder, &name);
        if (folder && name) {
            char *ini = snx_game_ini(folder, name), *text = snx_ini_value(ini, "addons");
            SnxAddon* list = (SnxAddon*)snx_alloc(SNX_ADDONS_MAX * sizeof *list);
            size_t count = snx_addons_parse(text, name, list, SNX_ADDONS_MAX);
            char* fallback_update = NULL;
            for (size_t i = 0; i < addons.count; ++i) {
                bool is_upd = addon_kind_of(addons.names[i]) == SNX_ADDON_UPDATE &&
                              addon_own_program(addons.names[i]);
                if (is_upd && !fallback_update) fallback_update = snx_absolute(addons.paths[i]);
                bool checked = false;
                for (size_t j = 0; j < count && !checked; ++j)
                    checked = !strcmp(addon_entry_of(addons.names[i]), list[j].entry);
                if (checked && is_upd) {
                    free(program);
                    program = snx_absolute(addons.paths[i]);
                }
            }
            if (!program && fallback_update && snx_ends_with_nocase(game, ".sparse-base")) {
                program = fallback_update;
                fallback_update = NULL;
            }
            free(fallback_update);
            free(list);
            free(text);
            free(ini);
        }
        free(name);
        free(folder);
    }
    gui_games_free(&addons);
    return program ? program : snx_strdup(game);
}

void snx_launcher_discard_handover(const char* game) {
    if (!game) return;
    char* folder = snx_dirname(game);
    if (!folder) return;
    const char* leaf = folder + strlen(folder);
    while (leaf > folder && leaf[-1] != '/' && leaf[-1] != '\\') --leaf;
    char* handover = snx_next_path(folder, leaf);
    if (handover && snx_is_file(handover)) remove(handover);
    free(handover);
    free(folder);
}

/* Keep in sync with main.c play() and play_program(..., true):
   ["scarletnx", "--game=<program>", gui_settings_options(settings, 1, ini, ...)..., gpu_driver, freedreno_env,
    optional "--state-load=0:<path>", NULL]. */
char** snx_launcher_play_argv_ex(GuiSettings* settings, const char* program, int play_program_index,
                                 const char* gpu_driver, const char* freedreno_env, const char* load_save_state,
                                 int* out_argc, char** out_game) {
    if (out_argc) *out_argc = 0;
    if (out_game) *out_game = NULL;
    if (!settings || !program || !*program) return NULL;

    char* folder = snx_dirname(program);
    char* game = NULL;
    if (folder) {
        const char* leaf = folder + strlen(folder);
        while (leaf > folder && leaf[-1] != '/' && leaf[-1] != '\\') --leaf;
        if (play_program_index > 0) {
            char picked[SNX_PATH_SIZE] = {0}, why[512] = {0};
            snx_program_pick(folder, leaf, play_program_index, picked, sizeof picked, why, sizeof why);
            if (picked[0]) game = snx_path_join(folder, picked);
        }
        free(folder);
    }
    if (!game) game = snx_strdup(program);
    if (!game) return NULL;

    char* option = snx_format("--game=%s", game);
    char* ini = game_ini_of(game);
    char* driver = gui_run_option("gpu_driver", ini, gpu_driver ? gpu_driver : "");
    char* freedreno = gui_run_option("freedreno_env", ini, freedreno_env ? freedreno_env : "");
    char* state_opt = (load_save_state && *load_save_state) ? snx_format("--state-load=0:%s", load_save_state) : NULL;
    const char** raw = (const char**)calloc((size_t)(settings->count + 16), sizeof *raw);
    char** owned = NULL;
    if (!option || !raw || ((load_save_state && *load_save_state) && !state_opt)) goto done;

    size_t n = 0;
    raw[n++] = "scarletnx";
    raw[n++] = option;
    n += gui_settings_options(settings, 1, ini, raw + n);
    if (driver) raw[n++] = driver;
    if (freedreno) raw[n++] = freedreno;
    if (state_opt) raw[n++] = state_opt;
    raw[n] = NULL;

    owned = clone_argv(raw, n, out_argc);
    if (owned && out_game) {
        *out_game = game;
        game = NULL;
    }

done:
    free(raw);
    free(state_opt);
    free(driver);
    free(freedreno);
    free(ini);
    free(option);
    free(game);
    return owned;
}

char** snx_launcher_play_argv(GuiSettings* settings, const char* program, int play_program_index,
                              const char* gpu_driver, const char* freedreno_env, int* out_argc, char** out_game) {
    return snx_launcher_play_argv_ex(settings, program, play_program_index, gpu_driver, freedreno_env, NULL, out_argc,
                                     out_game);
}

void snx_launcher_play_argv_free(char** argv) {
    if (!argv) return;
    for (size_t i = 0; argv[i]; ++i) free(argv[i]);
    free(argv);
}

char** snx_launcher_recompile_argv(GuiSettings* settings, const char* data_dir, const char* target,
                                   bool is_recompiled, const char* const* updates, size_t update_count,
                                   int* out_argc) {
    if (out_argc) *out_argc = 0;
    if (!settings || !data_dir || !*data_dir || !target || !*target) return NULL;

    char* game_ini = is_recompiled ? game_ini_of(target) : NULL;
    size_t cap = (size_t)settings->count + 16 + 2 * update_count;
    const char** raw = (const char**)calloc(cap, sizeof *raw);
    if (!raw) {
        free(game_ini);
        return NULL;
    }

    size_t n = 0;
    raw[n++] = "scarletnx";
    raw[n++] = "-r";
    raw[n++] = target;
    const char* tmpfs = gui_settings_tmpfs(settings);
    if (tmpfs) raw[n++] = tmpfs;
    n += gui_settings_recompile(settings, 1, game_ini, raw + n);
    const char* extract = gui_settings_extract(settings);
    if (extract) raw[n++] = extract;
    raw[n++] = "--data";
    raw[n++] = data_dir;
    for (size_t i = 0; i < update_count; ++i) {
        if (updates && updates[i] && updates[i][0]) {
            raw[n++] = "--update";
            raw[n++] = updates[i];
        }
    }
    raw[n] = NULL;

    char** owned = clone_argv(raw, n, out_argc);
    free(raw);
    free(game_ini);
    return owned;
}

char** snx_launcher_aot_argv(GuiSettings* settings, const char* data_dir, const char* program,
                             const char* jit_cache, char opt_level, int hook_direct_calls, int* out_argc) {
    if (out_argc) *out_argc = 0;
    if (!settings || !data_dir || !*data_dir || !program || !*program || !jit_cache || !*jit_cache) return NULL;

    char opt_str[2] = {opt_level ? opt_level : '2', 0};
    char* game_ini = game_ini_of(program);
    size_t cap = (size_t)settings->count + 20;
    const char** raw = (const char**)calloc(cap, sizeof *raw);
    if (!raw) {
        free(game_ini);
        return NULL;
    }

    size_t n = 0;
    raw[n++] = "scarletnx";
    raw[n++] = "-r";
    raw[n++] = program;
    const char* tmpfs = gui_settings_tmpfs(settings);
    if (tmpfs) raw[n++] = tmpfs;
    n += gui_settings_recompile(settings, 1, game_ini, raw + n);
    raw[n++] = "--jit-cache";
    raw[n++] = jit_cache;
    raw[n++] = "-O";
    raw[n++] = opt_str;
    if (hook_direct_calls) raw[n++] = "--hook-direct-calls";
    const char* extract = gui_settings_extract(settings);
    if (extract) raw[n++] = extract;
    raw[n++] = "--data";
    raw[n++] = data_dir;
    raw[n] = NULL;

    char** owned = clone_argv(raw, n, out_argc);
    free(raw);
    free(game_ini);
    return owned;
}

char** snx_launcher_icon_argv(const char* data_dir, const char* dump_path, const char* out_dir, int* out_argc) {
    if (out_argc) *out_argc = 0;
    if (!data_dir || !*data_dir || !dump_path || !*dump_path || !out_dir || !*out_dir) return NULL;
    const char* raw[] = {"scarletnx", "--data", data_dir, "-x", "--icon", "--out", out_dir, "--", dump_path, NULL};
    return clone_argv(raw, 9, out_argc);
}

bool snx_launcher_set_addon_enabled(const char* game_path, const char* entry, bool enabled,
                                    char* error, size_t error_size) {
    set_error(error, error_size, "");
    if (!game_path || !*game_path || !entry || !*entry) {
        set_error(error, error_size, "无效的游戏路径或附加内容条目");
        return false;
    }
    char *folder = NULL, *name = NULL;
    game_where(game_path, &folder, &name);
    if (!folder || !name || !*name) {
        free(folder);
        free(name);
        set_error(error, error_size, "无法解析游戏目录");
        return false;
    }
    SnxU64 own_id = 0, addon_id = 0;
    if (!snx_title_parse(name, &own_id) || !snx_addon_entry_id(own_id, entry, &addon_id)) {
        free(folder);
        free(name);
        set_error(error, error_size, "附加内容条目格式无效或不属于该游戏");
        return false;
    }
    int target_kind = snx_addon_kind(own_id, addon_id);

    char* ini = snx_game_ini(folder, name);
    char* current = ini ? snx_ini_value(ini, "addons") : NULL;
    SnxAddon* list = (SnxAddon*)calloc(SNX_ADDONS_MAX, sizeof *list);
    if (!ini || !list) {
        free(list);
        free(current);
        free(ini);
        free(folder);
        free(name);
        set_error(error, error_size, "内存不足");
        return false;
    }
    size_t count = snx_addons_parse(current, name, list, SNX_ADDONS_MAX);
    free(current);

    /* Remove matching entry (and any other update when enabling an update). */
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        bool same_entry = !strcmp(list[i].entry, entry);
        bool other_update = enabled && target_kind == SNX_ADDON_UPDATE &&
                            snx_addon_kind(own_id, list[i].id) == SNX_ADDON_UPDATE;
        if (!same_entry && !other_update) list[kept++] = list[i];
    }
    if (enabled) {
        if (kept >= SNX_ADDONS_MAX) {
            free(list);
            free(ini);
            free(folder);
            free(name);
            set_error(error, error_size, "附加内容数量已达上限");
            return false;
        }
        snprintf(list[kept].entry, sizeof list[kept].entry, "%s", entry);
        list[kept].id = addon_id;
        ++kept;
    }

    char* text = snx_addons_text(list, kept);
    bool ok = text && !snx_ini_record(ini, "addons", text);
    if (!ok) set_error(error, error_size, "无法保存游戏配置中的 addons=");

    free(text);
    free(list);
    free(ini);
    free(folder);
    free(name);
    return ok;
}

static bool update_sep_off_list(const char* game_path, const char* key, char sep, const char* item_name,
                                bool enabled, char* error, size_t error_size) {
    set_error(error, error_size, "");
    if (!game_path || !*game_path || !item_name || !*item_name) {
        set_error(error, error_size, "参数无效");
        return false;
    }
    for (const char* p = item_name; *p; ++p) {
        if (*p == '\r' || *p == '\n') {
            set_error(error, error_size, "名称不能包含换行符");
            return false;
        }
        if (*p == sep) {
            if (!enabled) {
                snprintf(error, error_size, "名称包含分隔符 \"%c\"，无法在配置中单独禁用", sep);
                return false;
            }
            /* Enabling an item that cannot be disabled is a no-op success. */
            return true;
        }
    }

    char *folder = NULL, *name = NULL;
    game_where(game_path, &folder, &name);
    if (!folder || !name || !*name) {
        free(folder);
        free(name);
        set_error(error, error_size, "无法解析游戏目录");
        return false;
    }
    char* ini = snx_game_ini(folder, name);
    char* cur = ini ? snx_ini_value(ini, key) : NULL;
    if (!ini) {
        free(cur);
        free(folder);
        free(name);
        set_error(error, error_size, "无法定位游戏配置文件");
        return false;
    }

    size_t cur_len = cur ? strlen(cur) : 0;
    size_t item_len = strlen(item_name);
    char* out = (char*)malloc(cur_len + item_len + 4);
    if (!out) {
        free(cur);
        free(ini);
        free(folder);
        free(name);
        set_error(error, error_size, "内存不足");
        return false;
    }
    size_t pos = 0;
    out[0] = 0;

    if (cur) {
        const char* p = cur;
        while (*p) {
            const char* end = strchr(p, sep);
            size_t len = end ? (size_t)(end - p) : strlen(p);
            if (len > 0 && !(len == item_len && !memcmp(p, item_name, len))) {
                if (pos > 0) out[pos++] = sep;
                memcpy(out + pos, p, len);
                pos += len;
                out[pos] = 0;
            }
            if (!end) break;
            p = end + 1;
        }
    }
    if (!enabled) {
        if (pos > 0) out[pos++] = sep;
        memcpy(out + pos, item_name, item_len);
        pos += item_len;
        out[pos] = 0;
    }

    bool ok = !snx_ini_record(ini, key, out);
    if (!ok) snprintf(error, error_size, "无法写入游戏配置项 %s", key);

    free(out);
    free(cur);
    free(ini);
    free(folder);
    free(name);
    return ok;
}

bool snx_launcher_set_mod_enabled(const char* game_path, const char* mod_name, bool enabled,
                                  char* error, size_t error_size) {
    return update_sep_off_list(game_path, "mods_off", SNX_MODS_SEPARATOR, mod_name, enabled, error, error_size);
}

bool snx_launcher_set_cheat_enabled(const char* game_path, const char* cheat_name, bool enabled,
                                    char* error, size_t error_size) {
    return update_sep_off_list(game_path, "cheats_off", SNX_CHEATS_SEPARATOR, cheat_name, enabled, error, error_size);
}

static void count_tree_nofollow(const char* path, uint64_t* bytes, size_t* files) {
    if (!path || !*path || snx_is_link(path)) return;
    if (snx_is_file(path)) {
        *bytes += snx_file_size(path);
        *files += 1;
        return;
    }
    if (!snx_is_dir(path)) return;
    char** names = NULL;
    size_t count = 0;
    if (snx_list_dir(path, &names, &count)) return;
    for (size_t i = 0; i < count; ++i) {
        char* child = snx_path_join(path, names[i]);
        if (child) count_tree_nofollow(child, bytes, files);
        free(child);
    }
    snx_free_strings(names, count);
}

static void resolve_game_caches(const char* game_path, char* caches[2]) {
    caches[0] = NULL;
    caches[1] = NULL;
    if (!game_path || !*game_path) return;
    char *folder = NULL, *name = NULL;
    game_where(game_path, &folder, &name);
    if (folder && name && *name) {
        char* dir = gui_game_kind_dir(folder, name, SNX_USER_CACHE);
        caches[0] = dir ? snx_path_join(dir, "shader_cache") : NULL;
        caches[1] = gui_aot_cache_path(folder, name);
        free(dir);
    }
    free(folder);
    free(name);
}

uint64_t snx_launcher_game_cache_bytes(const char* game_path) {
    char* caches[2] = {NULL, NULL};
    resolve_game_caches(game_path, caches);
    uint64_t bytes = 0;
    size_t files = 0;
    for (int i = 0; i < 2; ++i) {
        if (caches[i] && snx_path_exists(caches[i])) count_tree_nofollow(caches[i], &bytes, &files);
        free(caches[i]);
    }
    return bytes;
}

bool snx_launcher_clean_game_cache(const char* game_path, uint64_t* out_freed_bytes, size_t* out_removed_files,
                                   char* error, size_t error_size) {
    if (out_freed_bytes) *out_freed_bytes = 0;
    if (out_removed_files) *out_removed_files = 0;
    set_error(error, error_size, "");
    if (!game_path || !*game_path) {
        set_error(error, error_size, "无效的游戏路径");
        return false;
    }

    char* caches[2] = {NULL, NULL};
    resolve_game_caches(game_path, caches);
    uint64_t freed = 0;
    size_t removed = 0;
    bool ok = true;

    for (int i = 0; i < 2 && ok; ++i) {
        if (!caches[i] || !snx_path_exists(caches[i])) continue;
        if (snx_is_link(caches[i])) {
            snprintf(error, error_size, "拒绝清理符号链接路径：%s", caches[i]);
            ok = false;
            break;
        }
        uint64_t bytes = 0;
        size_t files = 0;
        count_tree_nofollow(caches[i], &bytes, &files);
        if (snx_remove_tree(caches[i])) {
            char why[256];
            snprintf(error, error_size, "无法删除缓存 %s：%s", caches[i], snx_os_error(why, sizeof why));
            ok = false;
            break;
        }
        freed += bytes;
        removed += files;
    }

    free(caches[0]);
    free(caches[1]);
    if (ok) {
        if (out_freed_bytes) *out_freed_bytes = freed;
        if (out_removed_files) *out_removed_files = removed;
    }
    return ok;
}

/* ---- Minimal RGBA8 -> PNG writer using snx_miniz (mz_compress2 + mz_crc32) ---- */
static void put_be32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static bool png_write_chunk(FILE* f, const char type[4], const unsigned char* data, uint32_t len) {
    unsigned char head[8];
    put_be32(head, len);
    memcpy(head + 4, type, 4);
    mz_ulong crc = mz_crc32(MZ_CRC32_INIT, head + 4, 4);
    if (len > 0) crc = mz_crc32(crc, data, len);
    unsigned char tail[4];
    put_be32(tail, (uint32_t)crc);
    return fwrite(head, 1, 8, f) == 8 && (len == 0 || fwrite(data, 1, len, f) == len) && fwrite(tail, 1, 4, f) == 4;
}

static bool write_rgba_png(const char* path, const uint8_t* rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0 || h == 0 || w > 4096 || h > 4096) return false;
    size_t stride = (size_t)w * 4u;
    size_t raw_size = (stride + 1u) * (size_t)h;
    unsigned char* raw = (unsigned char*)malloc(raw_size);
    if (!raw) return false;
    for (uint32_t y = 0; y < h; ++y) {
        unsigned char* dst = raw + (size_t)y * (stride + 1u);
        dst[0] = 0; /* PNG filter type 0: None */
        memcpy(dst + 1, rgba + (size_t)y * stride, stride);
    }

    mz_ulong comp_cap = mz_compressBound((mz_ulong)raw_size);
    unsigned char* comp = (unsigned char*)malloc((size_t)comp_cap);
    if (!comp) {
        free(raw);
        return false;
    }
    mz_ulong comp_len = comp_cap;
    int zrc = mz_compress2(comp, &comp_len, raw, (mz_ulong)raw_size, MZ_DEFAULT_LEVEL);
    free(raw);
    if (zrc != MZ_OK) {
        free(comp);
        return false;
    }

    char* tmp = snx_format("%s.part", path);
    if (!tmp) {
        free(comp);
        return false;
    }
    FILE* f = snx_fopen(tmp, "wb");
    bool ok = false;
    if (f) {
        static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
        unsigned char ihdr[13];
        put_be32(ihdr, w);
        put_be32(ihdr + 4, h);
        ihdr[8] = 8;  /* bit depth */
        ihdr[9] = 6;  /* RGBA */
        ihdr[10] = 0; /* deflate */
        ihdr[11] = 0; /* filter */
        ihdr[12] = 0; /* no interlace */
        ok = fwrite(sig, 1, 8, f) == 8 && png_write_chunk(f, "IHDR", ihdr, 13) &&
             png_write_chunk(f, "IDAT", comp, (uint32_t)comp_len) && png_write_chunk(f, "IEND", NULL, 0) &&
             fflush(f) == 0;
        if (fclose(f) != 0) ok = false;
    }
    free(comp);
    if (ok) {
        if (rename(tmp, path) != 0) {
            remove(tmp);
            ok = false;
        }
    } else {
        remove(tmp);
    }
    free(tmp);
    return ok;
}

static char* state_program_path(const char* folder, const char* program) {
    char* path = snx_path_join(folder, program);
    if (!path) return NULL;
    if (snx_is_file(path)) return path;
#ifdef __OHOS__
    char* obj = snx_format("%s_code.snxobj", path);
    if (obj && snx_is_file(obj)) {
        free(path);
        return obj;
    }
    free(obj);
#endif
    char* exe = snx_format("%s.exe", path);
    free(path);
    if (exe && snx_is_file(exe)) return exe;
    free(exe);
    return NULL;
}

static int compare_save_states_desc(const void* a, const void* b) {
    const SnxLauncherSaveState* x = (const SnxLauncherSaveState*)a;
    const SnxLauncherSaveState* y = (const SnxLauncherSaveState*)b;
    if (x->mtime_ms < y->mtime_ms) return 1;
    if (x->mtime_ms > y->mtime_ms) return -1;
    return strcmp(x->path ? x->path : "", y->path ? y->path : "");
}

static uint64_t fnv1a_text(const char* s) {
    uint64_t h = 14695981039346656037ull;
    for (const unsigned char* p = (const unsigned char*)s; p && *p; ++p) h = (h ^ *p) * 1099511628211ull;
    return h;
}

bool snx_launcher_save_states_list(const char* game_path, const char* thumb_cache_dir,
                                   SnxLauncherSaveStateList* out, char* error, size_t error_size) {
    *out = (SnxLauncherSaveStateList){0};
    set_error(error, error_size, "");
    if (!game_path || !*game_path) {
        set_error(error, error_size, "无效的游戏路径");
        return false;
    }
    char *folder = NULL, *name = NULL;
    game_where(game_path, &folder, &name);
    if (!folder || !name || !*name) {
        free(folder);
        free(name);
        set_error(error, error_size, "无法解析游戏目录");
        return false;
    }
    SnxU64 title_id = 0;
    if (!snx_title_parse(name, &title_id)) {
        free(folder);
        free(name);
        return true; /* Not a title-ID Switch game folder -> empty list. */
    }

    char* states_dir = snx_path_join(folder, "states");
    char** names = NULL;
    size_t count = 0;
    if (!states_dir || !snx_is_dir(states_dir) || snx_list_dir(states_dir, &names, &count) || count == 0) {
        snx_free_strings(names, count);
        free(states_dir);
        free(folder);
        free(name);
        return true;
    }

    if (thumb_cache_dir && *thumb_cache_dir) snx_mkdirs(thumb_cache_dir);

    SnxLauncherSaveState* items = (SnxLauncherSaveState*)calloc(count, sizeof *items);
    if (!items) {
        snx_free_strings(names, count);
        free(states_dir);
        free(folder);
        free(name);
        set_error(error, error_size, "内存不足");
        return false;
    }

    size_t found = 0;
    size_t name_len = strlen(name);
    for (size_t i = 0; i < count; ++i) {
        char prog[256] = {0}, slot[32] = {0};
        if (!snx_state_name(names[i], prog, sizeof prog, slot, sizeof slot)) continue;
        if (strncmp(prog, name, name_len) != 0 || (prog[name_len] != 0 && prog[name_len] != '_')) continue;

        char* full = snx_path_join(states_dir, names[i]);
        if (!full || snx_is_link(full) || !snx_is_file(full)) {
            free(full);
            continue;
        }
        char* abs = snx_absolute(full);
        if (abs) {
            free(full);
            full = abs;
        }

        SnxStateHeader hdr = {0};
        uint8_t* thumb = NULL;
        char why[256] = {0};
        if (snx_state_peek(full, &hdr, thumb_cache_dir ? &thumb : NULL, why, sizeof why) != 0) {
            free(thumb);
            free(full);
            continue;
        }

        SnxLauncherSaveState* st = &items[found];
        st->id = snx_strdup(names[i]);
        st->path = full;
        st->size_bytes = snx_file_size(full);
        uint64_t created_sec = hdr.created ? hdr.created : snx_file_time(full);
        st->mtime_ms = created_sec * 1000ull;

        char* prog_path = state_program_path(folder, prog);
        char stamp[64] = {0};
        if (prog_path) {
            snx_state_stamp(prog_path, stamp, sizeof stamp);
            st->compatible = snx_state_fits(&hdr, title_id, stamp, st->why, sizeof st->why) == 0;
            free(prog_path);
        } else {
            st->compatible = false;
            snprintf(st->why, sizeof st->why, "未找到对应的程序文件");
        }

        char when[40] = {0};
        if (created_sec > 0) {
            time_t t = (time_t)created_sec;
            struct tm tm_buf;
#ifdef _WIN32
            if (localtime_s(&tm_buf, &t) == 0)
#else
            if (localtime_r(&t, &tm_buf) != NULL)
#endif
                snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d", tm_buf.tm_year + 1900, tm_buf.tm_mon + 1,
                         tm_buf.tm_mday, tm_buf.tm_hour, tm_buf.tm_min);
        }
        uint64_t play_sec = hdr.guest_ns / 1000000000ull;
        char label[128];
        if (!strcmp(slot, "auto")) {
            snprintf(label, sizeof label, "自动  %s  %u:%02u:%02u", when, (unsigned)(play_sec / 3600u),
                     (unsigned)(play_sec / 60u % 60u), (unsigned)(play_sec % 60u));
        } else {
            snprintf(label, sizeof label, "槽位 %s  %s  %u:%02u:%02u", slot, when, (unsigned)(play_sec / 3600u),
                     (unsigned)(play_sec / 60u % 60u), (unsigned)(play_sec % 60u));
        }
        st->name = snx_strdup(label);

        if (thumb && thumb_cache_dir && *thumb_cache_dir && hdr.thumb_w > 0 && hdr.thumb_h > 0) {
            char hash_name[32];
            uint64_t h = fnv1a_text(full) ^ (created_sec * 1099511628211ull);
            snprintf(hash_name, sizeof hash_name, "%016llx.png", (unsigned long long)h);
            char* png = snx_path_join(thumb_cache_dir, hash_name);
            if (png) {
                bool ready = snx_is_file(png) && snx_file_time(png) >= snx_file_time(full);
                if (!ready) ready = write_rgba_png(png, thumb, hdr.thumb_w, hdr.thumb_h);
                if (ready) {
                    char* abs_png = snx_absolute(png);
                    st->thumb_path = abs_png ? abs_png : png;
                    if (abs_png) free(png);
                } else {
                    free(png);
                }
            }
        }
        free(thumb);
        if (!st->thumb_path) st->thumb_path = snx_strdup("");
        ++found;
    }

    if (found > 1) qsort(items, found, sizeof *items, compare_save_states_desc);
    out->items = items;
    out->count = found;

    snx_free_strings(names, count);
    free(states_dir);
    free(folder);
    free(name);
    return true;
}

void snx_launcher_save_states_free(SnxLauncherSaveStateList* list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i].id);
        free(list->items[i].path);
        free(list->items[i].name);
        free(list->items[i].thumb_path);
    }
    free(list->items);
    *list = (SnxLauncherSaveStateList){0};
}

/* ---- Safe zip extraction via snx_miniz (MINIZ_NO_STDIO compatible) ---- */
static size_t zip_file_read_cb(void* opaque, mz_uint64 file_ofs, void* buf, size_t n) {
    FILE* f = (FILE*)opaque;
    if (snx_seek(f, (SnxU64)file_ofs) != 0) return 0;
    return fread(buf, 1, n, f);
}

static bool zip_entry_is_symlink_or_special(const mz_zip_archive_file_stat* st) {
    uint32_t unix_type = (st->m_external_attr >> 16) & 0170000u;
    if (unix_type == 0120000u) return true; /* S_IFLNK */
    uint8_t made_by = (uint8_t)(st->m_version_made_by >> 8);
    if (made_by == 3 || made_by == 19) { /* Unix / macOS */
        if (unix_type != 0 && unix_type != 0100000u && unix_type != 0040000u) return true;
    }
    return false;
}

static bool zip_validate_member_path(const char* name, bool is_dir, char* error, size_t error_size) {
    if (!name || !*name) {
        set_error(error, error_size, "压缩包包含空路径条目");
        return false;
    }
    if (name[0] == '/' || name[0] == '\\') {
        snprintf(error, error_size, "压缩包包含非法绝对路径：%s", name);
        return false;
    }
    size_t len = strlen(name);
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f) {
            snprintf(error, error_size, "压缩包条目路径包含非法控制字符");
            return false;
        }
        if (c == '\\' || c == ':') {
            snprintf(error, error_size, "压缩包包含非法路径字符或盘符：%s", name);
            return false;
        }
    }
    size_t check_len = len;
    if (is_dir && check_len > 0 && name[check_len - 1] == '/') --check_len;
    if (check_len == 0) {
        set_error(error, error_size, "压缩包包含无效目录路径");
        return false;
    }

    const char* p = name;
    const char* end = name + check_len;
    while (p < end) {
        const char* slash = (const char*)memchr(p, '/', (size_t)(end - p));
        size_t seg_len = slash ? (size_t)(slash - p) : (size_t)(end - p);
        if (seg_len == 0 || seg_len > 240) {
            snprintf(error, error_size, "压缩包包含非法路径分段：%s", name);
            return false;
        }
        if ((seg_len == 1 && p[0] == '.') || (seg_len == 2 && p[0] == '.' && p[1] == '.')) {
            snprintf(error, error_size, "压缩包包含非法路径穿越片段：%s", name);
            return false;
        }
        if (!slash) break;
        p = slash + 1;
    }
    return true;
}

typedef struct {
#ifdef _WIN32
    FILE* f;
#else
    int fd;
#endif
    uint64_t written_file;
    uint64_t declared_file;
    uint64_t* written_total;
    uint64_t max_total;
    bool overflow;
    bool io_error;
} ZipExtractSink;

static size_t zip_extract_write_cb(void* opaque, mz_uint64 file_ofs, const void* buf, size_t n) {
    (void)file_ofs;
    ZipExtractSink* s = (ZipExtractSink*)opaque;
    if (n == 0) return 0;
    if (s->written_file + n > s->declared_file || *s->written_total + n > s->max_total) {
        s->overflow = true;
        return 0;
    }
#ifdef _WIN32
    size_t w = fwrite(buf, 1, n, s->f);
    if (w != n) {
        s->io_error = true;
        return 0;
    }
#else
    const unsigned char* p = (const unsigned char*)buf;
    size_t left = n;
    while (left > 0) {
        ssize_t m = write(s->fd, p, left);
        if (m < 0 && errno == EINTR) continue;
        if (m <= 0) {
            s->io_error = true;
            return 0;
        }
        p += (size_t)m;
        left -= (size_t)m;
    }
#endif
    s->written_file += n;
    *s->written_total += n;
    return n;
}

static bool has_symlink_ancestor(const char* root, const char* rel) {
    char* cur = snx_strdup(root);
    if (!cur) return true;
    if (snx_is_link(cur)) {
        free(cur);
        return true;
    }
    const char* p = rel;
    while (*p) {
        const char* slash = strchr(p, '/');
        if (!slash) break;
        size_t seg = (size_t)(slash - p);
        char* next = snx_format("%s/%.*s", cur, (int)seg, p);
        free(cur);
        cur = next;
        if (!cur || snx_is_link(cur)) {
            free(cur);
            return true;
        }
        p = slash + 1;
    }
    free(cur);
    return false;
}

bool snx_launcher_safe_extract_zip(const char* zip_path, const char* dest_dir,
                                   const SnxZipExtractOptions* opts, size_t* out_files, uint64_t* out_bytes,
                                   char* error, size_t error_size) {
    if (out_files) *out_files = 0;
    if (out_bytes) *out_bytes = 0;
    set_error(error, error_size, "");

    if (!zip_path || !*zip_path || !dest_dir || !*dest_dir) {
        set_error(error, error_size, "解压参数无效");
        return false;
    }
    if (snx_path_exists(dest_dir)) {
        set_error(error, error_size, "目标目录已存在，拒绝覆盖");
        return false;
    }

    uint64_t max_bytes = (opts && opts->max_total_bytes > 0) ? opts->max_total_bytes : LAUNCHER_ZIP_DEFAULT_MAX_BYTES;
    size_t max_files = (opts && opts->max_files > 0) ? opts->max_files : LAUNCHER_ZIP_DEFAULT_MAX_FILES;
    bool strip_root = opts ? opts->strip_single_root_dir : false;

    FILE* f = snx_fopen(zip_path, "rb");
    if (!f) {
        char why[256];
        snprintf(error, error_size, "无法打开压缩包：%s", snx_os_error(why, sizeof why));
        return false;
    }
    uint64_t zip_size = snx_file_size(zip_path);
    mz_zip_archive* zip = (mz_zip_archive*)calloc(1, sizeof *zip);
    if (!zip) {
        fclose(f);
        set_error(error, error_size, "内存不足");
        return false;
    }
    zip->m_pRead = zip_file_read_cb;
    zip->m_pIO_opaque = f;
    if (!mz_zip_reader_init(zip, (mz_uint64)zip_size, 0)) {
        snprintf(error, error_size, "压缩包格式无效：%s", mz_zip_get_error_string(mz_zip_get_last_error(zip)));
        free(zip);
        fclose(f);
        return false;
    }

    mz_uint num_entries = mz_zip_reader_get_num_files(zip);
    if (num_entries == 0) {
        set_error(error, error_size, "压缩包为空");
        mz_zip_reader_end(zip);
        free(zip);
        fclose(f);
        return false;
    }
    if ((size_t)num_entries > max_files) {
        snprintf(error, error_size, "压缩包条目数量（%u）超过安全上限（%zu）", (unsigned)num_entries, max_files);
        mz_zip_reader_end(zip);
        free(zip);
        fclose(f);
        return false;
    }

    /* Pass 1: validate every entry before touching the filesystem, and detect optional single wrapper folder. */
    uint64_t declared_total = 0;
    size_t file_count = 0;
    char common_root[256] = {0};
    bool can_strip = strip_root;
    bool has_sub_after_root = false;

    for (mz_uint i = 0; i < num_entries; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(zip, i, &st)) {
            snprintf(error, error_size, "无法读取压缩包条目 #%u", (unsigned)i);
            goto fail_zip;
        }
        if (st.m_is_encrypted) {
            snprintf(error, error_size, "不支持加密的压缩包条目：%s", st.m_filename);
            goto fail_zip;
        }
        if (zip_entry_is_symlink_or_special(&st)) {
            snprintf(error, error_size, "压缩包包含禁止的符号链接或特殊文件：%s", st.m_filename);
            goto fail_zip;
        }
        bool is_dir = st.m_is_directory || (st.m_filename[0] && st.m_filename[strlen(st.m_filename) - 1] == '/');
        if (!zip_validate_member_path(st.m_filename, is_dir, error, error_size)) goto fail_zip;

        if (!is_dir) {
            if (st.m_uncomp_size > max_bytes || declared_total > max_bytes - st.m_uncomp_size) {
                snprintf(error, error_size, "压缩包解压总大小超过安全上限（%llu MiB）",
                         (unsigned long long)(max_bytes / (1024ull * 1024ull)));
                goto fail_zip;
            }
            declared_total += st.m_uncomp_size;
            ++file_count;
        }

        if (can_strip) {
            const char* slash = strchr(st.m_filename, '/');
            if (!slash) {
                can_strip = false;
            } else {
                size_t root_len = (size_t)(slash - st.m_filename);
                if (root_len == 0 || root_len >= sizeof common_root) {
                    can_strip = false;
                } else if (!common_root[0]) {
                    memcpy(common_root, st.m_filename, root_len);
                    common_root[root_len] = 0;
                } else if (strlen(common_root) != root_len || memcmp(common_root, st.m_filename, root_len) != 0) {
                    can_strip = false;
                }
                if (slash[1] != 0) has_sub_after_root = true;
            }
        }
    }
    if (!has_sub_after_root) can_strip = false;
    if (file_count == 0) {
        set_error(error, error_size, "压缩包内没有可解压的常规文件");
        goto fail_zip;
    }

    /* Create hidden staging directory beside dest_dir. */
    char* parent = snx_dirname(dest_dir);
    const char* leaf = snx_path_leaf(dest_dir);
    if (!parent || !leaf || !*leaf) {
        free(parent);
        set_error(error, error_size, "目标目录路径无效");
        goto fail_zip;
    }
    if (!snx_is_dir(parent) && snx_mkdirs(parent)) {
        free(parent);
        set_error(error, error_size, "无法创建目标父目录");
        goto fail_zip;
    }

    char* staging = NULL;
    static unsigned extract_seq = 0;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        char* cand = snx_format("%s/.%s.snx-extract-%lu-%u", parent, leaf,
#ifdef _WIN32
                                (unsigned long)GetCurrentProcessId(),
#else
                                (unsigned long)getpid(),
#endif
                                ++extract_seq);
        if (!cand) break;
        if (!snx_path_exists(cand) && snx_mkdirs(cand) == 0) {
            staging = cand;
            break;
        }
        free(cand);
    }
    free(parent);
    if (!staging) {
        set_error(error, error_size, "无法创建临时解压目录");
        goto fail_zip;
    }

    /* Pass 2: stream extract entries into staging directory. */
    uint64_t written_total = 0;
    size_t extracted_files = 0;
    size_t strip_prefix_len = can_strip ? strlen(common_root) + 1 : 0;
    bool ok = true;

    for (mz_uint i = 0; i < num_entries && ok; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(zip, i, &st)) {
            snprintf(error, error_size, "无法读取压缩包条目 #%u", (unsigned)i);
            ok = false;
            break;
        }
        bool is_dir = st.m_is_directory || (st.m_filename[0] && st.m_filename[strlen(st.m_filename) - 1] == '/');
        const char* rel = st.m_filename + strip_prefix_len;
        if (!*rel) continue;

        char* target = snx_path_join(staging, rel);
        if (!target) {
            set_error(error, error_size, "内存不足");
            ok = false;
            break;
        }
        /* Strip trailing slash for directory creation. */
        size_t tlen = strlen(target);
        if (is_dir) {
            while (tlen > 0 && (target[tlen - 1] == '/' || target[tlen - 1] == '\\')) target[--tlen] = 0;
            if (has_symlink_ancestor(staging, rel) || snx_mkdirs(target) != 0) {
                snprintf(error, error_size, "无法创建解压子目录：%s", rel);
                ok = false;
            }
            free(target);
            continue;
        }

        char* target_parent = snx_dirname(target);
        if (!target_parent || has_symlink_ancestor(staging, rel) || snx_mkdirs(target_parent) != 0) {
            snprintf(error, error_size, "无法创建解压父目录：%s", rel);
            free(target_parent);
            free(target);
            ok = false;
            break;
        }
        free(target_parent);

        ZipExtractSink sink = {
            .declared_file = (uint64_t)st.m_uncomp_size,
            .written_total = &written_total,
            .max_total = max_bytes,
        };
#ifdef _WIN32
        sink.f = snx_fopen(target, "wb");
        if (!sink.f) {
            snprintf(error, error_size, "无法创建解压文件：%s", rel);
            free(target);
            ok = false;
            break;
        }
#else
        sink.fd = open(target, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (sink.fd < 0) {
            char why[256];
            snprintf(error, error_size, "无法创建解压文件 %s：%s", rel, snx_os_error(why, sizeof why));
            free(target);
            ok = false;
            break;
        }
#endif
        mz_bool extracted = mz_zip_reader_extract_to_callback(zip, i, zip_extract_write_cb, &sink, 0);
#ifdef _WIN32
        if (fclose(sink.f) != 0) ok = false;
#else
        if (close(sink.fd) != 0) ok = false;
#endif
        if (!extracted || sink.overflow || sink.io_error) {
            if (sink.overflow)
                set_error(error, error_size, "压缩包实际解压字节超过声明大小或安全上限");
            else if (sink.io_error)
                snprintf(error, error_size, "写入解压文件失败：%s", rel);
            else
                snprintf(error, error_size, "解压文件失败（校验不通过或损坏）：%s", rel);
            ok = false;
        } else {
            ++extracted_files;
        }
        free(target);
    }

    mz_zip_reader_end(zip);
    free(zip);
    fclose(f);

    if (ok) {
        if (rename(staging, dest_dir) != 0) {
            char why[256];
            snprintf(error, error_size, "无法原子落地解压目录：%s", snx_os_error(why, sizeof why));
            snx_remove_tree(staging);
            free(staging);
            return false;
        }
        if (out_files) *out_files = extracted_files;
        if (out_bytes) *out_bytes = written_total;
        free(staging);
        return true;
    }

    snx_remove_tree(staging);
    free(staging);
    return false;

fail_zip:
    mz_zip_reader_end(zip);
    free(zip);
    fclose(f);
    return false;
}
