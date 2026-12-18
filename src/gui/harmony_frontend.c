/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _GNU_SOURCE
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "harmony.h"
#include "harmony_launch.h"
#include "common/utilities/common.h"
#include "common/utilities/config_file.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/gpu_driver.h"
#include "common/utilities/ini_lines.h"
#include "common/utilities/setup.h"
#include "common/utilities/state_header.h"
#include "common/utilities/ui_quads.h"
#include "common/utilities/users.h"
#include "gui/browser.h"
#include "gui/gui.h"
#include "gui/i18n.h"
#include "gui/icons.h"
#include "gui/latin.h"
#include "gui/launcher_core.h"
#include "gui/model.h"
#include "gui/recent.h"
#include "gui/settings.h"
#include "gui/wide.h"
#include "common/cpu/recompiler/loader/code_publish_ohos.h"
#include "nx/loader/loader.h"
#include "nx/runtime/driver/container.h"
#include "nx/runtime/driver/game_name.h"
#include "nx/runtime/entry.h"
#include <yyjson.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    const FrontendPaths* paths;
    MadeGames made;
    MadeGames addons;
    RemovedList removed;
} ScanContext;

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char* json;
} ListGamesJob;

typedef struct {
    napi_deferred deferred;
    napi_threadsafe_function tsfn;
    FrontendPaths paths;
    char path[4096];
    int program_index;
    bool preserve_handover;
    char load_save_state[4096];
    char* json;
} PrepareLaunchJob;

static struct {
    pthread_mutex_t lock;
    bool initialized;
    bool preparing;
    char* init_json;
    FrontendPaths paths;
    GuiSettings settings;
    char* settings_list;
    char gpu_driver[128];
    char freedreno[512];
} frontend = {.lock = PTHREAD_MUTEX_INITIALIZER};

pthread_mutex_t* hf_lock(void) { return &frontend.lock; }

bool hf_is_initialized(void) {
    pthread_mutex_lock(&frontend.lock);
    bool ok = frontend.initialized;
    pthread_mutex_unlock(&frontend.lock);
    return ok;
}

void hf_paths_free(FrontendPaths* p) {
    if (!p) return;
    free(p->data_dir);
    free(p->home_dir);
    free(p->recompiled_dir);
    free(p->dumps_dir);
    free(p->keys_path);
    free(p->title_keys_path);
    free(p->firmware_dir);
    free(p->users_dir);
    free(p->config_dir);
    free(p->state_dir);
    free(p->cache_dir);
    free(p->work_dir);
    free(p->settings_file);
    free(p->app_file);
    free(p->recent_file);
    free(p->removed_file);
    free(p->folders_file);
    *p = (FrontendPaths){0};
}

static bool paths_clone_raw(const FrontendPaths* src, FrontendPaths* dst) {
    *dst = (FrontendPaths){0};
    dst->data_dir = src->data_dir ? snx_strdup(src->data_dir) : NULL;
    dst->home_dir = src->home_dir ? snx_strdup(src->home_dir) : NULL;
    dst->recompiled_dir = src->recompiled_dir ? snx_strdup(src->recompiled_dir) : NULL;
    dst->dumps_dir = src->dumps_dir ? snx_strdup(src->dumps_dir) : NULL;
    dst->keys_path = src->keys_path ? snx_strdup(src->keys_path) : NULL;
    dst->title_keys_path = src->title_keys_path ? snx_strdup(src->title_keys_path) : NULL;
    dst->firmware_dir = src->firmware_dir ? snx_strdup(src->firmware_dir) : NULL;
    dst->users_dir = src->users_dir ? snx_strdup(src->users_dir) : NULL;
    dst->config_dir = src->config_dir ? snx_strdup(src->config_dir) : NULL;
    dst->state_dir = src->state_dir ? snx_strdup(src->state_dir) : NULL;
    dst->cache_dir = src->cache_dir ? snx_strdup(src->cache_dir) : NULL;
    dst->work_dir = src->work_dir ? snx_strdup(src->work_dir) : NULL;
    dst->settings_file = src->settings_file ? snx_strdup(src->settings_file) : NULL;
    dst->app_file = src->app_file ? snx_strdup(src->app_file) : NULL;
    dst->recent_file = src->recent_file ? snx_strdup(src->recent_file) : NULL;
    dst->removed_file = src->removed_file ? snx_strdup(src->removed_file) : NULL;
    dst->folders_file = src->folders_file ? snx_strdup(src->folders_file) : NULL;
    if ((src->data_dir && !dst->data_dir) || (src->home_dir && !dst->home_dir) ||
        (src->recompiled_dir && !dst->recompiled_dir) || (src->dumps_dir && !dst->dumps_dir) ||
        (src->keys_path && !dst->keys_path) || (src->title_keys_path && !dst->title_keys_path) ||
        (src->firmware_dir && !dst->firmware_dir) || (src->users_dir && !dst->users_dir) ||
        (src->config_dir && !dst->config_dir) || (src->state_dir && !dst->state_dir) ||
        (src->cache_dir && !dst->cache_dir) || (src->work_dir && !dst->work_dir) ||
        (src->settings_file && !dst->settings_file) || (src->app_file && !dst->app_file) ||
        (src->recent_file && !dst->recent_file) || (src->removed_file && !dst->removed_file) ||
        (src->folders_file && !dst->folders_file)) {
        hf_paths_free(dst);
        return false;
    }
    return true;
}

bool hf_clone_paths(FrontendPaths* dst) {
    pthread_mutex_lock(&frontend.lock);
    bool ok = frontend.initialized && paths_clone_raw(&frontend.paths, dst);
    pthread_mutex_unlock(&frontend.lock);
    return ok;
}

GuiSettings* hf_settings_locked(void) { return &frontend.settings; }

const char* hf_settings_list_locked(void) { return frontend.settings_list ? frontend.settings_list : ""; }

void hf_refresh_settings_locked(void) {
    if (frontend.paths.settings_file) {
        char old_notice[512] = {0};
        gui_settings_reset(&frontend.settings, -1);
        gui_settings_load(&frontend.settings, frontend.paths.settings_file, old_notice, sizeof old_notice);
    }
    hf_load_app_gpu_options(frontend.paths.app_file, frontend.gpu_driver, sizeof frontend.gpu_driver,
                            frontend.freedreno, sizeof frontend.freedreno);
}

void hf_gpu_options_locked(char* driver, size_t driver_size, char* freedreno, size_t freedreno_size) {
    if (driver && driver_size) snprintf(driver, driver_size, "%s", frontend.gpu_driver);
    if (freedreno && freedreno_size) snprintf(freedreno, freedreno_size, "%s", frontend.freedreno);
}

bool hf_save_layout_global(void) {
    pthread_mutex_lock(&frontend.lock);
    bool global = true;
    if (frontend.initialized) {
        hf_refresh_settings_locked();
        const char* val = gui_settings_value(&frontend.settings, "save_layout");
        global = !val || strcmp(val, "game") != 0;
    }
    pthread_mutex_unlock(&frontend.lock);
    return global;
}

char* hf_json_error(const char* reason, const char* message) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return snx_strdup("{\"ok\":false,\"message\":\"内存不足\"}");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", false);
    if (reason && *reason) yyjson_mut_obj_add_strcpy(doc, root, "reason", reason);
    yyjson_mut_obj_add_strcpy(doc, root, "message", message && *message ? message : "未知错误");
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : snx_strdup("{\"ok\":false,\"message\":\"JSON 序列化失败\"}");
}

char* hf_json_ok(void) { return snx_strdup("{\"ok\":true}"); }

napi_value hf_napi_json_string(napi_env env, const char* text) {
    napi_value value = NULL;
    const char* safe = text ? text : "{\"ok\":false,\"message\":\"内部错误\"}";
    napi_create_string_utf8(env, safe, NAPI_AUTO_LENGTH, &value);
    return value;
}

napi_value hf_napi_resolved_json(napi_env env, const char* text) {
    napi_deferred deferred = NULL;
    napi_value promise = NULL;
    if (napi_create_promise(env, &deferred, &promise) != napi_ok) return NULL;
    napi_resolve_deferred(env, deferred, hf_napi_json_string(env, text));
    return promise;
}

bool hf_napi_get_string(napi_env env, napi_value value, char* out, size_t out_size) {
    if (!out || out_size == 0) return false;
    napi_valuetype type = napi_undefined;
    size_t len = 0;
    if (napi_typeof(env, value, &type) != napi_ok || type != napi_string) return false;
    if (napi_get_value_string_utf8(env, value, NULL, 0, &len) != napi_ok || len >= out_size) return false;
    size_t copied = 0;
    if (napi_get_value_string_utf8(env, value, out, out_size, &copied) != napi_ok) return false;
    return strlen(out) == copied;
}

bool hf_napi_get_string_alloc(napi_env env, napi_value value, char** out, size_t max_len) {
    *out = NULL;
    napi_valuetype type = napi_undefined;
    size_t len = 0;
    if (napi_typeof(env, value, &type) != napi_ok || type != napi_string) return false;
    if (napi_get_value_string_utf8(env, value, NULL, 0, &len) != napi_ok || len > max_len) return false;
    char* buf = (char*)malloc(len + 1);
    if (!buf) return false;
    size_t copied = 0;
    if (napi_get_value_string_utf8(env, value, buf, len + 1, &copied) != napi_ok || strlen(buf) != copied) {
        free(buf);
        return false;
    }
    *out = buf;
    return true;
}

bool hf_napi_get_int(napi_env env, napi_value value, int* out) {
    napi_valuetype type = napi_undefined;
    double d = 0;
    if (napi_typeof(env, value, &type) != napi_ok || type != napi_number) return false;
    if (napi_get_value_double(env, value, &d) != napi_ok) return false;
    if (!(d >= (double)INT_MIN && d <= (double)INT_MAX)) return false;
    int v = (int)d;
    if ((double)v != d) return false;
    *out = v;
    return true;
}

bool hf_napi_get_int64(napi_env env, napi_value value, int64_t* out) {
    napi_valuetype type = napi_undefined;
    double d = 0;
    if (napi_typeof(env, value, &type) != napi_ok || type != napi_number) return false;
    if (napi_get_value_double(env, value, &d) != napi_ok) return false;
    if (!(d >= -9007199254740991.0 && d <= 9007199254740991.0)) return false;
    int64_t v = (int64_t)d;
    if ((double)v != d) return false;
    *out = v;
    return true;
}

bool hf_napi_get_bool(napi_env env, napi_value value, bool* out) {
    napi_valuetype type = napi_undefined;
    if (napi_typeof(env, value, &type) != napi_ok || type != napi_boolean) return false;
    return napi_get_value_bool(env, value, out) == napi_ok;
}

