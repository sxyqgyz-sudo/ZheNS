/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS ArkTS frontend NAPI bridge (Wave 2): schema-driven settings,
   global/per-game read/write/reset, old settings cleanup, old file migration,
   storage usage breakdown, and legacy LLVM cache cleanup. */
#define _GNU_SOURCE
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "common/utilities/builtin_game_patches.h"
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/ini_lines.h"
#include "common/utilities/pad_map.h"
#include "common/utilities/pad_sdl.h"
#include "common/utilities/setup.h"
#include "common/utilities/users.h"
#include "common/utilities/vpad.h"
#include "nx/runtime/ini.h"
#include <SDL3/SDL.h>
#include "gui/browser.h"
#include "gui/clean.h"
#include "gui/i18n.h"
#include "gui/icons.h"
#include "gui/settings.h"
#include <yyjson.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- Section filtering & basicCategory mapping ---- */

#if defined(__OHOS__)
extern void snx_ohos_runtime_reload_ini(void);
extern int snx_ohos_runtime_is_running(void);
extern char* snx_ohos_runtime_list_gamepads_json(void);
extern char* snx_ohos_runtime_poll_gamepad_press_json(const char* action, int device_index);
#endif
static bool is_excluded_section(const char* name) {
    if (!name || !*name) return false;
    return !strcmp(name, "3DS") || !strcmp(name, "Vita") || !strcmp(name, "Linux") || !strcmp(name, "Android") ||
           !strcmp(name, "DS") || !strcmp(name, "GBA") || !strcmp(name, "Bluetooth");
}

static const char* map_section_to_basic_category(const char* sec) {
    if (!sec) return "geek";
    if (!strcmp(sec, "Display") || !strcmp(sec, "Audio") || !strcmp(sec, "User")) return "general";
    if (!strcmp(sec, "Graphics") || !strcmp(sec, "Performance")) return "graphics";
    if (!strcmp(sec, "On-screen controls") || !strcmp(sec, "Controllers")) return "controls";
    return "geek";
}

static const char* compute_basic_category(const char* section, const char* page, const char* key) {
    if (page && *page) {
        if (gui_page_is_basic(section, page)) return map_section_to_basic_category(section);
        return "geek";
    }
    const char* basic_sec = gui_setting_basic_section(section, key);
    if (!basic_sec) return "geek";
    return map_section_to_basic_category(basic_sec);
}

/* Split a row's section/page cleanly, preferring the active GUI_SETTING_PAGE range. */
static void resolve_row_section_page(const GuiSettings* gs, int row, int page_first, int page_end,
                                     const char* page_sec, const char* page_name, char* out_sec, size_t sec_size,
                                     char* out_page, size_t page_size) {
    const char* raw = gs->keys[row].section ? gs->keys[row].section : "";
    if (row >= page_first && row < page_end && page_sec && *page_sec) {
        snprintf(out_sec, sec_size, "%s", page_sec);
        snprintf(out_page, page_size, "%s", page_name ? page_name : "");
        return;
    }
    const char* slash = strchr(raw, '/');
    if (slash) {
        size_t len = (size_t)(slash - raw);
        if (len >= sec_size) len = sec_size - 1;
        memcpy(out_sec, raw, len);
        out_sec[len] = '\0';
        snprintf(out_page, page_size, "%s", slash + 1);
    } else {
        snprintf(out_sec, sec_size, "%s", raw);
        if (page_size) out_page[0] = '\0';
    }
}

/* ---- Scope resolution (global vs per-game <name>.picks) ---- */

static bool is_global_scope(const char* scope) { return scope && !strcmp(scope, "global"); }

/* Validate a per-game scope and compute its <name>.picks path. */
static bool resolve_game_picks_path(const char* scope, const FrontendPaths* paths, char** out_picks, char* err,
                                    size_t err_size) {
    *out_picks = NULL;
    if (!scope || !*scope || !paths->recompiled_dir || !*paths->recompiled_dir) {
        snprintf(err, err_size, "无效的游戏设置作用域");
        return false;
    }
    if (!hf_path_inside_dir(scope, paths->recompiled_dir, false) || !gui_game_folder(scope)) {
        snprintf(err, err_size, "游戏路径不在已重编译目录内或不是有效的游戏目录");
        return false;
    }
    char* folder = snx_dirname(scope);
    const char* name = folder ? snx_path_leaf(folder) : "";
    char* ini = (folder && *name) ? snx_game_ini(folder, name) : NULL;
    char* picks = ini ? snx_game_picks(ini) : NULL;
    free(ini);
    free(folder);
    if (!picks) {
        snprintf(err, err_size, "无法解析该游戏的独立设置文件路径");
        return false;
    }
    *out_picks = picks;
    return true;
}

static void strip_game_ini_keys(const char* game_ini, const char* single_key, const GuiSettings* reset_gs) {
    if (!game_ini || !snx_is_file(game_ini)) return;
    size_t size = 0;
    char* text = (char*)snx_read_file(game_ini, &size);
    if (!text) return;
    if (size == 0) {
        free(text);
        return;
    }
    char* out = (char*)malloc(size + 1);
    if (!out) {
        free(text);
        return;
    }
    size_t out_len = 0;
    bool removed = false;
    size_t i = 0;
    while (i < size) {
        size_t line_start = i;
        while (i < size && text[i] != '\n') ++i;
        size_t line_end = i;
        bool has_nl = i < size;

        size_t s = line_start;
        while (s < line_end && (text[s] == ' ' || text[s] == '\t' || text[s] == '\r')) ++s;

        bool drop = false;
        if (s < line_end && text[s] != ';' && text[s] != '#' && text[s] != '[') {
            size_t eq = line_start;
            while (eq < line_end && text[eq] != '=') ++eq;
            if (eq < line_end) {
                size_t ks = line_start;
                while (ks < eq && (text[ks] == ' ' || text[ks] == '\t' || text[ks] == '\r')) ++ks;
                size_t ke = eq;
                while (ke > ks && (text[ke - 1] == ' ' || text[ke - 1] == '\t' || text[ke - 1] == '\r')) --ke;
                size_t key_len = ke - ks;
                if (single_key) {
                    if (strlen(single_key) == key_len && !memcmp(text + ks, single_key, key_len)) drop = true;
                } else if (reset_gs) {
                    for (int r = reset_gs->own; r < reset_gs->count; ++r) {
                        const char* rk = reset_gs->values[r].key;
                        if (!rk || !rk[0]) continue;
                        if (strlen(rk) == key_len && !memcmp(text + ks, rk, key_len)) {
                            drop = true;
                            break;
                        }
                    }
                }
            }
        }

        if (drop) {
            removed = true;
        } else {
            size_t chunk = line_end - line_start + (has_nl ? 1 : 0);
            memcpy(out + out_len, text + line_start, chunk);
            out_len += chunk;
        }
        if (has_nl) ++i;
    }

    if (removed) {
        char* tmp = snx_format("%s.tmp", game_ini);
        if (tmp) {
            FILE* fp = fopen(tmp, "wb");
            if (fp) {
                if (out_len > 0) (void)fwrite(out, 1, out_len, fp);
                if (fclose(fp) == 0) {
                    if (rename(tmp, game_ini) != 0) remove(tmp);
                } else {
                    remove(tmp);
                }
            } else {
                remove(tmp);
            }
            free(tmp);
        }
    }

    free(out);
    free(text);
}

static const char* setting_raw_value(const GuiSettings* gs, int row) {
    const GuiThemeKey* k = &gs->keys[row];
    const GuiSetting* v = &gs->values[row];
    if (k->type == GUI_KEY_ACTION) return "";
    if (k->type == GUI_KEY_TEXT) return v->text;
    if (k->type == GUI_KEY_WORD) {
        if (!v->plain && v->word == 0) return "";
        if (v->values && v->values[v->word]) return v->values[v->word];
        if (k->words && k->words[v->word]) return k->words[v->word];
    }
    return "";
}

static int find_setting_row(const GuiSettings* gs, const char* key) {
    if (!gs || !key || !*key) return -1;
    for (int i = 0; i < gs->count; ++i) {
        if (gs->values[i].kind != 0 && gs->values[i].kind != GUI_SETTING_SECRET) continue;
        if (gs->values[i].key && !strcmp(gs->values[i].key, key)) return i;
    }
    return -1;
}

static bool scope_matches_title_id(const char* scope_path, const char* title16) {
    if (!scope_path || !title16 || strlen(title16) != 16) return false;
    for (const char* p = scope_path; *p; p++) {
        size_t i = 0;
        while (i < 16 && p[i]) {
            char a = p[i], b = title16[i];
            if (a >= 'a' && a <= 'f') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'f') b = (char)(b - 'a' + 'A');
            if (a != b) break;
            i++;
        }
        if (i == 16) return true;
    }
    return false;
}

static const char* ohos_title_default_for_path(const char* scope_path, const char* key) {
    if (!scope_path || !key) return NULL;
    if (scope_matches_title_id(scope_path, "0100C2500FC20000")) {
        if (!strcmp(key, "emulated_cores_mode") || !strcmp(key, "ohos_occlusion_queries")) return "1";
    }
    return NULL;
}

static const char* normalize_setting_raw(const char* key, const char* raw) {
    if (!raw) return "";
    if (key && !strcmp(key, "language")) {
        if (!strcmp(raw, "6")) return "15";  /* zh-CN -> zh-Hans (Simplified Chinese) */
        if (!strcmp(raw, "11")) return "16"; /* zh-TW -> zh-Hant (Traditional Chinese) */
    }
    return raw;
}

static bool is_row_explicitly_set(const GuiSettings* gs, int row) {
    if (!gs || row < 0 || row >= gs->count) return false;
    return gui_settings_at_start(gs, row) == 0;
}

static const char* effective_raw_value(const GuiSettings* target_gs, const GuiSettings* global_gs, bool is_game,
                                       const char* scope_path, int row) {
    const char* key = target_gs->values[row].key;
    if (is_row_explicitly_set(target_gs, row)) {
        const char* raw = setting_raw_value(target_gs, row);
        if (raw && raw[0]) return normalize_setting_raw(key, raw);
    }
    if (is_game && global_gs && key && key[0]) {
        int gidx = find_setting_row(global_gs, key);
        if (gidx >= 0 && is_row_explicitly_set(global_gs, gidx)) {
            const char* graw = setting_raw_value(global_gs, gidx);
            if (graw && graw[0]) return normalize_setting_raw(key, graw);
        }
    }
    if (is_game) {
        const char* tdef = ohos_title_default_for_path(scope_path, key);
        if (tdef) return normalize_setting_raw(key, tdef);
    }
    return normalize_setting_raw(key, target_gs->values[row].def ? target_gs->values[row].def : "");
}

static const char* word_label_for_raw(const GuiThemeKey* k, const GuiSetting* v, const char* raw) {
    if (!k || !v || !raw || !raw[0] || k->type != GUI_KEY_WORD || !k->words) return raw;
    int start = v->plain ? 0 : 1;
    for (int w = start; k->words[w]; ++w) {
        if (v->custom && w == v->custom) continue;
        const char* wval = (v->values && v->values[w]) ? v->values[w] : k->words[w];
        if (wval && !strcmp(wval, raw)) return snx_tr(k->words[w]);
    }
    return raw;
}

static void format_raw_label(const GuiThemeKey* k, const GuiSetting* v, const char* raw, char* out, size_t out_size) {
    if (!out || !out_size) return;
    out[0] = '\0';
    if (!k || !v) return;
    const char* val = normalize_setting_raw(v->key, raw);
    if (v->items > 0) {
        size_t pos = 0;
        int matched = 0;
        if (val && val[0]) {
            if (v->number == 'i') {
                char* end = NULL;
                long mask = strtol(val, &end, 10);
                if (end != val && mask > 0) {
                    for (int b = 0; b < v->items; ++b) {
                        long bit = v->item_value[b] ? strtol(v->item_value[b], NULL, 10) : 0;
                        if (bit > 0 && (mask & bit) != 0) {
                            const char* blbl = v->item_label[b] ? snx_tr(v->item_label[b]) : v->item_value[b];
                            pos += (size_t)snprintf(out + pos, pos < out_size ? out_size - pos : 0, "%s%s",
                                                    matched++ ? "、" : "", blbl ? blbl : "");
                        }
                    }
                }
            } else {
                for (int b = 0; b < v->items; ++b) {
                    const char* bv = v->item_value[b];
                    if (!bv || !bv[0]) continue;
                    size_t blen = strlen(bv);
                    const char* p = val;
                    while ((p = strstr(p, bv)) != NULL) {
                        bool left_ok = (p == val) || p[-1] == ',' || p[-1] == ' ';
                        bool right_ok = p[blen] == '\0' || p[blen] == ',' || p[blen] == ' ';
                        if (left_ok && right_ok) {
                            const char* blbl = v->item_label[b] ? snx_tr(v->item_label[b]) : bv;
                            pos += (size_t)snprintf(out + pos, pos < out_size ? out_size - pos : 0, "%s%s",
                                                    matched++ ? "、" : "", blbl ? blbl : "");
                            break;
                        }
                        p += blen;
                    }
                }
            }
        }
        if (matched == 0 && v->fallback && v->fallback[0]) {
            snprintf(out, out_size, "%s", snx_tr(v->fallback));
        }
        return;
    }
    if (k->type == GUI_KEY_WORD && k->words) {
        if (val && val[0]) {
            const char* lbl = word_label_for_raw(k, v, val);
            snprintf(out, out_size, "%s", lbl ? lbl : val);
            return;
        }
    }
    if (val && val[0]) {
        snprintf(out, out_size, "%s", val);
    } else if (v->fallback && v->fallback[0]) {
        snprintf(out, out_size, "%s", snx_tr(v->fallback));
    }
}

