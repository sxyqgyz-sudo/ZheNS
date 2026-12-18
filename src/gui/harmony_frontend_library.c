/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Single-game management NAPI bridge (§2.4): gameDetails, addon/mod/cheat toggles,
   save state deletion, cache cleanup, hide/restore/listHiddenGames, and removeGame. */
#define _GNU_SOURCE
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "common/utilities/cheat_list.h"
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/mods.h"
#include "common/utilities/state_header.h"
#include "common/utilities/users.h"
#include "gui/aot.h"
#include "gui/browser.h"
#include "gui/launcher_core.h"
#include "nx/runtime/cheats.h"
#include "gui/model.h"
#include "gui/recent.h"
#include "gui/settings.h"
#include <yyjson.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

/* ---- gameDetails (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char path[4096];
    char* json;
} GameDetailsJob;

static void game_details_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((GameDetailsJob*)data)->closing = true;
}

static void game_details_execute(napi_env env, void* data) {
    (void)env;
    GameDetailsJob* job = (GameDetailsJob*)data;
    GameRowList rows = {0};
    char scan_err[512] = {0};
    if (!hf_scan_game_rows(&job->paths, &rows, NULL, NULL, scan_err, sizeof scan_err)) {
        job->json = hf_json_error("error", scan_err[0] ? scan_err : "扫描游戏库失败");
        return;
    }

    const GameRow* match = NULL;
    GameRow interp_stub_row = {0};
    char stub_path_buf[SNX_PATH_SIZE] = {0};
    char stub_title_buf[256] = {0};

    for (size_t i = 0; i < rows.count; ++i) {
        if (!strcmp(rows.rows[i].path, job->path) || snx_same_file(rows.rows[i].path, job->path)) {
            match = &rows.rows[i];
            break;
        }
    }
    /* Support active zero-compile software interpreter stub paths (<recompiled>/<id>/<id>). */
    if (!match && job->paths.recompiled_dir &&
        hf_path_inside_dir(job->path, job->paths.recompiled_dir, false) && gui_game_folder(job->path)) {
        snprintf(stub_path_buf, sizeof stub_path_buf, "%s", job->path);
        const char* leaf = snx_path_leaf(job->path);
        SnxU64 tid_num = 0;
        if (strlen(leaf) == 16 && snx_title_parse(leaf, &tid_num) && tid_num != 0) {
            snx_title_text(tid_num, interp_stub_row.title_id);
        }
        snprintf(stub_title_buf, sizeof stub_title_buf, "%s", leaf);
        interp_stub_row.id = stub_path_buf;
        interp_stub_row.path = stub_path_buf;
        interp_stub_row.title = stub_title_buf;
        interp_stub_row.is_dump = false;
        interp_stub_row.state = "ready";
        match = &interp_stub_row;
    }
    if (!match) {
        hf_rows_free(&rows);
        job->json = hf_json_error("notFound", "未在游戏库中找到该游戏");
        return;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        hf_rows_free(&rows);
        job->json = hf_json_error("error", "内存不足");
        return;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", match->path ? match->path : "");
    yyjson_mut_obj_add_strcpy(doc, root, "title", match->title ? match->title : "");
    yyjson_mut_obj_add_strcpy(doc, root, "titleId", match->title_id);
    yyjson_mut_obj_add_strcpy(doc, root, "version", match->version);
    yyjson_mut_obj_add_str(doc, root, "kind", match->is_dump ? "dump" : "recompiled");
    yyjson_mut_obj_add_str(doc, root, "state", match->state ? match->state : "notRecompiled");
    yyjson_mut_obj_add_strcpy(doc, root, "icon", match->icon ? match->icon : "");

    char source_path[SNX_PATH_SIZE] = {0};
    char missing_src[SNX_PATH_SIZE] = {0};
    bool has_per_game = false;
    char per_game_summary[512] = {0};
    uint64_t cache_bytes = 0;

    yyjson_mut_val* addons_arr = yyjson_mut_arr(doc);
    yyjson_mut_val* mods_arr = yyjson_mut_arr(doc);
    yyjson_mut_val* cheats_arr = yyjson_mut_arr(doc);
    yyjson_mut_val* states_arr = yyjson_mut_arr(doc);
    yyjson_mut_val* progs_arr = yyjson_mut_arr(doc);
    yyjson_mut_val* aot_obj = yyjson_mut_obj(doc);

    if (!match->is_dump && gui_game_folder(match->path)) {
        char* folder = snx_dirname(match->path);
        const char* name = folder ? snx_path_leaf(folder) : "";
        char* ini = (folder && *name) ? snx_game_ini(folder, name) : NULL;

        if (folder && *name) {
            int recorded = 0;
            char* src = snx_game_source(folder, name, &recorded);
            if (src) {
                snprintf(source_path, sizeof source_path, "%s", src);
                free(src);
            }
        }
        if (gui_game_source_missing(match->path, job->paths.work_dir, missing_src, sizeof missing_src)) {
            if (!source_path[0] && missing_src[0]) snprintf(source_path, sizeof source_path, "%s", missing_src);
        }

        if (ini) {
            int own_count = gui_settings_game_own(ini, per_game_summary, sizeof per_game_summary);
            char* picks = snx_game_picks(ini);
            has_per_game = own_count > 0 || (picks && snx_is_file(picks));
            free(picks);
        }

        /* Add-ons (updates & DLCs). */
        GuiGames addons = {0};
        if (gui_game_addons(match->path, &addons)) {
            char* text = ini ? snx_ini_value(ini, "addons") : NULL;
            SnxAddon* checked = (SnxAddon*)calloc(SNX_ADDONS_MAX, sizeof *checked);
            size_t checked_count = (checked && *name) ? snx_addons_parse(text, name, checked, SNX_ADDONS_MAX) : 0;
            for (size_t i = 0; i < addons.count; ++i) {
                const char* entry = addon_entry_of(addons.names[i]);
                bool on = false;
                for (size_t j = 0; j < checked_count && !on; ++j) on = !strcmp(entry, checked[j].entry);
                int kind = addon_kind_of(addons.names[i]);
                yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, addons_arr);
                yyjson_mut_obj_add_strcpy(doc, obj, "entry", entry);
                yyjson_mut_obj_add_strcpy(doc, obj, "name", addons.names[i] ? addons.names[i] : "");
                yyjson_mut_obj_add_strcpy(doc, obj, "shown", addons.shown[i] ? addons.shown[i] : entry);
                yyjson_mut_obj_add_str(doc, obj, "kind", kind == SNX_ADDON_UPDATE ? "update" : "dlc");
                yyjson_mut_obj_add_bool(doc, obj, "enabled", on);
            }
            free(checked);
            free(text);
        }
        gui_games_free(&addons);

        /* Mods. */
        char* mods_folder = NULL;
        char** mod_names = NULL;
        size_t mod_count = gui_game_mods(match->path, &mods_folder, &mod_names);
        char* mods_off = ini ? snx_ini_value(ini, "mods_off") : NULL;
        for (size_t i = 0; i < mod_count; ++i) {
            yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, mods_arr);
            yyjson_mut_obj_add_strcpy(doc, obj, "name", mod_names[i]);
            yyjson_mut_obj_add_bool(doc, obj, "enabled", !snx_mod_off(mods_off, mod_names[i]));
        }
        free(mods_off);
        snx_free_strings(mod_names, mod_count);
        free(mods_folder);

        /* Cheats. */
        char* cheats_folder = NULL;
        char** cheat_names = NULL;
        size_t cheat_count = gui_game_cheats(match->path, &cheats_folder, &cheat_names);
        char* cheats_off = ini ? snx_ini_value(ini, "cheats_off") : NULL;
        for (size_t i = 0; i < cheat_count; ++i) {
            yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, cheats_arr);
            yyjson_mut_obj_add_strcpy(doc, obj, "name", cheat_names[i]);
            yyjson_mut_obj_add_bool(doc, obj, "enabled", !snx_cheat_off(cheats_off, cheat_names[i]));
        }
        free(cheats_off);
        snx_free_strings(cheat_names, cheat_count);
        free(cheats_folder);

        /* Save states. */
        char* thumb_dir = job->paths.cache_dir ? snx_path_join(job->paths.cache_dir, "state_thumbs") : NULL;
        SnxLauncherSaveStateList states = {0};
        char st_err[256] = {0};
        if (snx_launcher_save_states_list(match->path, thumb_dir, &states, st_err, sizeof st_err)) {
            for (size_t i = 0; i < states.count; ++i) {
                const SnxLauncherSaveState* s = &states.items[i];
                yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, states_arr);
                yyjson_mut_obj_add_strcpy(doc, obj, "id", s->id ? s->id : "");
                yyjson_mut_obj_add_strcpy(doc, obj, "path", s->path ? s->path : "");
                yyjson_mut_obj_add_strcpy(doc, obj, "name", s->name ? s->name : "");
                yyjson_mut_obj_add_uint(doc, obj, "mtimeMs", s->mtime_ms);
                yyjson_mut_obj_add_uint(doc, obj, "sizeBytes", s->size_bytes);
                yyjson_mut_obj_add_strcpy(doc, obj, "thumbPath", s->thumb_path ? s->thumb_path : "");
            }
        }
        snx_launcher_save_states_free(&states);
        free(thumb_dir);

        /* Multi-program collections. */
        int programs[SNX_PROGRAMS_MAX] = {0};
        int prog_count = gui_game_programs(match->path, programs);
        if (prog_count > 0) {
            yyjson_mut_val* p0 = yyjson_mut_arr_add_obj(doc, progs_arr);
            yyjson_mut_obj_add_int(doc, p0, "index", 0);
            yyjson_mut_obj_add_str(doc, p0, "name", "主程序");
            for (int i = 0; i < prog_count; ++i) {
                char label[48];
                snprintf(label, sizeof label, "程序 %d", programs[i]);
                yyjson_mut_val* pi = yyjson_mut_arr_add_obj(doc, progs_arr);
                yyjson_mut_obj_add_int(doc, pi, "index", programs[i]);
                yyjson_mut_obj_add_strcpy(doc, pi, "name", label);
            }
        }

        /* AOT status. */
        bool aot_avail = false, aot_compat = false;
        uint64_t aot_bytes = 0;
        char cache_opt[8] = {0};
        char aot_reason[160] = {0};
        char* cache_path = (folder && *name) ? gui_aot_cache_path(folder, name) : NULL;
        GuiAotInfo aot_info = {0};
        if (cache_path && snx_is_file(cache_path)) {
            if (gui_aot_cache_info(cache_path, &aot_info)) {
                aot_avail = true;
                aot_bytes = aot_info.size;
                snprintf(cache_opt, sizeof cache_opt, "O%c", aot_info.opt ? aot_info.opt : '?');
                aot_compat = gui_aot_levels_match("2", aot_info.opt) != 0;
                if (!aot_compat)
                    snprintf(aot_reason, sizeof aot_reason, "JIT 缓存为 %s，需运行一次游戏更新为 O2 后构建", cache_opt);
            } else {
                snprintf(aot_reason, sizeof aot_reason, "JIT 缓存无法读取，请运行一次游戏重新生成");
            }
        } else {
            snprintf(aot_reason, sizeof aot_reason, "暂无 JIT 缓存，请先运行一次游戏以收集热点代码");
        }
        free(cache_path);
        yyjson_mut_obj_add_bool(doc, aot_obj, "available", aot_avail);
        yyjson_mut_obj_add_bool(doc, aot_obj, "compatible", aot_compat);
        yyjson_mut_obj_add_uint(doc, aot_obj, "cacheBytes", aot_bytes);
        yyjson_mut_obj_add_strcpy(doc, aot_obj, "cacheOpt", cache_opt);
        yyjson_mut_obj_add_str(doc, aot_obj, "gameOpt", "O2");
        yyjson_mut_obj_add_strcpy(doc, aot_obj, "reason", aot_reason);

        cache_bytes = snx_launcher_game_cache_bytes(match->path);

        free(ini);
        free(folder);
    } else {
        yyjson_mut_obj_add_bool(doc, aot_obj, "available", false);
        yyjson_mut_obj_add_bool(doc, aot_obj, "compatible", false);
        yyjson_mut_obj_add_uint(doc, aot_obj, "cacheBytes", 0);
        yyjson_mut_obj_add_str(doc, aot_obj, "cacheOpt", "");
        yyjson_mut_obj_add_str(doc, aot_obj, "gameOpt", "O2");
        yyjson_mut_obj_add_str(doc, aot_obj, "reason", "需先完成首次编译");
    }

    yyjson_mut_obj_add_strcpy(doc, root, "sourcePath", source_path);
    yyjson_mut_obj_add_strcpy(doc, root, "missingSourcePath", missing_src);
    yyjson_mut_obj_add_bool(doc, root, "hasPerGameSettings", has_per_game);
    yyjson_mut_obj_add_strcpy(doc, root, "perGameSummary", per_game_summary);
    yyjson_mut_obj_add_val(doc, root, "addons", addons_arr);
    yyjson_mut_obj_add_val(doc, root, "mods", mods_arr);
    yyjson_mut_obj_add_val(doc, root, "cheats", cheats_arr);
    yyjson_mut_obj_add_val(doc, root, "saveStates", states_arr);
    yyjson_mut_obj_add_val(doc, root, "programs", progs_arr);
    bool dfps_needs_patch = false;
    const char* dfps_ver = "";
    const char* nres_ver = "";
    const char* patch_probe = match->title_id[0] ? match->title_id : match->path;
    bool supports_dfps = snx_cheats_supports_dynamic_fps(patch_probe, &dfps_needs_patch, &dfps_ver);
    if (!supports_dfps && match->path) {
        supports_dfps = snx_cheats_supports_dynamic_fps(match->path, &dfps_needs_patch, &dfps_ver);
    }
    bool supports_nres = snx_cheats_supports_native_res(patch_probe, &nres_ver);
    if (!supports_nres && match->path) {
        supports_nres = snx_cheats_supports_native_res(match->path, &nres_ver);
    }

    yyjson_mut_obj_add_val(doc, root, "aot", aot_obj);
    yyjson_mut_obj_add_uint(doc, root, "cacheBytes", cache_bytes);
    yyjson_mut_obj_add_bool(doc, root, "supportsDynamicFps", supports_dfps);
    yyjson_mut_obj_add_bool(doc, root, "dynamicFpsNeedsPatch", dfps_needs_patch);
    yyjson_mut_obj_add_strcpy(doc, root, "dynamicFpsSupportedVer", dfps_ver ? dfps_ver : "");
    yyjson_mut_obj_add_bool(doc, root, "supportsNativeRes", supports_nres);
    yyjson_mut_obj_add_strcpy(doc, root, "nativeResSupportedVer", nres_ver ? nres_ver : "");

    job->json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!job->json) job->json = hf_json_error("error", "序列化游戏详情 JSON 失败");
    hf_rows_free(&rows);
}