void hf_load_app_gpu_options(const char* app_file, char* driver, size_t driver_size, char* freedreno,
                             size_t freedreno_size) {
    driver[0] = 0;
    freedreno[0] = 0;
    if (!app_file) return;
    char *text = NULL, why[512] = {0};
    size_t bytes = 0;
    if (snx_config_read(app_file, &text, &bytes, why, sizeof why) <= 0 || !text) {
        free(text);
        return;
    }
    SnxIni ini;
    char *key = NULL, *value = NULL;
    snx_ini_start(&ini, text);
    while (snx_ini_next(&ini, &key, &value)) {
        if (!strcmp(ini.section, "app") && !strcmp(key, "gpu_driver")) {
            if (!*value || (snx_gpu_driver_id_valid(value) && strlen(value) < driver_size))
                snprintf(driver, driver_size, "%s", value);
        } else if (!strcmp(ini.section, "app") && !strcmp(key, "freedreno_env")) {
            if (strlen(value) < freedreno_size) snprintf(freedreno, freedreno_size, "%s", value);
        }
    }
    free(text);
}

char* hf_absolute_or_dup(const char* path) {
    if (!path) return snx_strdup("");
    char* abs = snx_absolute(path);
    return abs ? abs : snx_strdup(path);
}

bool hf_path_inside_dir(const char* path, const char* parent_dir, bool allow_same) {
    if (!path || !*path || !parent_dir || !*parent_dir) return false;
    if (snx_is_link(path)) return false;
    char* real_parent = realpath(parent_dir, NULL);
    if (!real_parent) return false;
    char* real_path = realpath(path, NULL);
    if (!real_path) {
        free(real_parent);
        return false;
    }
    size_t plen = strlen(real_parent);
    while (plen > 1 && real_parent[plen - 1] == '/') real_parent[--plen] = 0;
    size_t tlen = strlen(real_path);
    while (tlen > 1 && real_path[tlen - 1] == '/') real_path[--tlen] = 0;

    bool inside = false;
    if (tlen == plen && !strcmp(real_path, real_parent)) {
        inside = allow_same;
    } else if (tlen > plen && !strncmp(real_path, real_parent, plen)) {
        inside = (plen == 1 && real_parent[0] == '/') || real_path[plen] == '/';
    }
    free(real_path);
    free(real_parent);
    return inside;
}

bool hf_safe_leaf_name(const char* name) {
    if (!name || !*name || strlen(name) > 240 || !strcmp(name, ".") || !strcmp(name, "..")) return false;
    for (const unsigned char* p = (const unsigned char*)name; *p; ++p)
        if (*p < 32 || *p == 127 || *p == '/' || *p == '\\' || *p == ':') return false;
    return true;
}

void hf_made_free(MadeGames* made) {
    if (!made) return;
    for (size_t i = 0; i < made->count; ++i) {
        free(made->game[i].program);
        free(made->game[i].dump);
    }
    free(made->game);
    *made = (MadeGames){0};
}

static void made_add(MadeGames* made, const char* folder, const char* name, char* program) {
    int recorded = 0;
    char* dump = snx_game_source(folder, name, &recorded);
    if (!recorded || !dump) {
        free(program);
        free(dump);
        return;
    }
    MadeGame* grown = (MadeGame*)realloc(made->game, (made->count + 1) * sizeof *grown);
    if (!grown) {
        free(program);
        free(dump);
        return;
    }
    made->game = grown;
    made->game[made->count++] = (MadeGame){program, dump};
}

void hf_made_read_dir(MadeGames* made, const char* dir, bool addons) {
    char** names = NULL;
    size_t count = 0;
    if (!dir || snx_list_dir(dir, &names, &count) || !count) return;
    for (size_t i = 0; i < count; ++i) {
        char* program = gui_folder_game(dir, names[i]);
        if (!program) continue;
        char* folder = snx_path_join(dir, names[i]);
        if (!folder) {
            free(program);
            continue;
        }
        if (!addons) {
            made_add(made, folder, names[i], program);
        } else {
            GuiGames list = {0};
            if (gui_game_addons(program, &list)) {
                for (size_t j = 0; j < list.count; ++j)
                    made_add(made, folder, list.names[j], snx_strdup(program));
            }
            gui_games_free(&list);
            free(program);
        }
        free(folder);
    }
    snx_free_strings(names, count);
}

const char* hf_made_program(const MadeGames* made, const char* dump) {
    if (!made || !dump) return NULL;
    for (size_t i = 0; i < made->count; ++i)
        if (snx_same_file(made->game[i].dump, dump)) return made->game[i].program;
    /* Match main.c OHOS rule: a dump picked outside dumps/ was copied there under the same basename. */
    const char* leaf = snx_path_leaf(dump);
    if (*leaf) {
        for (size_t i = 0; i < made->count; ++i)
            if (!strcasecmp(snx_path_leaf(made->game[i].dump), leaf)) return made->game[i].program;
    }
    return NULL;
}

void hf_removed_free(RemovedList* removed) {
    if (!removed) return;
    snx_free_strings(removed->items, removed->count);
    *removed = (RemovedList){0};
}

bool hf_removed_has(const RemovedList* removed, const char* path) {
    for (size_t i = 0; removed && path && i < removed->count; ++i)
        if (!strcmp(removed->items[i], path) ||
            (!strcmp(snx_path_leaf(removed->items[i]), snx_path_leaf(path)) && snx_same_file(removed->items[i], path)))
            return true;
    return false;
}

void hf_removed_load(RemovedList* removed, const char* file) {
    *removed = (RemovedList){0};
    if (!file) return;
    char *text = NULL, why[512] = {0};
    size_t size = 0;
    if (snx_config_read(file, &text, &size, why, sizeof why) <= 0 || !text) {
        if (why[0]) fprintf(stderr, "HarmonyOS frontend: cannot read removed.txt (%s): %s\n", file, why);
        free(text);
        return;
    }
    for (char *line = text, *next; line && *line; line = next) {
        char* end = line + strcspn(line, "\r\n");
        next = end + strspn(end, "\r\n");
        *end = 0;
        if (*line && !hf_removed_has(removed, line)) {
            char** grown = (char**)realloc(removed->items, (removed->count + 1) * sizeof *grown);
            if (!grown) break;
            removed->items = grown;
            removed->items[removed->count++] = snx_strdup(line);
        }
    }
    free(text);
}

bool hf_removed_save(const RemovedList* removed, const char* file, char* error, size_t error_size) {
    if (!file || !*file) {
        if (error && error_size) snprintf(error, error_size, "隐藏列表文件路径无效");
        return false;
    }
    size_t total = 1;
    for (size_t i = 0; i < removed->count; ++i) total += strlen(removed->items[i]) + 1;
    char* buf = (char*)malloc(total);
    if (!buf) {
        if (error && error_size) snprintf(error, error_size, "内存不足");
        return false;
    }
    size_t pos = 0;
    for (size_t i = 0; i < removed->count; ++i) {
        size_t len = strlen(removed->items[i]);
        memcpy(buf + pos, removed->items[i], len);
        pos += len;
        buf[pos++] = '\n';
    }
    buf[pos] = 0;
    char why[512] = {0};
    bool ok = snx_config_write(file, ".new", buf, pos, why, sizeof why) == 0;
    free(buf);
    if (!ok && error && error_size) snprintf(error, error_size, "%s", why[0] ? why : "无法保存隐藏列表");
    return ok;
}

static bool scan_made_dump(const char* path, const void* user) {
    const ScanContext* ctx = (const ScanContext*)user;
    return hf_made_program(&ctx->made, path) != NULL || hf_made_program(&ctx->addons, path) != NULL;
}

static char* scan_title_ini_path(const FrontendPaths* paths, const char* dump_path) {
    const char* name = snx_path_leaf(dump_path);
    if (!gui_is_dump(name) || snx_ends_with_nocase(name, ".nro")) return NULL;
    char* dir = snx_launcher_dump_icon_dir(paths->cache_dir, paths->keys_path, dump_path);
    if (!dir) return NULL;
    char* ini = snx_path_join(dir, "title.ini");
    free(dir);
    return ini;
}

static bool scan_dump_titled(const char* path, const void* user, GuiDumpTitle* title) {
    const ScanContext* ctx = (const ScanContext*)user;
    char* ini = scan_title_ini_path(ctx->paths, path);
    bool known = ini && gui_dump_title(ini, title);
    free(ini);
    return known;
}

static bool scan_removed_listed(const char* path, const void* user) {
    const ScanContext* ctx = (const ScanContext*)user;
    return hf_removed_has(&ctx->removed, path);
}

void hf_rows_free(GameRowList* list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; ++i) {
        free(list->rows[i].id);
        free(list->rows[i].path);
        free(list->rows[i].title);
        free(list->rows[i].icon);
        free(list->rows[i].source_path);
    }
    free(list->rows);
    *list = (GameRowList){0};
}

void hf_addon_sets_free(AddonSetList* list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; ++i) {
        free(list->sets[i].name);
        free(list->sets[i].program);
        free(list->sets[i].dump);
        snx_free_strings(list->sets[i].files, list->sets[i].count);
    }
    free(list->sets);
    *list = (AddonSetList){0};
}

void hf_addon_summary(const AddonSetRow* set, char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (!set || set->count == 0) return;
    size_t dlc_count = set->has_update ? (set->count > 0 ? set->count - 1 : 0) : set->count;
    if (set->has_update && dlc_count > 0) {
        if (set->update_version[0])
            snprintf(out, out_size, "更新 %s + %zu 个 DLC", set->update_version, dlc_count);
        else
            snprintf(out, out_size, "1 个更新 + %zu 个 DLC", dlc_count);
    } else if (set->has_update) {
        if (set->update_version[0])
            snprintf(out, out_size, "更新 %s", set->update_version);
        else
            snprintf(out, out_size, "1 个更新");
    } else {
        snprintf(out, out_size, "%zu 个 DLC", dlc_count);
    }
}

static bool is_supported_icon(const char* path) {
    if (!path || !*path || !snx_is_file(path)) return false;
    return snx_ends_with_nocase(path, ".jpg") || snx_ends_with_nocase(path, ".jpeg") ||
           snx_ends_with_nocase(path, ".png");
}

static void read_program_version(const char* program, char out[32]) {
    out[0] = 0;
    if (!program) return;
    char* base = snx_launcher_program_base(program);
    if (!base) return;
    char* nacp_path = snx_format("%s_data/control.nacp", base);
    free(base);
    if (!nacp_path) return;
    size_t size = 0;
    unsigned char* bytes = snx_is_file(nacp_path) ? (unsigned char*)snx_read_file(nacp_path, &size) : NULL;
    if (bytes) {
        if (!snx_nacp_version(bytes, size, out, 32)) out[0] = 0;
        free(bytes);
    }
    free(nacp_path);
}