static void format_clean_setting_shown(const GuiSettings* target_gs, const GuiSettings* global_gs, bool is_game,
                                       const char* scope_path, int row, char* out, size_t out_size) {
    if (!target_gs || row < 0 || row >= target_gs->count) {
        if (out && out_size) out[0] = '\0';
        return;
    }
    const char* eff = effective_raw_value(target_gs, global_gs, is_game, scope_path, row);
    format_raw_label(&target_gs->keys[row], &target_gs->values[row], eff, out, out_size);
}

static bool word_allows_empty_value(const GuiThemeKey* k, const GuiSetting* v) {
    if (!k || !v || k->type != GUI_KEY_WORD || !v->values || !k->words) return false;
    int start = v->plain ? 0 : 1;
    for (int w = start; k->words[w]; ++w) {
        if (v->custom && w == v->custom) continue;
        if (v->values[w] && v->values[w][0] == '\0') return true;
    }
    return false;
}

/* ---- 1. settingsSchema(scope) ---- */

typedef struct {
    char name[128];
    yyjson_mut_val* items_arr;
} SchemaSectionSlot;

static yyjson_mut_val* find_or_add_section(yyjson_mut_doc* doc, yyjson_mut_val* sections_arr,
                                           SchemaSectionSlot** slots, size_t* count, size_t* cap,
                                           const char* section_name) {
    for (size_t i = 0; i < *count; ++i) {
        if (!strcmp((*slots)[i].name, section_name)) return (*slots)[i].items_arr;
    }
    if (*count == *cap) {
        size_t new_cap = *cap ? (*cap * 2) : 16;
        SchemaSectionSlot* grown = (SchemaSectionSlot*)realloc(*slots, new_cap * sizeof *grown);
        if (!grown) return NULL;
        *slots = grown;
        *cap = new_cap;
    }
    yyjson_mut_val* sec_obj = yyjson_mut_arr_add_obj(doc, sections_arr);
    if (!sec_obj) return NULL;
    yyjson_mut_val* items_arr = yyjson_mut_arr(doc);
    if (!items_arr) return NULL;
    yyjson_mut_obj_add_strcpy(doc, sec_obj, "name", section_name);
    yyjson_mut_obj_add_strcpy(doc, sec_obj, "label", snx_tr(gui_group_name(section_name)));
    yyjson_mut_obj_add_val(doc, sec_obj, "items", items_arr);

    SchemaSectionSlot* slot = &(*slots)[(*count)++];
    snprintf(slot->name, sizeof slot->name, "%s", section_name);
    slot->items_arr = items_arr;
    return items_arr;
}

static const char* setting_kind_str(const GuiThemeKey* k, const GuiSetting* v) {
    if (v->kind == GUI_SETTING_SECRET) return "secret";
    if (v->items > 0) return "boxes";
    if (v->slider) return "slider";
    if (k->type == GUI_KEY_WORD) return "words";
    if (k->numeric || (k->type == GUI_KEY_TEXT && v->number != 0)) return "number";
    return "text";
}