static void game_details_complete(napi_env env, napi_status status, void* data) {
    GameDetailsJob* job = (GameDetailsJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "读取游戏详情工作线程异常结束");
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

napi_value gui_harmony_game_details(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1) {
        napi_throw_error(env, NULL, "gameDetails needs (path: string)");
        return NULL;
    }
    GameDetailsJob* job = (GameDetailsJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_napi_get_string(env, arg, job->path, sizeof job->path)) {
        free(job);
        napi_throw_error(env, NULL, "gameDetails path must be a string");
        return NULL;
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX gameDetails", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, game_details_execute, game_details_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, game_details_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度游戏详情读取任务");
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

/* ---- Sync toggles: setAddonEnabled / setModEnabled / setCheatEnabled ---- */

static napi_value toggle_common(napi_env env, napi_callback_info info, int kind) {
    napi_value args[3] = {NULL, NULL, NULL};
    size_t argc = 3;
    char game_path[4096] = {0};
    char item_name[512] = {0};
    bool enabled = false;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 3 ||
        !hf_napi_get_string(env, args[0], game_path, sizeof game_path) ||
        !hf_napi_get_string(env, args[1], item_name, sizeof item_name) ||
        !hf_napi_get_bool(env, args[2], &enabled)) {
        napi_throw_error(env, NULL, "toggle needs (gamePath: string, name: string, enabled: boolean)");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    bool inside = paths.recompiled_dir && hf_path_inside_dir(game_path, paths.recompiled_dir, false);
    hf_paths_free(&paths);
    if (!inside) {
        char* err = hf_json_error("invalidPath", "仅允许修改应用内已重编译游戏的配置");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    char error[256] = {0};
    bool ok = false;
    if (kind == 0)
        ok = snx_launcher_set_addon_enabled(game_path, item_name, enabled, error, sizeof error);
    else if (kind == 1)
        ok = snx_launcher_set_mod_enabled(game_path, item_name, enabled, error, sizeof error);
    else
        ok = snx_launcher_set_cheat_enabled(game_path, item_name, enabled, error, sizeof error);

    if (!ok) {
        fprintf(stderr, "HarmonyOS frontend: toggle(%d) failed for %s: %s\n", kind, game_path, error);
        char* err = hf_json_error("error", error[0] ? error : "保存设置失败");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    hf_jobs_emit_library_changed("libraryEdit");
    return hf_napi_json_string(env, "{\"ok\":true}");
}

napi_value gui_harmony_set_addon_enabled(napi_env env, napi_callback_info info) { return toggle_common(env, info, 0); }
napi_value gui_harmony_set_mod_enabled(napi_env env, napi_callback_info info) { return toggle_common(env, info, 1); }
napi_value gui_harmony_set_cheat_enabled(napi_env env, napi_callback_info info) { return toggle_common(env, info, 2); }

/* ---- deleteSaveState (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char game_path[4096];
    char state_path[4096];
    char* json;
} DeleteStateJob;

static void delete_state_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((DeleteStateJob*)data)->closing = true;
}

static void delete_state_execute(napi_env env, void* data) {
    (void)env;
    DeleteStateJob* job = (DeleteStateJob*)data;
    if (!job->paths.recompiled_dir || !hf_path_inside_dir(job->game_path, job->paths.recompiled_dir, false)) {
        job->json = hf_json_error("invalidPath", "游戏路径无效");
        return;
    }
    char* folder = snx_dirname(job->game_path);
    char* states_dir = folder ? snx_path_join(folder, "states") : NULL;
    free(folder);

    if (!states_dir || !snx_is_dir(states_dir) || snx_is_link(job->state_path) ||
        !snx_ends_with_nocase(job->state_path, SNX_STATE_EXT) || !snx_is_file(job->state_path) ||
        !hf_path_inside_dir(job->state_path, states_dir, false)) {
        free(states_dir);
        fprintf(stderr, "HarmonyOS frontend: deleteSaveState rejected path %s\n", job->state_path);
        job->json = hf_json_error("invalidPath", "存档状态路径不合法或文件不存在");
        return;
    }
    free(states_dir);

    if (unlink(job->state_path) != 0) {
        int code = errno;
        char msg[256];
        snprintf(msg, sizeof msg, "无法删除存档状态：%s (errno=%d)", strerror(code), code);
        fprintf(stderr, "HarmonyOS frontend: deleteSaveState unlink failed (%s): %s\n", job->state_path, strerror(code));
        job->json = hf_json_error("error", msg);
        return;
    }
    job->json = snx_strdup("{\"ok\":true,\"message\":\"存档状态已删除\"}");
}

static void delete_state_complete(napi_env env, napi_status status, void* data) {
    DeleteStateJob* job = (DeleteStateJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "删除存档状态任务异常结束");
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

napi_value gui_harmony_delete_save_state(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 2) {
        napi_throw_error(env, NULL, "deleteSaveState needs (gamePath: string, statePath: string)");
        return NULL;
    }
    DeleteStateJob* job = (DeleteStateJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_napi_get_string(env, args[0], job->game_path, sizeof job->game_path) ||
        !hf_napi_get_string(env, args[1], job->state_path, sizeof job->state_path)) {
        free(job);
        napi_throw_error(env, NULL, "deleteSaveState arguments must be strings");
        return NULL;
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX deleteSaveState", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, delete_state_execute, delete_state_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, delete_state_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度删除存档状态任务");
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

/* ---- cleanCache (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char game_path[4096];
    char* json;
} CleanCacheJob;

static void clean_cache_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((CleanCacheJob*)data)->closing = true;
}

static void clean_cache_execute(napi_env env, void* data) {
    (void)env;
    CleanCacheJob* job = (CleanCacheJob*)data;
    if (!job->paths.recompiled_dir || !hf_path_inside_dir(job->game_path, job->paths.recompiled_dir, false)) {
        job->json = hf_json_error("invalidPath", "仅允许清理应用内已重编译游戏的缓存");
        return;
    }
    uint64_t freed = 0;
    size_t removed = 0;
    char error[256] = {0};
    if (!snx_launcher_clean_game_cache(job->game_path, &freed, &removed, error, sizeof error)) {
        fprintf(stderr, "HarmonyOS frontend: cleanCache failed (%s): %s\n", job->game_path, error);
        job->json = hf_json_error("error", error[0] ? error : "清理缓存失败");
        return;
    }
    uint64_t orphan_freed = 0;
    size_t orphan_removed = 0;
    hf_cleanup_orphan_temp_files(&job->paths, false, &orphan_freed, &orphan_removed);
    freed += orphan_freed;
    removed += orphan_removed;

    char size_text[32] = {0};
    gui_size_text(size_text, sizeof size_text, freed);
    char msg[160];
    if (removed > 0)
        snprintf(msg, sizeof msg, "已清理 %zu 个缓存文件，释放 %s", removed, size_text);
    else
        snprintf(msg, sizeof msg, "该游戏暂无可清理的缓存");

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_uint(doc, root, "freedBytes", freed);
        yyjson_mut_obj_add_uint(doc, root, "removedFiles", (uint64_t)removed);
        yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
        job->json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    if (!job->json) job->json = snx_strdup("{\"ok\":true,\"freedBytes\":0,\"removedFiles\":0,\"message\":\"缓存已清理\"}");
}

static void clean_cache_complete(napi_env env, napi_status status, void* data) {
    CleanCacheJob* job = (CleanCacheJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "清理缓存任务异常结束");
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

napi_value gui_harmony_clean_cache(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1) {
        napi_throw_error(env, NULL, "cleanCache needs (gamePath: string)");
        return NULL;
    }
    CleanCacheJob* job = (CleanCacheJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_napi_get_string(env, arg, job->game_path, sizeof job->game_path)) {
        free(job);
        napi_throw_error(env, NULL, "cleanCache gamePath must be a string");
        return NULL;
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX cleanCache", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, clean_cache_execute, clean_cache_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, clean_cache_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度清理缓存任务");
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

/* ---- hideGame / restoreGame / listHiddenGames (sync) ---- */

napi_value gui_harmony_hide_game(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    char path[4096] = {0};
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_string(env, arg, path, sizeof path)) {
        napi_throw_error(env, NULL, "hideGame needs (path: string)");
        return NULL;
    }
    if (!path[0]) {
        char* err = hf_json_error("invalidPath", "游戏路径不能为空");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    char* abs = hf_absolute_or_dup(path);
    RemovedList list = {0};
    char error[256] = {0};
    bool ok = true;

    pthread_mutex_lock(hf_lock());
    hf_removed_load(&list, paths.removed_file);
    if (!hf_removed_has(&list, abs)) {
        char** grown = (char**)realloc(list.items, (list.count + 1) * sizeof *grown);
        if (grown) {
            list.items = grown;
            list.items[list.count++] = snx_strdup(abs);
            ok = hf_removed_save(&list, paths.removed_file, error, sizeof error);
        } else {
            ok = false;
            snprintf(error, sizeof error, "内存不足");
        }
    }
    pthread_mutex_unlock(hf_lock());

    hf_removed_free(&list);
    free(abs);
    hf_paths_free(&paths);

    if (!ok) {
        char* err = hf_json_error("error", error[0] ? error : "保存隐藏列表失败");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    hf_jobs_emit_library_changed("libraryEdit");
    return hf_napi_json_string(env, "{\"ok\":true}");
}

napi_value gui_harmony_restore_game(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    char path[4096] = {0};
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_string(env, arg, path, sizeof path)) {
        napi_throw_error(env, NULL, "restoreGame needs (path: string)");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    RemovedList list = {0};
    char error[256] = {0};
    bool ok = true;

    pthread_mutex_lock(hf_lock());
    hf_removed_load(&list, paths.removed_file);
    size_t kept = 0;
    for (size_t i = 0; i < list.count; ++i) {
        bool match = !strcmp(list.items[i], path) || snx_same_file(list.items[i], path);
        if (match) {
            free(list.items[i]);
        } else {
            list.items[kept++] = list.items[i];
        }
    }
    list.count = kept;
    ok = hf_removed_save(&list, paths.removed_file, error, sizeof error);
    pthread_mutex_unlock(hf_lock());

    hf_removed_free(&list);
    hf_paths_free(&paths);

    if (!ok) {
        char* err = hf_json_error("error", error[0] ? error : "保存隐藏列表失败");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }
    hf_jobs_emit_library_changed("libraryEdit");
    return hf_napi_json_string(env, "{\"ok\":true}");
}

napi_value gui_harmony_list_hidden_games(napi_env env, napi_callback_info info) {
    (void)info;
    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value res = hf_napi_json_string(env, err);
        free(err);
        return res;
    }

    RemovedList list = {0};
    pthread_mutex_lock(hf_lock());
    hf_removed_load(&list, paths.removed_file);
    pthread_mutex_unlock(hf_lock());

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* text = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_val* arr = yyjson_mut_obj_add_arr(doc, root, "games");
        for (size_t i = 0; i < list.count; ++i) {
            const char* p = list.items[i];
            if (!p || !*p || !snx_path_exists(p)) continue;
            bool is_dump = gui_is_dump(snx_path_leaf(p)) || snx_extracted_game(p);
            char* title = NULL;
            if (!is_dump) {
                title = gui_game_shown(p);
            } else {
                char* dir = snx_launcher_dump_icon_dir(paths.cache_dir, paths.keys_path, p);
                char* tini = dir ? snx_path_join(dir, "title.ini") : NULL;
                GuiDumpTitle dt = {0};
                if (tini && gui_dump_title(tini, &dt) && dt.name[0]) title = snx_strdup(dt.name);
                free(tini);
                free(dir);
            }
            if (!title || !*title) {
                free(title);
                title = snx_strdup(snx_path_leaf(p));
            }
            yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, arr);
            yyjson_mut_obj_add_strcpy(doc, obj, "path", p);
            yyjson_mut_obj_add_strcpy(doc, obj, "title", title ? title : p);
            yyjson_mut_obj_add_str(doc, obj, "kind", is_dump ? "dump" : "recompiled");
            free(title);
        }
        text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }

    hf_removed_free(&list);
    hf_paths_free(&paths);

    napi_value res = hf_napi_json_string(env, text ? text : "{\"ok\":true,\"games\":[]}");
    free(text);
    return res;
}

/* ---- removeGame (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char path[4096];
    bool delete_saves;
    char* json;
} RemoveGameJob;

static void remove_game_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((RemoveGameJob*)data)->closing = true;
}

static bool remove_game_folder_keeping_saves(const char* game_folder, const char* game_name, char* error,
                                             size_t error_size) {
    char* data_name = snx_format("%s_data", game_name);
    char* data_dir = data_name ? snx_path_join(game_folder, data_name) : NULL;
    char* save_dir = data_dir ? snx_path_join(data_dir, "save") : NULL;
    bool has_local_saves = save_dir && snx_is_dir(save_dir);
    free(save_dir);

    if (!has_local_saves) {
        free(data_dir);
        free(data_name);
        if (snx_remove_tree(game_folder) != 0) {
            char why[256];
            snprintf(error, error_size, "无法删除游戏目录：%s", snx_os_error(why, sizeof why));
            return false;
        }
        return true;
    }

    /* Delete everything inside game_folder except <name>_data/save and <name>_data/trash. */
    bool ok = true;
    char** names = NULL;
    size_t count = 0;
    if (!snx_list_dir(game_folder, &names, &count)) {
        for (size_t i = 0; i < count && ok; ++i) {
            if (!strcmp(names[i], data_name)) continue;
            char* child = snx_path_join(game_folder, names[i]);
            if (child && snx_remove_tree(child) != 0) {
                char why[256];
                snprintf(error, error_size, "无法删除 %s：%s", names[i], snx_os_error(why, sizeof why));
                ok = false;
            }
            free(child);
        }
        snx_free_strings(names, count);
    }

    if (ok && data_dir && snx_is_dir(data_dir)) {
        char** dnames = NULL;
        size_t dcount = 0;
        if (!snx_list_dir(data_dir, &dnames, &dcount)) {
            for (size_t i = 0; i < dcount && ok; ++i) {
                if (!strcmp(dnames[i], "save") || !strcmp(dnames[i], "trash")) continue;
                char* child = snx_path_join(data_dir, dnames[i]);
                if (child && snx_remove_tree(child) != 0) {
                    char why[256];
                    snprintf(error, error_size, "无法删除数据项 %s：%s", dnames[i], snx_os_error(why, sizeof why));
                    ok = false;
                }
                free(child);
            }
            snx_free_strings(dnames, dcount);
        }
    }

    free(data_dir);
    free(data_name);
    return ok;
}

