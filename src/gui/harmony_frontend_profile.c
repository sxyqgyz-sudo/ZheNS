/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS ArkTS frontend NAPI bridge (M2 Wave 2): user profiles, Switch save listing,
   and multi-NCA packing into dXCI/dNSP via the background driver queue. */
#define _GNU_SOURCE
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "common/utilities/ascii.h"
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/mii_db.h"
#include "common/utilities/users.h"
#include "gui/browser.h"
#include "gui/queue.h"
#include "gui/saves.h"
#include "gui/settings.h"
#include <yyjson.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define PROFILE_PACK_MAX_FILES    64u
#define PROFILE_PACK_IO_CHUNK     (64u * 1024u)
#define PROFILE_PACK_MIN_HEADROOM (64ull * 1024ull * 1024ull)
#define PROFILE_PACK_TRACK_SLOTS  64u

typedef struct {
    char pack_dir[SNX_PATH_SIZE];
    char out_file[SNX_PATH_SIZE];
} ActivePackSlot;

static _Atomic uint32_t g_pack_seq = 1;
static _Atomic int g_active_pack_prep = 0;
static pthread_mutex_t g_pack_track_lock = PTHREAD_MUTEX_INITIALIZER;
static ActivePackSlot g_pack_track[PROFILE_PACK_TRACK_SLOTS];

static void register_enqueued_pack_dir(const char* pack_dir, const char* out_file) {
    if (!pack_dir || !*pack_dir || !out_file || !*out_file) return;
    pthread_mutex_lock(&g_pack_track_lock);
    size_t slot = PROFILE_PACK_TRACK_SLOTS;
    for (size_t i = 0; i < PROFILE_PACK_TRACK_SLOTS; ++i) {
        if (g_pack_track[i].pack_dir[0] && hf_jobs_active_id_for_path(g_pack_track[i].out_file) == 0) {
            g_pack_track[i].pack_dir[0] = '\0';
            g_pack_track[i].out_file[0] = '\0';
        }
        if (!g_pack_track[i].pack_dir[0] && slot == PROFILE_PACK_TRACK_SLOTS) {
            slot = i;
        }
    }
    if (slot < PROFILE_PACK_TRACK_SLOTS) {
        snprintf(g_pack_track[slot].pack_dir, sizeof g_pack_track[slot].pack_dir, "%s", pack_dir);
        snprintf(g_pack_track[slot].out_file, sizeof g_pack_track[slot].out_file, "%s", out_file);
    }
    pthread_mutex_unlock(&g_pack_track_lock);
}

bool hf_profile_is_pack_dir_busy(const char* pack_dir_path);
bool hf_profile_is_pack_dir_busy(const char* pack_dir_path) {
    if (atomic_load_explicit(&g_active_pack_prep, memory_order_acquire) > 0) return true;
    if (!pack_dir_path || !*pack_dir_path) return false;
    bool busy = false;
    pthread_mutex_lock(&g_pack_track_lock);
    for (size_t i = 0; i < PROFILE_PACK_TRACK_SLOTS; ++i) {
        if (!g_pack_track[i].pack_dir[0]) continue;
        if (!strcmp(g_pack_track[i].pack_dir, pack_dir_path)) {
            if (hf_jobs_active_id_for_path(g_pack_track[i].out_file) != 0) {
                busy = true;
            } else {
                g_pack_track[i].pack_dir[0] = '\0';
                g_pack_track[i].out_file[0] = '\0';
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_pack_track_lock);
    return busy;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static char* profile_json_ok_message(const char* message) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return snx_strdup("{\"ok\":true,\"message\":\"操作成功\"}");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "message", message && *message ? message : "操作成功");
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : snx_strdup("{\"ok\":true,\"message\":\"操作成功\"}");
}

static char* profile_json_error_logged(const char* reason, const char* message) {
    fprintf(stderr, "HarmonyOS frontend: profile error (%s): %s\n",
            reason && *reason ? reason : "error", message && *message ? message : "未知错误");
    return hf_json_error(reason, message);
}

static napi_value profile_sync_json(napi_env env, char* text) {
    napi_value out = hf_napi_json_string(env, text);
    free(text);
    return out;
}

static napi_value profile_resolved_json(napi_env env, char* text) {
    napi_value out = hf_napi_resolved_json(env, text);
    free(text);
    return out;
}

/* Load users using current settings' user_uid while holding hf_lock(). Falls back to user 1 if
   settings' user_uid points to a removed or invalid user so the UI remains usable. */
static bool load_users_locked(const FrontendPaths* paths, char* why, size_t why_size) {
    hf_refresh_settings_locked();
    const char* uid_text = gui_settings_value(hf_settings_locked(), "user_uid");
    int old_num = 0;
    if (snx_users_choose(paths->users_dir, uid_text, NULL, &old_num, why, why_size) == 0) return true;
    char fallback_why[256] = {0};
    if (snx_users_load(paths->users_dir, 1, fallback_why, sizeof fallback_why) == 0) return true;
    if (fallback_why[0]) snprintf(why, why_size, "%s", fallback_why);
    return false;
}

static bool generate_unique_uid_locked(uint64_t out_uid[2], char* error, size_t error_size) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(error, error_size, "无法打开随机数设备：%s", strerror(errno));
        return false;
    }
    bool ok = false;
    for (int attempt = 0; attempt < 32; ++attempt) {
        unsigned char bytes[16];
        size_t have = 0;
        while (have < sizeof bytes) {
            ssize_t n = read(fd, bytes + have, sizeof bytes - have);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            have += (size_t)n;
        }
        if (have != sizeof bytes) {
            snprintf(error, error_size, "读取随机用户 UID 失败");
            break;
        }
        uint64_t candidate[2];
        memcpy(candidate, bytes, sizeof candidate);
        if ((candidate[0] != 0 || candidate[1] != 0) && !snx_users_find(candidate)) {
            out_uid[0] = candidate[0];
            out_uid[1] = candidate[1];
            ok = true;
            break;
        }
    }
    close(fd);
    if (!ok && !error[0]) snprintf(error, error_size, "未能生成唯一用户 UID");
    return ok;
}