static void read_recompiled_title_id(const char* program, char out[17]) {
    out[0] = 0;
    if (!program) return;
    char* folder = snx_dirname(program);
    if (!folder) return;
    const char* leaf = snx_path_leaf(folder);
    SnxU64 tid = 0;
    if (snx_title_parse(leaf, &tid)) snx_title_text(tid, out);
    free(folder);
}

static int find_recent_rank(const GuiRecent* recent, const char* path) {
    for (int i = 0; i < recent->count; ++i)
        if (!strcmp(recent->game[i].path, path) || snx_same_file(recent->game[i].path, path)) return i;
    return -1;
}

bool hf_scan_game_rows(const FrontendPaths* paths, GameRowList* out, AddonSetList* out_addons,
                       MadeGames* out_made, char* error, size_t error_size) {
    *out = (GameRowList){0};
    if (out_addons) *out_addons = (AddonSetList){0};
    if (out_made) *out_made = (MadeGames){0};
    if (error && error_size) error[0] = 0;

    GuiGames games = {0};
    ScanContext ctx = {.paths = paths};
    GuiRecent* recent = (GuiRecent*)calloc(1, sizeof *recent);
    if (!recent) {
        if (error && error_size) snprintf(error, error_size, "扫描游戏列表失败：内存不足");
        return false;
    }
    hf_removed_load(&ctx.removed, paths->removed_file);
    if (paths->recent_file) gui_recent_load(recent, paths->recent_file);

    char scan_err[512] = {0};
    if (paths->recompiled_dir && snx_is_dir(paths->recompiled_dir)) {
        if (!gui_games_add(&games, paths->recompiled_dir, GUI_GAMES_RUN | GUI_GAMES_CIA, scan_err, sizeof scan_err))
            fprintf(stderr, "HarmonyOS frontend: scan recompiled failed (%s): %s\n", paths->recompiled_dir, scan_err);
    }
    if (paths->dumps_dir && snx_is_dir(paths->dumps_dir)) {
        scan_err[0] = 0;
        if (!gui_games_add_deep(&games, paths->dumps_dir, GUI_GAMES_DUMP | GUI_GAMES_CIA, FRONTEND_FOLDER_DEPTH,
                                scan_err, sizeof scan_err))
            fprintf(stderr, "HarmonyOS frontend: scan dumps failed (%s): %s\n", paths->dumps_dir, scan_err);
    }

    hf_made_read_dir(&ctx.made, paths->recompiled_dir, false);
    hf_made_read_dir(&ctx.addons, paths->recompiled_dir, true);

    GuiGroups groups = {
        .ready = "Recompiled",
        .dumps = "Dumps",
        .addons = "Updates and DLCs",
        .made = scan_made_dump,
        .titled = scan_dump_titled,
        .removed = scan_removed_listed,
        .user = &ctx,
    };
    if (!gui_games_group(&games, &groups)) {
        if (error && error_size) snprintf(error, error_size, "分组游戏列表失败：内存不足");
        fprintf(stderr, "HarmonyOS frontend: gui_games_group out of memory\n");
        gui_games_free(&games);
        hf_made_free(&ctx.made);
        hf_made_free(&ctx.addons);
        hf_removed_free(&ctx.removed);
        free(recent);
        return false;
    }

    GameRow* rows = games.count ? (GameRow*)calloc(games.count, sizeof *rows) : NULL;
    if (games.count && !rows) {
        if (error && error_size) snprintf(error, error_size, "分配游戏列表内存失败");
        gui_games_free(&games);
        hf_made_free(&ctx.made);
        hf_made_free(&ctx.addons);
        hf_removed_free(&ctx.removed);
        free(recent);
        return false;
    }

    AddonSetRow* addon_rows = NULL;
    size_t addon_count = 0;
    if (out_addons && games.set_count > 0) {
        addon_rows = (AddonSetRow*)calloc(games.set_count, sizeof *addon_rows);
    }

    size_t count = 0;
    for (size_t i = 0; i < games.count; ++i) {
        if (gui_games_heading(&games, i)) continue;
        const GuiAddonDumps* set = gui_games_addon_set(&games, i);
        if (set != NULL) {
            if (addon_rows && addon_count < games.set_count) {
                AddonSetRow* ar = &addon_rows[addon_count];
                if (set->game) snx_title_text(set->game, ar->title_id);
                ar->name = snx_strdup(set->name ? set->name : ar->title_id);
                ar->program = set->program ? hf_absolute_or_dup(set->program) : snx_strdup("");
                ar->dump = set->dump ? hf_absolute_or_dup(set->dump) : snx_strdup("");
                snprintf(ar->update_version, sizeof ar->update_version, "%s", set->version);
                ar->has_update = set->update;
                ar->count = set->count;
                if (set->count > 0) {
                    ar->files = (char**)calloc(set->count, sizeof *ar->files);
                    if (ar->files) {
                        for (size_t k = 0; k < set->count; ++k) ar->files[k] = hf_absolute_or_dup(set->files[k]);
                    } else {
                        ar->count = 0;
                    }
                }
                ++addon_count;
            }
            continue;
        }
        if (!games.paths[i]) continue;

        GameRow* row = &rows[count];
        bool is_dump = gui_games_dumps_group(&games, i);
        char* abs_path = hf_absolute_or_dup(games.paths[i]);
        row->id = snx_strdup(abs_path);
        row->path = abs_path;
        row->is_dump = is_dump;
        row->hidden = false;
        row->recent_rank = find_recent_rank(recent, abs_path);
        row->active_job_id = hf_jobs_active_id_for_path(abs_path);

        if (!is_dump) {
            char* shown = gui_game_shown(abs_path);
            row->title = shown && *shown ? shown : snx_strdup(games.shown[i] ? games.shown[i] : snx_path_leaf(abs_path));
            if (shown != row->title) free(shown);

            read_recompiled_title_id(abs_path, row->title_id);
            row->size_bytes = snx_is_file(abs_path) ? snx_file_size(abs_path) : 0;

            char* played = gui_game_folder(abs_path) ? snx_launcher_played_program(abs_path) : snx_strdup(abs_path);
            const char* active_prog = played ? played : abs_path;
            read_program_version(active_prog, row->version);
            if (!row->version[0] && strcmp(active_prog, abs_path)) read_program_version(abs_path, row->version);

            char missing_src[SNX_PATH_SIZE] = {0};
            if (gui_game_source_missing(abs_path, paths->work_dir, missing_src, sizeof missing_src)) {
                row->state = "sourceMissing";
                row->source_path = snx_strdup(missing_src);
            } else {
                row->source_path = snx_strdup("");
                if (snx_launcher_made_here(active_prog))
                    row->state = "ready";
                else
                    row->state = "needsRecompile";
            }
            free(played);

            char* icon = gui_game_icon(abs_path);
            if (icon && is_supported_icon(icon)) row->icon = hf_absolute_or_dup(icon);
            free(icon);

            if (!row->icon && paths->cache_dir && paths->keys_path) {
                char* folder = snx_dirname(abs_path);
                const char* leaf = folder ? snx_path_leaf(folder) : NULL;
                int recorded = 0;
                char* source = folder && leaf ? snx_game_source(folder, leaf, &recorded) : NULL;
                if (recorded && source && snx_is_link(source)) {
                    char* target = snx_link_target(source);
                    if (target) {
                        free(source);
                        source = target;
                    }
                }
                if (source && snx_is_file(source)) {
                    char* abs_source = hf_absolute_or_dup(source);
                    char* icon_dir = NULL;
                    if (abs_source) {
                        icon_dir = snx_launcher_dump_icon_dir(paths->cache_dir, paths->keys_path, abs_source);
                    }
                    free(abs_source);
                    if (icon_dir) {
                        char* jpg = snx_path_join(icon_dir, "icon.jpg");
                        if (jpg && snx_is_file(jpg)) {
                            row->icon = hf_absolute_or_dup(jpg);
                        } else {
                            char* png = snx_path_join(icon_dir, "icon.png");
                            if (png && snx_is_file(png)) row->icon = hf_absolute_or_dup(png);
                            free(png);
                        }
                        free(jpg);
                        free(icon_dir);
                    }
                }
                free(source);
                free(folder);
            }

            GuiGames addon_list = {0};
            row->addons = gui_game_addons(abs_path, &addon_list) ? addon_list.count : 0;
            gui_games_free(&addon_list);
        } else {
            row->state = "notRecompiled";
            row->addons = 0;
            row->size_bytes = snx_is_file(abs_path) ? snx_file_size(abs_path) : 0;
            row->source_path = snx_strdup("");

            GuiDumpTitle dt = {0};
            char* icon_dir = snx_launcher_dump_icon_dir(paths->cache_dir, paths->keys_path, abs_path);
            char* tini = icon_dir ? snx_path_join(icon_dir, "title.ini") : NULL;
            bool has_title_ini = tini && gui_dump_title(tini, &dt);
            free(tini);

            if (has_title_ini) {
                if (dt.name[0]) row->title = snx_strdup(dt.name);
                if (dt.game) snx_title_text(dt.game, row->title_id);
                else if (dt.title) snx_title_text(dt.title, row->title_id);
                if (dt.display[0]) snprintf(row->version, sizeof row->version, "%s", dt.display);
            }
            if (!row->title) {
                if (snx_extracted_game(abs_path)) {
                    char* shown = gui_game_shown(abs_path);
                    if (shown && *shown) row->title = shown;
                    else free(shown);
                }
                if (!row->title) {
                    const char* fallback = snx_path_leaf(abs_path);
                    row->title = snx_strdup(*fallback ? fallback : (games.shown[i] ? games.shown[i] : abs_path));
                }
            }
            if (icon_dir) {
                char* jpg = snx_path_join(icon_dir, "icon.jpg");
                if (jpg && snx_is_file(jpg)) {
                    row->icon = hf_absolute_or_dup(jpg);
                } else {
                    char* png = snx_path_join(icon_dir, "icon.png");
                    if (png && snx_is_file(png)) row->icon = hf_absolute_or_dup(png);
                    free(png);
                }
                free(jpg);
                free(icon_dir);
            }
            if (!row->icon && snx_extracted_game(abs_path)) {
                char* icon = gui_game_icon(abs_path);
                if (icon && is_supported_icon(icon)) row->icon = hf_absolute_or_dup(icon);
                free(icon);
            }
        }
        if (!row->icon) row->icon = snx_strdup("");
        if (!row->source_path) row->source_path = snx_strdup("");
        ++count;
    }

    {
        bool has_recompiled_title = false;
        for (size_t i = 0; i < count; ++i)
            if (!rows[i].is_dump && rows[i].title_id[0] != '\0') {
                has_recompiled_title = true;
                break;
            }
        if (has_recompiled_title) {
            unsigned char* drop = (unsigned char*)calloc(count, 1);
            if (drop) {
                for (size_t i = 0; i < count; ++i) {
                    if (!rows[i].is_dump || rows[i].title_id[0] == '\0') continue;
                    for (size_t j = 0; j < count; ++j) {
                        if (!rows[j].is_dump && rows[j].title_id[0] != '\0' &&
                            strcasecmp(rows[j].title_id, rows[i].title_id) == 0) {
                            drop[i] = 1;
                            break;
                        }
                    }
                }
                size_t write = 0;
                for (size_t i = 0; i < count; ++i) {
                    if (drop[i]) {
                        free(rows[i].id);
                        free(rows[i].path);
                        free(rows[i].title);
                        free(rows[i].icon);
                        free(rows[i].source_path);
                        continue;
                    }
                    if (write != i) rows[write] = rows[i];
                    ++write;
                }
                count = write;
                free(drop);
            }
        }
    }

    out->rows = rows;
    out->count = count;
    if (out_addons) {
        out_addons->sets = addon_rows;
        out_addons->count = addon_count;
    }
    if (out_made) {
        *out_made = ctx.made;
        ctx.made = (MadeGames){0};
    }

    gui_games_free(&games);
    hf_made_free(&ctx.made);
    hf_made_free(&ctx.addons);
    hf_removed_free(&ctx.removed);
    free(recent);
    return true;
}