napi_value gui_harmony_settings_schema(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    char scope[4096] = {0};
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_string(env, arg, scope, sizeof scope)) {
        napi_throw_error(env, NULL, "settingsSchema needs (scope: string)");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    bool is_game = !is_global_scope(scope);
    char* picks_path = NULL;
    if (is_game) {
        char scope_err[256] = {0};
        if (!resolve_game_picks_path(scope, &paths, &picks_path, scope_err, sizeof scope_err)) {
            fprintf(stderr, "HarmonyOS frontend: settingsSchema invalid scope '%s': %s\n", scope, scope_err);
            hf_paths_free(&paths);
            char* err = hf_json_error("invalidScope", scope_err);
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
    }
    hf_paths_free(&paths);

    GuiSettings game_gs = {0};
    const GuiSettings* target_gs = NULL;
    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    const GuiSettings* global_gs = hf_settings_locked();
    if (!is_game) {
        target_gs = global_gs;
    } else {
        const char* list = hf_settings_list_locked();
        if (gui_settings_read_game(&game_gs, list) != 0) {
            pthread_mutex_unlock(hf_lock());
            free(picks_path);
            fprintf(stderr, "HarmonyOS frontend: settingsSchema gui_settings_read_game failed\n");
            char* err = hf_json_error("error", "读取单游戏设置定义失败");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        gui_settings_mark(&game_gs);
        target_gs = &game_gs;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        if (is_game) gui_settings_free(&game_gs);
        pthread_mutex_unlock(hf_lock());
        free(picks_path);
        char* err = hf_json_error("error", "内存不足");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "scope", scope);
    yyjson_mut_obj_add_bool(doc, root, "isGame", is_game);
    yyjson_mut_val* sections_arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "sections", sections_arr);

    SchemaSectionSlot* slots = NULL;
    size_t slot_count = 0, slot_cap = 0;

    int page_first = -1, page_end = -1;
    char cur_page_sec[128] = {0};
    char cur_page_name[128] = {0};

    for (int i = 0; i < target_gs->count; ++i) {
        const GuiThemeKey* k = &target_gs->keys[i];
        const GuiSetting* v = &target_gs->values[i];

        if (v->kind == GUI_SETTING_PAGE) {
            page_first = v->first;
            page_end = v->first + v->count;
            snprintf(cur_page_sec, sizeof cur_page_sec, "%s", k->section ? k->section : "");
            snprintf(cur_page_name, sizeof cur_page_name, "%s", v->key ? v->key : "");
            continue;
        }
        if (v->kind == GUI_SETTING_ALL || v->kind == GUI_SETTING_LINK) continue;

        char sec_name[128] = {0};
        char page_name[128] = {0};
        resolve_row_section_page(target_gs, i, page_first, page_end, cur_page_sec, cur_page_name, sec_name,
                                 sizeof sec_name, page_name, sizeof page_name);
        if (!sec_name[0] || is_excluded_section(sec_name) || (page_name[0] && is_excluded_section(page_name)))
            continue;

        const char* key_str = v->key ? v->key : "";
        if (!strcmp(key_str, "ohos_frame_gen") && !snx_ohos_probe_ai_frame_gen()) continue;
        /* Hide resolution scale on HarmonyOS (forces non-1.0 slow paths & hurts perf); use native DRS/RRS + upscaler instead. */
        if (!strcmp(key_str, "resolution")) continue;
        /* Legacy BOTW-only key is superseded by the unified per-game game_dynamic_fps option. */
        if (!strcmp(key_str, "botw_dynamic_fps")) continue;
        const SnxBuiltinFpsProfile* fps_prof = NULL;
        const SnxBuiltinResProfile* res_prof = NULL;
        if (!strcmp(key_str, "game_dynamic_fps")) {
            if (!is_game) continue;
            fps_prof = snx_builtin_fps_profile_for_scope(picks_path ? picks_path : scope);
            if (!fps_prof) continue;
        }
        if (!strcmp(key_str, "game_native_res")) {
            if (!is_game) continue;
            res_prof = snx_builtin_res_profile_for_scope(picks_path ? picks_path : scope);
            if (!res_prof) continue;
        }
        yyjson_mut_val* items_arr = find_or_add_section(doc, sections_arr, &slots, &slot_count, &slot_cap, sec_name);
        if (!items_arr) continue;

        yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, items_arr);
        if (!item) continue;

        const char* label_en = (k->key && k->key[0]) ? k->key : key_str;
        const char* help_en = (k->about && k->about[0]) ? k->about : "";
        const char* kind = setting_kind_str(k, v);
        const char* basic_cat = compute_basic_category(sec_name, page_name, key_str);
        const char* def_val = normalize_setting_raw(key_str, v->def ? v->def : "");
        char def_lbl_buf[GUI_SETTING_TEXT + 128] = {0};
        if (is_game) {
            const char* tdef = ohos_title_default_for_path(picks_path ? picks_path : scope, key_str);
            if (tdef) def_val = normalize_setting_raw(key_str, tdef);
        }
        format_raw_label(k, v, def_val, def_lbl_buf, sizeof def_lbl_buf);
        const char* def_lbl = def_lbl_buf[0] ? def_lbl_buf : def_val;

        char inherited_lbl_buf[GUI_SETTING_TEXT + 128] = {0};
        if (is_game && global_gs && key_str[0]) {
            int gidx = find_setting_row(global_gs, key_str);
            if (gidx >= 0 && is_row_explicitly_set(global_gs, gidx)) {
                const char* graw = setting_raw_value(global_gs, gidx);
                format_raw_label(k, v, graw, inherited_lbl_buf, sizeof inherited_lbl_buf);
            }
        }
        const char* inherited_lbl = inherited_lbl_buf[0] ? inherited_lbl_buf : def_lbl;

        const char* help_zh = help_en[0] ? snx_tr(help_en) : "";
        char dynamic_help[1024] = {0};
        if (fps_prof) {
            snprintf(dynamic_help, sizeof dynamic_help,
                     "当前已识别《%s》（适配版本：%s）。%s%s",
                     fps_prof->name_zh, fps_prof->supported_ver,
                     fps_prof->needs_pchtxt
                         ? "首次开启将自动安装内置 ExeFS 代码补丁并提示执行一次「重新编译」，之后即可免重编译随时切换 30 / 45 / 60 帧且保持正常倍速。"
                         : "采用纯内存动态步长/帧率锁调节，免重编译实时生效，切换 30 / 45 / 60 帧均保持正常 1 倍时间流速。",
                     (fps_prof->build_id_hex && fps_prof->build_id_hex[0])
                         ? "（若游戏版本与适配版本不一致，该设置不会误写内存。）"
                         : "");
            help_zh = dynamic_help;
        } else if (res_prof) {
            snprintf(dynamic_help, sizeof dynamic_help,
                     "当前已识别《%s》（适配版本：%s）。直接调整游戏内部 3D 渲染分辨率比例（DRS/RRS），保持 2D 界面与文字原生清晰，同时保留模拟器「分辨率缩放 = 1.0」零开销快路径。推荐保持「分辨率缩放 = 1.0」并搭配「鸿蒙 XEngine AI 超分」使用，免重编译实时生效。",
                     res_prof->name_zh, res_prof->supported_ver);
            help_zh = dynamic_help;
        }

        yyjson_mut_obj_add_strcpy(doc, item, "key", key_str);
        yyjson_mut_obj_add_strcpy(doc, item, "section", sec_name);
        yyjson_mut_obj_add_strcpy(doc, item, "page", page_name);
        yyjson_mut_obj_add_strcpy(doc, item, "pageLabel", page_name[0] ? snx_tr(page_name) : "");
        yyjson_mut_obj_add_strcpy(doc, item, "label", label_en[0] ? snx_tr(label_en) : "");
        yyjson_mut_obj_add_strcpy(doc, item, "help", help_zh);
        yyjson_mut_obj_add_str(doc, item, "kind", kind);
        yyjson_mut_obj_add_str(doc, item, "basicCategory", basic_cat);
        yyjson_mut_obj_add_strcpy(doc, item, "defaultValue", def_val);
        yyjson_mut_obj_add_strcpy(doc, item, "defaultLabel", def_lbl);
        yyjson_mut_obj_add_strcpy(doc, item, "inheritedLabel", inherited_lbl);

        yyjson_mut_val* words_arr = yyjson_mut_arr(doc);
        if (k->type == GUI_KEY_WORD && k->words) {
            for (int w = 0; k->words[w]; ++w) {
                if (v->custom && w == v->custom) continue;
                if (!(!v->plain && w == 0) && !strcmp(key_str, "language")) {
                    const char* wval_chk = (v->values && v->values[w]) ? v->values[w] : k->words[w];
                    /* Hide legacy zh-CN (6) and zh-TW (11); keep standard zh-Hans (15) and zh-Hant (16). */
                    if (wval_chk && (!strcmp(wval_chk, "6") || !strcmp(wval_chk, "11"))) continue;
                }
                yyjson_mut_val* wobj = yyjson_mut_arr_add_obj(doc, words_arr);
                if (!wobj) continue;
                if (!v->plain && w == 0) {
                    yyjson_mut_obj_add_str(doc, wobj, "value", "");
                    yyjson_mut_obj_add_strcpy(doc, wobj, "label", is_game ? snx_tr("Global") : snx_tr("[default]"));
                } else {
                    const char* wval = (v->values && v->values[w]) ? v->values[w] : k->words[w];
                    yyjson_mut_obj_add_strcpy(doc, wobj, "value", wval ? wval : "");
                    yyjson_mut_obj_add_strcpy(doc, wobj, "label", snx_tr(k->words[w]));
                }
            }
        }
        yyjson_mut_obj_add_val(doc, item, "words", words_arr);

        const char* num_type = "";
        double min_val = 0.0, max_val = 0.0;
        if (v->number == 'i' || (k->numeric && k->whole)) {
            num_type = "int";
            min_val = k->numeric ? k->lo : v->lo;
            max_val = k->numeric ? k->hi : v->hi;
        } else if (v->number == 'f' || k->numeric) {
            num_type = "float";
            min_val = k->numeric ? k->lo : v->lo;
            max_val = k->numeric ? k->hi : v->hi;
        }
        if (!isfinite(min_val)) min_val = 0.0;
        if (!isfinite(max_val)) max_val = 0.0;

        yyjson_mut_obj_add_str(doc, item, "numberType", num_type);
        yyjson_mut_obj_add_real(doc, item, "min", min_val);
        yyjson_mut_obj_add_real(doc, item, "max", max_val);
        yyjson_mut_obj_add_bool(doc, item, "open", v->open != 0);

        bool ohos_haptics_unlocked = false;
#if defined(SNX_INI_OHOS_CONTROLS_HAPTICS)
        if (!strcmp(key_str, "controls_haptics")) ohos_haptics_unlocked = true;
#endif
        bool disabled = v->needs_build != 0 || (!ohos_haptics_unlocked && v->only != NULL && v->only[0] != '\0');
        const char* disabled_reason = "";
        if (v->needs_build)
            disabled_reason = "当前构建未启用此功能";
        else if (!ohos_haptics_unlocked && v->only && v->only[0])
            disabled_reason = snx_tr(v->only);
        yyjson_mut_obj_add_bool(doc, item, "disabled", disabled);
        yyjson_mut_obj_add_strcpy(doc, item, "disabledReason", disabled_reason);

        yyjson_mut_val* boxes_arr = yyjson_mut_arr(doc);
        if (v->items > 0) {
            for (int b = 0; b < v->items; ++b) {
                yyjson_mut_val* bobj = yyjson_mut_arr_add_obj(doc, boxes_arr);
                if (!bobj) continue;
                const char* bval = v->item_value[b] ? v->item_value[b] : "";
                const char* blbl = v->item_label[b] ? snx_tr(v->item_label[b]) : "";
                const char* babt = (v->item_about[b] && v->item_about[b][0]) ? snx_tr(v->item_about[b]) : "";
                yyjson_mut_obj_add_strcpy(doc, bobj, "value", bval);
                yyjson_mut_obj_add_strcpy(doc, bobj, "label", blbl);
                yyjson_mut_obj_add_strcpy(doc, bobj, "about", babt);
            }
        }
        yyjson_mut_obj_add_val(doc, item, "boxes", boxes_arr);
    }

    free(slots);
    if (is_game) gui_settings_free(&game_gs);
    pthread_mutex_unlock(hf_lock());
    free(picks_path);

    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!json) json = hf_json_error("error", "序列化设置结构失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

/* ---- 2. readSettings(scope) ---- */

napi_value gui_harmony_read_settings(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    char scope[4096] = {0};
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_string(env, arg, scope, sizeof scope)) {
        napi_throw_error(env, NULL, "readSettings needs (scope: string)");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    bool is_game = !is_global_scope(scope);
    char* picks_path = NULL;
    char* users_dir = paths.users_dir ? snx_strdup(paths.users_dir) : NULL;
    if (is_game) {
        char scope_err[256] = {0};
        if (!resolve_game_picks_path(scope, &paths, &picks_path, scope_err, sizeof scope_err)) {
            fprintf(stderr, "HarmonyOS frontend: readSettings invalid scope '%s': %s\n", scope, scope_err);
            free(users_dir);
            hf_paths_free(&paths);
            char* err = hf_json_error("invalidScope", scope_err);
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
    }
    hf_paths_free(&paths);

    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    GuiSettings* global_gs = hf_settings_locked();
    GuiSettings game_gs = {0};
    const GuiSettings* target_gs = global_gs;

    if (is_game) {
        const char* list = hf_settings_list_locked();
        if (gui_settings_read_game(&game_gs, list) != 0) {
            pthread_mutex_unlock(hf_lock());
            free(picks_path);
            free(users_dir);
            fprintf(stderr, "HarmonyOS frontend: readSettings gui_settings_read_game failed\n");
            char* err = hf_json_error("error", "读取单游戏设置表失败");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        gui_settings_mark(&game_gs);
        if (picks_path && snx_is_file(picks_path)) {
            char old_notice[512] = {0};
            gui_settings_load(&game_gs, picks_path, old_notice, sizeof old_notice);
        }
        target_gs = &game_gs;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        if (is_game) gui_settings_free(&game_gs);
        pthread_mutex_unlock(hf_lock());
        free(picks_path);
        free(users_dir);
        char* err = hf_json_error("error", "内存不足");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "scope", scope);
    yyjson_mut_obj_add_int(doc, root, "changedCount", gui_settings_changed(target_gs));
    yyjson_mut_val* values_obj = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "values", values_obj);

    int page_first = -1, page_end = -1;
    char cur_page_sec[128] = {0};
    char cur_page_name[128] = {0};

    for (int i = 0; i < target_gs->count; ++i) {
        const GuiThemeKey* k = &target_gs->keys[i];
        const GuiSetting* v = &target_gs->values[i];

        if (v->kind == GUI_SETTING_PAGE) {
            page_first = v->first;
            page_end = v->first + v->count;
            snprintf(cur_page_sec, sizeof cur_page_sec, "%s", k->section ? k->section : "");
            snprintf(cur_page_name, sizeof cur_page_name, "%s", v->key ? v->key : "");
            continue;
        }
        if (v->kind == GUI_SETTING_ALL || v->kind == GUI_SETTING_LINK) continue;
        if (!v->key || !v->key[0]) continue;

        char sec_name[128] = {0};
        char page_name[128] = {0};
        resolve_row_section_page(target_gs, i, page_first, page_end, cur_page_sec, cur_page_name, sec_name,
                                 sizeof sec_name, page_name, sizeof page_name);
        if (!sec_name[0] || is_excluded_section(sec_name) || (page_name[0] && is_excluded_section(page_name)))
            continue;

        bool is_def = gui_settings_at_start(target_gs, i) != 0;
        bool inherited = is_game && is_def;
        const char* raw = normalize_setting_raw(v->key, setting_raw_value(target_gs, i));
        char shown[GUI_SETTING_TEXT + 128] = {0};
        if (v->kind == GUI_SETTING_SECRET) {
            bool has_pw = false;
            if (!is_game && users_dir && users_dir[0]) {
                char pw_buf[GUI_SETTING_TEXT] = {0};
                char pw_why[256] = {0};
                if (snx_users_room_password(users_dir, pw_buf, sizeof pw_buf, NULL, pw_why, sizeof pw_why) == 0 &&
                    pw_buf[0] != '\0') {
                    has_pw = true;
                }
                memset(pw_buf, 0, sizeof pw_buf);
            }
            raw = has_pw ? "set" : "";
            snprintf(shown, sizeof shown, "%s", has_pw ? "已设置" : "");
            is_def = !has_pw;
            inherited = false;
        } else {
            format_clean_setting_shown(target_gs, global_gs, is_game, picks_path, i, shown, sizeof shown);
        }

        yyjson_mut_val* entry = yyjson_mut_obj(doc);
        if (!entry) continue;
        yyjson_mut_obj_add_strcpy(doc, entry, "raw", raw ? raw : "");
        yyjson_mut_obj_add_strcpy(doc, entry, "shown", shown);
        yyjson_mut_obj_add_bool(doc, entry, "isDefault", is_def);
        yyjson_mut_obj_add_bool(doc, entry, "inherited", inherited);
        const char* effective_raw =
            (v->kind == GUI_SETTING_SECRET) ? (raw ? raw : "")
                                            : effective_raw_value(target_gs, global_gs, is_game, picks_path, i);
        yyjson_mut_obj_add_strcpy(doc, entry, "effectiveRaw", effective_raw);
        yyjson_mut_obj_add(values_obj, yyjson_mut_strcpy(doc, v->key), entry);
    }

    if (is_game) gui_settings_free(&game_gs);
    pthread_mutex_unlock(hf_lock());
    free(picks_path);
    free(users_dir);

    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!json) json = hf_json_error("error", "序列化设置值失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

/* ---- 3. writeSetting(scope, key, value) ---- */

napi_value gui_harmony_write_setting(napi_env env, napi_callback_info info) {
    napi_value args[3] = {NULL, NULL, NULL};
    size_t argc = 3;
    char scope[4096] = {0};
    char key[256] = {0};
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 3 ||
        !hf_napi_get_string(env, args[0], scope, sizeof scope) ||
        !hf_napi_get_string(env, args[1], key, sizeof key)) {
        napi_throw_error(env, NULL, "writeSetting needs (scope: string, key: string, value: string | null)");
        return NULL;
    }

    napi_valuetype val_type = napi_undefined;
    if (napi_typeof(env, args[2], &val_type) != napi_ok) {
        napi_throw_error(env, NULL, "writeSetting value type check failed");
        return NULL;
    }
    bool is_null = (val_type == napi_null || val_type == napi_undefined);
    char val_buf[GUI_SETTING_TEXT] = {0};
    if (!is_null) {
        if (val_type != napi_string || !hf_napi_get_string(env, args[2], val_buf, sizeof val_buf)) {
            napi_throw_error(env, NULL, "writeSetting value must be a string or null");
            return NULL;
        }
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    bool is_game = !is_global_scope(scope);
    char* save_path = NULL;
    char* users_dir = paths.users_dir ? snx_strdup(paths.users_dir) : NULL;
    if (is_game) {
        char scope_err[256] = {0};
        if (!resolve_game_picks_path(scope, &paths, &save_path, scope_err, sizeof scope_err)) {
            fprintf(stderr, "HarmonyOS frontend: writeSetting invalid scope '%s': %s\n", scope, scope_err);
            free(users_dir);
            hf_paths_free(&paths);
            char* err = hf_json_error("invalidScope", scope_err);
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
    } else {
        save_path = paths.settings_file ? snx_strdup(paths.settings_file) : NULL;
    }
    hf_paths_free(&paths);

    if (!save_path || !*save_path) {
        free(save_path);
        free(users_dir);
        char* err = hf_json_error("error", "设置文件路径未配置");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    GuiSettings* global_gs = hf_settings_locked();
    GuiSettings game_gs = {0};
    GuiSettings* target_gs = global_gs;

    if (is_game) {
        const char* list = hf_settings_list_locked();
        if (gui_settings_read_game(&game_gs, list) != 0) {
            pthread_mutex_unlock(hf_lock());
            free(save_path);
            free(users_dir);
            char* err = hf_json_error("error", "读取单游戏设置表失败");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        gui_settings_mark(&game_gs);
        if (snx_is_file(save_path)) {
            char old_notice[512] = {0};
            gui_settings_load(&game_gs, save_path, old_notice, sizeof old_notice);
        }
        target_gs = &game_gs;
    }

    int idx = find_setting_row(target_gs, key);
    if (idx < 0) {
        if (is_game) gui_settings_free(&game_gs);
        pthread_mutex_unlock(hf_lock());
        free(save_path);
        free(users_dir);
        fprintf(stderr, "HarmonyOS frontend: writeSetting unknown key '%s'\n", key);
        char* err = hf_json_error("notFound", "未找到该设置项");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    GuiSetting* v = &target_gs->values[idx];
    if (v->kind == GUI_SETTING_SECRET) {
        if (is_game || !users_dir || !users_dir[0]) {
            if (is_game) gui_settings_free(&game_gs);
            pthread_mutex_unlock(hf_lock());
            free(save_path);
            free(users_dir);
            char* err = hf_json_error("invalidScope", "联机房间密码仅支持在全局设置中保存");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        const char* next_pw = is_null ? "" : val_buf;
        char pw_why[256] = {0};
        if (snx_users_room_password_set(users_dir, next_pw, pw_why, sizeof pw_why) != 0) {
            pthread_mutex_unlock(hf_lock());
            free(save_path);
            free(users_dir);
            fprintf(stderr, "HarmonyOS frontend: writeSetting room_password failed: %s\n", pw_why);
            char* err = hf_json_error("ioError", pw_why[0] ? pw_why : "保存联机房间密码失败");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        bool has_pw = next_pw[0] != '\0';
        int changed = gui_settings_changed(target_gs);
        pthread_mutex_unlock(hf_lock());
        free(save_path);
        free(users_dir);
        yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
        char* json = NULL;
        if (doc) {
            yyjson_mut_val* root = yyjson_mut_obj(doc);
            yyjson_mut_doc_set_root(doc, root);
            yyjson_mut_obj_add_bool(doc, root, "ok", true);
            yyjson_mut_obj_add_strcpy(doc, root, "key", key);
            yyjson_mut_obj_add_str(doc, root, "raw", has_pw ? "set" : "");
            yyjson_mut_obj_add_str(doc, root, "shown", has_pw ? "已设置" : "");
            yyjson_mut_obj_add_bool(doc, root, "isDefault", !has_pw);
            yyjson_mut_obj_add_int(doc, root, "changedCount", changed);
            json = yyjson_mut_write(doc, 0, NULL);
            yyjson_mut_doc_free(doc);
        }
        if (!json) json = hf_json_error("error", "序列化写入结果失败");
        napi_value ret = hf_napi_json_string(env, json);
        free(json);
        return ret;
    }

    if (v->needs_build) {
        if (is_game) gui_settings_free(&game_gs);
        pthread_mutex_unlock(hf_lock());
        free(save_path);
        free(users_dir);
        char* err = hf_json_error("disabled", "当前构建不支持修改此设置项");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    bool empty_allowed = !is_null && val_buf[0] == '\0' && word_allows_empty_value(&target_gs->keys[idx], v);
    if (is_null || (val_buf[0] == '\0' && !empty_allowed)) {
        gui_settings_reset(target_gs, idx);
    } else {
        int ok = gui_settings_set(target_gs, key, val_buf);
        if (!ok && v->items > 0) {
            snprintf(v->text, sizeof v->text, "%s", val_buf);
            ok = 1;
        }
        if (!ok) {
            if (is_game) gui_settings_free(&game_gs);
            pthread_mutex_unlock(hf_lock());
            free(save_path);
            free(users_dir);
            fprintf(stderr, "HarmonyOS frontend: writeSetting rejected %s=%s\n", key, val_buf);
            char* err = hf_json_error("invalidValue", "设置值无效或超出允许范围");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        gui_settings_sync(target_gs);
    }

    char* parent = snx_dirname(save_path);
    if (parent) {
        (void)snx_mkdirs(parent);
        free(parent);
    }

    if (gui_settings_save(target_gs, save_path) != 0) {
        if (!is_game) hf_refresh_settings_locked();
        if (is_game) gui_settings_free(&game_gs);
        pthread_mutex_unlock(hf_lock());
        fprintf(stderr, "HarmonyOS frontend: writeSetting save failed for '%s'\n", save_path);
        free(save_path);
        free(users_dir);
        char* err = hf_json_error("ioError", "保存设置文件失败");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    if (is_game && (is_null || (val_buf[0] == '\0' && !empty_allowed))) {
        size_t plen = strlen(save_path);
        if (plen > 6 && !strcmp(save_path + plen - 6, ".picks")) {
            char* game_ini = snx_format("%.*s.ini", (int)(plen - 6), save_path);
            if (game_ini) {
                strip_game_ini_keys(game_ini, key, NULL);
                free(game_ini);
            }
        }
    }

    bool needs_recompile = false;
    char recompile_hint[512] = {0};
    if (is_game && !strcmp(key, "game_dynamic_fps") && !is_null && val_buf[0] != '\0' && strcmp(val_buf, "0") != 0) {
        const SnxBuiltinFpsProfile* prof = snx_builtin_fps_profile_for_scope(save_path);
        if (prof && prof->needs_pchtxt) {
            (void)snx_builtin_fps_ensure_mod(scope, prof, &needs_recompile, recompile_hint, sizeof recompile_hint);
        }
    }

    bool is_def = gui_settings_at_start(target_gs, idx) != 0;
    const char* raw = normalize_setting_raw(key, setting_raw_value(target_gs, idx));
    char shown[GUI_SETTING_TEXT + 128] = {0};
    format_clean_setting_shown(target_gs, global_gs, is_game, save_path, idx, shown, sizeof shown);
    int changed = gui_settings_changed(target_gs);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* json = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_strcpy(doc, root, "key", key);
        yyjson_mut_obj_add_strcpy(doc, root, "raw", raw ? raw : "");
        yyjson_mut_obj_add_strcpy(doc, root, "effectiveRaw",
                                  effective_raw_value(target_gs, global_gs, is_game, save_path, idx));
        yyjson_mut_obj_add_strcpy(doc, root, "shown", shown);
        yyjson_mut_obj_add_bool(doc, root, "isDefault", is_def);
        yyjson_mut_obj_add_int(doc, root, "changedCount", changed);
        yyjson_mut_obj_add_bool(doc, root, "needsRecompile", needs_recompile);
        yyjson_mut_obj_add_strcpy(doc, root, "recompileHint", recompile_hint);
        json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }

    if (is_game) gui_settings_free(&game_gs);
    pthread_mutex_unlock(hf_lock());
#if defined(__OHOS__)
    snx_ohos_runtime_reload_ini();
#endif
    free(save_path);
    free(users_dir);

    if (!json) json = hf_json_error("error", "序列化写入结果失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

/* ---- 4. resetSettings(scope) ---- */

napi_value gui_harmony_reset_settings(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    char scope[4096] = {0};
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_string(env, arg, scope, sizeof scope)) {
        napi_throw_error(env, NULL, "resetSettings needs (scope: string)");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    bool is_game = !is_global_scope(scope);
    char* save_path = NULL;
    if (is_game) {
        char scope_err[256] = {0};
        if (!resolve_game_picks_path(scope, &paths, &save_path, scope_err, sizeof scope_err)) {
            fprintf(stderr, "HarmonyOS frontend: resetSettings invalid scope '%s': %s\n", scope, scope_err);
            hf_paths_free(&paths);
            char* err = hf_json_error("invalidScope", scope_err);
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
    } else {
        save_path = paths.settings_file ? snx_strdup(paths.settings_file) : NULL;
    }
    hf_paths_free(&paths);

    if (!save_path || !*save_path) {
        free(save_path);
        char* err = hf_json_error("error", "设置文件路径未配置");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    GuiSettings* global_gs = hf_settings_locked();
    GuiSettings game_gs = {0};
    GuiSettings* target_gs = global_gs;

    if (is_game) {
        const char* list = hf_settings_list_locked();
        if (gui_settings_read_game(&game_gs, list) != 0) {
            pthread_mutex_unlock(hf_lock());
            free(save_path);
            char* err = hf_json_error("error", "读取单游戏设置表失败");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        gui_settings_mark(&game_gs);
        if (snx_is_file(save_path)) {
            char old_notice[512] = {0};
            gui_settings_load(&game_gs, save_path, old_notice, sizeof old_notice);
        }
        target_gs = &game_gs;
    }

    gui_settings_reset(target_gs, -1);

    char* parent = snx_dirname(save_path);
    if (parent) {
        (void)snx_mkdirs(parent);
        free(parent);
    }
    if (gui_settings_save(target_gs, save_path) != 0) {
        if (!is_game) hf_refresh_settings_locked();
        if (is_game) gui_settings_free(&game_gs);
        pthread_mutex_unlock(hf_lock());
        fprintf(stderr, "HarmonyOS frontend: resetSettings save failed for '%s'\n", save_path);
        free(save_path);
        char* err = hf_json_error("ioError", "重置设置文件失败");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    if (is_game) {
        size_t plen = strlen(save_path);
        if (plen > 6 && !strcmp(save_path + plen - 6, ".picks")) {
            char* game_ini = snx_format("%.*s.ini", (int)(plen - 6), save_path);
            if (game_ini) {
                strip_game_ini_keys(game_ini, NULL, &game_gs);
                free(game_ini);
            }
        }
    }

    int changed = gui_settings_changed(target_gs);
    if (is_game) gui_settings_free(&game_gs);
    pthread_mutex_unlock(hf_lock());
#if defined(__OHOS__)
    snx_ohos_runtime_reload_ini();
#endif
    free(save_path);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* json = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_int(doc, root, "changedCount", changed);
        yyjson_mut_obj_add_str(doc, root, "message",
                               is_game ? "已重置该游戏的自定义设置" : "已恢复全部全局默认设置");
        json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }
    if (!json) json = hf_json_error("error", "序列化重置结果失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

/* ---- Shared GuiCleaned JSON serializer ---- */

static char* serialize_cleaned_json(const GuiCleaned* cleaned, const char* message) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_int(doc, root, "count", cleaned->count);
    yyjson_mut_obj_add_int(doc, root, "done", cleaned->done);
    yyjson_mut_val* items = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "items", items);

    char* file_buf = (char*)malloc(4400);
    char* what_buf = (char*)malloc(4400);
    if (file_buf && what_buf && cleaned->text) {
        const char* at = cleaned->text;
        while (at && *at) {
            bool ok = false;
            at = gui_cleaned_entry(at, &ok, file_buf, what_buf, 4400);
            yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, items);
            if (!obj) continue;
            yyjson_mut_obj_add_bool(doc, obj, "ok", ok);
            yyjson_mut_obj_add_strcpy(doc, obj, "file", file_buf);
            yyjson_mut_obj_add_strcpy(doc, obj, "what", what_buf);
        }
    }
    free(file_buf);
    free(what_buf);

    yyjson_mut_obj_add_strcpy(doc, root, "message", message ? message : "");
    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return json ? json : hf_json_error("error", "序列化结果 JSON 失败");
}

/* ---- 5. cleanOldSettings(includePerGame, previewOnly) (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char* settings_list;
    bool include_per_game;
    bool preview_only;
    char* json;
} CleanOldSettingsJob;

static void clean_old_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((CleanOldSettingsJob*)data)->closing = true;
}

static bool ini_file_has_deprecated(const char* path) {
    size_t size = 0;
    char* text = (char*)snx_read_file(path, &size);
    if (!text) return false;
    size_t cleaned_size = gui_clean_deprecated(text, size);
    free(text);
    return cleaned_size != size;
}

static void preview_deprecated_inis_in_dir(GuiCleaned* out, const char* folder) {
    if (!folder || !snx_is_dir(folder)) return;
    char** names = NULL;
    size_t count = 0;
    if (snx_list_dir(folder, &names, &count)) return;
    for (size_t i = 0; i < count; ++i) {
        size_t len = strlen(names[i]);
        char* entry = snx_path_join(folder, names[i]);
        if (!entry) continue;
        if (len > 4 && !strcmp(names[i] + len - 4, ".ini") && snx_is_file(entry)) {
            if (ini_file_has_deprecated(entry)) gui_cleaned_add(out, true, entry, "将清理 [Deprecated] 节");
        } else if (snx_is_dir(entry)) {
            char* sub_ini = snx_format("%s/%s.ini", entry, names[i]);
            if (sub_ini && snx_is_file(sub_ini) && ini_file_has_deprecated(sub_ini))
                gui_cleaned_add(out, true, sub_ini, "将清理 [Deprecated] 节");
            free(sub_ini);
        }
        free(entry);
    }
    snx_free_strings(names, count);
}

static void clean_old_execute(napi_env env, void* data) {
    (void)env;
    CleanOldSettingsJob* job = (CleanOldSettingsJob*)data;
    GuiCleaned cleaned = {0};
    GuiSettings gs = {0};
    const char* list = job->settings_list ? job->settings_list : "";

    if (gui_settings_read(&gs, list) != 0) {
        job->json = hf_json_error("error", "读取设置定义失败");
        return;
    }
    gui_settings_mark(&gs);

    /* 1. Game .ini files with [Deprecated] sections. */
    char* dirs[2] = {NULL, NULL};
    int dir_count = 0;
    if (job->paths.recompiled_dir && *job->paths.recompiled_dir) {
        char* cfg = snx_user_path(job->paths.recompiled_dir, SNX_USER_CONFIG);
        if (cfg) dirs[dir_count++] = cfg;
        if (!dir_count || strcmp(dirs[0], job->paths.recompiled_dir))
            dirs[dir_count++] = snx_strdup(job->paths.recompiled_dir);
    }

    for (int i = 0; i < dir_count; ++i) {
        if (!dirs[i]) continue;
        if (job->preview_only)
            preview_deprecated_inis_in_dir(&cleaned, dirs[i]);
        else
            (void)gui_clean_inis(&cleaned, dirs[i]);
    }

    /* 2. Per-game .picks files (optional). */
    if (job->include_per_game && gs.count > gs.own) {
        GuiSettings game_gs = {0};
        if (gui_settings_read_game(&game_gs, list) == 0) {
            gui_settings_mark(&game_gs);
            for (int i = 0; i < dir_count; ++i) {
                if (!dirs[i]) continue;
                char** paths = NULL;
                size_t pcount = gui_picks_files(dirs[i], &paths);
                for (size_t k = 0; k < pcount; ++k) {
                    char unread[1024] = {0};
                    int stale = gui_settings_unread(&game_gs, paths[k], unread, sizeof unread);
                    if (stale <= 0) continue;
                    char what[1152] = {0};
                    if (job->preview_only) {
                        snprintf(what, sizeof what, "将移除旧键: %s", unread);
                        gui_cleaned_add(&cleaned, true, paths[k], what);
                    } else {
                        gui_settings_reset(&game_gs, -1);
                        gui_settings_load(&game_gs, paths[k], NULL, 0);
                        int failed = gui_settings_clean(&game_gs, paths[k]);
                        snprintf(what, sizeof what, failed ? "清理失败: %s" : "已移除旧键: %s", unread);
                        gui_cleaned_add(&cleaned, !failed, paths[k], what);
                    }
                }
                snx_free_strings(paths, pcount);
            }
            gui_settings_free(&game_gs);
        }
    }

    /* 3. Global settings.ini unread/deprecated keys. */
    if (job->paths.settings_file && snx_is_file(job->paths.settings_file) && gs.count > gs.own) {
        char unread[1024] = {0};
        int stale = gui_settings_unread(&gs, job->paths.settings_file, unread, sizeof unread);
        if (stale > 0) {
            char what[1152] = {0};
            if (job->preview_only) {
                snprintf(what, sizeof what, "将移除旧键: %s", unread);
                gui_cleaned_add(&cleaned, true, job->paths.settings_file, what);
            } else {
                gui_settings_reset(&gs, -1);
                gui_settings_load(&gs, job->paths.settings_file, NULL, 0);
                int failed = gui_settings_clean(&gs, job->paths.settings_file);
                snprintf(what, sizeof what, failed ? "清理失败: %s" : "已移除旧键: %s", unread);
                gui_cleaned_add(&cleaned, !failed, job->paths.settings_file, what);
                if (!failed) {
                    pthread_mutex_lock(hf_lock());
                    hf_refresh_settings_locked();
                    pthread_mutex_unlock(hf_lock());
                }
            }
        }
    }

    for (int i = 0; i < dir_count; ++i) free(dirs[i]);
    gui_settings_free(&gs);

    char msg[256] = {0};
    if (cleaned.count == 0) {
        snprintf(msg, sizeof msg, "未发现需要清理的旧设置");
    } else if (job->preview_only) {
        snprintf(msg, sizeof msg, "检测到 %d 项可清理的旧设置", cleaned.count);
    } else {
        snprintf(msg, sizeof msg, "已清理 %d / %d 项旧设置", cleaned.done, cleaned.count);
    }
    job->json = serialize_cleaned_json(&cleaned, msg);
    gui_cleaned_free(&cleaned);
}

static void clean_old_complete(napi_env env, napi_status status, void* data) {
    CleanOldSettingsJob* job = (CleanOldSettingsJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "清理旧设置工作线程异常结束");
            payload = fallback;
        }
        napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, payload));
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    hf_paths_free(&job->paths);
    free(job->settings_list);
    free(job->json);
    free(job);
}

napi_value gui_harmony_clean_old_settings(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    bool include_per_game = false, preview_only = true;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 2 ||
        !hf_napi_get_bool(env, args[0], &include_per_game) || !hf_napi_get_bool(env, args[1], &preview_only)) {
        napi_throw_error(env, NULL, "cleanOldSettings needs (includePerGame: boolean, previewOnly: boolean)");
        return NULL;
    }

    CleanOldSettingsJob* job = (CleanOldSettingsJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    job->include_per_game = include_per_game;
    job->preview_only = preview_only;

    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    pthread_mutex_lock(hf_lock());
    job->settings_list = snx_strdup(hf_settings_list_locked());
    pthread_mutex_unlock(hf_lock());

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX cleanOldSettings", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, clean_old_execute, clean_old_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, clean_old_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        free(job->settings_list);
        char* err = hf_json_error("error", "无法调度旧设置清理任务");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fb = hf_napi_resolved_json(env, err);
        free(err);
        return fb;
    }
    return promise;
}

/* ---- 6. moveOldFiles(apply) (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    bool save_layout_global;
    bool apply;
    char* json;
} MoveOldFilesJob;

static void move_old_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((MoveOldFilesJob*)data)->closing = true;
}

static bool dir_has_save_files(const char* folder) {
    char** names = NULL;
    size_t count = 0;
    if (!folder || snx_list_dir(folder, &names, &count)) return false;
    bool has = false;
    for (size_t i = 0; i < count && !has; ++i) {
        if (!SNX_SAVE_HIDDEN(names[i])) has = true;
    }
    snx_free_strings(names, count);
    return has;
}

static void move_old_saves_in(GuiCleaned* cleaned, const char* folder, int deep, bool apply) {
    char** names = NULL;
    size_t count = 0;
    if (!folder || snx_list_dir(folder, &names, &count)) return;
    size_t tail = sizeof GUI_SAVE_MOVING - 1;
    for (size_t i = 0; i < count; ++i) {
        size_t n = strlen(names[i]);
        if ((n > tail && !strcmp(names[i] + n - tail, GUI_SAVE_MOVING)) || SNX_SAVE_HIDDEN(names[i])) continue;
        char* child = snx_path_join(folder, names[i]);
        if (!child) continue;
        if (snx_is_dir(child)) {
            if (deep > 1)
                move_old_saves_in(cleaned, child, deep - 1, apply);
            else if (gui_save_old(child))
                (void)gui_move_save_committed(cleaned, child, apply);
        }
        free(child);
    }
    snx_free_strings(names, count);
}

static void move_old_execute(napi_env env, void* data) {
    (void)env;
    MoveOldFilesJob* job = (MoveOldFilesJob*)data;
    GuiCleaned cleaned = {0};
    const FrontendPaths* p = &job->paths;

    /* 1. Legacy data_dir/gui/ split into config_dir and state_dir. */
    if (p->data_dir) {
        char* old_gui = snx_path_join(p->data_dir, "gui");
        if (old_gui && snx_is_dir(old_gui)) {
            static const char* const cfg_only[] = {"settings.ini", "app.ini", "folders.txt", NULL};
            static const char* const state_only[] = {"recent.txt", "removed.txt", NULL};
            if (p->config_dir && !snx_same_file(old_gui, p->config_dir))
                (void)gui_move_entries(&cleaned, old_gui, p->config_dir, cfg_only, job->apply);
            if (p->state_dir && !snx_same_file(old_gui, p->state_dir))
                (void)gui_move_entries(&cleaned, old_gui, p->state_dir, state_only, job->apply);
        }
        free(old_gui);

        /* 2. Legacy data_dir/games/ -> recompiled_dir. */
        char* old_games = snx_path_join(p->data_dir, "games");
        if (old_games && snx_is_dir(old_games) && p->recompiled_dir && !snx_same_file(old_games, p->recompiled_dir))
            (void)gui_move_entries(&cleaned, old_games, p->recompiled_dir, NULL, job->apply);
        free(old_games);

        /* 3. Legacy data_dir/work/ -> work_dir (cache/work). */
        char* old_work = snx_path_join(p->data_dir, "work");
        if (old_work && snx_is_dir(old_work) && p->work_dir && !snx_same_file(old_work, p->work_dir))
            (void)gui_move_entries(&cleaned, old_work, p->work_dir, NULL, job->apply);
        free(old_work);

        /* 4. Legacy flat saves in data_dir/save/. */
        char* save_root = snx_path_join(p->data_dir, "save");
        if (save_root && snx_is_dir(save_root)) {
            char** kinds = NULL;
            size_t kcount = 0;
            if (!snx_list_dir(save_root, &kinds, &kcount)) {
                for (size_t i = 0; i < kcount; ++i) {
                    const char* kind = kinds[i];
                    bool is_user = !strncmp(kind, "user.", 5) && strlen(kind) == 37;
                    bool is_cache = !strcmp(kind, "cache");
                    if (is_user || is_cache || !strcmp(kind, "device") || !strcmp(kind, "bcat") ||
                        !strcmp(kind, "system") || !strcmp(kind, "sysbcat")) {
                        char* kind_dir = snx_path_join(save_root, kind);
                        if (kind_dir && snx_is_dir(kind_dir))
                            move_old_saves_in(&cleaned, kind_dir, is_cache ? 2 : 1, job->apply);
                        free(kind_dir);
                    }
                }
                snx_free_strings(kinds, kcount);
            }
        }
        free(save_root);
    }

    /* 5. Legacy per-game saves under recompiled/<game>/<game>_data/save/<kind>. */
    if (p->recompiled_dir && p->data_dir && snx_is_dir(p->recompiled_dir)) {
        char** games = NULL;
        size_t gcount = 0;
        if (!snx_list_dir(p->recompiled_dir, &games, &gcount)) {
            for (size_t i = 0; i < gcount; ++i) {
                SnxU64 tid = 0;
                bool moves_global = job->save_layout_global && snx_title_parse(games[i], &tid);
                char* gsave = snx_format("%s/%s/%s_data/save", p->recompiled_dir, games[i], games[i]);
                if (!gsave || !snx_is_dir(gsave)) {
                    free(gsave);
                    continue;
                }
                char** kinds = NULL;
                size_t kcount = 0;
                if (!snx_list_dir(gsave, &kinds, &kcount)) {
                    for (size_t k = 0; k < kcount; ++k) {
                        const char* kind = kinds[k];
                        bool is_user = !strncmp(kind, "user.", 5) && strlen(kind) == 37;
                        bool is_cache = !strcmp(kind, "cache");
                        if (!is_user && !is_cache && strcmp(kind, "device") && strcmp(kind, "bcat")) continue;
                        char* old_save = snx_path_join(gsave, kind);
                        if (!old_save || !snx_is_dir(old_save)) {
                            free(old_save);
                            continue;
                        }
                        if (!moves_global) {
                            if (gui_save_old(old_save)) (void)gui_move_save_committed(&cleaned, old_save, job->apply);
                        } else if (dir_has_save_files(old_save)) {
                            char* now_save = snx_format("%s/save/%s/%s%s", p->data_dir, kind, games[i],
                                                        is_cache ? "/0" : "");
                            if (now_save) {
                                (void)gui_move_save_into(&cleaned, old_save, now_save, job->apply);
                                (void)gui_move_save_note(&cleaned, old_save, now_save, job->apply);
                                free(now_save);
                            }
                        }
                        free(old_save);
                    }
                    snx_free_strings(kinds, kcount);
                }
                free(gsave);
            }
            snx_free_strings(games, gcount);
        }
    }

    char msg[256] = {0};
    if (cleaned.count == 0) {
        snprintf(msg, sizeof msg, "未发现需要迁移的旧目录或旧存档");
    } else if (!job->apply) {
        snprintf(msg, sizeof msg, "检测到 %d 项可迁移的旧文件/存档", cleaned.count);
    } else {
        snprintf(msg, sizeof msg, "已迁移 %d / %d 项旧文件/存档", cleaned.done, cleaned.count);
    }
    job->json = serialize_cleaned_json(&cleaned, msg);
    gui_cleaned_free(&cleaned);
}

static void move_old_complete(napi_env env, napi_status status, void* data) {
    MoveOldFilesJob* job = (MoveOldFilesJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "迁移旧文件工作线程异常结束");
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

napi_value gui_harmony_move_old_files(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    bool apply = false;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_bool(env, arg, &apply)) {
        napi_throw_error(env, NULL, "moveOldFiles needs (apply: boolean)");
        return NULL;
    }

    MoveOldFilesJob* job = (MoveOldFilesJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    job->apply = apply;
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    job->save_layout_global = hf_save_layout_global();

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX moveOldFiles", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, move_old_execute, move_old_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, move_old_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度旧文件迁移任务");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fb = hf_napi_resolved_json(env, err);
        free(err);
        return fb;
    }
    return promise;
}

/* ---- Legacy LLVM cache helpers (shared by storageDetails & cleanLlvmCaches) ---- */

static const char* const LLVM_CACHE_NAMES[3] = {"units", "linux-jit", "android-jit"};

typedef struct {
    const char* name;
    char* path;
    uint64_t files;
    uint64_t bytes;
} LlvmCacheEntry;

/* Count files and bytes inside a real directory without following symlinks. */
static void count_dir_no_follow(const char* dir, uint64_t* out_files, uint64_t* out_bytes, int depth) {
    if (!dir || depth > 32) return;
    DIR* d = opendir(dir);
    if (!d) return;
    struct dirent* ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char* child = snx_path_join(dir, ent->d_name);
        if (!child) continue;
        struct stat st;
        if (lstat(child, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                count_dir_no_follow(child, out_files, out_bytes, depth + 1);
            } else if (!S_ISLNK(st.st_mode)) {
                *out_files += 1;
                if (st.st_size > 0) *out_bytes += (uint64_t)st.st_size;
            }
        }
        free(child);
    }
    closedir(d);
}

/* Safely delete a real directory tree without following symlinks. */
static void remove_dir_no_follow(const char* dir, uint64_t* removed_files, uint64_t* removed_bytes, int depth) {
    if (!dir || depth > 32) return;
    struct stat dir_st;
    if (lstat(dir, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) return;

    DIR* d = opendir(dir);
    if (!d) return;
    struct dirent* ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char* child = snx_path_join(dir, ent->d_name);
        if (!child) continue;
        struct stat st;
        if (lstat(child, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                remove_dir_no_follow(child, removed_files, removed_bytes, depth + 1);
            } else {
                uint64_t sz = (!S_ISLNK(st.st_mode) && st.st_size > 0) ? (uint64_t)st.st_size : 0;
                if (unlink(child) == 0 && !S_ISLNK(st.st_mode)) {
                    *removed_files += 1;
                    *removed_bytes += sz;
                }
            }
        }
        free(child);
    }
    closedir(d);
    (void)rmdir(dir);
}

static size_t collect_llvm_caches(const FrontendPaths* p, LlvmCacheEntry* out, size_t max_entries) {
    const char* roots[3] = {p->cache_dir, p->work_dir, p->data_dir};
    size_t found = 0;

    for (size_t r = 0; r < 3; ++r) {
        if (!roots[r] || !*roots[r] || !snx_is_dir(roots[r])) continue;
        bool dup_root = false;
        for (size_t prev = 0; prev < r && !dup_root; ++prev) {
            if (roots[prev] && (!strcmp(roots[prev], roots[r]) || snx_same_file(roots[prev], roots[r])))
                dup_root = true;
        }
        if (dup_root) continue;

        for (size_t n = 0; n < 3 && found < max_entries; ++n) {
            char* cand = snx_path_join(roots[r], LLVM_CACHE_NAMES[n]);
            if (!cand) continue;
            struct stat st;
            if (lstat(cand, &st) == 0 && S_ISDIR(st.st_mode) && hf_path_inside_dir(cand, roots[r], false)) {
                uint64_t files = 0, bytes = 0;
                count_dir_no_follow(cand, &files, &bytes, 0);
                if (files > 0 || bytes > 0) {
                    out[found].name = LLVM_CACHE_NAMES[n];
                    out[found].path = cand;
                    out[found].files = files;
                    out[found].bytes = bytes;
                    ++found;
                    cand = NULL;
                }
            }
            free(cand);
        }
    }
    return found;
}

static void free_llvm_caches(LlvmCacheEntry* entries, size_t count) {
    for (size_t i = 0; i < count; ++i) free(entries[i].path);
}

/* ---- 7. storageDetails() (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char* json;
} StorageDetailsJob;

static void storage_details_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((StorageDetailsJob*)data)->closing = true;
}

static void add_storage_folder(yyjson_mut_doc* doc, yyjson_mut_val* arr, const char* key, const char* label,
                               const char* path, uint64_t bytes) {
    yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, arr);
    if (!obj) return;
    yyjson_mut_obj_add_str(doc, obj, "key", key);
    yyjson_mut_obj_add_str(doc, obj, "label", label);
    yyjson_mut_obj_add_strcpy(doc, obj, "path", path ? path : "");
    yyjson_mut_obj_add_uint(doc, obj, "bytes", bytes);
}

static void storage_details_execute(napi_env env, void* data) {
    (void)env;
    StorageDetailsJob* job = (StorageDetailsJob*)data;
    const FrontendPaths* p = &job->paths;

    SnxU64 free_bytes = 0, total_bytes = 0;
    if (p->data_dir && *p->data_dir) (void)snx_disk_room(p->data_dir, &free_bytes, &total_bytes);

    uint64_t recompiled_bytes = p->recompiled_dir ? gui_tree_size(p->recompiled_dir, NULL) : 0;
    uint64_t dumps_bytes = p->dumps_dir ? gui_tree_size(p->dumps_dir, NULL) : 0;
    uint64_t cache_bytes = p->cache_dir ? gui_tree_size(p->cache_dir, NULL) : 0;
    uint64_t logs_bytes = p->state_dir ? gui_tree_size(p->state_dir, NULL) : 0;

    char* save_dir = p->data_dir ? snx_path_join(p->data_dir, "save") : NULL;
    uint64_t saves_bytes = 0;
    if (save_dir) saves_bytes += gui_tree_size(save_dir, NULL);
    if (p->users_dir && (!save_dir || !snx_same_file(p->users_dir, save_dir)))
        saves_bytes += gui_tree_size(p->users_dir, NULL);

    LlvmCacheEntry llvm[9] = {0};
    size_t llvm_count = collect_llvm_caches(p, llvm, 9);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        free(save_dir);
        free_llvm_caches(llvm, llvm_count);
        job->json = hf_json_error("error", "内存不足");
        return;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "root", p->data_dir ? p->data_dir : "");
    yyjson_mut_obj_add_uint(doc, root, "freeBytes", (uint64_t)free_bytes);
    yyjson_mut_obj_add_uint(doc, root, "totalBytes", (uint64_t)total_bytes);

    yyjson_mut_val* folders = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "folders", folders);
    add_storage_folder(doc, folders, "recompiled", "已重编译游戏", p->recompiled_dir, recompiled_bytes);
    add_storage_folder(doc, folders, "dumps", "游戏镜像 (Dumps)", p->dumps_dir, dumps_bytes);
    add_storage_folder(doc, folders, "saves", "用户与存档", save_dir ? save_dir : p->users_dir, saves_bytes);
    add_storage_folder(doc, folders, "cache", "缓存与着色器", p->cache_dir, cache_bytes);
    add_storage_folder(doc, folders, "logs", "运行日志与状态", p->state_dir, logs_bytes);

    yyjson_mut_val* llvm_arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "llvmCaches", llvm_arr);
    for (size_t i = 0; i < llvm_count; ++i) {
        yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, llvm_arr);
        if (!obj) continue;
        yyjson_mut_obj_add_str(doc, obj, "name", llvm[i].name);
        yyjson_mut_obj_add_strcpy(doc, obj, "path", llvm[i].path ? llvm[i].path : "");
        yyjson_mut_obj_add_uint(doc, obj, "files", llvm[i].files);
        yyjson_mut_obj_add_uint(doc, obj, "bytes", llvm[i].bytes);
    }

    job->json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!job->json) job->json = hf_json_error("error", "序列化存储详情失败");
    free(save_dir);
    free_llvm_caches(llvm, llvm_count);
}

static void storage_details_complete(napi_env env, napi_status status, void* data) {
    StorageDetailsJob* job = (StorageDetailsJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "读取存储详情工作线程异常结束");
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

napi_value gui_harmony_storage_details(napi_env env, napi_callback_info info) {
    size_t argc = 0;
    if (napi_get_cb_info(env, info, &argc, NULL, NULL, NULL) != napi_ok || argc != 0) {
        napi_throw_error(env, NULL, "storageDetails takes no arguments");
        return NULL;
    }

    StorageDetailsJob* job = (StorageDetailsJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX storageDetails", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, storage_details_execute, storage_details_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, storage_details_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度存储详情读取任务");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fb = hf_napi_resolved_json(env, err);
        free(err);
        return fb;
    }
    return promise;
}

/* ---- 8. cleanLlvmCaches(apply) (async) ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    bool apply;
    char* json;
} CleanLlvmCachesJob;

static void clean_llvm_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((CleanLlvmCachesJob*)data)->closing = true;
}

static void clean_llvm_execute(napi_env env, void* data) {
    (void)env;
    CleanLlvmCachesJob* job = (CleanLlvmCachesJob*)data;
    LlvmCacheEntry llvm[9] = {0};
    size_t llvm_count = collect_llvm_caches(&job->paths, llvm, 9);

    uint64_t total_files = 0, total_bytes = 0;

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        free_llvm_caches(llvm, llvm_count);
        job->json = hf_json_error("error", "内存不足");
        return;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_val* folders = yyjson_mut_arr(doc);

    for (size_t i = 0; i < llvm_count; ++i) {
        uint64_t f = llvm[i].files;
        uint64_t b = llvm[i].bytes;
        if (job->apply && llvm[i].path) {
            f = 0;
            b = 0;
            remove_dir_no_follow(llvm[i].path, &f, &b, 0);
        }
        total_files += f;
        total_bytes += b;

        yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, folders);
        if (!obj) continue;
        yyjson_mut_obj_add_str(doc, obj, "name", llvm[i].name);
        yyjson_mut_obj_add_uint(doc, obj, "files", f);
        yyjson_mut_obj_add_uint(doc, obj, "bytes", b);
    }

    char msg[256] = {0};
    if (llvm_count == 0) {
        snprintf(msg, sizeof msg, "未发现旧 LLVM 缓存目录");
    } else if (!job->apply) {
        snprintf(msg, sizeof msg, "检测到 %llu 个旧 LLVM 缓存文件（共 %.1f MB）", (unsigned long long)total_files,
                 (double)total_bytes / (1024.0 * 1024.0));
    } else {
        snprintf(msg, sizeof msg, "已清理 %llu 个旧 LLVM 缓存文件，释放 %.1f MB", (unsigned long long)total_files,
                 (double)total_bytes / (1024.0 * 1024.0));
    }

    yyjson_mut_obj_add_uint(doc, root, "totalFiles", total_files);
    yyjson_mut_obj_add_uint(doc, root, "totalBytes", total_bytes);
    yyjson_mut_obj_add_val(doc, root, "folders", folders);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);

    job->json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!job->json) job->json = hf_json_error("error", "序列化 LLVM 缓存清理结果失败");
    free_llvm_caches(llvm, llvm_count);
}

static void clean_llvm_complete(napi_env env, napi_status status, void* data) {
    CleanLlvmCachesJob* job = (CleanLlvmCachesJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* payload = job->json;
        if (status != napi_ok || !payload) {
            fallback = hf_json_error("error", "清理旧 LLVM 缓存工作线程异常结束");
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

napi_value gui_harmony_clean_llvm_caches(napi_env env, napi_callback_info info) {
    napi_value arg = NULL;
    size_t argc = 1;
    bool apply = false;
    if (napi_get_cb_info(env, info, &argc, &arg, NULL, NULL) != napi_ok || argc != 1 ||
        !hf_napi_get_bool(env, arg, &apply)) {
        napi_throw_error(env, NULL, "cleanLlvmCaches needs (apply: boolean)");
        return NULL;
    }

    CleanLlvmCachesJob* job = (CleanLlvmCachesJob*)calloc(1, sizeof *job);
    if (!job) {
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    job->apply = apply;
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    napi_value promise = NULL, name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX cleanLlvmCaches", NAPI_AUTO_LENGTH, &name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, name, clean_llvm_execute, clean_llvm_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, clean_llvm_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        hf_paths_free(&job->paths);
        char* err = hf_json_error("error", "无法调度旧 LLVM 缓存清理任务");
        if (promise && job->deferred) {
            napi_resolve_deferred(env, job->deferred, hf_napi_json_string(env, err));
            free(err);
            free(job);
            return promise;
        }
        free(job);
        napi_value fb = hf_napi_resolved_json(env, err);
        free(err);
        return fb;
    }
    return promise;
}

/* ---- 9. Global/Per-game Virtual Pad Layout & Connected Gamepad Mapper Bridge ---- */

typedef struct {
    float x;
    float y;
    int size;
    bool has_place;
} VpadIniEntry;

static int find_vpad_control_by_key(const char* key) {
    if (!key || strncmp(key, "controls_", 9) != 0) return -1;
    const char* sub = key + 9;
    for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
        const char* cid = vpad_control_id(c);
        if (cid && !strcmp(sub, cid)) return c;
    }
    return -1;
}

static void parse_vpad_places_from_ini_file(const char* ini_path, VpadIniEntry out[SNX_VPAD_COUNT]) {
    if (!ini_path || !snx_is_file(ini_path)) return;
    size_t size = 0;
    char* text = (char*)snx_read_file(ini_path, &size);
    if (!text) return;
    const char* p = text;
    const char* end = text + size;
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (len > 0 && len < 256) {
            char line[256];
            memcpy(line, p, len);
            line[len] = '\0';
            if (len > 0 && line[len - 1] == '\r') line[len - 1] = '\0';
            char* s = line;
            while (*s == ' ' || *s == '\t') ++s;
            if (*s != '\0' && *s != '#' && *s != ';' && *s != '[') {
                char* eq = strchr(s, '=');
                if (eq) {
                    *eq = '\0';
                    char* k = s;
                    char* ke = eq - 1;
                    while (ke >= k && (*ke == ' ' || *ke == '\t')) *ke-- = '\0';
                    int c = find_vpad_control_by_key(k);
                    if (c >= 0) {
                        const char* v = eq + 1;
                        while (*v == ' ' || *v == '\t') ++v;
                        char* e1 = NULL;
                        char* e2 = NULL;
                        char* e3 = NULL;
                        double fx = strtod(v, &e1);
                        double fy = (e1 && e1 != v) ? strtod(e1, &e2) : 0.0;
                        double fs = (e2 && e2 != e1) ? strtod(e2, &e3) : 0.0;
                        if (e3 && e3 != e2 && isfinite(fx) && isfinite(fy) && isfinite(fs)) {
                            if (fx < 0.0) fx = 0.0;
                            if (fx > 1.0) fx = 1.0;
                            if (fy < 0.0) fy = 0.0;
                            if (fy > 1.0) fy = 1.0;
                            int sz = (int)llround(fs);
                            if (sz < SNX_VPAD_SIZE_MIN) sz = SNX_VPAD_SIZE_MIN;
                            if (sz > SNX_VPAD_SIZE_MAX) sz = SNX_VPAD_SIZE_MAX;
                            out[c].x = (float)fx;
                            out[c].y = (float)fy;
                            out[c].size = sz;
                            out[c].has_place = true;
                        }
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(text);
}

static void strip_all_vpad_place_keys(const char* ini_path) {
    if (!ini_path || !snx_is_file(ini_path)) return;
    for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
        char key[48];
        snprintf(key, sizeof key, "controls_%s", vpad_control_id(c));
        strip_game_ini_keys(ini_path, key, NULL);
    }
}

void hf_seed_global_vpad_layout_to_game(const char* global_settings_file, const char* played_program) {
    if (!global_settings_file || !*global_settings_file || !played_program || !*played_program) return;
    if (!snx_is_file(global_settings_file)) return;

    VpadIniEntry global_entries[SNX_VPAD_COUNT];
    memset(global_entries, 0, sizeof global_entries);
    parse_vpad_places_from_ini_file(global_settings_file, global_entries);

    bool any_global = false;
    for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
        if (global_entries[c].has_place) {
            any_global = true;
            break;
        }
    }
    if (!any_global) return;

    char* folder = snx_dirname(played_program);
    const char* leaf = snx_path_leaf(played_program);
    if (!folder || !leaf || !*leaf) {
        free(folder);
        return;
    }
    char* game_ini = snx_game_ini(folder, leaf);
    free(folder);
    if (!game_ini) return;

    VpadIniEntry game_entries[SNX_VPAD_COUNT];
    memset(game_entries, 0, sizeof game_entries);
    parse_vpad_places_from_ini_file(game_ini, game_entries);

    for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
        if (global_entries[c].has_place && !game_entries[c].has_place) {
            char key[48], val[64];
            snprintf(key, sizeof key, "controls_%s", vpad_control_id(c));
            snprintf(val, sizeof val, "%.4f %.4f %d", (double)global_entries[c].x, (double)global_entries[c].y,
                     global_entries[c].size);
            (void)snx_ini_record_in(game_ini, SNX_VPAD_PAGE, key, val);
        }
    }
    free(game_ini);
}

napi_value gui_harmony_vpad_layout_config(napi_env env, napi_callback_info info) {
    napi_value args[3] = {NULL, NULL, NULL};
    size_t argc = 3;
    char scope[4096] = {0};
    char action[32] = {0};
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 2 ||
        !hf_napi_get_string(env, args[0], scope, sizeof scope) ||
        !hf_napi_get_string(env, args[1], action, sizeof action)) {
        napi_throw_error(env, NULL, "vpadLayoutConfig needs (scope: string, action: string, payloadJson?: string)");
        return NULL;
    }
    char* payload = NULL;
    if (argc >= 3) {
        (void)hf_napi_get_string_alloc(env, args[2], &payload, 65536);
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        free(payload);
        char* err = hf_json_error("notInitialized", "前端尚未初始化，请先调用 frontendInit()");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    bool is_game = !is_global_scope(scope);
    char* picks_path = NULL;
    char* place_ini_path = NULL;
    char* global_ini_path = paths.settings_file ? snx_strdup(paths.settings_file) : NULL;
    if (is_game) {
        char scope_err[256] = {0};
        if (!resolve_game_picks_path(scope, &paths, &picks_path, scope_err, sizeof scope_err)) {
            free(payload);
            free(global_ini_path);
            hf_paths_free(&paths);
            char* err = hf_json_error("invalidScope", scope_err);
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        size_t plen = strlen(picks_path);
        if (plen > 6 && !strcmp(picks_path + plen - 6, ".picks")) {
            place_ini_path = snx_format("%.*s.ini", (int)(plen - 6), picks_path);
        }
    } else {
        picks_path = global_ini_path ? snx_strdup(global_ini_path) : NULL;
        place_ini_path = global_ini_path ? snx_strdup(global_ini_path) : NULL;
    }
    hf_paths_free(&paths);

    if (!picks_path || !place_ini_path) {
        free(payload);
        free(picks_path);
        free(place_ini_path);
        free(global_ini_path);
        char* err = hf_json_error("error", "无法解析虚拟按键布局配置文件路径");
        napi_value ret = hf_napi_json_string(env, err);
        free(err);
        return ret;
    }

    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    GuiSettings* global_gs = hf_settings_locked();
    GuiSettings game_gs = {0};
    GuiSettings* target_gs = global_gs;
    if (is_game) {
        const char* list = hf_settings_list_locked();
        if (gui_settings_read_game(&game_gs, list) != 0) {
            pthread_mutex_unlock(hf_lock());
            free(payload);
            free(picks_path);
            free(place_ini_path);
            free(global_ini_path);
            char* err = hf_json_error("error", "读取单游戏设置表失败");
            napi_value ret = hf_napi_json_string(env, err);
            free(err);
            return ret;
        }
        gui_settings_mark(&game_gs);
        if (snx_is_file(picks_path)) {
            char old_notice[512] = {0};
            gui_settings_load(&game_gs, picks_path, old_notice, sizeof old_notice);
        }
        target_gs = &game_gs;
    }

    if (!strcmp(action, "reset")) {
        for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
            char shown_key[64];
            snprintf(shown_key, sizeof shown_key, "controls_%s_shown", vpad_control_id(c));
            int row = find_setting_row(target_gs, shown_key);
            if (row >= 0) {
                if (is_game)
                    gui_settings_reset(target_gs, row);
                else
                    (void)gui_settings_set(target_gs, shown_key, "1");
            }
        }
        int snap_row = find_setting_row(target_gs, "controls_snap");
        if (snap_row >= 0) gui_settings_reset(target_gs, snap_row);
        gui_settings_sync(target_gs);
        char* parent = snx_dirname(picks_path);
        if (parent) {
            (void)snx_mkdirs(parent);
            free(parent);
        }
        (void)gui_settings_save(target_gs, picks_path);
        strip_all_vpad_place_keys(place_ini_path);
    } else if (!strcmp(action, "write") && payload && *payload) {
        yyjson_doc* pdoc = yyjson_read(payload, strlen(payload), 0);
        yyjson_val* proot = pdoc ? yyjson_doc_get_root(pdoc) : NULL;
        if (proot && yyjson_is_obj(proot)) {
            yyjson_val* vsnap = yyjson_obj_get(proot, "snapToGrid");
            if (vsnap && yyjson_is_bool(vsnap)) {
                (void)gui_settings_set(target_gs, "controls_snap", yyjson_get_bool(vsnap) ? "1" : "0");
            }
            yyjson_val* vscale = yyjson_obj_get(proot, "scale");
            if (vscale && yyjson_is_num(vscale)) {
                char sbuf[32];
                snprintf(sbuf, sizeof sbuf, "%d", (int)llround(yyjson_get_num(vscale)));
                (void)gui_settings_set(target_gs, "controls_scale", sbuf);
            }
            yyjson_val* vop = yyjson_obj_get(proot, "opacity");
            if (vop && yyjson_is_num(vop)) {
                char obuf[32];
                snprintf(obuf, sizeof obuf, "%d", (int)llround(yyjson_get_num(vop)));
                (void)gui_settings_set(target_gs, "controls_opacity", obuf);
            }
            yyjson_val* arr = yyjson_obj_get(proot, "controls");
            if (arr && yyjson_is_arr(arr)) {
                size_t idx_it = 0, max_it = 0;
                yyjson_val* cobj = NULL;
                yyjson_arr_foreach(arr, idx_it, max_it, cobj) {
                    if (!yyjson_is_obj(cobj)) continue;
                    yyjson_val* vcid = yyjson_obj_get(cobj, "id");
                    yyjson_val* vsh = yyjson_obj_get(cobj, "shown");
                    if (vcid && yyjson_is_str(vcid) && vsh && yyjson_is_bool(vsh)) {
                        char shown_key[64];
                        snprintf(shown_key, sizeof shown_key, "controls_%s_shown", yyjson_get_str(vcid));
                        (void)gui_settings_set(target_gs, shown_key, yyjson_get_bool(vsh) ? "1" : "0");
                    }
                }
            }
            char* parent = snx_dirname(picks_path);
            if (parent) {
                (void)snx_mkdirs(parent);
                free(parent);
            }
            gui_settings_sync(target_gs);
            (void)gui_settings_save(target_gs, picks_path);
            if (arr && yyjson_is_arr(arr)) {
                size_t idx_it = 0, max_it = 0;
                yyjson_val* cobj = NULL;
                yyjson_arr_foreach(arr, idx_it, max_it, cobj) {
                    if (!yyjson_is_obj(cobj)) continue;
                    yyjson_val* vcid = yyjson_obj_get(cobj, "id");
                    yyjson_val* vx = yyjson_obj_get(cobj, "x");
                    yyjson_val* vy = yyjson_obj_get(cobj, "y");
                    yyjson_val* vsz = yyjson_obj_get(cobj, "size");
                    if (!vcid || !yyjson_is_str(vcid) || !vx || !yyjson_is_num(vx) || !vy || !yyjson_is_num(vy) ||
                        !vsz || !yyjson_is_num(vsz))
                        continue;
                    const char* cid = yyjson_get_str(vcid);
                    int valid_c = -1;
                    for (int k = 0; k < SNX_VPAD_COUNT; ++k) {
                        if (!strcmp(vpad_control_id(k), cid)) {
                            valid_c = k;
                            break;
                        }
                    }
                    if (valid_c < 0) continue;
                    double fx = yyjson_get_num(vx), fy = yyjson_get_num(vy);
                    int sz = (int)llround(yyjson_get_num(vsz));
                    if (fx < 0.0) fx = 0.0;
                    if (fx > 1.0) fx = 1.0;
                    if (fy < 0.0) fy = 0.0;
                    if (fy > 1.0) fy = 1.0;
                    if (sz < SNX_VPAD_SIZE_MIN) sz = SNX_VPAD_SIZE_MIN;
                    if (sz > SNX_VPAD_SIZE_MAX) sz = SNX_VPAD_SIZE_MAX;
                    char place_key[64], place_val[64];
                    snprintf(place_key, sizeof place_key, "controls_%s", cid);
                    snprintf(place_val, sizeof place_val, "%.4f %.4f %d", fx, fy, sz);
                    (void)snx_ini_record_in(place_ini_path, SNX_VPAD_PAGE, place_key, place_val);
                }
            }
        }
        if (pdoc) yyjson_doc_free(pdoc);
    }

    SnxVpadConfig defaults_cfg;
    vpad_defaults(&defaults_cfg);
    VpadIniEntry entries[SNX_VPAD_COUNT];
    memset(entries, 0, sizeof entries);
    if (is_game && global_ini_path) {
        parse_vpad_places_from_ini_file(global_ini_path, entries);
    }
    parse_vpad_places_from_ini_file(place_ini_path, entries);

    int snap_idx = find_setting_row(target_gs, "controls_snap");
    const char* snap_eff = snap_idx >= 0 ? effective_raw_value(target_gs, global_gs, is_game, picks_path, snap_idx) : "0";
    int scale_idx = find_setting_row(target_gs, "controls_scale");
    const char* scale_eff = scale_idx >= 0 ? effective_raw_value(target_gs, global_gs, is_game, picks_path, scale_idx) : "50";
    int op_idx = find_setting_row(target_gs, "controls_opacity");
    const char* op_eff = op_idx >= 0 ? effective_raw_value(target_gs, global_gs, is_game, picks_path, op_idx) : "50";

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    char* json = NULL;
    if (doc) {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_strcpy(doc, root, "scope", scope);
        yyjson_mut_obj_add_bool(doc, root, "snapToGrid", snap_eff && !strcmp(snap_eff, "1"));
        yyjson_mut_obj_add_int(doc, root, "scale", scale_eff ? atoi(scale_eff) : 50);
        yyjson_mut_obj_add_int(doc, root, "opacity", op_eff ? atoi(op_eff) : 50);
        yyjson_mut_val* carr = yyjson_mut_arr(doc);
        yyjson_mut_obj_add_val(doc, root, "controls", carr);
        for (int c = 0; c < SNX_VPAD_COUNT; ++c) {
            const char* cid = vpad_control_id(c);
            char shown_key[64];
            snprintf(shown_key, sizeof shown_key, "controls_%s_shown", cid);
            int srow = find_setting_row(target_gs, shown_key);
            const char* sh_eff = srow >= 0 ? effective_raw_value(target_gs, global_gs, is_game, picks_path, srow) : "1";
            float cx = entries[c].has_place ? entries[c].x : defaults_cfg.at[c].x;
            float cy = entries[c].has_place ? entries[c].y : defaults_cfg.at[c].y;
            int csz = entries[c].has_place ? entries[c].size : defaults_cfg.at[c].size;
            yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, carr);
            if (!item) continue;
            yyjson_mut_obj_add_int(doc, item, "index", c);
            yyjson_mut_obj_add_strcpy(doc, item, "id", cid);
            yyjson_mut_obj_add_strcpy(doc, item, "name", snx_tr(vpad_name(c)));
            yyjson_mut_obj_add_real(doc, item, "x", (double)cx);
            yyjson_mut_obj_add_real(doc, item, "y", (double)cy);
            yyjson_mut_obj_add_int(doc, item, "size", csz);
            yyjson_mut_obj_add_bool(doc, item, "shown", !sh_eff || strcmp(sh_eff, "0") != 0);
        }
        json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
    }

    if (is_game) gui_settings_free(&game_gs);
    pthread_mutex_unlock(hf_lock());
#if defined(__OHOS__)
    if (!strcmp(action, "write") || !strcmp(action, "reset")) {
        snx_ohos_runtime_reload_ini();
    }
#endif
    free(payload);
    free(picks_path);
    free(place_ini_path);
    free(global_ini_path);

    if (!json) json = hf_json_error("error", "序列化虚拟按键布局失败");
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

/* Launcher-side (non-running runtime) gamepad enumeration & button-press polling mutex. */
static pthread_mutex_t g_launcher_pad_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_launcher_pad_listening = false;
static int g_launcher_pad_target_idx = -1;
static unsigned g_launcher_pad_baseline_held[16] = {0};

static char* launcher_list_gamepads_json(void) {
    pthread_mutex_lock(&g_launcher_pad_lock);
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        (void)SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD);
    }
    SDL_UpdateGamepads();
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        if (ids) SDL_free(ids);
        pthread_mutex_unlock(&g_launcher_pad_lock);
        return hf_json_error("error", "内存不足");
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_val* arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "gamepads", arr);

    char seen_guids[16][64];
    int seen_counts[16] = {0};
    int seen_n = 0;

    for (int i = 0; ids && i < count && i < 16; ++i) {
        bool opened_temp = false;
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
        if (!pad) {
            pad = SDL_OpenGamepad(ids[i]);
            opened_temp = (pad != NULL);
        }
        SDL_GUID guid = SDL_GetGamepadGUIDForID(ids[i]);
        char guid_str[64] = {0};
        SDL_GUIDToString(guid, guid_str, sizeof guid_str);

        int dup_num = 1;
        int found_g = -1;
        for (int g = 0; g < seen_n; ++g) {
            if (!strcmp(seen_guids[g], guid_str)) {
                found_g = g;
                break;
            }
        }
        if (found_g >= 0) {
            seen_counts[found_g]++;
            dup_num = seen_counts[found_g];
        } else if (seen_n < 16) {
            snprintf(seen_guids[seen_n], sizeof seen_guids[seen_n], "%s", guid_str);
            seen_counts[seen_n] = 1;
            seen_n++;
        }

        char device_key[80] = {0};
        if (dup_num > 1)
            snprintf(device_key, sizeof device_key, "%s/%d", guid_str, dup_num);
        else
            snprintf(device_key, sizeof device_key, "%s", guid_str);

        const char* raw_name = pad ? SDL_GetGamepadName(pad) : SDL_GetGamepadNameForID(ids[i]);
        int labels[4] = {0, 0, 0, 0};
        int symmetric = 0;
        if (pad) {
            snx_pad_labels(pad, labels);
            symmetric = snx_pad_symmetric(pad);
        }

        yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, arr);
        if (item) {
            yyjson_mut_obj_add_int(doc, item, "index", i);
            yyjson_mut_obj_add_uint(doc, item, "id", (uint64_t)ids[i]);
            yyjson_mut_obj_add_strcpy(doc, item, "guid", guid_str);
            yyjson_mut_obj_add_strcpy(doc, item, "deviceKey", device_key);
            yyjson_mut_obj_add_strcpy(doc, item, "name", (raw_name && *raw_name) ? raw_name : "控制器");
            yyjson_mut_obj_add_int(doc, item, "playerSlot", -1);
            yyjson_mut_obj_add_bool(doc, item, "symmetric", symmetric != 0);
            yyjson_mut_val* larr = yyjson_mut_arr(doc);
            for (int l = 0; l < 4; ++l) yyjson_mut_arr_add_int(doc, larr, labels[l]);
            yyjson_mut_obj_add_val(doc, item, "labels", larr);
        }
        if (opened_temp && pad) SDL_CloseGamepad(pad);
    }
    if (ids) SDL_free(ids);
    pthread_mutex_unlock(&g_launcher_pad_lock);

    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return json ? json : hf_json_error("error", "序列化手柄列表失败");
}

static unsigned sample_pad_controls_mask(SDL_Gamepad* pad) {
    if (!pad) return 0;
    unsigned mask = 0;
    for (int c = 0; c < SNX_PAD_CONTROLS; ++c) {
        if (snx_pad_held(pad, c)) mask |= (1u << c);
    }
    return mask;
}

static char* launcher_poll_gamepad_press_json(const char* action, int device_index) {
    pthread_mutex_lock(&g_launcher_pad_lock);
    if (!strcmp(action, "stop")) {
        g_launcher_pad_listening = false;
        g_launcher_pad_target_idx = -1;
        memset(g_launcher_pad_baseline_held, 0, sizeof g_launcher_pad_baseline_held);
        pthread_mutex_unlock(&g_launcher_pad_lock);
        return snx_strdup("{\"ok\":true,\"listening\":false,\"pressedControl\":-1,\"controlKey\":\"\",\"controlLabel\":\"\"}");
    }

    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        (void)SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD);
    }
    SDL_UpdateGamepads();
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);

    if (!strcmp(action, "start")) {
        g_launcher_pad_listening = true;
        g_launcher_pad_target_idx = device_index;
        memset(g_launcher_pad_baseline_held, 0, sizeof g_launcher_pad_baseline_held);
        for (int i = 0; ids && i < count && i < 16; ++i) {
            bool opened_temp = false;
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
            if (!pad) {
                pad = SDL_OpenGamepad(ids[i]);
                opened_temp = (pad != NULL);
            }
            g_launcher_pad_baseline_held[i] = sample_pad_controls_mask(pad);
            if (opened_temp && pad) SDL_CloseGamepad(pad);
        }
        if (ids) SDL_free(ids);
        pthread_mutex_unlock(&g_launcher_pad_lock);
        return snx_strdup("{\"ok\":true,\"listening\":true,\"pressedControl\":-1,\"controlKey\":\"\",\"controlLabel\":\"\"}");
    }

    int pressed_ctrl = -1;
    int hit_labels[4] = {0, 0, 0, 0};
    bool has_labels = false;
    if (g_launcher_pad_listening) {
        for (int i = 0; ids && i < count && i < 16; ++i) {
            if (g_launcher_pad_target_idx >= 0 && i != g_launcher_pad_target_idx) continue;
            bool opened_temp = false;
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
            if (!pad) {
                pad = SDL_OpenGamepad(ids[i]);
                opened_temp = (pad != NULL);
            }
            unsigned mask = sample_pad_controls_mask(pad);
            g_launcher_pad_baseline_held[i] &= mask;
            unsigned newly = mask & ~g_launcher_pad_baseline_held[i];
            if (newly != 0 && pressed_ctrl < 0) {
                for (int c = 0; c < SNX_PAD_CONTROLS; ++c) {
                    if ((newly >> c) & 1u) {
                        pressed_ctrl = c;
                        if (pad) {
                            snx_pad_labels(pad, hit_labels);
                            has_labels = true;
                        }
                        g_launcher_pad_listening = false;
                        break;
                    }
                }
            }
            if (opened_temp && pad) SDL_CloseGamepad(pad);
            if (pressed_ctrl >= 0) break;
        }
    }
    if (ids) SDL_free(ids);
    bool still_listening = g_launcher_pad_listening;
    pthread_mutex_unlock(&g_launcher_pad_lock);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_bool(doc, root, "listening", still_listening);
    yyjson_mut_obj_add_int(doc, root, "pressedControl", pressed_ctrl);
    yyjson_mut_obj_add_strcpy(doc, root, "controlKey", pressed_ctrl >= 0 ? snx_pad_control_key(pressed_ctrl) : "");
    yyjson_mut_obj_add_strcpy(doc, root, "controlLabel",
                              pressed_ctrl >= 0 ? snx_pad_control_name(pressed_ctrl, has_labels ? hit_labels : NULL) : "");
    char* json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return json ? json : hf_json_error("error", "序列化手柄按键监听结果失败");
}