/* =========================================================================
 * 1. listUsers() -> string
 * ========================================================================= */
napi_value gui_harmony_list_users(napi_env env, napi_callback_info info) {
    (void)info;
    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        return profile_sync_json(env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        hf_paths_free(&paths);
        return profile_sync_json(env, profile_json_error_logged("oom", "内存不足"));
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    char why[256] = {0};
    pthread_mutex_lock(hf_lock());
    bool loaded = load_users_locked(&paths, why, sizeof why);
    if (loaded) {
        int selected_num = snx_users_selected_number();
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_int(doc, root, "selectedNumber", selected_num);

        yyjson_mut_val* mii_arr = yyjson_mut_arr(doc);
        const char* const* mii_names = snx_mii_db_names();
        for (size_t i = 0; mii_names && mii_names[i]; ++i) {
            yyjson_mut_arr_add_strcpy(doc, mii_arr, mii_names[i]);
        }
        yyjson_mut_obj_add_val(doc, root, "miiNames", mii_arr);

        yyjson_mut_val* users_arr = yyjson_mut_arr(doc);
        for (int i = 0; i < g_user_count; ++i) {
            const SnxUser* u = &g_users[i];
            char uid_hex[33];
            snx_users_uid_text(u->uid, uid_hex);

            const char* mii_name = snx_mii_db_name(u->mii);
            if (!mii_name) mii_name = "";

            char* pic_rel = snx_format("%s/%s.jpg", paths.users_dir, uid_hex);
            char* pic_abs = NULL;
            if (pic_rel && snx_is_file(pic_rel)) {
                pic_abs = hf_absolute_or_dup(pic_rel);
            }
            free(pic_rel);

            yyjson_mut_val* item = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_int(doc, item, "number", i + 1);
            yyjson_mut_obj_add_strcpy(doc, item, "uid", uid_hex);
            yyjson_mut_obj_add_strcpy(doc, item, "nickname", u->nickname);
            yyjson_mut_obj_add_bool(doc, item, "selected", (i + 1) == selected_num);
            yyjson_mut_obj_add_strcpy(doc, item, "miiName", mii_name);
            yyjson_mut_obj_add_strcpy(doc, item, "pictureMode", u->picture_mii ? "mii" : "file");
            yyjson_mut_obj_add_strcpy(doc, item, "picturePath", pic_abs ? pic_abs : "");
            yyjson_mut_arr_append(users_arr, item);
            free(pic_abs);
        }
        yyjson_mut_obj_add_val(doc, root, "users", users_arr);
    }
    pthread_mutex_unlock(hf_lock());
    hf_paths_free(&paths);

    if (!loaded) {
        yyjson_mut_doc_free(doc);
        char msg[320];
        snprintf(msg, sizeof msg, "加载用户列表失败：%s", why[0] ? why : "未知错误");
        return profile_sync_json(env, profile_json_error_logged("ioError", msg));
    }

    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!text) return profile_sync_json(env, profile_json_error_logged("oom", "序列化用户列表失败"));
    return profile_sync_json(env, text);
}

/* =========================================================================
 * 2. createUser(nickname: string) -> string
 * ========================================================================= */
napi_value gui_harmony_create_user(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 1) {
        napi_throw_error(env, "EINVAL", "createUser(nickname) 需要 1 个字符串参数");
        return NULL;
    }
    char nickname[128] = {0};
    if (!hf_napi_get_string(env, argv[0], nickname, sizeof nickname)) {
        napi_throw_error(env, "EINVAL", "nickname 必须为字符串");
        return NULL;
    }
    if (!snx_users_nickname_valid(nickname)) {
        return profile_sync_json(
            env, profile_json_error_logged("invalidNickname",
                                           "昵称不合法：需为 1~32 字节 UTF-8，且不能包含控制字符或首尾空格"));
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        return profile_sync_json(env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    char why[256] = {0};
    char msg[320] = {0};
    const char* err_reason = NULL;

    pthread_mutex_lock(hf_lock());
    if (!load_users_locked(&paths, why, sizeof why)) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "加载现有用户失败：%s", why[0] ? why : "未知错误");
    } else if (g_user_count >= SNX_USERS_MAX) {
        err_reason = "limitReached";
        snprintf(msg, sizeof msg, "最多只能创建 %d 位用户", SNX_USERS_MAX);
    } else if (snx_mkdirs(paths.users_dir) != 0) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "无法创建用户目录：%s", strerror(errno));
    } else {
        uint64_t uid[2] = {0, 0};
        if (!generate_unique_uid_locked(uid, why, sizeof why)) {
            err_reason = "error";
            snprintf(msg, sizeof msg, "%s", why[0] ? why : "生成用户 UID 失败");
        } else if (snx_users_begin(uid, why, sizeof why) != 0) {
            err_reason = "error";
            snprintf(msg, sizeof msg, "注册新用户失败：%s", why[0] ? why : "未知错误");
        } else {
            int new_number = g_user_count;
            if (snx_users_save(paths.users_dir, new_number, why, sizeof why) != 0) {
                char drop_why[128] = {0};
                snx_users_remove(paths.users_dir, new_number, drop_why, sizeof drop_why);
                err_reason = "ioError";
                snprintf(msg, sizeof msg, "保存新用户失败：%s", why[0] ? why : "未知错误");
            } else if (snx_users_rename(paths.users_dir, new_number, nickname, why, sizeof why) != 0) {
                err_reason = "ioError";
                snprintf(msg, sizeof msg, "设置新用户昵称失败：%s", why[0] ? why : "未知错误");
            }
        }
    }
    pthread_mutex_unlock(hf_lock());
    hf_paths_free(&paths);

    if (err_reason) {
        return profile_sync_json(env, profile_json_error_logged(err_reason, msg));
    }
    snprintf(msg, sizeof msg, "已创建用户「%s」", nickname);
    return profile_sync_json(env, profile_json_ok_message(msg));
}