static char* serialize_game_rows(const GameRowList* list, const AddonSetList* addons) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error(NULL, "生成游戏列表 JSON 失败：内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);

    yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, root, "games");
    for (size_t i = 0; i < list->count; ++i) {
        const GameRow* r = &list->rows[i];
        yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, arr);
        yyjson_mut_obj_add_strcpy(doc, item, "id", r->id ? r->id : "");
        yyjson_mut_obj_add_strcpy(doc, item, "path", r->path ? r->path : "");
        yyjson_mut_obj_add_strcpy(doc, item, "title", r->title ? r->title : "");
        yyjson_mut_obj_add_strcpy(doc, item, "titleId", r->title_id);
        yyjson_mut_obj_add_strcpy(doc, item, "version", r->version);
        yyjson_mut_obj_add_str(doc, item, "kind", r->is_dump ? "dump" : "recompiled");
        yyjson_mut_obj_add_str(doc, item, "state", r->state ? r->state : "notRecompiled");
        yyjson_mut_obj_add_strcpy(doc, item, "icon", r->icon ? r->icon : "");
        yyjson_mut_obj_add_int(doc, item, "recentRank", r->recent_rank);
        yyjson_mut_obj_add_uint(doc, item, "addons", (uint64_t)r->addons);
        yyjson_mut_obj_add_bool(doc, item, "hidden", r->hidden);
        yyjson_mut_obj_add_uint(doc, item, "sizeBytes", r->size_bytes);
        yyjson_mut_obj_add_strcpy(doc, item, "sourcePath", r->source_path ? r->source_path : "");
        yyjson_mut_obj_add_uint(doc, item, "activeJobId", (uint64_t)r->active_job_id);
    }

    yyjson_mut_val* aarr = yyjson_mut_obj_add_arr(doc, root, "addonSets");
    if (addons) {
        for (size_t i = 0; i < addons->count; ++i) {
            const AddonSetRow* s = &addons->sets[i];
            yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, aarr);
            yyjson_mut_obj_add_strcpy(doc, item, "titleId", s->title_id);
            yyjson_mut_obj_add_strcpy(doc, item, "name", s->name ? s->name : "");
            yyjson_mut_obj_add_strcpy(doc, item, "program", s->program ? s->program : "");
            yyjson_mut_obj_add_strcpy(doc, item, "dump", s->dump ? s->dump : "");
            yyjson_mut_obj_add_strcpy(doc, item, "updateVersion", s->update_version);
            yyjson_mut_obj_add_uint(doc, item, "count", (uint64_t)s->count);
            yyjson_mut_val* files = yyjson_mut_obj_add_arr(doc, item, "files");
            for (size_t k = 0; k < s->count; ++k)
                yyjson_mut_arr_add_strcpy(doc, files, s->files[k] ? s->files[k] : "");
        }
    }

    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error(NULL, "序列化游戏列表 JSON 失败");
}

napi_value gui_harmony_frontend_init(napi_env env, napi_callback_info info) {
    (void)info;
    pthread_mutex_lock(&frontend.lock);
    if (frontend.initialized && frontend.init_json) {
        napi_value cached = hf_napi_json_string(env, frontend.init_json);
        pthread_mutex_unlock(&frontend.lock);
        return cached;
    }

    const char* root = gui_harmony_own_folder();
    if (!root || !*root) {
        pthread_mutex_unlock(&frontend.lock);
        fprintf(stderr, "HarmonyOS frontend: frontendInit called before configure()\n");
        char* err = hf_json_error(NULL, "原生存储尚未配置，请先调用 configure()");
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }

    /* Follow M0_SUMMARY §3 initialization order: stdio buffering -> log -> hooks -> i18n -> paths -> settings. */
    setvbuf(stdout, NULL, _IOLBF, BUFSIZ);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (gui_harmony_log_start()) {
        int code = errno;
        pthread_mutex_unlock(&frontend.lock);
        char msg[512];
        snprintf(msg, sizeof msg, "无法初始化会话日志：%s (errno=%d)", strerror(code), code);
        fprintf(stderr, "HarmonyOS frontend: frontendInit log_start failed: %s (errno=%d)\n", strerror(code), code);
        char* err = hf_json_error(NULL, msg);
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }

    snx_switch_menu_hooks();

    snx_tr_languages(snx_gui_languages, snx_gui_language_count);
    int zh = snx_tr_find(FRONTEND_LANGUAGE);
    if (zh > 0) snx_tr_use(zh);
    snx_ui_tr_set(snx_tr);
    {
        SnxUiFont ui_font = {gui_menu_glyph, gui_glyph_cols, gui_glyph_rows, gui_glyph_count(),
                             256 + 2 * GUI_ICON_COUNT};
        ui_font_set(&ui_font);
    }

    FrontendPaths paths = {0};
    paths.data_dir = snx_strdup(root);
    paths.home_dir = snx_strdup(root);
    paths.recompiled_dir = snx_recompiled_dir(paths.data_dir);
    paths.dumps_dir = snx_path_join(paths.data_dir, "dumps");
    if (paths.dumps_dir && !snx_is_dir(paths.dumps_dir) && snx_mkdirs(paths.dumps_dir)) {
        fprintf(stderr, "HarmonyOS frontend: cannot create dumps directory %s\n", paths.dumps_dir);
    }
    char* keys_dir = snx_keys_dir(paths.data_dir);
    paths.keys_path = keys_dir ? snx_path_join(keys_dir, "prod.keys") : NULL;
    paths.title_keys_path = keys_dir ? snx_path_join(keys_dir, "title.keys") : NULL;
    free(keys_dir);
    char* system_dir = snx_path_join(paths.data_dir, "system");
    paths.firmware_dir = system_dir ? snx_path_join(system_dir, "archives") : NULL;
    free(system_dir);
    if (paths.firmware_dir && !snx_is_dir(paths.firmware_dir)) snx_mkdirs(paths.firmware_dir);
    paths.users_dir = snx_users_dir(paths.home_dir);
    paths.config_dir = snx_menu_dir(paths.home_dir, SNX_USER_CONFIG);
    paths.state_dir = snx_menu_dir(paths.home_dir, SNX_USER_STATE);
    paths.cache_dir = snx_menu_dir(paths.home_dir, SNX_USER_CACHE);
    if (paths.config_dir) snx_mkdirs(paths.config_dir);
    if (paths.state_dir) snx_mkdirs(paths.state_dir);
    if (paths.cache_dir) snx_mkdirs(paths.cache_dir);
    char* work_base = snx_path_join(paths.data_dir, "work");
    paths.work_dir = work_base ? snx_user_path(work_base, SNX_USER_CACHE) : NULL;
    free(work_base);
    paths.settings_file = paths.config_dir ? snx_path_join(paths.config_dir, "settings.ini") : NULL;
    paths.app_file = paths.config_dir ? snx_path_join(paths.config_dir, "app.ini") : NULL;
    paths.recent_file = paths.state_dir ? snx_path_join(paths.state_dir, "recent.txt") : NULL;
    paths.removed_file = paths.state_dir ? snx_path_join(paths.state_dir, "removed.txt") : NULL;
    paths.folders_file = paths.config_dir ? snx_path_join(paths.config_dir, "folders.txt") : NULL;

    if (!paths.data_dir || !paths.recompiled_dir || !paths.dumps_dir || !paths.keys_path || !paths.config_dir ||
        !paths.state_dir || !paths.cache_dir || !paths.settings_file || !paths.recent_file || !paths.removed_file) {
        hf_paths_free(&paths);
        pthread_mutex_unlock(&frontend.lock);
        fprintf(stderr, "HarmonyOS frontend: frontendInit path initialization failed\n");
        char* err = hf_json_error(NULL, "初始化原生存储路径失败");
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }

    /* Load GuiSettings matching main.c settings_of(). */
    char* list = snx_menu_settings ? snx_menu_settings() : NULL;
    GuiSettings loaded = {0};
    if (gui_settings_read(&loaded, list ? list : "")) {
        free(list);
        hf_paths_free(&paths);
        pthread_mutex_unlock(&frontend.lock);
        fprintf(stderr, "HarmonyOS frontend: gui_settings_read failed\n");
        char* err = hf_json_error(NULL, "加载原生设置项失败（内存不足）");
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }
    gui_settings_always(&loaded, "fullscreen", "1");
    gui_settings_always(&loaded, "controls", "2");
    gui_settings_mark(&loaded);
    char old_notice[1024] = {0};
    if (gui_settings_load(&loaded, paths.settings_file, old_notice, sizeof old_notice) && old_notice[0])
        fprintf(stderr, "HarmonyOS frontend: settings notice (%s): %s\n", paths.settings_file, old_notice);

    hf_load_app_gpu_options(paths.app_file, frontend.gpu_driver, sizeof frontend.gpu_driver, frontend.freedreno,
                            sizeof frontend.freedreno);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* init_json = NULL;
    if (doc) {
        yyjson_mut_val* obj = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, obj);
        yyjson_mut_obj_add_bool(doc, obj, "ok", true);
        yyjson_mut_obj_add_strcpy(doc, obj, "root", paths.data_dir);
        yyjson_mut_obj_add_str(doc, obj, "language", FRONTEND_LANGUAGE);
        init_json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    if (!init_json) {
        gui_settings_free(&loaded);
        free(list);
        hf_paths_free(&paths);
        pthread_mutex_unlock(&frontend.lock);
        fprintf(stderr, "HarmonyOS frontend: frontendInit JSON serialization failed\n");
        char* err = hf_json_error(NULL, "生成初始化结果 JSON 失败");
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }

    hf_paths_free(&frontend.paths);
    frontend.paths = paths;
    gui_settings_free(&frontend.settings);
    free(frontend.settings_list);
    frontend.settings = loaded;
    frontend.settings_list = list;
    free(frontend.init_json);
    frontend.init_json = init_json;
    frontend.initialized = true;

    uint64_t orphan_freed = 0;
    size_t orphan_removed = 0;
    hf_cleanup_orphan_temp_files(&frontend.paths, true, &orphan_freed, &orphan_removed);
    if (orphan_removed > 0) {
        fprintf(stderr, "HarmonyOS frontend: startup swept %zu orphan temp files (%llu bytes)\n",
                orphan_removed, (unsigned long long)orphan_freed);
    }
    fprintf(stderr, "HarmonyOS frontend: frontendInit ok; root=%s; language=%s\n", frontend.paths.data_dir,
            FRONTEND_LANGUAGE);
    napi_value result = hf_napi_json_string(env, frontend.init_json);
    pthread_mutex_unlock(&frontend.lock);
    hf_jobs_init();
    return result;
}