napi_value gui_harmony_list_connected_gamepads(napi_env env, napi_callback_info info) {
    (void)info;
    char* json = NULL;
#if defined(__OHOS__)
    if (snx_ohos_runtime_is_running()) {
        json = snx_ohos_runtime_list_gamepads_json();
    }
#endif
    if (!json) json = launcher_list_gamepads_json();
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}

napi_value gui_harmony_poll_gamepad_mapping_press(napi_env env, napi_callback_info info) {
    napi_value args[2] = {NULL, NULL};
    size_t argc = 2;
    char action[32] = {0};
    int32_t dev_idx = -1;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1 ||
        !hf_napi_get_string(env, args[0], action, sizeof action)) {
        napi_throw_error(env, NULL, "pollGamepadMappingPress needs (action: string, deviceIndex?: number)");
        return NULL;
    }
    if (argc >= 2) (void)napi_get_value_int32(env, args[1], &dev_idx);

    char* json = NULL;
#if defined(__OHOS__)
    if (snx_ohos_runtime_is_running()) {
        json = snx_ohos_runtime_poll_gamepad_press_json(action, (int)dev_idx);
    }
#endif
    if (!json) json = launcher_poll_gamepad_press_json(action, (int)dev_idx);
    napi_value ret = hf_napi_json_string(env, json);
    free(json);
    return ret;
}