/* =========================================================================
 * 3. renameUser(userNumber: number, nickname: string) -> string
 * ========================================================================= */
napi_value gui_harmony_rename_user(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 2) {
        napi_throw_error(env, "EINVAL", "renameUser(userNumber, nickname) 需要 2 个参数");
        return NULL;
    }
    int user_number = 0;
    char nickname[128] = {0};
    if (!hf_napi_get_int(env, argv[0], &user_number) || !hf_napi_get_string(env, argv[1], nickname, sizeof nickname)) {
        napi_throw_error(env, "EINVAL", "参数类型错误：userNumber 须为整数，nickname 须为字符串");
        return NULL;
    }
    if (!snx_users_nickname_valid(nickname)) {
        return profile_sync_json(
            env, profile_json_error_logged("invalidNickname",
                                           "昵称不合法：需为 1~32 字节 UTF-8，且不能包含控制字符或首尾空格"));
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        return profile_sync_json(env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    char why[256] = {0};
    char msg[320] = {0};
    const char* err_reason = NULL;

    pthread_mutex_lock(hf_lock());
    if (!load_users_locked(&paths, why, sizeof why)) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "加载用户列表失败：%s", why[0] ? why : "未知错误");
    } else if (user_number < 1 || user_number > g_user_count) {
        err_reason = "notFound";
        snprintf(msg, sizeof msg, "用户编号 %d 超出范围（当前共 %d 位用户）", user_number, g_user_count);
    } else if (snx_users_rename(paths.users_dir, user_number, nickname, why, sizeof why) != 0) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "修改昵称失败：%s", why[0] ? why : "未知错误");
    }
    pthread_mutex_unlock(hf_lock());
    hf_paths_free(&paths);

    if (err_reason) {
        return profile_sync_json(env, profile_json_error_logged(err_reason, msg));
    }
    snprintf(msg, sizeof msg, "已将用户 %d 更名为「%s」", user_number, nickname);
    return profile_sync_json(env, profile_json_ok_message(msg));
}

/* =========================================================================
 * 4. deleteUser(userNumber: number) -> string
 * ========================================================================= */
napi_value gui_harmony_delete_user(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 1) {
        napi_throw_error(env, "EINVAL", "deleteUser(userNumber) 需要 1 个整数参数");
        return NULL;
    }
    int user_number = 0;
    if (!hf_napi_get_int(env, argv[0], &user_number)) {
        napi_throw_error(env, "EINVAL", "userNumber 必须为整数");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        return profile_sync_json(env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    char why[256] = {0};
    char msg[320] = {0};
    const char* err_reason = NULL;

    pthread_mutex_lock(hf_lock());
    if (!load_users_locked(&paths, why, sizeof why)) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "加载用户列表失败：%s", why[0] ? why : "未知错误");
    } else if (g_user_count <= 1) {
        err_reason = "lastUser";
        snprintf(msg, sizeof msg, "至少需要保留 1 位用户，无法删除最后一位用户");
    } else if (user_number < 1 || user_number > g_user_count) {
        err_reason = "notFound";
        snprintf(msg, sizeof msg, "用户编号 %d 超出范围（当前共 %d 位用户）", user_number, g_user_count);
    } else {
        const char* cur_setting_uid = gui_settings_value(hf_settings_locked(), "user_uid");
        char target_uid[33];
        snx_users_uid_text(g_users[user_number - 1].uid, target_uid);
        bool deleting_selected = (snx_users_selected_number() == user_number) ||
                                 (cur_setting_uid && *cur_setting_uid && !strcmp(cur_setting_uid, target_uid));

        if (snx_users_remove(paths.users_dir, user_number, why, sizeof why) != 0) {
            err_reason = "ioError";
            snprintf(msg, sizeof msg, "删除用户失败：%s", why[0] ? why : "未知错误");
        } else if (deleting_selected && g_user_count > 0) {
            int next_idx = (user_number - 1 < g_user_count) ? (user_number - 1) : (g_user_count - 1);
            char next_uid[33];
            snx_users_uid_text(g_users[next_idx].uid, next_uid);
            gui_settings_set(hf_settings_locked(), "user_uid", next_uid);
            if (paths.settings_file && gui_settings_save(hf_settings_locked(), paths.settings_file) != 0) {
                err_reason = "ioError";
                snprintf(msg, sizeof msg, "用户已删除，但更新当前选中用户配置失败");
            }
        }
    }
    pthread_mutex_unlock(hf_lock());
    hf_paths_free(&paths);

    if (err_reason) {
        return profile_sync_json(env, profile_json_error_logged(err_reason, msg));
    }
    return profile_sync_json(env, profile_json_ok_message("已删除用户"));
}

/* =========================================================================
 * 5. selectUser(userNumber: number) -> string
 * ========================================================================= */