static void delete_global_saves_for_title(const FrontendPaths* paths, const char* title_id) {
    if (!paths->data_dir || !title_id || strlen(title_id) != 16) return;
    char* save_root = snx_path_join(paths->data_dir, "save");
    if (!save_root || !snx_is_dir(save_root)) {
        free(save_root);
        return;
    }
    char** users = NULL;
    size_t ucount = 0;
    if (!snx_list_dir(save_root, &users, &ucount)) {
        for (size_t i = 0; i < ucount; ++i) {
            if (strncmp(users[i], "user.", 5) != 0) continue;
            char* udir = snx_path_join(save_root, users[i]);
            char* gsave = udir ? snx_path_join(udir, title_id) : NULL;
            if (gsave && snx_is_dir(gsave) && !snx_is_link(gsave)) snx_remove_tree(gsave);
            char* note = gsave ? snx_format("%s%s", gsave, SNX_SAVE_NOTE) : NULL;
            if (note && snx_is_file(note) && !snx_is_link(note)) unlink(note);
            free(note);
            free(gsave);
            free(udir);
        }
        snx_free_strings(users, ucount);
    }
    free(save_root);
}

static void scrub_from_state_lists(const FrontendPaths* paths, const char* target_path) {
    pthread_mutex_lock(hf_lock());
    if (paths->removed_file) {
        RemovedList rem = {0};
        hf_removed_load(&rem, paths->removed_file);
        size_t kept = 0;
        bool changed = false;
        for (size_t i = 0; i < rem.count; ++i) {
            if (!strcmp(rem.items[i], target_path)) {
                free(rem.items[i]);
                changed = true;
            } else {
                rem.items[kept++] = rem.items[i];
            }
        }
        rem.count = kept;
        if (changed) hf_removed_save(&rem, paths->removed_file, NULL, 0);
        hf_removed_free(&rem);
    }
    if (paths->recent_file) {
        GuiRecent* rec = (GuiRecent*)calloc(1, sizeof *rec);
        if (rec) {
            gui_recent_load(rec, paths->recent_file);
            bool changed = false;
            for (int i = rec->count - 1; i >= 0; --i) {
                if (!strcmp(rec->game[i].path, target_path)) {
                    gui_recent_remove(rec, i);
                    changed = true;
                }
            }
            if (changed) gui_recent_save(rec, paths->recent_file);
            free(rec);
        }
    }
    pthread_mutex_unlock(hf_lock());
}