napi_value gui_harmony_storage_status(napi_env env, napi_callback_info info) {
    (void)info;
    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        fprintf(stderr, "HarmonyOS frontend: storageStatus called before frontendInit()\n");
        char* err = hf_json_error(NULL, "前端尚未初始化，请先调用 frontendInit()");
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }

    bool keys_installed = paths.keys_path && snx_is_file(paths.keys_path);
    bool title_keys_installed = paths.title_keys_path && snx_is_file(paths.title_keys_path);
    size_t firmware_ncas = hf_count_firmware_ncas(paths.firmware_dir);
    bool firmware_installed = firmware_ncas > 0;
    SnxU64 free_bytes = 0, total_bytes = 0;
    if (snx_disk_room(paths.data_dir, &free_bytes, &total_bytes)) {
        int code = errno;
        fprintf(stderr, "HarmonyOS frontend: snx_disk_room failed for %s: %s (errno=%d)\n", paths.data_dir,
                strerror(code), code);
        char msg[512];
        snprintf(msg, sizeof msg, "无法读取存储可用空间：%s (errno=%d)", strerror(code), code);
        hf_paths_free(&paths);
        char* err = hf_json_error(NULL, msg);
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* text = NULL;
    if (doc) {
        yyjson_mut_val* obj = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, obj);
        yyjson_mut_obj_add_bool(doc, obj, "ok", true);
        yyjson_mut_obj_add_bool(doc, obj, "keysInstalled", keys_installed);
        yyjson_mut_obj_add_strcpy(doc, obj, "keysPath", paths.keys_path ? paths.keys_path : "");
        yyjson_mut_obj_add_bool(doc, obj, "titleKeysInstalled", title_keys_installed);
        yyjson_mut_obj_add_strcpy(doc, obj, "titleKeysPath", paths.title_keys_path ? paths.title_keys_path : "");
        yyjson_mut_obj_add_bool(doc, obj, "firmwareInstalled", firmware_installed);
        yyjson_mut_obj_add_uint(doc, obj, "firmwareNcaCount", (uint64_t)firmware_ncas);
        yyjson_mut_obj_add_strcpy(doc, obj, "firmwareDir", paths.firmware_dir ? paths.firmware_dir : "");
        yyjson_mut_obj_add_strcpy(doc, obj, "dataDir", paths.data_dir ? paths.data_dir : "");
        yyjson_mut_obj_add_strcpy(doc, obj, "recompiledDir", paths.recompiled_dir ? paths.recompiled_dir : "");
        yyjson_mut_obj_add_strcpy(doc, obj, "dumpsDir", paths.dumps_dir ? paths.dumps_dir : "");
        yyjson_mut_obj_add_uint(doc, obj, "freeBytes", (uint64_t)free_bytes);
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    hf_paths_free(&paths);
    if (!text) {
        fprintf(stderr, "HarmonyOS frontend: storageStatus JSON serialization failed\n");
        text = hf_json_error(NULL, "生成存储状态 JSON 失败");
    }
    napi_value result = hf_napi_json_string(env, text);
    free(text);
    return result;
}

static void list_games_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((ListGamesJob*)data)->closing = true;
}

static void list_games_execute(napi_env env, void* data) {
    (void)env;
    ListGamesJob* job = (ListGamesJob*)data;
    GameRowList rows = {0};
    AddonSetList addons = {0};
    char error[512] = {0};
    if (hf_scan_game_rows(&job->paths, &rows, &addons, NULL, error, sizeof error)) {
        job->json = serialize_game_rows(&rows, &addons);
    } else {
        fprintf(stderr, "HarmonyOS frontend: listGames failed: %s\n", error);
        job->json = hf_json_error(NULL, error[0] ? error : "扫描游戏列表失败");
    }
    hf_rows_free(&rows);
    hf_addon_sets_free(&addons);
}

static void list_games_complete(napi_env env, napi_status status, void* data) {
    ListGamesJob* job = (ListGamesJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error(NULL, "游戏扫描工作线程异常结束");
            payload = fallback;
        }
        napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, payload));
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    hf_paths_free(&job->paths);
    free(job->json);
    free(job);
}

napi_value gui_harmony_list_games(napi_env env, napi_callback_info info) {
    (void)info;
    ListGamesJob* job = (ListGamesJob*)calloc(1, sizeof *job);
    if (!job) {
        fprintf(stderr, "HarmonyOS frontend: listGames out of memory\n");
        char* err = hf_json_error(NULL, "无法启动游戏扫描：内存不足");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        fprintf(stderr, "HarmonyOS frontend: listGames called before frontendInit()\n");
        char* err = hf_json_error(NULL, "前端尚未初始化，请先调用 frontendInit()");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }

    napi_value promise = NULL, name = NULL;
    napi_status status = napi_create_promise(env, &job->deferred, &promise);
    if (status == napi_ok) status = napi_create_string_utf8(env, "ScarletNX listGames", NAPI_AUTO_LENGTH, &name);
    if (status == napi_ok)
        status = napi_create_async_work(env, NULL, name, list_games_execute, list_games_complete, job, &job->work);
    if (status == napi_ok) status = napi_add_async_cleanup_hook(env, list_games_teardown, job, &job->cleanup);
    if (status == napi_ok) status = napi_queue_async_work(env, job->work);
    if (status != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        fprintf(stderr, "HarmonyOS frontend: listGames failed to queue async work (status=%d)\n", (int)status);
        char* err = hf_json_error(NULL, "无法调度游戏扫描任务");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fallback = hf_napi_resolved_json(env, err);
        free(err);
        return fallback;
    }
    return promise;
}

static napi_value prepare_launch_noop(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value undef = NULL;
    napi_get_undefined(env, &undef);
    return undef;
}

static void prepare_launch_js_cb(napi_env env, napi_value js_cb, void* context, void* data) {
    (void)js_cb;
    (void)context;
    PrepareLaunchJob* job = (PrepareLaunchJob*)data;
    if (env && job->deferred) napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, job->json));
    if (job->tsfn) napi_release_threadsafe_function(job->tsfn, napi_tsfn_release);
    hf_paths_free(&job->paths);
    free(job->json);
    free(job);
}

static int hf_read_key_int_file(const char* path, const char* key, int* out_val) {
    if (!path || !key || !snx_is_file(path)) return 0;
    size_t sz = 0;
    char* text = (char*)snx_read_file(path, &sz);
    if (!text) return 0;
    size_t klen = strlen(key);
    int found = 0;
    size_t i = 0;
    while (i < sz) {
        size_t s = i;
        while (i < sz && text[i] != '\n') ++i;
        size_t e = i;
        if (i < sz) ++i;
        while (s < e && (text[s] == ' ' || text[s] == '\t')) ++s;
        while (e > s && (text[e - 1] == '\r' || text[e - 1] == ' ' || text[e - 1] == '\t')) --e;
        if (e - s > klen && !memcmp(text + s, key, klen)) {
            size_t p = s + klen;
            while (p < e && (text[p] == ' ' || text[p] == '\t')) ++p;
            if (p < e && text[p] == '=') {
                ++p;
                while (p < e && (text[p] == ' ' || text[p] == '\t')) ++p;
                if (p < e) {
                    char buf[32];
                    size_t n = e - p;
                    if (n >= sizeof buf) n = sizeof buf - 1;
                    memcpy(buf, text + p, n);
                    buf[n] = 0;
                    *out_val = atoi(buf);
                    found = 1;
                }
            }
        }
    }
    free(text);
    return found;
}

static int hf_effective_cpu_backend(const char* match_path, const GuiSettings* global_gs) {
    int val = 0;
    if (match_path && gui_game_folder(match_path)) {
        char* folder = snx_dirname(match_path);
        const char* name = folder ? snx_path_leaf(folder) : "";
        char* ini = (folder && *name) ? snx_game_ini(folder, name) : NULL;
        char* picks = ini ? snx_game_picks(ini) : NULL;
        int hit = picks ? hf_read_key_int_file(picks, "cpu_backend", &val) : 0;
        free(picks);
        free(ini);
        free(folder);
        if (hit && val >= 0 && val <= 2) return val;
    }
    if (global_gs && global_gs->values) {
        for (int i = 0; i < global_gs->count; ++i) {
            const GuiSetting* r = &global_gs->values[i];
            if (r->key && !strcmp(r->key, "cpu_backend")) {
                if (r->values && r->word > 0 && r->values[r->word] && r->values[r->word][0]) {
                    val = atoi(r->values[r->word]);
                } else if (r->text[0]) {
                    val = atoi(r->text);
                } else if (r->def && r->def[0]) {
                    val = atoi(r->def);
                }
                if (val >= 0 && val <= 2) return val;
            }
        }
    }
    return 0;
}

static pthread_mutex_t s_dump_inspect_lock = PTHREAD_MUTEX_INITIALIZER;

bool hf_will_use_software_interpreter(const char* match_path, int* out_configured_backend, bool* out_rx_blocked) {
    int configured = 0;
    pthread_mutex_lock(&frontend.lock);
    if (frontend.initialized) {
        hf_refresh_settings_locked();
        configured = hf_effective_cpu_backend(match_path, &frontend.settings);
    }
    pthread_mutex_unlock(&frontend.lock);

    char probe_why[256] = {0};
    bool rx_blocked = snx_ohos_code_publish_probe(probe_why, sizeof probe_why) != 0;
    if (out_configured_backend) *out_configured_backend = configured;
    if (out_rx_blocked) *out_rx_blocked = rx_blocked;

    if (configured == 2) return true;
    if (configured == 0 && rx_blocked) return true;
    return false;
}