napi_value gui_harmony_select_user(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 1) {
        napi_throw_error(env, "EINVAL", "selectUser(userNumber) 需要 1 个整数参数");
        return NULL;
    }
    int user_number = 0;
    if (!hf_napi_get_int(env, argv[0], &user_number)) {
        napi_throw_error(env, "EINVAL", "userNumber 必须为整数");
        return NULL;
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        return profile_sync_json(env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    char why[256] = {0};
    char msg[320] = {0};
    char chosen_nick[SNX_USERS_NICKNAME + 1] = {0};
    const char* err_reason = NULL;

    pthread_mutex_lock(hf_lock());
    if (!load_users_locked(&paths, why, sizeof why)) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "加载用户列表失败：%s", why[0] ? why : "未知错误");
    } else if (user_number < 1 || user_number > g_user_count) {
        err_reason = "notFound";
        snprintf(msg, sizeof msg, "用户编号 %d 超出范围（当前共 %d 位用户）", user_number, g_user_count);
    } else {
        char uid_hex[33];
        snx_users_uid_text(g_users[user_number - 1].uid, uid_hex);
        snprintf(chosen_nick, sizeof chosen_nick, "%s", g_users[user_number - 1].nickname);
        if (!gui_settings_set(hf_settings_locked(), "user_uid", uid_hex)) {
            err_reason = "error";
            snprintf(msg, sizeof msg, "写入 user_uid 设置失败");
        } else if (paths.settings_file && gui_settings_save(hf_settings_locked(), paths.settings_file) != 0) {
            err_reason = "ioError";
            snprintf(msg, sizeof msg, "保存用户切换配置失败");
        }
    }
    pthread_mutex_unlock(hf_lock());
    hf_paths_free(&paths);

    if (err_reason) {
        return profile_sync_json(env, profile_json_error_logged(err_reason, msg));
    }
    snprintf(msg, sizeof msg, "已切换为「%s」", chosen_nick[0] ? chosen_nick : "Player");
    return profile_sync_json(env, profile_json_ok_message(msg));
}

/* =========================================================================
 * 6. setUserMii(userNumber: number, miiName: string, pictureMode: string) -> string
 * ========================================================================= */
napi_value gui_harmony_set_user_mii(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 3) {
        napi_throw_error(env, "EINVAL", "setUserMii(userNumber, miiName, pictureMode) 需要 3 个参数");
        return NULL;
    }
    int user_number = 0;
    char mii_name[128] = {0};
    char picture_mode[32] = {0};
    if (!hf_napi_get_int(env, argv[0], &user_number) ||
        !hf_napi_get_string(env, argv[1], mii_name, sizeof mii_name) ||
        !hf_napi_get_string(env, argv[2], picture_mode, sizeof picture_mode)) {
        napi_throw_error(env, "EINVAL", "参数类型错误：userNumber 须为整数，miiName/pictureMode 须为字符串");
        return NULL;
    }
    if (snx_mii_db_find(mii_name) < 0) {
        return profile_sync_json(env, profile_json_error_logged("invalidMii", "所选 Mii 不在内置 Mii 数据库中"));
    }
    if (strcmp(picture_mode, "mii") != 0 && strcmp(picture_mode, "file") != 0) {
        return profile_sync_json(env,
                                 profile_json_error_logged("invalidMode", "头像模式仅支持 \"mii\" 或 \"file\""));
    }

    FrontendPaths paths = {0};
    if (!hf_clone_paths(&paths)) {
        return profile_sync_json(env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    char why[256] = {0};
    char msg[320] = {0};
    const char* err_reason = NULL;

    pthread_mutex_lock(hf_lock());
    if (!load_users_locked(&paths, why, sizeof why)) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "加载用户列表失败：%s", why[0] ? why : "未知错误");
    } else if (user_number < 1 || user_number > g_user_count) {
        err_reason = "notFound";
        snprintf(msg, sizeof msg, "用户编号 %d 超出范围（当前共 %d 位用户）", user_number, g_user_count);
    } else if (snx_users_set(paths.users_dir, user_number, "mii", mii_name, why, sizeof why) != 0) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "保存 Mii 形象失败：%s", why[0] ? why : "未知错误");
    } else if (snx_users_set(paths.users_dir, user_number, "picture", picture_mode, why, sizeof why) != 0) {
        err_reason = "ioError";
        snprintf(msg, sizeof msg, "保存头像显示模式失败：%s", why[0] ? why : "未知错误");
    }
    pthread_mutex_unlock(hf_lock());
    hf_paths_free(&paths);

    if (err_reason) {
        return profile_sync_json(env, profile_json_error_logged(err_reason, msg));
    }
    return profile_sync_json(env, profile_json_ok_message("已更新用户头像与 Mii 设置"));
}

/* =========================================================================
 * 7. listSaves() -> Promise<string>
 * ========================================================================= */
typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    char* json;
} ListSavesJob;

static void list_saves_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((ListSavesJob*)data)->closing = true;
}