static void remove_game_execute(napi_env env, void* data) {
    (void)env;
    RemoveGameJob* job = (RemoveGameJob*)data;
    if (!job->path[0] || snx_is_link(job->path) || !snx_path_exists(job->path)) {
        job->json = hf_json_error("notFound", "目标文件或游戏目录不存在");
        return;
    }

    if (hf_jobs_active_id_for_path(job->path) != 0) {
        job->json = hf_json_error("jobRunning", "该游戏当前在编译队列中，请先取消或移除对应任务");
        return;
    }

    bool in_dumps = job->paths.dumps_dir && hf_path_inside_dir(job->path, job->paths.dumps_dir, false);
    bool in_recompiled = job->paths.recompiled_dir && hf_path_inside_dir(job->path, job->paths.recompiled_dir, false);
    if (!in_dumps && !in_recompiled) {
        fprintf(stderr, "HarmonyOS frontend: removeGame refused outside private storage: %s\n", job->path);
        job->json = hf_json_error("invalidPath", "仅允许移除应用私有 recompiled/ 或 dumps/ 目录内的游戏");
        return;
    }

    if (in_dumps) {
        if (!snx_is_file(job->path)) {
            job->json = hf_json_error("invalidPath", "不支持移除 dumps 内的非文件目标");
            return;
        }
        if (unlink(job->path) != 0) {
            int code = errno;
            char msg[256];
            snprintf(msg, sizeof msg, "无法删除安装包文件：%s (errno=%d)", strerror(code), code);
            job->json = hf_json_error("error", msg);
            return;
        }
        scrub_from_state_lists(&job->paths, job->path);
        hf_jobs_emit_library_changed("libraryEdit");
        job->json = snx_strdup("{\"ok\":true,\"message\":\"已移除安装包文件\"}");
        return;
    }

    /* in_recompiled: resolve the direct child game folder under recompiled_dir. */
    char* game_folder = snx_is_dir(job->path) ? snx_strdup(job->path) : snx_dirname(job->path);
    if (!game_folder || !hf_path_inside_dir(game_folder, job->paths.recompiled_dir, false)) {
        free(game_folder);
        job->json = hf_json_error("invalidPath", "无法定位有效的已重编译游戏目录");
        return;
    }
    /* Ensure game_folder is a direct child of recompiled_dir, never a nested subdir or root. */
    char* folder_parent = snx_dirname(game_folder);
    bool direct_child = folder_parent && hf_path_inside_dir(folder_parent, job->paths.recompiled_dir, true) &&
                        !hf_path_inside_dir(folder_parent, job->paths.recompiled_dir, false);
    free(folder_parent);
    if (!direct_child) {
        free(game_folder);
        job->json = hf_json_error("invalidPath", "目标不是有效的游戏根目录");
        return;
    }

    const char* game_name = snx_path_leaf(game_folder);
    char cache_err[256] = {0};
    snx_launcher_clean_game_cache(job->path, NULL, NULL, cache_err, sizeof cache_err);

    char err[256] = {0};
    bool ok = false;
    if (job->delete_saves) {
        ok = snx_remove_tree(game_folder) == 0;
        if (!ok) {
            char why[256];
            snprintf(err, sizeof err, "无法删除游戏目录：%s", snx_os_error(why, sizeof why));
        } else {
            SnxU64 tid = 0;
            if (snx_title_parse(game_name, &tid)) delete_global_saves_for_title(&job->paths, game_name);
        }
    } else {
        ok = remove_game_folder_keeping_saves(game_folder, game_name, err, sizeof err);
    }

    free(game_folder);
    if (!ok) {
        fprintf(stderr, "HarmonyOS frontend: removeGame failed (%s): %s\n", job->path, err);
        job->json = hf_json_error("error", err[0] ? err : "移除游戏失败");
        return;
    }

    scrub_from_state_lists(&job->paths, job->path);
    hf_jobs_emit_library_changed("libraryEdit");
    job->json = snx_strdup(job->delete_saves ? "{\"ok\":true,\"message\":\"已彻底移除游戏及存档\"}"
                                             : "{\"ok\":true,\"message\":\"已移除游戏（已保留存档）\"}");
}