static bool inspect_dump_npdm_locked(const FrontendPaths* paths, const char* dump_path, const char* update_path,
                                     int* out_arch_bits, char out_title_id[17], bool* out_sparse_base,
                                     char* out_err, size_t err_size) {
    if (!dump_path || !snx_is_file(dump_path)) return false;
    const char* leaf = snx_path_leaf(dump_path);
    if (snx_ends_with_nocase(leaf, ".nro")) {
        unsigned char hdr[0x80] = {0};
        FILE* fp = snx_fopen(dump_path, "rb");
        if (!fp) return false;
        size_t got = fread(hdr, 1, sizeof hdr, fp);
        fclose(fp);
        if (got >= 0x80 && !memcmp(hdr + 0x10, "NRO0", 4)) {
            *out_arch_bits = 64;
            return true;
        }
        return false;
    }
    if (!snx_switch_dump_name(leaf) && !snx_is_dump(dump_path)) return false;

    const char* kpath = (paths->keys_path && snx_is_file(paths->keys_path)) ? paths->keys_path : NULL;
    const char* tkpath = (paths->title_keys_path && snx_is_file(paths->title_keys_path)) ? paths->title_keys_path : NULL;

    SnxDump d = {0};
    if (snx_dump_open(&d, dump_path, (update_path && *update_path) ? update_path : NULL, 0,
                      kpath, tkpath, paths->data_dir, 0) != 0) {
        if (out_err && err_size) snprintf(out_err, err_size, "%s", snx_hac_message());
        snx_dump_close(&d);
        return false;
    }
    if (d.game && out_title_id && !out_title_id[0]) {
        snx_title_text(d.game, out_title_id);
    }
    SnxHacFs* dfs = snx_dump_fs(&d);
    if (!dfs) {
        if (d.program.found && d.program.info.sparse_empty_exefs && out_sparse_base) {
            *out_sparse_base = true;
        }
        snx_dump_close(&d);
        return false;
    }
    if (snx_hac_fs_sparse_empty_exefs(dfs)) {
        if (out_sparse_base) *out_sparse_base = true;
        snx_hac_fs_free(dfs);
        snx_dump_close(&d);
        return true;
    }
    const SnxHacEntry* entries = NULL;
    size_t count = snx_hac_fs_files(dfs, &entries);
    bool parsed_ok = false;
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].name && !strcmp(entries[i].name, "main.npdm") &&
            entries[i].size >= 0x80 && entries[i].size <= 65536u) {
            unsigned char* nbuf = (unsigned char*)malloc((size_t)entries[i].size);
            if (nbuf) {
                if (snx_hac_fs_read(dfs, i, 0, nbuf, (size_t)entries[i].size) == 0) {
                    SnxNpdm npdm;
                    char perr[128] = {0};
                    if (snx_parse_npdm(nbuf, (size_t)entries[i].size, &npdm, perr, sizeof perr) == 0) {
                        *out_arch_bits = npdm.is64 ? 64 : 32;
                        if (npdm.title_id && out_title_id && !out_title_id[0]) {
                            snx_title_text(npdm.title_id, out_title_id);
                        }
                        parsed_ok = true;
                    }
                }
                free(nbuf);
            }
            break;
        }
    }
    snx_hac_fs_free(dfs);
    snx_dump_close(&d);
    return parsed_ok;
}

bool hf_inspect_game_arch_and_title(const FrontendPaths* paths, const GameRow* match, int* out_arch_bits,
                                    char out_title_id[17], bool* out_sparse_base, char* out_err, size_t err_size) {
    if (out_arch_bits) *out_arch_bits = 0;
    if (out_title_id) out_title_id[0] = '\0';
    if (out_sparse_base) *out_sparse_base = false;
    if (out_err && err_size) out_err[0] = '\0';
    if (!paths || !match || !match->path) return false;

    int arch = 0;
    bool sparse = false;
    char tid[17] = {0};
    if (match->title_id[0]) snprintf(tid, sizeof tid, "%s", match->title_id);

    if (!match->is_dump && gui_game_folder(match->path)) {
        char* folder = snx_dirname(match->path);
        const char* name = folder ? snx_path_leaf(folder) : "";
        if (folder && *name) {
            char npdm_path[SNX_PATH_SIZE];
            if (!snx_path_format(npdm_path, sizeof npdm_path, "%s/%s_data/exefs/main.npdm", folder, name) &&
                snx_is_file(npdm_path)) {
                size_t nsz = 0;
                unsigned char* nbuf = (unsigned char*)snx_read_file(npdm_path, &nsz);
                if (nbuf) {
                    SnxNpdm npdm;
                    char perr[128] = {0};
                    if (snx_parse_npdm(nbuf, nsz, &npdm, perr, sizeof perr) == 0) {
                        arch = npdm.is64 ? 64 : 32;
                        if (!tid[0] && npdm.title_id) snx_title_text(npdm.title_id, tid);
                    }
                    free(nbuf);
                }
            }
            if (arch == 0) {
                char nro_path[SNX_PATH_SIZE];
                if (!snx_path_format(nro_path, sizeof nro_path, "%s/%s_data/main.nro", folder, name) &&
                    snx_is_file(nro_path)) {
                    arch = 64;
                }
            }
            if (arch == 0) {
                int recorded = 0;
                char* src = snx_game_source(folder, name, &recorded);
                if (src && snx_is_file(src)) {
                    pthread_mutex_lock(&s_dump_inspect_lock);
                    inspect_dump_npdm_locked(paths, src, NULL, &arch, tid, &sparse, out_err, err_size);
                    pthread_mutex_unlock(&s_dump_inspect_lock);
                }
                free(src);
            }
        }
        free(folder);
    } else if (match->is_dump) {
        pthread_mutex_lock(&s_dump_inspect_lock);
        inspect_dump_npdm_locked(paths, match->path, NULL, &arch, tid, &sparse, out_err, err_size);
        pthread_mutex_unlock(&s_dump_inspect_lock);
    }

    if (out_arch_bits) *out_arch_bits = arch;
    if (out_title_id) snprintf(out_title_id, 17, "%s", tid);
    if (out_sparse_base) *out_sparse_base = sparse;
    return arch != 0 || sparse;
}

bool hf_is_heavy_3d_game(const char* title_id, uint64_t size_bytes) {
    /* ROM >= 2.0 GiB is almost always a commercial 3D title rather than a lightweight 2D indie/homebrew. */
    if (size_bytes >= (2ull * 1024ull * 1024ull * 1024ull)) return true;
    if (!title_id || strlen(title_id) != 16) return false;
    static const char* const heavy_titles[] = {
        "01007EF00011E000", /* Breath of the Wild */
        "0100F2C0115B6000", /* Tears of the Kingdom */
        "0100000000010000", /* Super Mario Odyssey */
        "0100152000022000", /* Mario Kart 8 Deluxe */
        "010074F013262000", /* Xenoblade Chronicles 3 */
        "0100E95004038000", /* Xenoblade Chronicles 2 */
        "0100FF500E34A000", /* Xenoblade Chronicles DE */
        "0100B04011742000", /* Monster Hunter Rise */
        "0100A3D008C5C000", /* Pokemon Scarlet */
        "01008F6008C5E000", /* Pokemon Violet */
        "01001F5010DFA000", /* Pokemon Legends: Arceus */
        "0100453009AA0000", /* Fire Emblem: Three Houses */
        "0100A6301214E000", /* Fire Emblem Engage */
        "01007300020FA000", /* Astral Chain */
        "010049900F546000", /* Kirby and the Forgotten Land */
        "01005CA01580E000", /* Persona 5 Royal */
        "010063B012DC6000", /* Shin Megami Tensei V */
    };
    for (size_t i = 0; i < sizeof heavy_titles / sizeof heavy_titles[0]; ++i) {
        if (!strcasecmp(title_id, heavy_titles[i])) return true;
    }
    return false;
}

static void sanitize_interp_stub_stem(const char* file_path, char* out, size_t out_size) {
    const char* leaf = snx_path_leaf(file_path ? file_path : "game");
    const char* dot = strrchr(leaf, '.');
    size_t len = (dot && dot > leaf) ? (size_t)(dot - leaf) : strlen(leaf);
    size_t j = 0;
    if (out_size < 8) return;
    out[j++] = 'h';
    out[j++] = 'b';
    out[j++] = '_';
    for (size_t i = 0; i < len && j + 1 < out_size && j < 48; ++i) {
        unsigned char c = (unsigned char)leaf[i];
        if (isalnum(c)) out[j++] = (char)tolower(c);
        else if (c == '_' || c == '-') out[j++] = '_';
    }
    if (j <= 3) {
        snprintf(out, out_size, "hb_game");
    } else {
        out[j] = '\0';
    }
}

static bool copy_nro_to_stub_data(const char* src_nro, const char* dst_nro, char* err, size_t err_size) {
    struct stat src_st;
    if (stat(src_nro, &src_st) != 0 || !S_ISREG(src_st.st_mode) || src_st.st_size <= 0) {
        snprintf(err, err_size, "无法读取 NRO 文件：%s", strerror(errno));
        return false;
    }
    struct stat dst_st;
    if (stat(dst_nro, &dst_st) == 0 && S_ISREG(dst_st.st_mode) && dst_st.st_size == src_st.st_size) {
        return true;
    }
    int in_fd = open(src_nro, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in_fd < 0) {
        snprintf(err, err_size, "打开 NRO 文件失败：%s", strerror(errno));
        return false;
    }
    char tmp_path[SNX_PATH_SIZE];
    snprintf(tmp_path, sizeof tmp_path, "%s.tmp", dst_nro);
    unlink(tmp_path);
    int out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        close(in_fd);
        snprintf(err, err_size, "创建 NRO 运行副本失败：%s", strerror(errno));
        return false;
    }
    size_t chunk_cap = 1024u * 1024u;
    unsigned char* buf = (unsigned char*)malloc(chunk_cap);
    bool ok = buf != NULL;
    while (ok) {
        ssize_t n = read(in_fd, buf, chunk_cap);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        size_t done = 0;
        while (done < (size_t)n) {
            ssize_t m = write(out_fd, buf + done, (size_t)n - done);
            if (m < 0 && errno == EINTR) continue;
            if (m <= 0) { ok = false; break; }
            done += (size_t)m;
        }
    }
    free(buf);
    close(in_fd);
    if (ok && fsync(out_fd) != 0) ok = false;
    if (close(out_fd) != 0) ok = false;
    if (!ok || rename(tmp_path, dst_nro) != 0) {
        unlink(tmp_path);
        snprintf(err, err_size, "同步 NRO 运行副本失败：%s", strerror(errno));
        return false;
    }
    return true;
}