static void list_saves_execute(napi_env env, void* data) {
    (void)env;
    ListSavesJob* job = (ListSavesJob*)data;

    int user_number = 1;
    char user_nickname[SNX_USERS_NICKNAME + 1] = "Player";
    char user_uid[33] = {0};
    char why[256] = {0};
    bool loaded = false;

    pthread_mutex_lock(hf_lock());
    loaded = load_users_locked(&job->paths, why, sizeof why);
    if (loaded) {
        const SnxUser* sel = snx_users_selected();
        user_number = snx_users_selected_number();
        if (sel) {
            snprintf(user_nickname, sizeof user_nickname, "%s", sel->nickname);
            snx_users_uid_text(sel->uid, user_uid);
        }
    }
    pthread_mutex_unlock(hf_lock());

    if (!loaded || !user_uid[0]) {
        char msg[320];
        snprintf(msg, sizeof msg, "无法获取当前用户信息：%s", why[0] ? why : "未知错误");
        job->json = profile_json_error_logged("ioError", msg);
        return;
    }

    bool global_layout = hf_save_layout_global();
    const char* folders[1] = {job->paths.recompiled_dir};
    size_t folder_count = (job->paths.recompiled_dir && job->paths.recompiled_dir[0]) ? 1u : 0u;

    GuiSavesNx saves = {0};
    gui_saves_nx_list(job->paths.data_dir, folders, folder_count, user_uid, global_layout, &saves);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        gui_saves_nx_free(&saves);
        job->json = profile_json_error_logged("oom", "生成存档列表 JSON 失败：内存不足");
        return;
    }

    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_int(doc, root, "userNumber", user_number);
    yyjson_mut_obj_add_strcpy(doc, root, "userNickname", user_nickname);
    yyjson_mut_obj_add_strcpy(doc, root, "userUid", user_uid);

    yyjson_mut_val* arr = yyjson_mut_arr(doc);
    _Atomic int stop_flag = 0;

    for (size_t i = 0; i < saves.count; ++i) {
        const GuiSaveNx* s = &saves.at[i];
        char tid[17] = {0};
        if (!snx_title_text(s->title, tid)) continue;

        char* game_path = NULL;
        if (job->paths.recompiled_dir && job->paths.recompiled_dir[0]) {
            game_path = gui_folder_game(job->paths.recompiled_dir, tid);
        }
        char* game_title = game_path ? gui_game_shown(game_path) : NULL;
        char* icon_path = game_path ? gui_game_icon(game_path) : NULL;

        bool exists = s->folder && snx_is_dir(s->folder);
        uint64_t bytes = exists ? gui_tree_size(s->folder, &stop_flag) : 0;

        yyjson_mut_val* item = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_strcpy(doc, item, "titleId", tid);
        yyjson_mut_obj_add_strcpy(doc, item, "gameTitle", (game_title && *game_title) ? game_title : tid);
        yyjson_mut_obj_add_strcpy(doc, item, "gamePath", game_path ? game_path : "");
        yyjson_mut_obj_add_strcpy(doc, item, "folder", s->folder ? s->folder : "");
        yyjson_mut_obj_add_bool(doc, item, "exists", exists);
        yyjson_mut_obj_add_uint(doc, item, "bytes", bytes);
        yyjson_mut_obj_add_strcpy(doc, item, "icon", icon_path ? icon_path : "");
        yyjson_mut_arr_append(arr, item);

        free(icon_path);
        free(game_title);
        free(game_path);
    }

    yyjson_mut_obj_add_val(doc, root, "saves", arr);
    job->json = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    gui_saves_nx_free(&saves);

    if (!job->json) job->json = profile_json_error_logged("oom", "序列化存档列表 JSON 失败");
}