static void remove_game_complete(napi_env env, napi_status status, void* data) {
    RemoveGameJob* job = (RemoveGameJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "移除游戏任务异常结束");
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

napi_value gui_harmony_remove_game(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1 || argc > 2) {
        napi_throw_error(env, NULL, "removeGame needs (path: string, deleteSaves?: boolean)");
        return NULL;
    }

    bool delete_saves = false;
    if (argc == 2) {
        napi_valuetype t1 = napi_undefined;
        if (napi_typeof(env, args[1], &t1) != napi_ok) {
            napi_throw_error(env, NULL, "removeGame invalid deleteSaves argument");
            return NULL;
        }
        if (t1 != napi_undefined && t1 != napi_null) {
            if (!hf_napi_get_bool(env, args[1], &delete_saves)) {
                napi_throw_error(env, NULL, "removeGame deleteSaves must be a boolean");
                return NULL;
            }
        }
    }

    RemoveGameJob* job = (RemoveGameJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_napi_get_string(env, args[0], job->path, sizeof job->path)) {
        free(job);
        napi_throw_error(env, NULL, "removeGame path must be a string");
        return NULL;
    }
    job->delete_saves = delete_saves;
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("error", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX removeGame", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, remove_game_execute, remove_game_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, remove_game_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度移除游戏任务");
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