static bool prepare_interpreter_dump_stub(const FrontendPaths* paths, const GameRow* match, const char* detected_tid,
                                          char** out_played, char* err, size_t err_size) {
    *out_played = NULL;
    if (!paths || !paths->recompiled_dir || !match || !match->path) {
        snprintf(err, err_size, "解释器直启参数无效");
        return false;
    }
    char stub_name[64] = {0};
    const char* raw_tid = (detected_tid && strlen(detected_tid) == 16) ? detected_tid
                        : (strlen(match->title_id) == 16 ? match->title_id : NULL);
    SnxU64 parsed_tid = 0;
    if (raw_tid && snx_title_parse(raw_tid, &parsed_tid) && parsed_tid != 0) {
        for (size_t i = 0; i < 16; ++i) stub_name[i] = (char)tolower((unsigned char)raw_tid[i]);
        stub_name[16] = '\0';
    } else {
        sanitize_interp_stub_stem(match->path, stub_name, sizeof stub_name);
    }

    char* folder = snx_path_join(paths->recompiled_dir, stub_name);
    char* stub_prog = folder ? snx_path_join(folder, stub_name) : NULL;
    char* data_dir = stub_prog ? snx_format("%s_data", stub_prog) : NULL;
    char* abs_dump = hf_absolute_or_dup(match->path);
    if (!folder || !stub_prog || !data_dir || !abs_dump || snx_mkdirs(data_dir)) {
        snprintf(err, err_size, "无法创建纯软件解释器免编译运行目录");
        free(abs_dump);
        free(data_dir);
        free(stub_prog);
        free(folder);
        return false;
    }

    /* Write a non-executable stub marker <folder>/<name> so gui_game_folder() accepts per-game settings
       and save states, while browser.c folder_game() still treats the game as not AOT-compiled. */
    if (!snx_is_file(stub_prog)) {
        static const char marker[] = "interp-stub\n";
        if (snx_write_file(stub_prog, marker, sizeof(marker) - 1) != 0) {
            snprintf(err, err_size, "无法写入解释器免编译目录标记");
            free(abs_dump);
            free(data_dir);
            free(stub_prog);
            free(folder);
            return false;
        }
    }

    (void)snx_record_folders(folder, stub_name);

    bool is_nro = snx_ends_with_nocase(snx_path_leaf(abs_dump), ".nro");
    if (is_nro) {
        char* dst_nro = snx_path_join(data_dir, "main.nro");
        bool nro_ok = dst_nro && copy_nro_to_stub_data(abs_dump, dst_nro, err, err_size);
        free(dst_nro);
        if (!nro_ok) {
            free(abs_dump);
            free(data_dir);
            free(stub_prog);
            free(folder);
            return false;
        }
    } else {
        if (snx_record_source(folder, stub_name, abs_dump) != 0) {
            snprintf(err, err_size, "无法记录游戏镜像路径（source=）");
            free(abs_dump);
            free(data_dir);
            free(stub_prog);
            free(folder);
            return false;
        }
    }

    *out_played = stub_prog;
    stub_prog = NULL;
    free(abs_dump);
    free(data_dir);
    free(stub_prog);
    free(folder);
    return true;
}

static void* prepare_launch_thread(void* arg) {
    PrepareLaunchJob* job = (PrepareLaunchJob*)arg;
    char* result_json = NULL;
    GameRowList rows = {0};
    char** argv = NULL;
    char* played = NULL;
    char* resolved_game = NULL;
    bool icons_paused = false;
    bool launch_committed = false;

    if (gui_harmony_played(NULL) != NULL) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch refused: alreadyPrepared\n");
        result_json = hf_json_error("alreadyPrepared", "本次会话已准备启动游戏，不能重复准备");
        goto finish;
    }

    if (hf_jobs_has_running(NULL, NULL, 0)) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch refused: jobRunning\n");
        result_json = hf_json_error("jobRunning", "当前有编译任务正在运行，请等待完成或先取消任务");
        goto finish;
    }

    /* Stop any background icon extractor so the single in-process driver thread is free. */
    hf_jobs_abort_icons_and_wait();
    icons_paused = true;

    char scan_err[512] = {0};
    if (!hf_scan_game_rows(&job->paths, &rows, NULL, NULL, scan_err, sizeof scan_err)) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch scan failed: %s\n", scan_err);
        result_json = hf_json_error("error", scan_err[0] ? scan_err : "扫描游戏库失败");
        goto finish;
    }

    const GameRow* match = NULL;
    for (size_t i = 0; i < rows.count; ++i) {
        if (!strcmp(rows.rows[i].path, job->path) || snx_same_file(rows.rows[i].path, job->path)) {
            match = &rows.rows[i];
            break;
        }
    }
    if (!match) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch notFound: %s\n", job->path);
        result_json = hf_json_error("notFound", "未在游戏库中找到该游戏");
        goto finish;
    }

    int effective_cpu_backend = 0;
    bool rx_blocked = false;
    bool will_use_interp = hf_will_use_software_interpreter(match->path, &effective_cpu_backend, &rx_blocked);

    int arch_bits = 0;
    char detected_tid[17] = {0};
    bool is_sparse_base = false;
    char inspect_err[256] = {0};
    hf_inspect_game_arch_and_title(&job->paths, match, &arch_bits, detected_tid, &is_sparse_base,
                                   inspect_err, sizeof inspect_err);

    if (arch_bits == 32 && will_use_interp) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch blocked 32-bit Switch game in interpreter mode: %s\n",
                match->path);
        result_json = hf_json_error(
            "unsupported32Bit",
            (!rx_blocked && effective_cpu_backend == 2)
                ? "检测到该游戏为 32 位（ARMv7/AArch32）Switch 游戏。纯软件解释器当前仅支持 64 位（AArch64）游戏，已提前拦截以避免黑屏闪退；可在设置中将「CPU 执行引擎」切回「自动」或「高速重编译」后再编译运行。"
                : "检测到该游戏为 32 位（ARMv7/AArch32）Switch 游戏。当前纯软件解释器模式仅支持 64 位（AArch64）Switch 游戏，已提前拦截以避免黑屏闪退。");
        goto finish;
    }

    if (!strcmp(match->state, "sourceMissing")) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch sourceMissing: %s\n", match->path);
        result_json = hf_json_error("sourceMissing", "该游戏的源文件缺失，无法启动");
        goto finish;
    }
    if (!strcmp(match->state, "notRecompiled") && !will_use_interp) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch notRecompiled: %s\n", match->path);
        result_json = hf_json_error("notRecompiled", "该游戏尚未重编译，暂无法直接启动");
        goto finish;
    }
    if (!strcmp(match->state, "needsRecompile") && !will_use_interp) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch needsRecompile: %s\n", match->path);
        result_json = hf_json_error("needsRecompile", "该游戏需要重新编译后才能启动");
        goto finish;
    }

    if (match->is_dump && will_use_interp) {
        const char* leaf = snx_path_leaf(match->path);
        bool unencrypted = snx_ends_with_nocase(leaf, ".nro") || snx_ends_with_nocase(leaf, ".dnsp") ||
                           snx_ends_with_nocase(leaf, ".dxci");
        bool keys_ok = job->paths.keys_path && snx_is_file(job->paths.keys_path);
        if (!unencrypted && !keys_ok) {
            result_json = hf_json_error("keysMissing",
                                        "运行加密 Switch 游戏前请先在「设置 → 密钥与系统固件」中导入 prod.keys");
            goto finish;
        }
        if (is_sparse_base) {
            result_json = hf_json_error("error",
                                        "该游戏本体为裁剪基座包（ExeFS 为空），请先导入配套升级档后再启动");
            goto finish;
        }
        char stub_err[256] = {0};
        if (!prepare_interpreter_dump_stub(&job->paths, match, detected_tid, &played, stub_err, sizeof stub_err)) {
            result_json = hf_json_error("error", stub_err[0] ? stub_err : "准备纯软件解释器免编译启动环境失败");
            goto finish;
        }
    } else {
        played = gui_game_folder(match->path) ? snx_launcher_played_program(match->path) : snx_strdup(match->path);
    }

    if (!played) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch failed to resolve program: %s\n", match->path);
        result_json = hf_json_error("error", "解析游戏启动程序失败（内存不足）");
        goto finish;
    }
    if (snx_ends_with_nocase(played, ".sparse-base")) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch blocked on sparse-base without compiled update: %s\n",
                played);
        result_json = hf_json_error("error", "该游戏本体为裁剪基座包，请先导入并编译配套升级档后再启动");
        goto finish;
    }

    /* Validate optional save state path stays strictly inside the game's states/ folder. */
    if (job->load_save_state[0]) {
        char* folder = snx_dirname(played);
        char* states_dir = folder ? snx_path_join(folder, "states") : NULL;
        bool valid_state = states_dir && snx_ends_with_nocase(job->load_save_state, SNX_STATE_EXT) &&
                           snx_is_file(job->load_save_state) &&
                           hf_path_inside_dir(job->load_save_state, states_dir, false);
        free(states_dir);
        free(folder);
        if (!valid_state) {
            fprintf(stderr, "HarmonyOS frontend: prepareLaunch invalid loadSaveState: %s\n", job->load_save_state);
            result_json = hf_json_error("invalidState", "指定的存档状态文件无效或不存在");
            goto finish;
        }
    }

    hf_seed_global_vpad_layout_to_game(job->paths.settings_file, played);
    int argc = 0;
    pthread_mutex_lock(&frontend.lock);
    hf_refresh_settings_locked();
    argv = snx_launcher_play_argv_ex(&frontend.settings, played, job->program_index, frontend.gpu_driver,
                                     frontend.freedreno, job->load_save_state[0] ? job->load_save_state : NULL,
                                     &argc, &resolved_game);
    pthread_mutex_unlock(&frontend.lock);

    if (!argv || argc <= 0) {
        fprintf(stderr, "HarmonyOS frontend: snx_launcher_play_argv_ex failed for %s\n", played);
        result_json = hf_json_error("error", "构造游戏启动参数失败");
        goto finish;
    }

    char why[1024] = {0};
    int started = gui_harmony_play_ex((const char* const*)argv, will_use_interp ? (rx_blocked ? 0 : 2) : effective_cpu_backend,
                                      why, sizeof why);
    if (!started) {
        if (gui_harmony_played(NULL) != NULL) {
            fprintf(stderr, "HarmonyOS frontend: prepareLaunch alreadyPrepared after play call\n");
            result_json = hf_json_error("alreadyPrepared", "本次会话已准备启动游戏，不能重复准备");
        } else if (gui_harmony_last_play_vulkan_blocked()) {
            const char* vk_msg =
                why[0] ? why
                       : "当前设备图形驱动未满足 ScarletNX 所需的 Vulkan 1.3（或 1.2 全套 1.3 扩展）要求，暂无法运行游戏。";
            fprintf(stderr, "HarmonyOS frontend: prepareLaunch vulkanUnsupported: %s\n", vk_msg);
            result_json = hf_json_error("vulkanUnsupported", vk_msg);
        } else {
            char msg[1280];
            snprintf(msg, sizeof msg, "启动预检失败：%s", why[0] ? why : "原生代码执行预检未通过");
            fprintf(stderr, "HarmonyOS frontend: prepareLaunch probeFailed: %s\n", why);
            result_json = hf_json_error("probeFailed", msg);
        }
        goto finish;
    }

    launch_committed = true;
    snx_ohos_set_legacy_session(0);
    if (!job->preserve_handover) {
        snx_launcher_discard_handover(played);
    }

    /* Record recently played game matching main.c launch(). */
    if (job->paths.recent_file) {
        GuiRecent* recent = (GuiRecent*)calloc(1, sizeof *recent);
        if (recent) {
            pthread_mutex_lock(&frontend.lock);
            gui_recent_load(recent, job->paths.recent_file);
            if (!gui_recent_add(recent, match->path, GUI_SWITCH, 1)) {
                if (gui_recent_save(recent, job->paths.recent_file)) {
                    fprintf(stderr, "HarmonyOS frontend: failed to save recent list (%s)\n", job->paths.recent_file);
                }
            }
            pthread_mutex_unlock(&frontend.lock);
            free(recent);
        }
    }

    int launched_cpu_mode = gui_harmony_launched_cpu_mode();
    const char* cpu_mode_str = launched_cpu_mode == 2 ? "interpreterFallback"
                             : launched_cpu_mode == 1 ? "interpreter"
                                                      : "recompiler";
    const char* active_session_path = (resolved_game && resolved_game[0]) ? resolved_game : played;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_int(doc, root, "argc", argc);
        yyjson_mut_obj_add_str(doc, root, "cpuMode", cpu_mode_str);
        yyjson_mut_obj_add_strcpy(doc, root, "launchedPath", active_session_path ? active_session_path : match->path);
        yyjson_mut_obj_add_bool(doc, root, "is64Bit", arch_bits != 32);
        result_json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    if (!result_json) result_json = snx_strdup("{\"ok\":true,\"argc\":0}");
    fprintf(stderr, "HarmonyOS frontend: prepareLaunch ok; argc=%d; program=%s\n", argc, active_session_path);