static void list_saves_complete(napi_env env, napi_status status, void* data) {
    ListSavesJob* job = (ListSavesJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* out = job->json;
        if (status != napi_ok || !out) {
            fallback = profile_json_error_logged("error", "扫描存档工作线程异常结束");
            out = fallback ? fallback : "{\"ok\":false,\"reason\":\"error\",\"message\":\"扫描存档工作线程异常结束\"}";
        }
        napi_value val = hf_napi_json_string(env, out);
        if (val) napi_resolve_deferred(env, job->deferred, val);
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
    hf_paths_free(&job->paths);
    free(job->json);
    free(job);
}

napi_value gui_harmony_list_saves(napi_env env, napi_callback_info info) {
    (void)info;
    ListSavesJob* job = (ListSavesJob*)calloc(1, sizeof *job);
    if (!job) {
        return profile_resolved_json(env, profile_json_error_logged("oom", "无法启动存档扫描：内存不足"));
    }
    if (!hf_clone_paths(&job->paths)) {
        free(job);
        return profile_resolved_json(
            env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    napi_value promise = NULL;
    if (napi_create_promise(env, &job->deferred, &promise) != napi_ok) {
        hf_paths_free(&job->paths);
        free(job);
        return NULL;
    }

    napi_value work_name = NULL;
    napi_status st = napi_create_string_utf8(env, "ZheNSListSaves", NAPI_AUTO_LENGTH, &work_name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, work_name, list_saves_execute, list_saves_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, list_saves_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        char* err = profile_json_error_logged("error", "无法调度存档扫描任务");
        const char* out = err ? err : "{\"ok\":false,\"reason\":\"error\",\"message\":\"无法调度存档扫描任务\"}";
        napi_value val = hf_napi_json_string(env, out);
        if (val) napi_resolve_deferred(env, job->deferred, val);
        free(err);
        hf_paths_free(&job->paths);
        free(job);
    }
    return promise;
}

/* =========================================================================
 * 8. packNcaFiles(fds: number[], names: string[], format: string, outputName: string) -> Promise<string>
 * ========================================================================= */
typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    int* fds;
    char** names;
    size_t count;
    char format[16];
    char* output_name;
    char* json;
} PackNcaJob;

static void pack_nca_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((PackNcaJob*)data)->closing = true;
}

static void pack_job_close_fds(PackNcaJob* job) {
    if (!job || !job->fds) return;
    for (size_t i = 0; i < job->count; ++i) {
        if (job->fds[i] >= 0) {
            close(job->fds[i]);
            job->fds[i] = -1;
        }
    }
}

static void pack_job_free(PackNcaJob* job) {
    if (!job) return;
    pack_job_close_fds(job);
    free(job->fds);
    if (job->names) {
        for (size_t i = 0; i < job->count; ++i) free(job->names[i]);
        free(job->names);
    }
    free(job->output_name);
    free(job->json);
    hf_paths_free(&job->paths);
    free(job);
}

static bool has_ci_ext(const char* name, const char* ext) {
    size_t nlen = strlen(name);
    size_t elen = strlen(ext);
    if (nlen <= elen) return false;
    for (size_t i = 0; i < elen; ++i) {
        if (snx_to_lower((unsigned char)name[nlen - elen + i]) != snx_to_lower((unsigned char)ext[i])) {
            return false;
        }
    }
    return true;
}

static bool is_allowed_pack_name(const char* name, bool* is_nca) {
    if (!hf_safe_leaf_name(name)) return false;
    if (has_ci_ext(name, ".nca")) {
        if (is_nca) *is_nca = true;
        return true;
    }
    if (has_ci_ext(name, ".tik") || has_ci_ext(name, ".cert") || has_ci_ext(name, ".xml")) {
        if (is_nca) *is_nca = false;
        return true;
    }
    return false;
}

static bool ci_equals(const char* a, const char* b) {
    while (*a && *b) {
        if (snx_to_lower((unsigned char)*a) != snx_to_lower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

static bool check_disk_space(const char* dir, uint64_t need_bytes, char* error, size_t error_size) {
    struct statvfs vfs;
    if (statvfs(dir, &vfs) != 0) {
        snprintf(error, error_size, "无法检测目录可用空间：%s", strerror(errno));
        return false;
    }
    uint64_t avail = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    if (avail < need_bytes) {
        snprintf(error, error_size, "可用存储空间不足（需要至少 %llu MiB，当前剩余 %llu MiB）",
                 (unsigned long long)((need_bytes + 1024ull * 1024ull - 1ull) / (1024ull * 1024ull)),
                 (unsigned long long)(avail / (1024ull * 1024ull)));
        return false;
    }
    return true;
}

static bool write_all_fd(int fd, const unsigned char* buf, size_t len, char* error, size_t error_size) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(error, error_size, "写入临时文件失败：%s", strerror(errno));
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static bool copy_fd_to_pack_dir(int src_fd, const char* dst_path, uint64_t expected_size, unsigned char* io_buf,
                                char* error, size_t error_size) {
    int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        snprintf(error, error_size, "无法创建临时打包文件：%s", strerror(errno));
        return false;
    }
    uint64_t copied = 0;
    bool ok = true;
    while (copied < expected_size) {
        size_t want = (expected_size - copied) < PROFILE_PACK_IO_CHUNK ? (size_t)(expected_size - copied)
                                                                       : PROFILE_PACK_IO_CHUNK;
        ssize_t n = pread(src_fd, io_buf, want, (off_t)copied);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(error, error_size, "读取所选文件失败：%s", strerror(errno));
            ok = false;
            break;
        }
        if (n == 0) {
            snprintf(error, error_size, "读取所选文件提前结束");
            ok = false;
            break;
        }
        if (!write_all_fd(out_fd, io_buf, (size_t)n, error, error_size)) {
            ok = false;
            break;
        }
        copied += (uint64_t)n;
    }
    if (close(out_fd) != 0 && ok) {
        snprintf(error, error_size, "关闭临时打包文件失败：%s", strerror(errno));
        ok = false;
    }
    if (!ok) unlink(dst_path);
    return ok;
}

static void pack_nca_execute(napi_env env, void* data) {
    (void)env;
    PackNcaJob* job = (PackNcaJob*)data;
    atomic_fetch_add_explicit(&g_active_pack_prep, 1, memory_order_acq_rel);
    char error[320] = {0};
    char* tmp_dir = NULL;
    char* out_file = NULL;
    char* display_name = NULL;
    unsigned char* io_buf = NULL;
    uint64_t* sizes = NULL;

    bool has_nca = false;
    for (size_t i = 0; i < job->count; ++i) {
        bool is_nca = false;
        if (!is_allowed_pack_name(job->names[i], &is_nca)) {
            snprintf(error, sizeof error, "文件名「%s」不安全或扩展名不受支持（仅允许 .nca/.tik/.cert/.xml）",
                     job->names[i] ? job->names[i] : "");
            job->json = profile_json_error_logged("invalidFile", error);
            goto cleanup;
        }
        if (is_nca) has_nca = true;
        for (size_t j = 0; j < i; ++j) {
            if (ci_equals(job->names[i], job->names[j])) {
                snprintf(error, sizeof error, "所选文件中存在重复文件名「%s」", job->names[i]);
                job->json = profile_json_error_logged("duplicateFile", error);
                goto cleanup;
            }
        }
    }
    if (!has_nca) {
        job->json = profile_json_error_logged("noNca", "所选文件中至少需要包含 1 个 .nca 文件");
        goto cleanup;
    }

    sizes = (uint64_t*)calloc(job->count, sizeof *sizes);
    if (!sizes) {
        job->json = profile_json_error_logged("oom", "内存不足");
        goto cleanup;
    }

    uint64_t total_bytes = 0;
    for (size_t i = 0; i < job->count; ++i) {
        struct stat st;
        if (fstat(job->fds[i], &st) != 0) {
            snprintf(error, sizeof error, "无法检查文件「%s」：%s", job->names[i], strerror(errno));
            job->json = profile_json_error_logged("ioError", error);
            goto cleanup;
        }
        if (!S_ISREG(st.st_mode) || st.st_size <= 0) {
            snprintf(error, sizeof error, "文件「%s」不是有效的非空常规文件", job->names[i]);
            job->json = profile_json_error_logged("invalidFile", error);
            goto cleanup;
        }
        sizes[i] = (uint64_t)st.st_size;
        if (total_bytes > UINT64_MAX - sizes[i]) {
            job->json = profile_json_error_logged("invalidFile", "所选文件总大小超出限制");
            goto cleanup;
        }
        total_bytes += sizes[i];
    }

    if (snx_mkdirs(job->paths.cache_dir) != 0 || snx_mkdirs(job->paths.dumps_dir) != 0) {
        snprintf(error, sizeof error, "无法准备沙箱缓存或输出目录：%s", strerror(errno));
        job->json = profile_json_error_logged("ioError", error);
        goto cleanup;
    }

    /* Need space for staging copy + packed output plus headroom. */
    uint64_t need_space = (total_bytes > (UINT64_MAX - PROFILE_PACK_MIN_HEADROOM) / 2ull)
                              ? UINT64_MAX
                              : (total_bytes * 2ull + PROFILE_PACK_MIN_HEADROOM);
    if (!check_disk_space(job->paths.cache_dir, need_space, error, sizeof error)) {
        job->json = profile_json_error_logged("noSpace", error);
        goto cleanup;
    }

    /* Build output path: <dumps_dir>/<safeOutputName>.<format> (avoid double suffix). */
    char dot_fmt[20];
    snprintf(dot_fmt, sizeof dot_fmt, ".%s", job->format);
    if (has_ci_ext(job->output_name, dot_fmt)) {
        out_file = snx_format("%s/%s", job->paths.dumps_dir, job->output_name);
        display_name = snx_strdup(job->output_name);
    } else {
        out_file = snx_format("%s/%s.%s", job->paths.dumps_dir, job->output_name, job->format);
        display_name = snx_format("%s.%s", job->output_name, job->format);
    }
    if (!out_file || !display_name) {
        job->json = profile_json_error_logged("oom", "内存不足");
        goto cleanup;
    }
    if (snx_path_exists(out_file)) {
        snprintf(error, sizeof error, "输出文件「%s」已存在，请更换输出名称", display_name);
        job->json = profile_json_error_logged("exists", error);
        goto cleanup;
    }

    uint32_t seq = atomic_fetch_add_explicit(&g_pack_seq, 1u, memory_order_relaxed);
    tmp_dir = snx_format("%s/pack-%ld-%llu-%u", job->paths.cache_dir, (long)getpid(),
                         (unsigned long long)monotonic_ms(), (unsigned)seq);
    if (!tmp_dir) {
        job->json = profile_json_error_logged("oom", "内存不足");
        goto cleanup;
    }
    if (mkdir(tmp_dir, 0700) != 0) {
        snprintf(error, sizeof error, "无法创建临时打包目录：%s", strerror(errno));
        job->json = profile_json_error_logged("ioError", error);
        free(tmp_dir);
        tmp_dir = NULL;
        goto cleanup;
    }

    io_buf = (unsigned char*)malloc(PROFILE_PACK_IO_CHUNK);
    if (!io_buf) {
        job->json = profile_json_error_logged("oom", "内存不足");
        goto cleanup_dir;
    }

    for (size_t i = 0; i < job->count; ++i) {
        char* dst_path = snx_path_join(tmp_dir, job->names[i]);
        if (!dst_path) {
            job->json = profile_json_error_logged("oom", "内存不足");
            goto cleanup_dir;
        }
        bool copied = copy_fd_to_pack_dir(job->fds[i], dst_path, sizes[i], io_buf, error, sizeof error);
        free(dst_path);
        close(job->fds[i]);
        job->fds[i] = -1;
        if (!copied) {
            job->json = profile_json_error_logged("ioError", error);
            goto cleanup_dir;
        }
    }

    bool is_xci = (strcmp(job->format, "dxci") == 0);
    const char* driver_argv[10];
    size_t n = 0;
    driver_argv[n++] = "scarletnx";
    driver_argv[n++] = "--pack";
    driver_argv[n++] = tmp_dir;
    driver_argv[n++] = is_xci ? "--xci" : "--nsp";
    driver_argv[n++] = "--out";
    driver_argv[n++] = out_file;
    driver_argv[n++] = "--data";
    driver_argv[n++] = job->paths.data_dir;
    driver_argv[n] = NULL;

    uint32_t job_id = 0;
    bool added = false;
    int qrc = hf_jobs_enqueue_driver(driver_argv, out_file, out_file, display_name, GUI_JOB_COMPILE, false, &job_id,
                                     &added);
    if (qrc != 0) {
        const char* reason = (qrc == -1) ? "queueFull" : "error";
        const char* msg = (qrc == -1) ? "任务队列已满，请等待现有任务完成后重试" : "无法启动后台打包服务线程";
        job->json = profile_json_error_logged(reason, msg);
        goto cleanup_dir;
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        job->json = snx_strdup("{\"ok\":true,\"jobId\":0,\"message\":\"已加入打包队列，可在「游戏」页进度卡查看\"}");
    } else {
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", true);
        yyjson_mut_obj_add_uint(doc, root, "jobId", job_id);
        yyjson_mut_obj_add_strcpy(doc, root, "message", "已加入打包队列，可在「游戏」页进度卡查看");
        job->json = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
        if (!job->json) {
            job->json =
                snx_strdup("{\"ok\":true,\"jobId\":0,\"message\":\"已加入打包队列，可在「游戏」页进度卡查看\"}");
        }
    }
    /* Enqueue succeeded: track tmp_dir against out_file so hf_cleanup_orphan_temp_files
       preserves it while queued/running and reclaims it once the driver job finishes. */
    register_enqueued_pack_dir(tmp_dir, out_file);
    goto cleanup;

cleanup_dir:
    if (tmp_dir) snx_remove_tree(tmp_dir);
cleanup:
    pack_job_close_fds(job);
    free(io_buf);
    free(sizes);
    free(display_name);
    free(out_file);
    free(tmp_dir);
    atomic_fetch_sub_explicit(&g_active_pack_prep, 1, memory_order_acq_rel);
}

static void pack_nca_complete(napi_env env, napi_status status, void* data) {
    PackNcaJob* job = (PackNcaJob*)data;
    if (!job->closing) {
        char* fallback = NULL;
        const char* out = job->json;
        if (status != napi_ok || !out) {
            fallback = profile_json_error_logged("error", "NCA 打包准备工作线程异常结束");
            out = fallback ? fallback : "{\"ok\":false,\"reason\":\"error\",\"message\":\"NCA 打包准备工作线程异常结束\"}";
        }
        napi_value val = hf_napi_json_string(env, out);
        if (val) napi_resolve_deferred(env, job->deferred, val);
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
    pack_job_free(job);
}

napi_value gui_harmony_pack_nca_files(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value argv[4];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 4) {
        napi_throw_error(env, "EINVAL", "packNcaFiles(fds, names, format, outputName) 需要 4 个参数");
        return NULL;
    }

    bool fds_is_arr = false;
    bool names_is_arr = false;
    if (napi_is_array(env, argv[0], &fds_is_arr) != napi_ok || !fds_is_arr ||
        napi_is_array(env, argv[1], &names_is_arr) != napi_ok || !names_is_arr) {
        napi_throw_error(env, "EINVAL", "fds 与 names 必须为数组");
        return NULL;
    }

    char format[16] = {0};
    char* output_name = NULL;
    if (!hf_napi_get_string(env, argv[2], format, sizeof format) ||
        !hf_napi_get_string_alloc(env, argv[3], &output_name, 255)) {
        free(output_name);
        napi_throw_error(env, "EINVAL", "format 与 outputName 必须为字符串");
        return NULL;
    }

    uint32_t fd_len = 0;
    uint32_t name_len = 0;
    if (napi_get_array_length(env, argv[0], &fd_len) != napi_ok ||
        napi_get_array_length(env, argv[1], &name_len) != napi_ok) {
        free(output_name);
        napi_throw_error(env, "EINVAL", "无法读取 fds/names 数组长度");
        return NULL;
    }

    if (fd_len == 0 || fd_len > PROFILE_PACK_MAX_FILES || fd_len != name_len) {
        free(output_name);
        return profile_resolved_json(
            env, profile_json_error_logged("invalidArgs", "文件数量需为 1~64 个，且 fds 与 names 长度必须一致"));
    }
    if (strcmp(format, "dxci") != 0 && strcmp(format, "dnsp") != 0) {
        free(output_name);
        return profile_resolved_json(
            env, profile_json_error_logged("invalidFormat", "输出格式仅支持 \"dxci\" 或 \"dnsp\""));
    }
    if (!hf_safe_leaf_name(output_name)) {
        free(output_name);
        return profile_resolved_json(
            env, profile_json_error_logged("invalidName", "输出文件名不合法，不能包含路径分隔符或特殊名称"));
    }

    PackNcaJob* job = (PackNcaJob*)calloc(1, sizeof *job);
    if (!job) {
        free(output_name);
        return profile_resolved_json(env, profile_json_error_logged("oom", "内存不足"));
    }
    job->output_name = output_name;
    snprintf(job->format, sizeof job->format, "%s", format);
    job->count = fd_len;

    if (!hf_clone_paths(&job->paths)) {
        pack_job_free(job);
        return profile_resolved_json(
            env, profile_json_error_logged("notReady", "前端尚未初始化，请先调用 frontendInit()"));
    }

    job->fds = (int*)malloc(sizeof(int) * job->count);
    job->names = (char**)calloc(job->count, sizeof(char*));
    if (!job->fds || !job->names) {
        pack_job_free(job);
        return profile_resolved_json(env, profile_json_error_logged("oom", "内存不足"));
    }
    for (size_t i = 0; i < job->count; ++i) job->fds[i] = -1;

    /* Validate elements and immediately dup every fd on the JS thread before returning. */
    for (uint32_t i = 0; i < fd_len; ++i) {
        napi_value fd_val = NULL;
        napi_value name_val = NULL;
        int raw_fd = -1;
        if (napi_get_element(env, argv[0], i, &fd_val) != napi_ok || !hf_napi_get_int(env, fd_val, &raw_fd)) {
            pack_job_free(job);
            napi_throw_error(env, "EINVAL", "fds 数组元素必须为整数");
            return NULL;
        }
        if (napi_get_element(env, argv[1], i, &name_val) != napi_ok ||
            !hf_napi_get_string_alloc(env, name_val, &job->names[i], 255)) {
            pack_job_free(job);
            napi_throw_error(env, "EINVAL", "names 数组元素必须为字符串");
            return NULL;
        }
        if (raw_fd < 0) {
            pack_job_free(job);
            return profile_resolved_json(env, profile_json_error_logged("invalidFd", "存在无效的文件描述符"));
        }
        int dup_fd = fcntl(raw_fd, F_DUPFD_CLOEXEC, 3);
        if (dup_fd < 0) {
            char msg[192];
            snprintf(msg, sizeof msg, "复制文件描述符失败：%s", strerror(errno));
            pack_job_free(job);
            return profile_resolved_json(env, profile_json_error_logged("ioError", msg));
        }
        job->fds[i] = dup_fd;
    }

    napi_value promise = NULL;
    if (napi_create_promise(env, &job->deferred, &promise) != napi_ok) {
        pack_job_free(job);
        return NULL;
    }

    napi_value work_name = NULL;
    napi_status st = napi_create_string_utf8(env, "ZheNSPackNcaFiles", NAPI_AUTO_LENGTH, &work_name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, work_name, pack_nca_execute, pack_nca_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, pack_nca_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        char* err = profile_json_error_logged("error", "无法调度 NCA 打包任务");
        const char* out = err ? err : "{\"ok\":false,\"reason\":\"error\",\"message\":\"无法调度 NCA 打包任务\"}";
        napi_value val = hf_napi_json_string(env, out);
        if (val) napi_resolve_deferred(env, job->deferred, val);
        free(err);
        pack_job_free(job);
    }
    return promise;
}