finish:
    if (icons_paused && !launch_committed) {
        hf_jobs_pause_icons_for_inspect(false);
    }
    snx_launcher_play_argv_free(argv);
    free(resolved_game);
    free(played);
    hf_rows_free(&rows);

    pthread_mutex_lock(&frontend.lock);
    frontend.preparing = false;
    pthread_mutex_unlock(&frontend.lock);

    job->json = result_json ? result_json : hf_json_error("error", "准备启动时发生内部错误");
    if (napi_call_threadsafe_function(job->tsfn, job, napi_tsfn_blocking) != napi_ok) {
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch failed to post result to JS thread\n");
        napi_release_threadsafe_function(job->tsfn, napi_tsfn_abort);
        hf_paths_free(&job->paths);
        free(job->json);
        free(job);
    }
    return NULL;
}

napi_value gui_harmony_prepare_launch(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    napi_valuetype type0 = napi_undefined;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1 || argc > 2 ||
        napi_typeof(env, args[0], &type0) != napi_ok || type0 != napi_string) {
        napi_throw_error(env, NULL, "prepareLaunch needs (path: string, optionsJson?: string)");
        return NULL;
    }

    size_t len = 0;
    if (napi_get_value_string_utf8(env, args[0], NULL, 0, &len) != napi_ok) {
        napi_throw_error(env, NULL, "prepareLaunch failed to read path string");
        return NULL;
    }
    if (len == 0 || len >= 4096) {
        char* err = hf_json_error("notFound", len == 0 ? "游戏路径不能为空" : "游戏路径过长");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }

    int program_index = 0;
    bool preserve_handover = false;
    char* load_state = NULL;
    if (argc == 2) {
        napi_valuetype type1 = napi_undefined;
        if (napi_typeof(env, args[1], &type1) != napi_ok) {
            napi_throw_error(env, NULL, "prepareLaunch invalid optionsJson argument");
            return NULL;
        }
        if (type1 != napi_undefined && type1 != napi_null) {
            if (type1 != napi_string) {
                napi_throw_error(env, NULL, "prepareLaunch optionsJson must be a string");
                return NULL;
            }
            char* opt_str = NULL;
            if (!hf_napi_get_string_alloc(env, args[1], &opt_str, 16384)) {
                napi_throw_error(env, NULL, "prepareLaunch failed to read optionsJson");
                return NULL;
            }
            if (opt_str[0]) {
                yyjson_doc* odoc = yyjson_read(opt_str, strlen(opt_str), 0);
                if (!odoc || !yyjson_is_obj(yyjson_doc_get_root(odoc))) {
                    yyjson_doc_free(odoc);
                    free(opt_str);
                    char* err = hf_json_error("error", "启动选项 JSON 格式无效");
                    napi_value promise = hf_napi_resolved_json(env, err);
                    free(err);
                    return promise;
                }
                yyjson_val* oroot = yyjson_doc_get_root(odoc);
                yyjson_val* pi = yyjson_obj_get(oroot, "programIndex");
                if (pi && yyjson_is_int(pi)) {
                    int64_t v = yyjson_get_sint(pi);
                    if (v >= 0 && v < SNX_PROGRAMS_MAX) program_index = (int)v;
                }
                yyjson_val* ls = yyjson_obj_get(oroot, "loadSaveState");
                if (ls && yyjson_is_str(ls)) {
                    const char* s = yyjson_get_str(ls);
                    if (s && *s && strlen(s) < 4096) load_state = snx_strdup(s);
                }
                yyjson_val* ho = yyjson_obj_get(oroot, "handover");
                if (ho && yyjson_is_bool(ho)) {
                    preserve_handover = yyjson_get_bool(ho);
                }
                yyjson_doc_free(odoc);
            }
            free(opt_str);
        }
    }

    PrepareLaunchJob* job = (PrepareLaunchJob*)calloc(1, sizeof *job);
    if (!job) {
        free(load_state);
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch out of memory\n");
        char* err = hf_json_error("error", "无法创建启动准备任务：内存不足");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }
    size_t copied = 0;
    if (napi_get_value_string_utf8(env, args[0], job->path, sizeof job->path, &copied) != napi_ok ||
        strlen(job->path) != copied) {
        free(load_state);
        free(job);
        napi_throw_error(env, NULL, "prepareLaunch received an invalid UTF-8 string");
        return NULL;
    }
    job->program_index = program_index;
    job->preserve_handover = preserve_handover;
    if (load_state) {
        snprintf(job->load_save_state, sizeof job->load_save_state, "%s", load_state);
        free(load_state);
    }

    if (hf_jobs_has_running(NULL, NULL, 0)) {
        free(job);
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch refused: jobRunning\n");
        char* err = hf_json_error("jobRunning", "当前有编译任务正在运行，请等待完成或先取消任务");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }

    pthread_mutex_lock(&frontend.lock);
    if (!frontend.initialized) {
        pthread_mutex_unlock(&frontend.lock);
        free(job);
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch called before frontendInit()\n");
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }
    if (frontend.preparing || gui_harmony_played(NULL) != NULL) {
        pthread_mutex_unlock(&frontend.lock);
        free(job);
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch refused: alreadyPrepared\n");
        char* err = hf_json_error("alreadyPrepared", "本次会话已准备启动游戏，不能重复准备");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }
    if (!paths_clone_raw(&frontend.paths, &job->paths)) {
        pthread_mutex_unlock(&frontend.lock);
        free(job);
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch paths_clone out of memory\n");
        char* err = hf_json_error("error", "复制存储路径失败：内存不足");
        napi_value promise = hf_napi_resolved_json(env, err);
        free(err);
        return promise;
    }
    frontend.preparing = true;
    pthread_mutex_unlock(&frontend.lock);

    napi_value promise = NULL, name = NULL, noop = NULL;
    napi_status status = napi_create_promise(env, &job->deferred, &promise);
    if (status == napi_ok) status = napi_create_string_utf8(env, "ScarletNX prepareLaunch", NAPI_AUTO_LENGTH, &name);
    if (status == napi_ok)
        status = napi_create_function(env, "prepareLaunchNoop", NAPI_AUTO_LENGTH, prepare_launch_noop, NULL, &noop);
    if (status == napi_ok)
        status = napi_create_threadsafe_function(env, noop, NULL, name, 1, 1, NULL, NULL, NULL, prepare_launch_js_cb,
                                                 &job->tsfn);
    if (status != napi_ok) {
        pthread_mutex_lock(&frontend.lock);
        frontend.preparing = false;
        pthread_mutex_unlock(&frontend.lock);
        if (job->tsfn) napi_release_threadsafe_function(job->tsfn, napi_tsfn_abort);
        hf_paths_free(&job->paths);
        fprintf(stderr, "HarmonyOS frontend: prepareLaunch failed to create TSFN (status=%d)\n", (int)status);
        char* err = hf_json_error("error", "无法创建启动回调通道");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fallback = hf_napi_resolved_json(env, err);
        free(err);
        return fallback;
    }

    /* Preflight uses real-time signals to pause peer threads: run on a dedicated native pthread with an 8 MiB stack. */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, FRONTEND_LAUNCH_STACK);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t tid;
    int rc = pthread_create(&tid, &attr, prepare_launch_thread, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        pthread_mutex_lock(&frontend.lock);
        frontend.preparing = false;
        pthread_mutex_unlock(&frontend.lock);
        napi_release_threadsafe_function(job->tsfn, napi_tsfn_abort);
        hf_paths_free(&job->paths);
        char msg[256];
        snprintf(msg, sizeof msg, "无法创建启动预检线程：%s (errno=%d)", strerror(rc), rc);
        fprintf(stderr, "HarmonyOS frontend: pthread_create failed: %s (errno=%d)\n", strerror(rc), rc);
        char* err = hf_json_error("error", msg);
        napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
        free(err);
        free(job);
        return promise;
    }
    return promise;
}

napi_value gui_harmony_prepare_legacy_ui(napi_env env, napi_callback_info info) {
    (void)info;
    pthread_mutex_lock(&frontend.lock);
    bool busy = frontend.preparing || gui_harmony_played(NULL) != NULL;
    pthread_mutex_unlock(&frontend.lock);
    if (busy) {
        fprintf(stderr, "HarmonyOS frontend: prepareLegacyUi refused: alreadyPrepared\n");
        char* err = hf_json_error("alreadyPrepared", "本次会话已准备直接启动游戏，无法进入原版界面");
        napi_value result = hf_napi_json_string(env, err);
        free(err);
        return result;
    }
    snx_ohos_set_legacy_session(1);
    fprintf(stderr, "HarmonyOS frontend: prepareLegacyUi ok (legacy session unlocked)\n");
    return hf_napi_json_string(env, "{\"ok\":true}");
}
