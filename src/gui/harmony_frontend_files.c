/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Generic file import & export NAPI bridge (§2.5): importFile / exportFile via dup'd fds. */
#define _GNU_SOURCE
#include "harmony_frontend.h"
#include "harmony_frontend_internal.h"
#include "harmony_import.h"
#include "harmony_launch.h"
#include "common/utilities/common.h"
#include "common/utilities/game_ini.h"
#include "common/utilities/users.h"
#include "gui/clean.h"
#include "gui/launcher_core.h"
#include "gui/model.h"
#include "gui/saves.h"
#include "gui/settings.h"
#include "nx/runtime/driver/hactool/snx_hac.h"
#if defined(__OHOS__)
#include "nx/runtime/main.h"
#endif
#include <miniz.h>
#include <yyjson.h>
#include <ctype.h>
#include <dirent.h>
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
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <time.h>
#include <unistd.h>

#define FILES_IO_CHUNK            (4u * 1024u * 1024u)
#define FILES_KEYS_MAX            (16ull * 1024ull * 1024ull)
#define FILES_CHEAT_MAX           (4ull * 1024ull * 1024ull)
#define FILES_AVATAR_MAX          (128ull * 1024ull)
#define FILES_MOD_ZIP_MAX         (256ull * 1024ull * 1024ull)
#define FILES_SAVE_ZIP_MAX        (512ull * 1024ull * 1024ull)
#define FILES_BACKUP_ZIP_MAX      (512ull * 1024ull * 1024ull)
#define FILES_BACKUP_MAX_ENT      8192u
#define FILES_FIRMWARE_ZIP_MAX    (1024ull * 1024ull * 1024ull)
#define FILES_FIRMWARE_UNCOMP_MAX (1536ull * 1024ull * 1024ull)
#define FILES_FIRMWARE_MAX_ENT    2048u

bool hf_profile_is_pack_dir_busy(const char* pack_dir_path);

static _Atomic uint32_t g_tmp_seq = 1;
static _Atomic int g_active_file_ops = 0;

static void make_temp_path(const char* dir, const char* prefix, const char* suffix, char* out, size_t out_size) {
    struct timespec now = {0};
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint32_t seq = atomic_fetch_add_explicit(&g_tmp_seq, 1u, memory_order_relaxed);
    snprintf(out, out_size, "%s/%s-%ld-%lld-%u%s", dir, prefix, (long)getpid(), (long long)now.tv_sec,
             (unsigned)seq, suffix ? suffix : "");
}

static bool write_all_fd(int fd, const void* data, size_t size, char* error, size_t error_size) {
    const unsigned char* p = (const unsigned char*)data;
    size_t done = 0;
    while (done < size) {
        ssize_t n = write(fd, p + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(error, error_size, "写入文件失败：%s", strerror(errno));
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static bool write_file_atomic(const char* dst_path, const void* data, size_t size, char* error, size_t error_size) {
    char* parent = snx_dirname(dst_path);
    if (!parent || snx_mkdirs(parent)) {
        snprintf(error, error_size, "无法创建目标目录：%s", strerror(errno));
        free(parent);
        return false;
    }
    char tmp_path[SNX_PATH_SIZE];
    make_temp_path(parent, ".snx-atomic", ".tmp", tmp_path, sizeof tmp_path);
    free(parent);

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        snprintf(error, error_size, "无法创建临时文件：%s", strerror(errno));
        return false;
    }
    bool ok = write_all_fd(fd, data, size, error, error_size);
    if (ok && fsync(fd) != 0) {
        snprintf(error, error_size, "同步写入文件失败：%s", strerror(errno));
        ok = false;
    }
    if (close(fd) != 0 && ok) {
        snprintf(error, error_size, "关闭临时文件失败：%s", strerror(errno));
        ok = false;
    }
    if (!ok) {
        unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, dst_path) != 0) {
        snprintf(error, error_size, "替换目标文件失败：%s", strerror(errno));
        unlink(tmp_path);
        return false;
    }
    return true;
}

static bool read_fd_all(int fd, int64_t expected_size, uint64_t min_bytes, uint64_t max_bytes,
                        unsigned char** out_buf, size_t* out_size, char* error, size_t error_size) {
    *out_buf = NULL;
    *out_size = 0;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        snprintf(error, error_size, "无法读取所选文件信息：%s", strerror(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        snprintf(error, error_size, "所选对象不是常规可读文件");
        return false;
    }
    uint64_t total = (uint64_t)st.st_size;
    if (expected_size >= 0 && (uint64_t)expected_size != total) {
        snprintf(error, error_size, "文件大小与预期不符");
        return false;
    }
    if (total < min_bytes || total > max_bytes) {
        snprintf(error, error_size, "文件大小（%llu 字节）超出允许范围（%llu..%llu 字节）",
                 (unsigned long long)total, (unsigned long long)min_bytes, (unsigned long long)max_bytes);
        return false;
    }
    unsigned char* buf = (unsigned char*)malloc((size_t)total + 1u);
    if (!buf) {
        snprintf(error, error_size, "内存不足");
        return false;
    }
    size_t have = 0;
    while (have < (size_t)total) {
        ssize_t n = pread(fd, buf + have, (size_t)total - have, (off_t)have);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(error, error_size, "读取所选文件失败：%s", strerror(errno));
            free(buf);
            return false;
        }
        if (n == 0) {
            snprintf(error, error_size, "读取文件提前结束");
            free(buf);
            return false;
        }
        have += (size_t)n;
    }
    buf[total] = 0;
    *out_buf = buf;
    *out_size = (size_t)total;
    return true;
}

static bool copy_fd_to_file_progress(int src_fd, int64_t expected_size, uint64_t max_bytes, const char* dst_path,
                                     const char* progress_kind, const char* progress_name,
                                     int pct_start, int pct_span,
                                     uint64_t* out_bytes, char* error, size_t error_size) {
    if (out_bytes) *out_bytes = 0;
    struct stat st;
    if (fstat(src_fd, &st) != 0) {
        snprintf(error, error_size, "无法检查源文件：%s", strerror(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        snprintf(error, error_size, "所选对象不是常规文件");
        return false;
    }
    uint64_t total = (uint64_t)st.st_size;
    if (expected_size >= 0 && (uint64_t)expected_size != total) {
        snprintf(error, error_size, "文件大小在导入前发生变化");
        return false;
    }
    if (total == 0) {
        snprintf(error, error_size, "所选文件为空");
        return false;
    }
    if (max_bytes > 0 && total > max_bytes) {
        snprintf(error, error_size, "文件体积超出安全上限（%llu MiB）",
                 (unsigned long long)(max_bytes / (1024ull * 1024ull)));
        return false;
    }

    int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        snprintf(error, error_size, "无法创建临时导入文件：%s", strerror(errno));
        return false;
    }

    if (progress_kind && *progress_kind) {
        hf_jobs_emit_import_progress(progress_kind, progress_name ? progress_name : "", "正在读取文件",
                                     0, total, pct_start, false);
    }

    unsigned char* buf = NULL;
    uint64_t copied = 0;
    bool ok = true;
#if defined(__linux__) && defined(SYS_copy_file_range)
    bool can_cfr = true;
#endif
    while (copied < total) {
        size_t chunk = (total - copied) < FILES_IO_CHUNK ? (size_t)(total - copied) : FILES_IO_CHUNK;
#if defined(__linux__) && defined(SYS_copy_file_range)
        if (can_cfr) {
            off_t in_off = (off_t)copied;
            off_t out_off = (off_t)copied;
            ssize_t cfr = (ssize_t)syscall(SYS_copy_file_range, src_fd, &in_off, out_fd, &out_off, chunk, 0u);
            if (cfr < 0 && errno == EINTR) continue;
            if (cfr > 0) {
                copied += (uint64_t)cfr;
                if (progress_kind && *progress_kind) {
                    int pct = pct_start + (int)((copied * (uint64_t)pct_span) / total);
                    hf_jobs_emit_import_progress(progress_kind, progress_name ? progress_name : "", "正在读取文件",
                                                 copied, total, pct, false);
                }
                continue;
            }
            if (cfr < 0 && (errno == ENOSPC || errno == EDQUOT)) {
                snprintf(error, error_size, "写入临时文件失败（存储空间不足）：%s", strerror(errno));
                ok = false;
                break;
            }
            can_cfr = false;
        }
#endif
        if (!buf) {
            buf = (unsigned char*)malloc(FILES_IO_CHUNK);
            if (!buf) {
                snprintf(error, error_size, "内存不足");
                ok = false;
                break;
            }
        }
        ssize_t n = pread(src_fd, buf, chunk, (off_t)copied);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(error, error_size, "读取源文件失败：%s", strerror(errno));
            ok = false;
            break;
        }
        if (n == 0) {
            snprintf(error, error_size, "源文件在复制期间被截断");
            ok = false;
            break;
        }
        if (lseek(out_fd, (off_t)copied, SEEK_SET) < 0 ||
            !write_all_fd(out_fd, buf, (size_t)n, error, error_size)) {
            if (!error[0]) snprintf(error, error_size, "写入临时文件失败：%s", strerror(errno));
            ok = false;
            break;
        }
        copied += (uint64_t)n;
        if (progress_kind && *progress_kind) {
            int pct = pct_start + (int)((copied * (uint64_t)pct_span) / total);
            hf_jobs_emit_import_progress(progress_kind, progress_name ? progress_name : "", "正在读取文件",
                                         copied, total, pct, false);
        }
    }
    free(buf);
    if (close(out_fd) != 0 && ok) {
        snprintf(error, error_size, "关闭临时文件失败：%s", strerror(errno));
        ok = false;
    }
    if (!ok) {
        unlink(dst_path);
        return false;
    }
    if (out_bytes) *out_bytes = copied;
    return true;
}

static bool copy_fd_to_file(int src_fd, int64_t expected_size, uint64_t max_bytes, const char* dst_path,
                            const char* progress_kind, const char* progress_name,
                            uint64_t* out_bytes, char* error, size_t error_size) {
    return copy_fd_to_file_progress(src_fd, expected_size, max_bytes, dst_path, progress_kind, progress_name,
                                    0, 85, out_bytes, error, error_size);
}

static bool copy_file_to_fd(const char* src_path, int dst_fd, uint64_t* out_bytes, char* error, size_t error_size) {
    if (out_bytes) *out_bytes = 0;
    if (dst_fd < 0) {
        snprintf(error, error_size, "无效的导出目标文件描述符");
        return false;
    }
    int in_fd = open(src_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in_fd < 0) {
        snprintf(error, error_size, "无法读取导出的临时文件：%s", strerror(errno));
        return false;
    }
    if (lseek(dst_fd, 0, SEEK_SET) < 0 || ftruncate(dst_fd, 0) != 0) {
        snprintf(error, error_size, "重置导出目标文件失败：%s", strerror(errno));
        close(in_fd);
        return false;
    }
    unsigned char* buf = (unsigned char*)malloc(FILES_IO_CHUNK);
    if (!buf) {
        close(in_fd);
        snprintf(error, error_size, "内存不足");
        return false;
    }
    uint64_t total = 0;
    bool ok = true;
    for (;;) {
        ssize_t n = read(in_fd, buf, FILES_IO_CHUNK);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            snprintf(error, error_size, "读取临时导出文件失败：%s", strerror(errno));
            ok = false;
            break;
        }
        if (n == 0) break;
        if (!write_all_fd(dst_fd, buf, (size_t)n, error, error_size)) {
            ok = false;
            break;
        }
        total += (uint64_t)n;
    }
    free(buf);
    close(in_fd);
    if (ok && ftruncate(dst_fd, (off_t)total) != 0) {
        snprintf(error, error_size, "截断导出目标文件大小失败：%s", strerror(errno));
        ok = false;
    }
    if (ok && fsync(dst_fd) != 0) {
        snprintf(error, error_size, "同步导出目标文件失败：%s", strerror(errno));
        ok = false;
    }
    if (ok && out_bytes) *out_bytes = total;
    return ok;
}

static void sanitize_stem(const char* name, bool strip_ext, char* out, size_t out_size) {
    if (!out || !out_size) return;
    out[0] = 0;
    if (!name) name = "";
    const char* leaf = snx_path_leaf(name);
    size_t len = strlen(leaf);
    if (strip_ext) {
        const char* dot = strrchr(leaf, '.');
        if (dot && dot > leaf) len = (size_t)(dot - leaf);
    }
    size_t j = 0;
    for (size_t i = 0; i < len && j + 1 < out_size; ++i) {
        unsigned char c = (unsigned char)leaf[i];
        if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            out[j++] = '_';
        else
            out[j++] = (char)c;
    }
    while (j > 0 && (out[j - 1] == ' ' || out[j - 1] == '.')) --j;
    out[j] = 0;
    if (!out[0] || !strcmp(out, ".") || !strcmp(out, "..")) snprintf(out, out_size, "item");
}

static bool current_user_uid(const FrontendPaths* paths, char uid_out[33], char* error, size_t error_size) {
    char setting_uid[64] = {0};
    char why[256] = {0};
    pthread_mutex_lock(hf_lock());
    GuiSettings* settings = hf_settings_locked();
    if (settings) {
        const char* v = gui_settings_value(settings, "user_uid");
        if (v && *v) snprintf(setting_uid, sizeof setting_uid, "%s", v);
    }
    int rc = snx_users_choose(paths->users_dir, setting_uid, NULL, NULL, why, sizeof why);
    if (rc != 0) rc = snx_users_load(paths->users_dir, 1, why, sizeof why);
    const SnxUser* sel = (rc == 0) ? snx_users_selected() : NULL;
    if (sel) snx_users_uid_text(sel->uid, uid_out);
    pthread_mutex_unlock(hf_lock());
    if (!sel) {
        snprintf(error, error_size, "无法读取当前用户档案：%s", why[0] ? why : "未知错误");
        return false;
    }
    return true;
}

static bool dir_has_any_entry(const char* path) {
    if (!path || !snx_is_dir(path)) return false;
    DIR* d = opendir(path);
    if (!d) return false;
    bool has = false;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        has = true;
        break;
    }
    closedir(d);
    return has;
}

/* ---- miniz FILE* callbacks (MINIZ_NO_STDIO compatible) ---- */

static size_t mz_file_read_cb(void* opaque, mz_uint64 file_ofs, void* buf, size_t n) {
    FILE* f = (FILE*)opaque;
    if (fseeko(f, (off_t)file_ofs, SEEK_SET) != 0) return 0;
    return fread(buf, 1, n, f);
}

static size_t mz_file_write_cb(void* opaque, mz_uint64 file_ofs, const void* buf, size_t n) {
    FILE* f = (FILE*)opaque;
    if (fseeko(f, (off_t)file_ofs, SEEK_SET) != 0) return 0;
    return fwrite(buf, 1, n, f);
}

static bool backup_add_file(mz_zip_archive* zip, const char* archive_name, const char* fs_path,
                            size_t* out_files, char* error, size_t error_size) {
    struct stat st;
    if (lstat(fs_path, &st) != 0 || !S_ISREG(st.st_mode)) return true;
    size_t fsize = 0;
    unsigned char* data = snx_read_file(fs_path, &fsize);
    if (!data && fsize > 0) {
        snprintf(error, error_size, "读取备份文件失败：%s", fs_path);
        return false;
    }
    mz_bool ok = mz_zip_writer_add_mem(zip, archive_name, data ? (const void*)data : (const void*)"", fsize,
                                       MZ_DEFAULT_COMPRESSION);
    free(data);
    if (!ok) {
        snprintf(error, error_size, "写入备份压缩包失败（%s）：%s", archive_name,
                 mz_zip_get_error_string(mz_zip_get_last_error(zip)));
        return false;
    }
    if (out_files) ++(*out_files);
    return true;
}

static bool backup_add_tree_recursive(mz_zip_archive* zip, const char* fs_dir, const char* zip_prefix,
                                      int depth, size_t* out_files, char* error, size_t error_size) {
    if (depth > 32) return true;
    DIR* d = opendir(fs_dir);
    if (!d) return true;
    struct dirent* e;
    bool ok = true;
    while (ok && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (e->d_name[0] == '.') continue;
        char* child_fs = snx_path_join(fs_dir, e->d_name);
        char* child_zip = snx_format("%s/%s", zip_prefix, e->d_name);
        if (!child_fs || !child_zip) {
            free(child_fs);
            free(child_zip);
            snprintf(error, error_size, "内存不足");
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(child_fs, &st) == 0) {
            if (S_ISREG(st.st_mode)) {
                ok = backup_add_file(zip, child_zip, child_fs, out_files, error, error_size);
            } else if (S_ISDIR(st.st_mode)) {
                ok = backup_add_tree_recursive(zip, child_fs, child_zip, depth + 1, out_files, error, error_size);
            }
        }
        free(child_fs);
        free(child_zip);
    }
    closedir(d);
    return ok;
}

static bool backup_member_path_safe(const char* name) {
    if (!name || !*name) return false;
    if (name[0] == '/' || name[0] == '\\') return false;
    if (strlen(name) >= 2 && name[1] == ':') return false;
    for (const unsigned char* p = (const unsigned char*)name; *p; ++p) {
        if (*p < 32 || *p == 127 || *p == '\\') return false;
    }
    const char* seg = name;
    while (*seg) {
        const char* slash = strchr(seg, '/');
        size_t slen = slash ? (size_t)(slash - seg) : strlen(seg);
        if (slen == 0 && slash) return false;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') return false;
        if (slen == 1 && seg[0] == '.') return false;
        if (!slash) break;
        seg = slash + 1;
    }
    return true;
}

static bool backup_zip_entry_is_special(const mz_zip_archive_file_stat* st) {
    uint32_t host = (st->m_version_made_by >> 8) & 0xFFu;
    if (host == 3u || host == 19u) {
        uint32_t mode = (st->m_external_attr >> 16) & 0xF000u;
        if (mode != 0 && mode != 0x8000u && mode != 0x4000u) return true;
    }
    return false;
}

/* ---- importFile implementations ---- */

typedef struct {
    const char* kind;
    const char* file_name;
} ImportProgressCtx;

static void on_game_copy_progress(uint64_t copied, uint64_t total, void* user_data) {
    const ImportProgressCtx* ctx = (const ImportProgressCtx*)user_data;
    int pct = total > 0 ? (int)((copied * 100ull) / total) : 0;
    if (pct > 100) pct = 100;
    hf_jobs_emit_import_progress(ctx ? ctx->kind : "game", ctx ? ctx->file_name : "",
                                 "正在流式导入游戏镜像", copied, total, pct, false);
}

static char* do_import_game(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size) {
    char out_path[SNX_PATH_SIZE] = {0};
    char err[512] = {0};
    ImportProgressCtx pctx = {.kind = "game", .file_name = name};
    int rc = gui_harmony_import_fd_progress(paths->data_dir, fd, name, expected_size, "game", NULL, NULL,
                                            on_game_copy_progress, &pctx,
                                            out_path, sizeof out_path, err, sizeof err);
    hf_jobs_emit_import_progress("game", name, rc == 0 ? "导入完成" : "导入中止", 0, 0, rc == 0 ? 100 : -1, true);
    if (rc != 0) {
        return hf_json_error("importFailed", err[0] ? err : "导入游戏失败");
    }
    hf_jobs_emit_library_changed("import");
    const char* leaf = snx_path_leaf(out_path);
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", out_path);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", leaf);
    char msg[512];
    snprintf(msg, sizeof msg, "已导入游戏：%s", leaf);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static bool is_exact_hex_len(const char* s, size_t expected_len) {
    if (!s || strlen(s) != expected_len) return false;
    for (size_t i = 0; i < expected_len; ++i) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static bool is_core_prod_key_name(const char* key) {
    if (!key) return false;
    return !strncmp(key, "master_key_", 11) || !strcmp(key, "header_key") ||
           !strcmp(key, "aes_kek_generation_source") || !strcmp(key, "aes_key_generation_source") ||
           !strncmp(key, "key_area_key_application_", 25) || !strncmp(key, "titlekek_", 9) ||
           !strncmp(key, "master_kek_", 11) || !strncmp(key, "package2_key_", 13);
}

static bool classify_switch_keys_text(const char* text, size_t size, size_t* out_prod_keys,
                                      bool* out_has_core_prod, size_t* out_title_keys) {
    *out_prod_keys = 0;
    *out_has_core_prod = false;
    *out_title_keys = 0;
    if (!text || size == 0 || memchr(text, 0, size) != NULL) return false;

    SnxHac* hac = snx_hac_new();
    size_t pos = 0;
    if (size >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        pos = 3;
    }
    while (pos < size) {
        size_t line_start = pos;
        while (pos < size && text[pos] != '\n') ++pos;
        size_t line_end = pos;
        if (pos < size) ++pos;

        /* Strip comments starting with # or ; */
        for (size_t c = line_start; c < line_end; ++c) {
            if (text[c] == '#' || text[c] == ';') {
                line_end = c;
                break;
            }
        }
        while (line_start < line_end && isspace((unsigned char)text[line_start])) ++line_start;
        while (line_end > line_start && isspace((unsigned char)text[line_end - 1])) --line_end;
        if (line_start >= line_end) continue;

        const char* eq_ptr = (const char*)memchr(text + line_start, '=', line_end - line_start);
        if (!eq_ptr) continue;
        size_t eq = (size_t)(eq_ptr - text);

        size_t ks = line_start, ke = eq;
        while (ke > ks && isspace((unsigned char)text[ke - 1])) --ke;
        size_t vs = eq + 1, ve = line_end;
        while (vs < ve && isspace((unsigned char)text[vs])) ++vs;
        if (ks >= ke || vs >= ve) continue;

        size_t klen = ke - ks, vlen = ve - vs;
        if (klen >= 96 || vlen >= 512) continue;

        char kbuf[96], vbuf[512];
        for (size_t i = 0; i < klen; ++i) kbuf[i] = (char)tolower((unsigned char)text[ks + i]);
        kbuf[klen] = '\0';
        memcpy(vbuf, text + vs, vlen);
        vbuf[vlen] = '\0';

        if (is_exact_hex_len(kbuf, 32) && is_exact_hex_len(vbuf, 32)) {
            ++(*out_title_keys);
            continue;
        }
        bool recognized = hac ? (snx_hac_set_key(hac, kbuf, vbuf) != 0)
                              : (is_core_prod_key_name(kbuf) && (is_exact_hex_len(vbuf, 32) || is_exact_hex_len(vbuf, 64)));
        if (recognized) {
            ++(*out_prod_keys);
            if (is_core_prod_key_name(kbuf)) *out_has_core_prod = true;
        }
    }
    if (hac) snx_hac_free(hac);
    return true;
}

static char* do_import_prod_keys(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size) {
    if (!snx_ends_with_nocase(name, ".keys") && !snx_ends_with_nocase(name, ".txt")) {
        return hf_json_error("invalidFile", "请选择 .keys 或 .txt 格式的 Switch 主机密钥文件（prod.keys）");
    }
    unsigned char* buf = NULL;
    size_t size = 0;
    char err[512] = {0};
    if (!read_fd_all(fd, expected_size, 1, FILES_KEYS_MAX, &buf, &size, err, sizeof err)) {
        return hf_json_error("invalidFile", err);
    }
    size_t prod_count = 0, title_count = 0;
    bool has_core_prod = false;
    if (!classify_switch_keys_text((const char*)buf, size, &prod_count, &has_core_prod, &title_count)) {
        free(buf);
        return hf_json_error("invalidKeys", "所选文件包含二进制空字节或无法解析，不是有效的文本密钥文件");
    }
    if (!has_core_prod || prod_count == 0) {
        free(buf);
        if (title_count > 0) {
            return hf_json_error("wrongKeyKind",
                                 "检测到所选文件为 title.keys（32 位十六进制游戏产权密钥），而非主机系统密钥 prod.keys，已拒绝覆盖！请改用下方的「导入 title.keys」入口。");
        }
        return hf_json_error("invalidKeys",
                             "所选文件未包含有效的 Switch 主机密钥特征（需包含 master_key_00 或 header_key 等键），已拒绝覆盖。");
    }
    if (title_count > prod_count) {
        free(buf);
        return hf_json_error("wrongKeyKind",
                             "检测到所选文件混入大量 title.keys 条目，为防止污染 prod.keys 已拒绝覆盖，请将 prod.keys 与 title.keys 分别导入。");
    }
    if (!gui_keys_text((const char*)buf, size)) {
        free(buf);
        return hf_json_error("invalidKeys", "所选文件内容未通过 Switch 主机密钥（prod.keys）格式校验");
    }
    bool ok = write_file_atomic(paths->keys_path, buf, size, err, sizeof err);
    free(buf);
    if (!ok) return hf_json_error("ioError", err);

    hf_jobs_emit_library_changed("import");
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", paths->keys_path);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", snx_path_leaf(paths->keys_path));
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)prod_count);
    char msg[256];
    snprintf(msg, sizeof msg, "已安装主机系统密钥 prod.keys（共校验 %zu 项密钥）", prod_count);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_import_title_keys(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size) {
    if (!paths->title_keys_path || !*paths->title_keys_path) {
        return hf_json_error("notInitialized", "密钥存储目录尚未初始化");
    }
    if (!snx_ends_with_nocase(name, ".keys") && !snx_ends_with_nocase(name, ".txt")) {
        return hf_json_error("invalidFile", "请选择 .keys 或 .txt 格式的游戏产权密钥文件（title.keys）");
    }
    unsigned char* buf = NULL;
    size_t size = 0;
    char err[512] = {0};
    if (!read_fd_all(fd, expected_size, 1, FILES_KEYS_MAX, &buf, &size, err, sizeof err)) {
        return hf_json_error("invalidFile", err);
    }
    size_t prod_count = 0, title_count = 0;
    bool has_core_prod = false;
    if (!classify_switch_keys_text((const char*)buf, size, &prod_count, &has_core_prod, &title_count)) {
        free(buf);
        return hf_json_error("invalidKeys", "所选文件包含二进制空字节或无法解析，不是有效的文本密钥文件");
    }
    if (has_core_prod || prod_count > 0) {
        free(buf);
        return hf_json_error("wrongKeyKind",
                             "检测到所选文件为 prod.keys（主机系统密钥），而非 title.keys（32 位十六进制游戏产权密钥），已拒绝导入！请改用上方的「导入 prod.keys」入口。");
    }
    if (title_count == 0) {
        free(buf);
        return hf_json_error("invalidKeys",
                             "所选文件未包含有效的 title.keys 条目（每行格式应为 32 位十六进制 Rights ID = 32 位十六进制密钥）。");
    }
    bool ok = write_file_atomic(paths->title_keys_path, buf, size, err, sizeof err);
    free(buf);
    if (!ok) return hf_json_error("ioError", err);

    hf_jobs_emit_library_changed("import");
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", paths->title_keys_path);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", snx_path_leaf(paths->title_keys_path));
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)title_count);
    char msg[256];
    snprintf(msg, sizeof msg, "已安装游戏产权密钥 title.keys（共识别 %zu 条密钥）", title_count);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

typedef struct {
    int fd;
    bool ok;
    uint64_t written;
    uint64_t base_bytes;
    uint64_t total_bytes;
    const char* zip_name;
    char error[256];
} FirmwareStreamWriteCtx;

static size_t firmware_stream_write_cb(void* opaque, mz_uint64 file_ofs, const void* pBuf, size_t n) {
    (void)file_ofs;
    FirmwareStreamWriteCtx* ctx = (FirmwareStreamWriteCtx*)opaque;
    if (!ctx || !ctx->ok) return 0;
    if (!write_all_fd(ctx->fd, pBuf, n, ctx->error, sizeof ctx->error)) {
        ctx->ok = false;
        return 0;
    }
    ctx->written += (uint64_t)n;
    if (ctx->total_bytes > 0) {
        uint64_t done_bytes = ctx->base_bytes + ctx->written;
        int pct = 45 + (int)((done_bytes * 53ull) / ctx->total_bytes);
        if (pct > 99) pct = 99;
        hf_jobs_emit_import_progress("firmware", ctx->zip_name ? ctx->zip_name : "firmware.zip",
                                     "正在流式解压系统固件 .nca 归档", done_bytes, ctx->total_bytes, pct, false);
    }
    return n;
}

/* Resolve an entry inside a Switch firmware .zip to its canonical <id>.nca or <id>.cnmt.nca leaf name.
   Supports flat .nca entries, nested folder/xxx.nca, and Daybreak/FAT32 xxx.nca/00 entries. */
static bool resolve_firmware_nca_leaf(const char* entry_name, char* out_leaf, size_t out_size) {
    if (!out_leaf || out_size == 0) return false;
    out_leaf[0] = '\0';
    if (!backup_member_path_safe(entry_name)) return false;
    const char* leaf = snx_path_leaf(entry_name);
    if (snx_ends_with_nocase(leaf, ".nca")) {
        if (!hf_safe_leaf_name(leaf) || strlen(leaf) >= out_size) return false;
        snprintf(out_leaf, out_size, "%s", leaf);
        return true;
    }
    if (!strcmp(leaf, "00") && leaf > entry_name + 1 && leaf[-1] == '/') {
        const char* parent_end = leaf - 1;
        const char* parent_start = parent_end;
        while (parent_start > entry_name && parent_start[-1] != '/') --parent_start;
        size_t plen = (size_t)(parent_end - parent_start);
        if (plen > 4 && plen < out_size) {
            char candidate[256];
            if (plen < sizeof candidate) {
                memcpy(candidate, parent_start, plen);
                candidate[plen] = '\0';
                if (snx_ends_with_nocase(candidate, ".nca") && hf_safe_leaf_name(candidate)) {
                    snprintf(out_leaf, out_size, "%s", candidate);
                    return true;
                }
            }
        }
    }
    return false;
}

static void remove_staging_dir_flat(const char* dir_path) {
    if (!dir_path || !snx_is_dir(dir_path)) return;
    DIR* d = opendir(dir_path);
    if (d) {
        struct dirent* e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char* child = snx_path_join(dir_path, e->d_name);
            if (child) {
                struct stat st;
                if (lstat(child, &st) == 0 && !S_ISDIR(st.st_mode)) unlink(child);
                free(child);
            }
        }
        closedir(d);
    }
    rmdir(dir_path);
}

static void fsync_dir_best_effort(const char* dir_path) {
    if (!dir_path || !*dir_path) return;
    int dfd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
}

static char* do_import_firmware(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size) {
    if (!paths->firmware_dir || !*paths->firmware_dir) {
        return hf_json_error("notInitialized", "固件存储目录尚未初始化");
    }
    if (!snx_ends_with_nocase(name, ".zip")) {
        return hf_json_error("invalidFile", "系统固件导入仅支持 .zip 格式压缩包");
    }
    bool game_busy = (gui_harmony_played(NULL) != NULL);
#if defined(__OHOS__)
    if (snx_ohos_runtime_is_running()) game_busy = true;
#endif
    if (game_busy || hf_jobs_has_running(NULL, NULL, 0)) {
        hf_jobs_emit_import_progress("firmware", name, "导入失败", 0, 0, -1, true);
        return hf_json_error("busy", game_busy
                                         ? "游戏正在运行中，请先退出游戏后再导入系统固件"
                                         : "后台编译或打包任务正在运行中，请等待任务完成后再导入系统固件");
    }
    if (snx_mkdirs(paths->cache_dir) || snx_mkdirs(paths->firmware_dir)) {
        return hf_json_error("ioError", "无法创建系统固件目录");
    }

    char tmp_zip[SNX_PATH_SIZE];
    make_temp_path(paths->cache_dir, ".import-firmware", ".zip", tmp_zip, sizeof tmp_zip);
    char err[512] = {0};
    if (!copy_fd_to_file_progress(fd, expected_size, FILES_FIRMWARE_ZIP_MAX, tmp_zip, "firmware", name,
                                  0, 45, NULL, err, sizeof err)) {
        hf_jobs_emit_import_progress("firmware", name, "导入失败", 0, 0, -1, true);
        return hf_json_error("ioError", err);
    }

    FILE* f = snx_fopen(tmp_zip, "rb");
    if (!f) {
        unlink(tmp_zip);
        hf_jobs_emit_import_progress("firmware", name, "导入失败", 0, 0, -1, true);
        return hf_json_error("ioError", "无法打开固件压缩包");
    }
    uint64_t zip_size = snx_file_size(tmp_zip);
    mz_zip_archive* zip = (mz_zip_archive*)calloc(1, sizeof *zip);
    if (!zip) {
        fclose(f);
        unlink(tmp_zip);
        hf_jobs_emit_import_progress("firmware", name, "导入失败", 0, 0, -1, true);
        return hf_json_error("error", "内存不足");
    }
    zip->m_pRead = mz_file_read_cb;
    zip->m_pIO_opaque = f;
    if (!mz_zip_reader_init(zip, (mz_uint64)zip_size, 0)) {
        snprintf(err, sizeof err, "固件压缩包格式无效：%s", mz_zip_get_error_string(mz_zip_get_last_error(zip)));
        free(zip);
        fclose(f);
        unlink(tmp_zip);
        hf_jobs_emit_import_progress("firmware", name, "导入失败", 0, 0, -1, true);
        return hf_json_error("invalidZip", err);
    }

    char* sys_parent = snx_dirname(paths->firmware_dir);
    char staging_dir[SNX_PATH_SIZE] = {0};
    size_t nca_candidates = 0;
    uint64_t total_nca_bytes = 0;

    mz_uint num = mz_zip_reader_get_num_files(zip);
    if (num == 0 || num > FILES_FIRMWARE_MAX_ENT) {
        snprintf(err, sizeof err, num == 0 ? "所选固件压缩包为空" : "固件压缩包文件数超出安全上限");
        goto fail_fw;
    }

    for (mz_uint i = 0; i < num; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(zip, i, &st)) {
            snprintf(err, sizeof err, "无法读取固件压缩包条目 #%u", (unsigned)i);
            goto fail_fw;
        }
        if (st.m_is_encrypted || backup_zip_entry_is_special(&st) || !backup_member_path_safe(st.m_filename)) {
            snprintf(err, sizeof err, "固件压缩包包含不安全或加密的路径条目：%.160s", st.m_filename);
            goto fail_fw;
        }
        if (st.m_is_directory) continue;
        char leaf_nca[256];
        if (!resolve_firmware_nca_leaf(st.m_filename, leaf_nca, sizeof leaf_nca)) continue;
        if (st.m_uncomp_size == 0) continue;
        if (st.m_uncomp_size > FILES_FIRMWARE_UNCOMP_MAX ||
            total_nca_bytes > FILES_FIRMWARE_UNCOMP_MAX - st.m_uncomp_size) {
            snprintf(err, sizeof err, "固件压缩包解压总大小超出安全上限");
            goto fail_fw;
        }
        total_nca_bytes += st.m_uncomp_size;
        ++nca_candidates;
    }

    if (nca_candidates == 0) {
        snprintf(err, sizeof err, "所选压缩包中未找到任何有效的系统固件 .nca 文件");
        goto fail_fw;
    }

    if (!sys_parent || snx_mkdirs(sys_parent)) {
        snprintf(err, sizeof err, "无法准备固件暂存父目录");
        goto fail_fw;
    }
    make_temp_path(sys_parent, ".archives-staging", "", staging_dir, sizeof staging_dir);
    if (mkdir(staging_dir, 0700) != 0) {
        staging_dir[0] = '\0';
        snprintf(err, sizeof err, "无法创建固件解压暂存目录：%s", strerror(errno));
        goto fail_fw;
    }

    size_t extracted_ncas = 0;
    uint64_t extracted_bytes = 0;
    for (mz_uint i = 0; i < num; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(zip, i, &st) || st.m_is_directory || st.m_uncomp_size == 0) continue;
        char leaf_nca[256];
        if (!resolve_firmware_nca_leaf(st.m_filename, leaf_nca, sizeof leaf_nca)) continue;

        char* staged_path = snx_path_join(staging_dir, leaf_nca);
        if (!staged_path) {
            snprintf(err, sizeof err, "内存不足");
            goto fail_fw;
        }
        /* Avoid duplicate NCA names inside the same zip overwriting with O_EXCL failure. */
        unlink(staged_path);
        int out_fd = open(staged_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (out_fd < 0) {
            free(staged_path);
            snprintf(err, sizeof err, "无法写入固件归档 %.96s：%s", leaf_nca, strerror(errno));
            goto fail_fw;
        }
        FirmwareStreamWriteCtx wctx = {
            .fd = out_fd,
            .ok = true,
            .written = 0,
            .base_bytes = extracted_bytes,
            .total_bytes = total_nca_bytes,
            .zip_name = name,
            .error = {0},
        };
        mz_bool ex_ok = mz_zip_reader_extract_to_callback(zip, i, firmware_stream_write_cb, &wctx, 0);
        bool sync_ok = ex_ok && wctx.ok && fsync(out_fd) == 0;
        if (close(out_fd) != 0) sync_ok = false;
        if (!sync_ok) {
            unlink(staged_path);
            free(staged_path);
            snprintf(err, sizeof err, "流式解压固件归档 %.96s 失败：%.180s", leaf_nca,
                     wctx.error[0] ? wctx.error : mz_zip_get_error_string(mz_zip_get_last_error(zip)));
            goto fail_fw;
        }
        free(staged_path);
        extracted_bytes += wctx.written;
        ++extracted_ncas;
    }

    mz_zip_reader_end(zip);
    free(zip);
    zip = NULL;
    fclose(f);
    f = NULL;
    unlink(tmp_zip);

    /* Atomically swap staging_dir into paths->firmware_dir via a sibling backup directory
       so an interrupted or failed commit never leaves system/archives empty or half-written. */
    {
        fsync_dir_best_effort(staging_dir);
        char backup_dir[SNX_PATH_SIZE] = {0};
        make_temp_path(sys_parent, ".snx-fw-old", "", backup_dir, sizeof backup_dir);

        struct stat fw_st;
        bool had_existing = (lstat(paths->firmware_dir, &fw_st) == 0);
        if (had_existing && rename(paths->firmware_dir, backup_dir) != 0) {
            snprintf(err, sizeof err, "备份既有系统固件目录失败：%s", strerror(errno));
            goto fail_fw;
        }
        if (rename(staging_dir, paths->firmware_dir) != 0) {
            int swap_err = errno;
            if (had_existing) {
                (void)rename(backup_dir, paths->firmware_dir);
            }
            snprintf(err, sizeof err, "原子切换系统固件目录失败：%s", strerror(swap_err));
            goto fail_fw;
        }
        staging_dir[0] = '\0';
        fsync_dir_best_effort(paths->firmware_dir);
        fsync_dir_best_effort(sys_parent);
        if (had_existing) {
            (void)snx_remove_tree(backup_dir);
            fsync_dir_best_effort(sys_parent);
        }
    }
    free(sys_parent);

    hf_jobs_emit_import_progress("firmware", name, "系统固件导入完成", extracted_bytes, extracted_bytes, 100, true);
    hf_jobs_emit_library_changed("import");

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", paths->firmware_dir);
    yyjson_mut_obj_add_str(doc, root, "installedAs", "system/archives");
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)extracted_ncas);
    yyjson_mut_obj_add_uint(doc, root, "bytes", extracted_bytes);
    char msg[256];
    snprintf(msg, sizeof msg, "已导入系统固件（共提取 %zu 个 .nca 归档文件）", extracted_ncas);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");

fail_fw:
    if (zip) {
        mz_zip_reader_end(zip);
        free(zip);
    }
    if (f) fclose(f);
    unlink(tmp_zip);
    if (staging_dir[0]) remove_staging_dir_flat(staging_dir);
    free(sys_parent);
    hf_jobs_emit_import_progress("firmware", name, "导入失败", 0, 0, -1, true);
    return hf_json_error("invalidFirmware", err[0] ? err : "导入系统固件失败");
}

size_t hf_count_firmware_ncas(const char* firmware_dir) {
    if (!firmware_dir || !snx_is_dir(firmware_dir)) return 0;
    DIR* d = opendir(firmware_dir);
    if (!d) return 0;
    size_t count = 0;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || e->d_name[0] == '.') continue;
        if (!snx_ends_with_nocase(e->d_name, ".nca")) continue;
        char* full = snx_path_join(firmware_dir, e->d_name);
        if (full) {
            struct stat st;
            if (lstat(full, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) ++count;
            free(full);
        }
    }
    closedir(d);
    return count;
}

static bool is_orphan_temp_leaf(const char* leaf) {
    if (!leaf || leaf[0] != '.') return false;
    if (!strncmp(leaf, ".snx-import-", 12) && snx_ends_with_nocase(leaf, ".part")) return true;
    if (!strncmp(leaf, ".import-", 8) && snx_ends_with_nocase(leaf, ".zip")) return true;
    if (!strncmp(leaf, ".export-", 8) && snx_ends_with_nocase(leaf, ".zip")) return true;
    if (!strncmp(leaf, ".snx-atomic-", 12) && snx_ends_with_nocase(leaf, ".tmp")) return true;
    return false;
}

static void measure_tree_stats(const char* dir_path, unsigned depth, uint64_t* out_bytes, size_t* out_files) {
    if (!dir_path || depth > 8u) return;
    DIR* d = opendir(dir_path);
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char* child = snx_path_join(dir_path, e->d_name);
        if (!child) continue;
        struct stat st;
        if (lstat(child, &st) == 0) {
            if (S_ISREG(st.st_mode)) {
                if (st.st_size > 0 && out_bytes) *out_bytes += (uint64_t)st.st_size;
                if (out_files) ++(*out_files);
            } else if (S_ISDIR(st.st_mode)) {
                measure_tree_stats(child, depth + 1u, out_bytes, out_files);
            }
        }
        free(child);
    }
    closedir(d);
}

static void remove_tree_counted(const char* dir_path, uint64_t* io_freed, size_t* io_removed) {
    uint64_t bytes = 0;
    size_t files = 0;
    measure_tree_stats(dir_path, 0u, &bytes, &files);
    if (snx_remove_tree(dir_path) == 0) {
        if (io_freed) *io_freed += bytes;
        if (io_removed) *io_removed += (files > 0 ? files : 1u);
    }
}

static void sweep_orphan_dir(const char* dir_path, bool startup_sweep, uint64_t* io_freed, size_t* io_removed) {
    if (!dir_path || !snx_is_dir(dir_path)) return;
    DIR* d = opendir(dir_path);
    if (!d) return;
    time_t now_sec = time(NULL);
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!strncmp(e->d_name, ".archives-staging-", 18) || !strncmp(e->d_name, ".snx-fw-old-", 12)) {
            char* st_dir = snx_path_join(dir_path, e->d_name);
            if (st_dir) {
                struct stat st;
                if (lstat(st_dir, &st) == 0 && S_ISDIR(st.st_mode) &&
                    (startup_sweep || (now_sec > st.st_mtime && (now_sec - st.st_mtime) >= 60))) {
                    remove_tree_counted(st_dir, io_freed, io_removed);
                }
                free(st_dir);
            }
            continue;
        }
        if (!is_orphan_temp_leaf(e->d_name)) continue;
        char* full = snx_path_join(dir_path, e->d_name);
        if (!full) continue;
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            if (startup_sweep || (now_sec > st.st_mtime && (now_sec - st.st_mtime) >= 60)) {
                uint64_t sz = st.st_size > 0 ? (uint64_t)st.st_size : 0;
                if (unlink(full) == 0) {
                    if (io_freed) *io_freed += sz;
                    if (io_removed) ++(*io_removed);
                }
            }
        }
        free(full);
    }
    closedir(d);
}

static void sweep_orphan_pack_dirs(const char* cache_dir, bool startup_sweep, uint64_t* io_freed, size_t* io_removed) {
    if (!cache_dir || !snx_is_dir(cache_dir)) return;
    if (!startup_sweep && hf_jobs_has_running(NULL, NULL, 0)) return;
    DIR* d = opendir(cache_dir);
    if (!d) return;
    long self_pid = (long)getpid();
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "pack-", 5) != 0) continue;
        char* full = snx_path_join(cache_dir, e->d_name);
        if (!full) continue;
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            char* endp = NULL;
            long dir_pid = strtol(e->d_name + 5, &endp, 10);
            bool foreign_pid = (endp && *endp == '-' && dir_pid > 0 && dir_pid != self_pid);
            if (startup_sweep || foreign_pid || !hf_profile_is_pack_dir_busy(full)) {
                remove_tree_counted(full, io_freed, io_removed);
            }
        }
        free(full);
    }
    closedir(d);
}

void hf_cleanup_orphan_temp_files(const FrontendPaths* paths, bool startup_sweep,
                                  uint64_t* out_freed_bytes, size_t* out_removed_files) {
    if (out_freed_bytes) *out_freed_bytes = 0;
    if (out_removed_files) *out_removed_files = 0;
    if (!paths || !paths->data_dir) return;
    if (!startup_sweep && atomic_load_explicit(&g_active_file_ops, memory_order_acquire) > 0) return;

    uint64_t freed = 0;
    size_t removed = 0;
    sweep_orphan_dir(paths->dumps_dir, startup_sweep, &freed, &removed);
    sweep_orphan_dir(paths->cache_dir, startup_sweep, &freed, &removed);
    sweep_orphan_pack_dirs(paths->cache_dir, startup_sweep, &freed, &removed);
    sweep_orphan_dir(paths->firmware_dir, startup_sweep, &freed, &removed);

    char* imported_keys = snx_path_join(paths->data_dir, "imported_keys");
    char* keys_dir = paths->keys_path ? snx_dirname(paths->keys_path) : NULL;
    char* tmp_dir = snx_path_join(paths->data_dir, "tmp");
    char* sys_dir = snx_path_join(paths->data_dir, "system");
    sweep_orphan_dir(imported_keys, startup_sweep, &freed, &removed);
    sweep_orphan_dir(keys_dir, startup_sweep, &freed, &removed);
    sweep_orphan_dir(tmp_dir, startup_sweep, &freed, &removed);
    sweep_orphan_dir(sys_dir, startup_sweep, &freed, &removed);
    free(imported_keys);
    free(keys_dir);
    free(tmp_dir);
    free(sys_dir);

    if (out_freed_bytes) *out_freed_bytes = freed;
    if (out_removed_files) *out_removed_files = removed;
}

static char* do_import_save(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size,
                            const char* target_json) {
    char game_path[SNX_PATH_SIZE] = {0};
    char filter_tid_str[32] = {0};
    SnxU64 filter_tid = 0;
    bool has_filter_tid = false;
    bool overwrite_confirmed = false;

    if (target_json && *target_json) {
        yyjson_doc* jdoc = yyjson_read(target_json, strlen(target_json), 0);
        if (jdoc) {
            yyjson_val* jroot = yyjson_doc_get_root(jdoc);
            if (yyjson_is_obj(jroot)) {
                yyjson_val* v = yyjson_obj_get(jroot, "gamePath");
                if (yyjson_is_str(v)) snprintf(game_path, sizeof game_path, "%s", yyjson_get_str(v));
                v = yyjson_obj_get(jroot, "titleId");
                if (yyjson_is_str(v)) {
                    snprintf(filter_tid_str, sizeof filter_tid_str, "%s", yyjson_get_str(v));
                    if (snx_title_parse(filter_tid_str, &filter_tid)) has_filter_tid = true;
                }
                v = yyjson_obj_get(jroot, "overwriteConfirmed");
                if (yyjson_is_bool(v)) overwrite_confirmed = yyjson_get_bool(v);
            }
            yyjson_doc_free(jdoc);
        }
    }

    if (snx_mkdirs(paths->cache_dir)) {
        return hf_json_error("ioError", "无法创建缓存目录");
    }
    char tmp_zip[SNX_PATH_SIZE];
    make_temp_path(paths->cache_dir, ".import-save", ".zip", tmp_zip, sizeof tmp_zip);
    char err[512] = {0};
    if (!copy_fd_to_file(fd, expected_size, FILES_SAVE_ZIP_MAX, tmp_zip, "save", name, NULL, err, sizeof err)) {
        return hf_json_error("ioError", err);
    }

    SnxU64* zip_titles = NULL;
    size_t zip_count = 0;
    const char* prefix = "";
    if (gui_saves_eden_titles(tmp_zip, name, "", &zip_titles, &zip_count, err, sizeof err) != 0 || zip_count == 0) {
        free(zip_titles);
        zip_titles = NULL;
        zip_count = 0;
        char err2[512] = {0};
        if (gui_saves_eden_titles(tmp_zip, name, GUI_SAVES_SWITCH, &zip_titles, &zip_count, err2, sizeof err2) == 0 &&
            zip_count > 0) {
            prefix = GUI_SAVES_SWITCH;
        } else {
            unlink(tmp_zip);
            free(zip_titles);
            return hf_json_error("invalidZip", err[0] ? err : "所选文件不是有效的 Switch 存档压缩包");
        }
    }

    char uid[33] = {0};
    if (!current_user_uid(paths, uid, err, sizeof err)) {
        unlink(tmp_zip);
        free(zip_titles);
        return hf_json_error("error", err);
    }
    bool global = hf_save_layout_global();

    GuiSavesNx targets = {0};
    if (game_path[0]) {
        if (!hf_path_inside_dir(game_path, paths->recompiled_dir, false)) {
            unlink(tmp_zip);
            free(zip_titles);
            return hf_json_error("invalidPath", "目标游戏路径不在已重编译目录内");
        }
        char* folder = snx_dirname(game_path);
        const char* gname = folder ? snx_path_leaf(folder) : "";
        GuiSaveNx one = {0};
        if (folder && *gname && gui_saves_nx_place(folder, gname, paths->data_dir, uid, global, &one)) {
            targets.at = (GuiSaveNx*)snx_alloc(sizeof *targets.at);
            targets.at[0] = one;
            targets.count = 1;
        }
        free(folder);
    } else {
        const char* folders[1] = {paths->recompiled_dir};
        for (size_t i = 0; i < zip_count; ++i) {
            if (has_filter_tid && zip_titles[i] != filter_tid) continue;
            GuiSaveNx found = {0};
            if (gui_saves_nx_find(paths->data_dir, folders, 1, uid, global, zip_titles[i], &found)) {
                targets.at = (GuiSaveNx*)snx_realloc(targets.at, (targets.count + 1) * sizeof *targets.at);
                targets.at[targets.count++] = found;
            }
        }
    }

    if (targets.count == 0) {
        unlink(tmp_zip);
        free(zip_titles);
        gui_saves_nx_free(&targets);
        return hf_json_error("notFound", "压缩包中没有可导入到当前目标的游戏存档");
    }

    size_t existing_count = 0;
    for (size_t i = 0; i < targets.count; ++i) {
        if (dir_has_any_entry(targets.at[i].folder)) ++existing_count;
    }

    if (!overwrite_confirmed && existing_count > 0) {
        yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
        char* text = NULL;
        if (doc) {
            yyjson_mut_val* root = yyjson_mut_obj(doc);
            yyjson_mut_doc_set_root(doc, root);
            yyjson_mut_obj_add_bool(doc, root, "ok", false);
            yyjson_mut_obj_add_str(doc, root, "reason", "confirmOverwrite");
            yyjson_mut_obj_add_uint(doc, root, "existingCount", (uint64_t)existing_count);
            yyjson_mut_val* arr = yyjson_mut_arr(doc);
            for (size_t i = 0; i < targets.count; ++i) {
                char tid[17];
                if (snx_title_text(targets.at[i].title, tid)) yyjson_mut_arr_add_strcpy(doc, arr, tid);
            }
            yyjson_mut_obj_add_val(doc, root, "titles", arr);
            char msg[256];
            snprintf(msg, sizeof msg, "检测到 %zu 个游戏已有本地存档，确认覆盖后旧存档将自动备份到回收站",
                     existing_count);
            yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
            text = yyjson_mut_write(doc, 0, NULL);
            yyjson_mut_doc_free(doc);
        }
        unlink(tmp_zip);
        free(zip_titles);
        gui_saves_nx_free(&targets);
        return text ? text : hf_json_error("confirmOverwrite", "目标已有本地存档，请确认是否覆盖");
    }

    GuiCleaned cleaned = {0};
    GuiSavesDone done = {0};
    int rc = gui_saves_eden_import(&cleaned, tmp_zip, name, prefix, targets.at, targets.count, &done, err, sizeof err);
    unlink(tmp_zip);
    free(zip_titles);
    gui_saves_nx_free(&targets);
    gui_cleaned_free(&cleaned);

    if (rc != 0) {
        return hf_json_error("importFailed", err[0] ? err : "导入存档失败");
    }

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_uint(doc, root, "saves", (uint64_t)done.saves);
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)done.files);
    yyjson_mut_obj_add_uint(doc, root, "bytes", (uint64_t)done.bytes);
    yyjson_mut_obj_add_uint(doc, root, "backups", (uint64_t)done.backups);
    char msg[256];
    snprintf(msg, sizeof msg, "已导入 %zu 个存档（共 %zu 个文件）", done.saves, done.files);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static bool extract_game_path_from_json(const char* target_json, char* out, size_t out_size) {
    out[0] = 0;
    if (!target_json || !*target_json) return false;
    yyjson_doc* jdoc = yyjson_read(target_json, strlen(target_json), 0);
    if (!jdoc) return false;
    yyjson_val* jroot = yyjson_doc_get_root(jdoc);
    bool ok = false;
    if (yyjson_is_obj(jroot)) {
        yyjson_val* v = yyjson_obj_get(jroot, "gamePath");
        if (yyjson_is_str(v) && yyjson_get_str(v)[0]) {
            snprintf(out, out_size, "%s", yyjson_get_str(v));
            ok = true;
        }
    }
    yyjson_doc_free(jdoc);
    return ok;
}

static char* do_import_exefs_patch_mod(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size,
                                       const char* target_json) {
    char game_path[SNX_PATH_SIZE];
    if (!extract_game_path_from_json(target_json, game_path, sizeof game_path) ||
        !hf_path_inside_dir(game_path, paths->recompiled_dir, false)) {
        return hf_json_error("invalidPath", "目标游戏路径无效或不在已重编译目录内");
    }
    bool is_ips = snx_ends_with_nocase(name, ".ips");
    bool is_pchtxt = snx_ends_with_nocase(name, ".pchtxt");
    if (!is_ips && !is_pchtxt) {
        return hf_json_error("invalidFile", "仅支持 .pchtxt 或 .ips 补丁文件");
    }

    unsigned char* buf = NULL;
    size_t size = 0;
    char err[512] = {0};
    if (!read_fd_all(fd, expected_size, 1, FILES_CHEAT_MAX, &buf, &size, err, sizeof err)) {
        return hf_json_error("invalidFile", err);
    }
    if (is_pchtxt) {
        if (memchr(buf, 0, size) != NULL) {
            free(buf);
            return hf_json_error("invalidFile", "补丁文件包含二进制空字节，不是有效文本文件");
        }
    } else if (size < 5 || (memcmp(buf, "PATCH", 5) != 0 && memcmp(buf, "IPS32", 5) != 0)) {
        free(buf);
        return hf_json_error("invalidFile", "不是有效的 .ips 补丁文件（缺少 PATCH/IPS32 头）");
    }

    char* folder = snx_dirname(game_path);
    const char* gname = folder ? snx_path_leaf(folder) : "";
    if (!folder || !*gname || !snx_is_dir(folder)) {
        free(folder);
        free(buf);
        return hf_json_error("notFound", "未找到目标游戏目录");
    }
    char* mods_dir = snx_format("%s/%s_data/mods", folder, gname);
    free(folder);
    if (!mods_dir || snx_mkdirs(mods_dir)) {
        free(mods_dir);
        free(buf);
        return hf_json_error("ioError", "无法创建 Mod 目录");
    }

    char stem[160];
    sanitize_stem(name, true, stem, sizeof stem);
    char dest_dir[SNX_PATH_SIZE] = {0};
    for (unsigned i = 0; i < 1000; ++i) {
        if (i == 0) snprintf(dest_dir, sizeof dest_dir, "%s/%s", mods_dir, stem);
        else snprintf(dest_dir, sizeof dest_dir, "%s/%s (%u)", mods_dir, stem, i);
        if (!snx_path_exists(dest_dir)) break;
        dest_dir[0] = 0;
    }
    free(mods_dir);
    if (!dest_dir[0]) {
        free(buf);
        return hf_json_error("ioError", "无法生成唯一的 Mod 目录名");
    }

    char* exefs_dir = snx_format("%s/exefs", dest_dir);
    if (!exefs_dir || snx_mkdirs(exefs_dir)) {
        free(exefs_dir);
        free(buf);
        return hf_json_error("ioError", "无法创建 ExeFS 补丁目录");
    }

    char safe_leaf[256];
    sanitize_stem(name, false, safe_leaf, sizeof safe_leaf);
    char dest_path[SNX_PATH_SIZE];
    snprintf(dest_path, sizeof dest_path, "%s/%s", exefs_dir, safe_leaf);
    free(exefs_dir);

    bool ok = write_file_atomic(dest_path, buf, size, err, sizeof err);
    free(buf);
    if (!ok) return hf_json_error("ioError", err);

    hf_jobs_emit_library_changed("import");
    const char* leaf = snx_path_leaf(dest_dir);
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", dest_dir);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", leaf);
    yyjson_mut_obj_add_uint(doc, root, "files", 1);
    yyjson_mut_obj_add_uint(doc, root, "bytes", (uint64_t)size);
    char msg[512];
    snprintf(msg, sizeof msg, "已导入 ExeFS 补丁 Mod：%s（请在游戏详情中重新编译以生效）", leaf);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_import_mod(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size,
                           const char* target_json) {
    char game_path[SNX_PATH_SIZE];
    if (!extract_game_path_from_json(target_json, game_path, sizeof game_path) ||
        !hf_path_inside_dir(game_path, paths->recompiled_dir, false)) {
        return hf_json_error("invalidPath", "目标游戏路径无效或不在已重编译目录内");
    }
    if (snx_ends_with_nocase(name, ".pchtxt") || snx_ends_with_nocase(name, ".ips")) {
        return do_import_exefs_patch_mod(paths, fd, name, expected_size, target_json);
    }
    if (!snx_ends_with_nocase(name, ".zip")) {
        return hf_json_error("invalidFile", "Mod 导入支持 .zip 压缩包或 .pchtxt/.ips 补丁");
    }
    char* folder = snx_dirname(game_path);
    const char* gname = folder ? snx_path_leaf(folder) : "";
    if (!folder || !*gname || !snx_is_dir(folder)) {
        free(folder);
        return hf_json_error("notFound", "未找到目标游戏目录");
    }
    char* mods_dir = snx_format("%s/%s_data/mods", folder, gname);
    free(folder);
    if (!mods_dir || snx_mkdirs(mods_dir) || snx_mkdirs(paths->cache_dir)) {
        free(mods_dir);
        return hf_json_error("ioError", "无法创建 Mod 目录");
    }

    char tmp_zip[SNX_PATH_SIZE];
    make_temp_path(paths->cache_dir, ".import-mod", ".zip", tmp_zip, sizeof tmp_zip);
    char err[512] = {0};
    if (!copy_fd_to_file(fd, expected_size, FILES_MOD_ZIP_MAX, tmp_zip, "mod", name, NULL, err, sizeof err)) {
        free(mods_dir);
        return hf_json_error("ioError", err);
    }

    char stem[160];
    sanitize_stem(name, true, stem, sizeof stem);
    char dest_dir[SNX_PATH_SIZE] = {0};
    for (unsigned i = 0; i < 1000; ++i) {
        if (i == 0) snprintf(dest_dir, sizeof dest_dir, "%s/%s", mods_dir, stem);
        else snprintf(dest_dir, sizeof dest_dir, "%s/%s (%u)", mods_dir, stem, i);
        if (!snx_path_exists(dest_dir)) break;
        dest_dir[0] = 0;
    }
    free(mods_dir);
    if (!dest_dir[0]) {
        unlink(tmp_zip);
        return hf_json_error("ioError", "无法生成唯一的 Mod 目录名");
    }

    SnxZipExtractOptions opts = {
        .max_total_bytes = FILES_MOD_ZIP_MAX,
        .max_files = 4096,
        .strip_single_root_dir = true,
    };
    size_t files = 0;
    uint64_t bytes = 0;
    bool ok = snx_launcher_safe_extract_zip(tmp_zip, dest_dir, &opts, &files, &bytes, err, sizeof err);
    unlink(tmp_zip);
    if (!ok) {
        return hf_json_error("extractFailed", err[0] ? err : "解压 Mod 压缩包失败");
    }

    hf_jobs_emit_library_changed("import");
    const char* leaf = snx_path_leaf(dest_dir);
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", dest_dir);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", leaf);
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)files);
    yyjson_mut_obj_add_uint(doc, root, "bytes", bytes);
    char msg[512];
    snprintf(msg, sizeof msg, "已导入 Mod：%s", leaf);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_import_cheat(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size,
                             const char* target_json) {
    char game_path[SNX_PATH_SIZE];
    if (!extract_game_path_from_json(target_json, game_path, sizeof game_path) ||
        !hf_path_inside_dir(game_path, paths->recompiled_dir, false)) {
        return hf_json_error("invalidPath", "目标游戏路径无效或不在已重编译目录内");
    }
    if (snx_ends_with_nocase(name, ".pchtxt")) {
        return do_import_exefs_patch_mod(paths, fd, name, expected_size, target_json);
    }
    const char* ext = NULL;
    if (snx_ends_with_nocase(name, ".txt")) ext = ".txt";
    else return hf_json_error("invalidFile", "金手指文件仅支持 .txt 或 .pchtxt 格式");

    unsigned char* buf = NULL;
    size_t size = 0;
    char err[512] = {0};
    if (!read_fd_all(fd, expected_size, 1, FILES_CHEAT_MAX, &buf, &size, err, sizeof err)) {
        return hf_json_error("invalidFile", err);
    }
    if (memchr(buf, 0, size) != NULL) {
        free(buf);
        return hf_json_error("invalidFile", "金手指文件包含二进制空字节，不是有效文本文件");
    }

    char* folder = snx_dirname(game_path);
    const char* gname = folder ? snx_path_leaf(folder) : "";
    if (!folder || !*gname || !snx_is_dir(folder)) {
        free(folder);
        free(buf);
        return hf_json_error("notFound", "未找到目标游戏目录");
    }
    char* cheats_dir = snx_format("%s/%s_data/cheats", folder, gname);
    free(folder);
    if (!cheats_dir || snx_mkdirs(cheats_dir)) {
        free(cheats_dir);
        free(buf);
        return hf_json_error("ioError", "无法创建金手指目录");
    }

    char stem[160];
    sanitize_stem(name, true, stem, sizeof stem);
    char dest_path[SNX_PATH_SIZE] = {0};
    for (unsigned i = 0; i < 1000; ++i) {
        if (i == 0) snprintf(dest_path, sizeof dest_path, "%s/%s%s", cheats_dir, stem, ext);
        else snprintf(dest_path, sizeof dest_path, "%s/%s (%u)%s", cheats_dir, stem, i, ext);
        if (!snx_path_exists(dest_path)) break;
        dest_path[0] = 0;
    }
    free(cheats_dir);
    if (!dest_path[0]) {
        free(buf);
        return hf_json_error("ioError", "无法生成唯一的金手指文件名");
    }

    bool ok = write_file_atomic(dest_path, buf, size, err, sizeof err);
    free(buf);
    if (!ok) return hf_json_error("ioError", err);

    hf_jobs_emit_library_changed("import");
    const char* leaf = snx_path_leaf(dest_path);
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", dest_path);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", leaf);
    char msg[512];
    snprintf(msg, sizeof msg, "已导入金手指：%s", leaf);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_import_avatar(const FrontendPaths* paths, int fd, int64_t expected_size, const char* target_json) {
    int user_number = 0;
    if (target_json && *target_json) {
        yyjson_doc* jdoc = yyjson_read(target_json, strlen(target_json), 0);
        if (jdoc) {
            yyjson_val* jroot = yyjson_doc_get_root(jdoc);
            if (yyjson_is_obj(jroot)) {
                yyjson_val* v = yyjson_obj_get(jroot, "userNumber");
                if (yyjson_is_int(v)) user_number = (int)yyjson_get_sint(v);
            }
            yyjson_doc_free(jdoc);
        }
    }
    if (user_number < 1 || user_number > SNX_USERS_MAX) {
        return hf_json_error("invalidUser", "用户编号必须在 1 到 8 之间");
    }

    unsigned char* buf = NULL;
    size_t size = 0;
    char err[512] = {0};
    if (!read_fd_all(fd, expected_size, 3, FILES_AVATAR_MAX, &buf, &size, err, sizeof err)) {
        return hf_json_error("invalidFile", err);
    }
    if (!(buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF)) {
        free(buf);
        return hf_json_error("invalidFile", "头像必须是有效的 JPEG 图片（不超过 128 KiB）");
    }

    char why[256] = {0};
    int rc = -1;
    pthread_mutex_lock(hf_lock());
    rc = snx_users_load(paths->users_dir, user_number, why, sizeof why);
    if (rc == 0 && user_number > g_user_count) {
        snprintf(why, sizeof why, "指定用户不存在");
        rc = -1;
    }
    if (rc == 0) rc = snx_users_set_picture(paths->users_dir, user_number, buf, (uint32_t)size, why, sizeof why);
    if (rc == 0) rc = snx_users_set(paths->users_dir, user_number, "picture", "file", why, sizeof why);
    pthread_mutex_unlock(hf_lock());
    free(buf);

    if (rc != 0) {
        return hf_json_error("error", why[0] ? why : "保存用户头像失败");
    }
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_int(doc, root, "userNumber", user_number);
    yyjson_mut_obj_add_uint(doc, root, "bytes", (uint64_t)size);
    yyjson_mut_obj_add_str(doc, root, "message", "已更新用户头像");
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_import_locate_source(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size,
                                     const char* target_json) {
    char game_path[SNX_PATH_SIZE];
    if (!extract_game_path_from_json(target_json, game_path, sizeof game_path) ||
        !hf_path_inside_dir(game_path, paths->recompiled_dir, false)) {
        return hf_json_error("invalidPath", "目标游戏路径无效或不在已重编译目录内");
    }
    char* folder = snx_dirname(game_path);
    const char* gname = folder ? snx_path_leaf(folder) : "";
    if (!folder || !*gname || !snx_is_dir(folder)) {
        free(folder);
        return hf_json_error("notFound", "未找到目标游戏目录");
    }

    char out_path[SNX_PATH_SIZE] = {0};
    char err[512] = {0};
    ImportProgressCtx pctx = {.kind = "locateSource", .file_name = name};
    int imp_rc = gui_harmony_import_fd_progress(paths->data_dir, fd, name, expected_size, "game", NULL, NULL,
                                                on_game_copy_progress, &pctx,
                                                out_path, sizeof out_path, err, sizeof err);
    hf_jobs_emit_import_progress("locateSource", name, imp_rc == 0 ? "导入完成" : "导入中止", 0, 0, imp_rc == 0 ? 100 : -1, true);
    if (imp_rc != 0) {
        free(folder);
        return hf_json_error("importFailed", err[0] ? err : "导入游戏源文件失败");
    }
    if (snx_record_source(folder, gname, out_path) != 0) {
        free(folder);
        return hf_json_error("ioError", "已导入文件，但更新游戏配置 source= 失败");
    }
    free(folder);

    hf_jobs_emit_library_changed("import");
    const char* leaf = snx_path_leaf(out_path);
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_strcpy(doc, root, "path", out_path);
    yyjson_mut_obj_add_strcpy(doc, root, "installedAs", leaf);
    char msg[512];
    snprintf(msg, sizeof msg, "已重新关联源文件：%s", leaf);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_import_backup(const FrontendPaths* paths, int fd, const char* name, int64_t expected_size,
                              const char* target_json) {
    bool overwrite_confirmed = false;
    if (target_json && *target_json) {
        yyjson_doc* jdoc = yyjson_read(target_json, strlen(target_json), 0);
        if (jdoc) {
            yyjson_val* jroot = yyjson_doc_get_root(jdoc);
            if (yyjson_is_obj(jroot)) {
                yyjson_val* v = yyjson_obj_get(jroot, "overwriteConfirmed");
                if (yyjson_is_bool(v)) overwrite_confirmed = yyjson_get_bool(v);
            }
            yyjson_doc_free(jdoc);
        }
    }

    if (snx_mkdirs(paths->cache_dir)) {
        return hf_json_error("ioError", "无法创建缓存目录");
    }
    char tmp_zip[SNX_PATH_SIZE];
    make_temp_path(paths->cache_dir, ".import-backup", ".zip", tmp_zip, sizeof tmp_zip);
    char err[512] = {0};
    if (!copy_fd_to_file(fd, expected_size, FILES_BACKUP_ZIP_MAX, tmp_zip, "backup", name, NULL, err, sizeof err)) {
        return hf_json_error("ioError", err);
    }

    FILE* f = snx_fopen(tmp_zip, "rb");
    if (!f) {
        unlink(tmp_zip);
        return hf_json_error("ioError", "无法打开备份压缩包");
    }
    uint64_t zip_size = snx_file_size(tmp_zip);
    mz_zip_archive* zip = (mz_zip_archive*)calloc(1, sizeof *zip);
    if (!zip) {
        fclose(f);
        unlink(tmp_zip);
        return hf_json_error("error", "内存不足");
    }
    zip->m_pRead = mz_file_read_cb;
    zip->m_pIO_opaque = f;
    if (!mz_zip_reader_init(zip, (mz_uint64)zip_size, 0)) {
        snprintf(err, sizeof err, "备份压缩包格式无效：%s", mz_zip_get_error_string(mz_zip_get_last_error(zip)));
        free(zip);
        fclose(f);
        unlink(tmp_zip);
        return hf_json_error("invalidZip", err);
    }

    mz_uint num = mz_zip_reader_get_num_files(zip);
    if (num == 0 || num > FILES_BACKUP_MAX_ENT) {
        mz_zip_reader_end(zip);
        free(zip);
        fclose(f);
        unlink(tmp_zip);
        return hf_json_error("invalidZip", num == 0 ? "备份压缩包为空" : "备份压缩包条目数超出安全上限");
    }

    bool has_config = false, has_users = false, has_saves = false;
    uint64_t total_uncomp = 0;
    for (mz_uint i = 0; i < num; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(zip, i, &st)) {
            snprintf(err, sizeof err, "无法读取压缩包条目 #%u", (unsigned)i);
            goto fail_zip;
        }
        if (st.m_is_encrypted || backup_zip_entry_is_special(&st) || !backup_member_path_safe(st.m_filename)) {
            snprintf(err, sizeof err, "备份压缩包包含不安全或不受支持的条目：%s", st.m_filename);
            goto fail_zip;
        }
        if (st.m_uncomp_size > FILES_BACKUP_ZIP_MAX || total_uncomp > FILES_BACKUP_ZIP_MAX - st.m_uncomp_size) {
            snprintf(err, sizeof err, "备份压缩包解压体积超出安全上限");
            goto fail_zip;
        }
        total_uncomp += st.m_uncomp_size;
        if (!strcmp(st.m_filename, "config/settings.ini")) {
            has_config = true;
        } else if (!strncmp(st.m_filename, "users/", 6) && st.m_filename[6] != '\0') {
            if (!st.m_is_directory && !strchr(st.m_filename + 6, '/')) has_users = true;
        } else if (!strncmp(st.m_filename, "saves/", 6) && st.m_filename[6] != '\0') {
            has_saves = true;
        }
    }

    if (!has_config && !has_users && !has_saves) {
        snprintf(err, sizeof err, "压缩包中不包含有效的配置、用户档案或 Switch 存档");
        goto fail_zip;
    }

    /* Check overwrite confirmation when local config/users/saves already exist. */
    size_t existing_count = 0;
    if (has_config && snx_is_file(paths->settings_file)) ++existing_count;
    char* users_ini = snx_path_join(paths->users_dir, "users.ini");
    if (has_users && users_ini && snx_is_file(users_ini)) ++existing_count;
    free(users_ini);

    char uid_before[33] = {0};
    if (has_saves && current_user_uid(paths, uid_before, err, sizeof err)) {
        GuiSavesNx cur = {0};
        const char* folders[1] = {paths->recompiled_dir};
        gui_saves_nx_list(paths->data_dir, folders, 1, uid_before, hf_save_layout_global(), &cur);
        for (size_t i = 0; i < cur.count; ++i) {
            if (dir_has_any_entry(cur.at[i].folder)) ++existing_count;
        }
        gui_saves_nx_free(&cur);
    }

    if (!overwrite_confirmed && existing_count > 0) {
        mz_zip_reader_end(zip);
        free(zip);
        fclose(f);
        unlink(tmp_zip);
        yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
        if (!doc) return hf_json_error("confirmOverwrite", "检测到已有本机配置或存档，请确认覆盖");
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_obj_add_bool(doc, root, "ok", false);
        yyjson_mut_obj_add_str(doc, root, "reason", "confirmOverwrite");
        yyjson_mut_obj_add_uint(doc, root, "existingCount", (uint64_t)existing_count);
        yyjson_mut_obj_add_str(doc, root, "message", "检测到本机已有配置、用户或存档，确认恢复将覆盖现有配置并备份旧存档");
        char* text = yyjson_mut_write(doc, 0, NULL);
        yyjson_mut_doc_free(doc);
        return text ? text : hf_json_error("confirmOverwrite", "请确认覆盖");
    }

    /* Restore config/settings.ini and users/ files */
    size_t restored_files = 0;
    for (mz_uint i = 0; i < num; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(zip, i, &st) || st.m_is_directory) continue;
        char dst[SNX_PATH_SIZE] = {0};
        if (!strcmp(st.m_filename, "config/settings.ini")) {
            snprintf(dst, sizeof dst, "%s", paths->settings_file);
        } else if (!strncmp(st.m_filename, "users/", 6) && st.m_filename[6] != '\0' &&
                   !strchr(st.m_filename + 6, '/') && hf_safe_leaf_name(st.m_filename + 6)) {
            snprintf(dst, sizeof dst, "%s/%s", paths->users_dir, st.m_filename + 6);
        } else {
            continue;
        }
        size_t sz = 0;
        void* extracted = mz_zip_reader_extract_to_heap(zip, i, &sz, 0);
        if (!extracted && sz > 0) {
            snprintf(err, sizeof err, "解压备份条目失败：%s", st.m_filename);
            goto fail_zip;
        }
        bool wok = write_file_atomic(dst, extracted ? extracted : "", sz, err, sizeof err);
        mz_free(extracted);
        if (!wok) goto fail_zip;
        ++restored_files;
    }

    mz_zip_reader_end(zip);
    free(zip);
    fclose(f);
    zip = NULL;
    f = NULL;

    /* Refresh settings after restoring settings.ini and users/. */
    pthread_mutex_lock(hf_lock());
    hf_refresh_settings_locked();
    pthread_mutex_unlock(hf_lock());

    /* Restore saves/ via gui_saves_eden_import (prefix "saves/"). */
    size_t restored_saves = 0;
    if (has_saves) {
        SnxU64* zip_titles = NULL;
        size_t zip_count = 0;
        if (gui_saves_eden_titles(tmp_zip, name, "saves/", &zip_titles, &zip_count, err, sizeof err) == 0 &&
            zip_count > 0) {
            char uid_after[33] = {0};
            if (current_user_uid(paths, uid_after, err, sizeof err)) {
                bool global = hf_save_layout_global();
                const char* folders[1] = {paths->recompiled_dir};
                GuiSavesNx targets = {0};
                for (size_t i = 0; i < zip_count; ++i) {
                    GuiSaveNx found = {0};
                    if (gui_saves_nx_find(paths->data_dir, folders, 1, uid_after, global, zip_titles[i], &found)) {
                        targets.at = (GuiSaveNx*)snx_realloc(targets.at, (targets.count + 1) * sizeof *targets.at);
                        targets.at[targets.count++] = found;
                    }
                }
                if (targets.count > 0) {
                    GuiCleaned cleaned = {0};
                    GuiSavesDone done = {0};
                    int rc = gui_saves_eden_import(&cleaned, tmp_zip, name, "saves/", targets.at, targets.count,
                                                   &done, err, sizeof err);
                    gui_cleaned_free(&cleaned);
                    gui_saves_nx_free(&targets);
                    free(zip_titles);
                    if (rc != 0) {
                        unlink(tmp_zip);
                        return hf_json_error("importFailed", err[0] ? err : "恢复备份中的存档失败");
                    }
                    restored_saves = done.saves;
                    restored_files += done.files;
                } else {
                    gui_saves_nx_free(&targets);
                    free(zip_titles);
                }
            } else {
                free(zip_titles);
            }
        } else {
            free(zip_titles);
        }
    }

    unlink(tmp_zip);
    hf_jobs_emit_library_changed("import");

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)restored_files);
    yyjson_mut_obj_add_uint(doc, root, "saves", (uint64_t)restored_saves);
    char msg[256];
    snprintf(msg, sizeof msg, "已恢复整机迁移备份（%zu 个文件，%zu 个存档）", restored_files, restored_saves);
    yyjson_mut_obj_add_strcpy(doc, root, "message", msg);
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");

fail_zip:
    if (zip) {
        mz_zip_reader_end(zip);
        free(zip);
    }
    if (f) fclose(f);
    unlink(tmp_zip);
    return hf_json_error("invalidZip", err[0] ? err : "备份压缩包校验失败");
}

/* ---- exportFile implementations ---- */

static char* do_export_saves(const FrontendPaths* paths, int dst_fd, bool all_saves, const char* target_json) {
    char err[512] = {0};
    char uid[33] = {0};
    if (!current_user_uid(paths, uid, err, sizeof err)) {
        return hf_json_error("error", err);
    }
    bool global = hf_save_layout_global();

    GuiSavesNx list = {0};
    if (!all_saves) {
        char game_path[SNX_PATH_SIZE];
        if (!extract_game_path_from_json(target_json, game_path, sizeof game_path) ||
            !hf_path_inside_dir(game_path, paths->recompiled_dir, false)) {
            return hf_json_error("invalidPath", "目标游戏路径无效或不在已重编译目录内");
        }
        char* folder = snx_dirname(game_path);
        const char* gname = folder ? snx_path_leaf(folder) : "";
        GuiSaveNx one = {0};
        if (folder && *gname && gui_saves_nx_place(folder, gname, paths->data_dir, uid, global, &one)) {
            list.at = (GuiSaveNx*)snx_alloc(sizeof *list.at);
            list.at[0] = one;
            list.count = 1;
        }
        free(folder);
    } else {
        const char* folders[1] = {paths->recompiled_dir};
        gui_saves_nx_list(paths->data_dir, folders, 1, uid, global, &list);
    }

    if (list.count == 0) {
        gui_saves_nx_free(&list);
        return hf_json_error("noSaves", "当前没有可导出的 Switch 存档");
    }
    if (snx_mkdirs(paths->cache_dir)) {
        gui_saves_nx_free(&list);
        return hf_json_error("ioError", "无法创建临时导出目录");
    }

    char tmp_zip[SNX_PATH_SIZE];
    make_temp_path(paths->cache_dir, ".export-save", ".zip", tmp_zip, sizeof tmp_zip);
    GuiCleaned cleaned = {0};
    int rc = gui_saves_eden_export(&cleaned, tmp_zip, list.at, list.count, err, sizeof err);
    size_t files_done = (size_t)(cleaned.done > 0 ? cleaned.done : 0);
    gui_cleaned_free(&cleaned);
    gui_saves_nx_free(&list);

    if (rc != 0) {
        unlink(tmp_zip);
        return hf_json_error("exportFailed", err[0] ? err : "打包存档失败");
    }

    uint64_t written = 0;
    bool ok = copy_file_to_fd(tmp_zip, dst_fd, &written, err, sizeof err);
    unlink(tmp_zip);
    if (!ok) return hf_json_error("ioError", err);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_uint(doc, root, "bytes", written);
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)files_done);
    yyjson_mut_obj_add_str(doc, root, "message", all_saves ? "已导出全部 Switch 存档" : "已导出游戏存档");
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

static char* do_export_backup(const FrontendPaths* paths, int dst_fd) {
    char err[512] = {0};
    if (snx_mkdirs(paths->cache_dir)) {
        return hf_json_error("ioError", "无法创建临时导出目录");
    }
    char tmp_zip[SNX_PATH_SIZE];
    make_temp_path(paths->cache_dir, ".export-backup", ".zip", tmp_zip, sizeof tmp_zip);
    FILE* f = snx_fopen(tmp_zip, "wb");
    if (!f) {
        return hf_json_error("ioError", "无法创建临时备份文件");
    }

    mz_zip_archive* zip = (mz_zip_archive*)calloc(1, sizeof *zip);
    if (!zip) {
        fclose(f);
        unlink(tmp_zip);
        return hf_json_error("error", "内存不足");
    }
    zip->m_pWrite = mz_file_write_cb;
    zip->m_pIO_opaque = f;
    if (!mz_zip_writer_init_v2(zip, 0, 0)) {
        snprintf(err, sizeof err, "初始化备份压缩包失败：%s", mz_zip_get_error_string(mz_zip_get_last_error(zip)));
        free(zip);
        fclose(f);
        unlink(tmp_zip);
        return hf_json_error("exportFailed", err);
    }

    size_t files = 0;
    bool ok = true;

    /* 1. config/settings.ini */
    if (ok && snx_is_file(paths->settings_file)) {
        ok = backup_add_file(zip, "config/settings.ini", paths->settings_file, &files, err, sizeof err);
    }

    /* 2. users/ files */
    if (ok && snx_is_dir(paths->users_dir)) {
        DIR* ud = opendir(paths->users_dir);
        if (ud) {
            struct dirent* e;
            while (ok && (e = readdir(ud)) != NULL) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || e->d_name[0] == '.') continue;
                char* ufs = snx_path_join(paths->users_dir, e->d_name);
                char* uzip = snx_format("users/%s", e->d_name);
                if (ufs && uzip) ok = backup_add_file(zip, uzip, ufs, &files, err, sizeof err);
                free(ufs);
                free(uzip);
            }
            closedir(ud);
        }
    }

    /* 3. saves/<TITLEID>/... for current user */
    char uid[33] = {0};
    if (ok && current_user_uid(paths, uid, err, sizeof err)) {
        GuiSavesNx saves = {0};
        const char* folders[1] = {paths->recompiled_dir};
        gui_saves_nx_list(paths->data_dir, folders, 1, uid, hf_save_layout_global(), &saves);
        for (size_t i = 0; ok && i < saves.count; ++i) {
            char tid[17];
            if (!snx_title_text(saves.at[i].title, tid)) continue;
            char* committed = snx_path_join(saves.at[i].folder, SNX_SAVE_COMMITTED);
            const char* src_dir = (committed && snx_is_dir(committed)) ? committed : saves.at[i].folder;
            if (snx_is_dir(src_dir)) {
                char prefix[40];
                snprintf(prefix, sizeof prefix, "saves/%s", tid);
                ok = backup_add_tree_recursive(zip, src_dir, prefix, 0, &files, err, sizeof err);
            }
            free(committed);
        }
        gui_saves_nx_free(&saves);
    }

    if (ok && !mz_zip_writer_finalize_archive(zip)) {
        snprintf(err, sizeof err, "封包备份压缩包失败：%s", mz_zip_get_error_string(mz_zip_get_last_error(zip)));
        ok = false;
    }
    mz_zip_writer_end(zip);
    free(zip);
    if (fclose(f) != 0 && ok) {
        snprintf(err, sizeof err, "关闭临时备份文件失败：%s", strerror(errno));
        ok = false;
    }

    if (!ok) {
        unlink(tmp_zip);
        return hf_json_error("exportFailed", err[0] ? err : "导出整机备份失败");
    }

    uint64_t written = 0;
    ok = copy_file_to_fd(tmp_zip, dst_fd, &written, err, sizeof err);
    unlink(tmp_zip);
    if (!ok) return hf_json_error("ioError", err);

    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return hf_json_error("error", "内存不足");
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_bool(doc, root, "ok", true);
    yyjson_mut_obj_add_uint(doc, root, "bytes", written);
    yyjson_mut_obj_add_uint(doc, root, "files", (uint64_t)files);
    yyjson_mut_obj_add_str(doc, root, "message", "已导出整机迁移备份");
    char* text = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return text ? text : hf_json_error("error", "序列化结果失败");
}

/* ---- NAPI async work: importFile ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    int fd;
    int64_t size;
    char kind[32];
    char name[256];
    char* target_json;
    char* json;
} ImportFileJob;

static void import_file_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((ImportFileJob*)data)->closing = true;
}

static void import_file_execute(napi_env env, void* data) {
    (void)env;
    ImportFileJob* job = (ImportFileJob*)data;
    atomic_fetch_add_explicit(&g_active_file_ops, 1, memory_order_acq_rel);
    if (!strcmp(job->kind, "game")) {
        job->json = do_import_game(&job->paths, job->fd, job->name, job->size);
    } else if (!strcmp(job->kind, "keys") || !strcmp(job->kind, "prod_keys")) {
        job->json = do_import_prod_keys(&job->paths, job->fd, job->name, job->size);
    } else if (!strcmp(job->kind, "title_keys")) {
        job->json = do_import_title_keys(&job->paths, job->fd, job->name, job->size);
    } else if (!strcmp(job->kind, "firmware")) {
        job->json = do_import_firmware(&job->paths, job->fd, job->name, job->size);
    } else if (!strcmp(job->kind, "save")) {
        job->json = do_import_save(&job->paths, job->fd, job->name, job->size, job->target_json);
    } else if (!strcmp(job->kind, "mod")) {
        job->json = do_import_mod(&job->paths, job->fd, job->name, job->size, job->target_json);
    } else if (!strcmp(job->kind, "cheat")) {
        job->json = do_import_cheat(&job->paths, job->fd, job->name, job->size, job->target_json);
    } else if (!strcmp(job->kind, "avatar")) {
        job->json = do_import_avatar(&job->paths, job->fd, job->size, job->target_json);
    } else if (!strcmp(job->kind, "locateSource")) {
        job->json = do_import_locate_source(&job->paths, job->fd, job->name, job->size, job->target_json);
    } else if (!strcmp(job->kind, "backup")) {
        job->json = do_import_backup(&job->paths, job->fd, job->name, job->size, job->target_json);
    } else {
        job->json = hf_json_error("unsupportedKind", "不支持的文件导入类型");
    }
    if (job->fd >= 0) {
        close(job->fd);
        job->fd = -1;
    }
    if (strcmp(job->kind, "game") && strcmp(job->kind, "firmware") && strcmp(job->kind, "locateSource")) {
        hf_jobs_emit_import_progress(job->kind, job->name, "处理完成", 0, 0, 100, true);
    }
    atomic_fetch_sub_explicit(&g_active_file_ops, 1, memory_order_acq_rel);
}

static void import_file_complete(napi_env env, napi_status status, void* data) {
    ImportFileJob* job = (ImportFileJob*)data;
    if (job->fd >= 0) {
        close(job->fd);
        job->fd = -1;
    }
    if (!job->closing) {
        char* fallback = NULL;
        const char* out = job->json;
        if (status != napi_ok || !out) {
            fallback = hf_json_error("error", "文件导入任务异常中止");
            out = fallback;
        }
        napi_value val = hf_napi_json_string(env, out);
        if (val) napi_resolve_deferred(env, job->deferred, val);
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    hf_paths_free(&job->paths);
    free(job->target_json);
    free(job->json);
    free(job);
}

napi_value gui_harmony_import_file(napi_env env, napi_callback_info info) {
    napi_value args[5];
    size_t argc = 5;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 4 || argc > 5) {
        napi_throw_error(env, NULL, "importFile expects (kind, fd, name, size, targetJson?)");
        return NULL;
    }
    char kind[32] = {0};
    int source_fd = -1;
    char name[256] = {0};
    int64_t size = -1;
    char* target_json = NULL;

    if (!hf_napi_get_string(env, args[0], kind, sizeof kind) || !hf_napi_get_int(env, args[1], &source_fd) ||
        source_fd < 0 || !hf_napi_get_string(env, args[2], name, sizeof name) ||
        !hf_napi_get_int64(env, args[3], &size) || size < -1) {
        napi_throw_error(env, NULL, "importFile argument types are invalid");
        return NULL;
    }
    if (argc == 5) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, args[4], &t) != napi_ok) {
            napi_throw_error(env, NULL, "importFile targetJson type check failed");
            return NULL;
        }
        if (t != napi_undefined && t != napi_null) {
            if (t != napi_string || !hf_napi_get_string_alloc(env, args[4], &target_json, 65536)) {
                napi_throw_error(env, NULL, "importFile targetJson must be a string");
                return NULL;
            }
        }
    }

    if (!hf_is_initialized()) {
        free(target_json);
        char* err = hf_json_error("notInitialized", "前端尚未初始化");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    ImportFileJob* job = (ImportFileJob*)calloc(1, sizeof *job);
    if (!job) {
        free(target_json);
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    job->fd = fcntl(source_fd, F_DUPFD_CLOEXEC, 3);
    if (job->fd < 0) {
        free(target_json);
        free(job);
        char* err = hf_json_error("ioError", "无法复制所选文件描述符");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_clone_paths(&job->paths)) {
        close(job->fd);
        free(target_json);
        free(job);
        char* err = hf_json_error("notInitialized", "前端路径尚未就绪");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    snprintf(job->kind, sizeof job->kind, "%s", kind);
    snprintf(job->name, sizeof job->name, "%s", name);
    job->size = size;
    job->target_json = target_json;

    napi_value promise = NULL, work_name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX importFile", NAPI_AUTO_LENGTH, &work_name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, work_name, import_file_execute, import_file_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, import_file_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        close(job->fd);
        hf_paths_free(&job->paths);
        free(job->target_json);
        free(job);
        char* err = hf_json_error("error", "无法启动文件导入任务");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    return promise;
}

/* ---- NAPI async work: exportFile ---- */

typedef struct {
    napi_async_work work;
    napi_deferred deferred;
    napi_async_cleanup_hook_handle cleanup;
    bool closing;
    FrontendPaths paths;
    int fd;
    char kind[32];
    char* target_json;
    char* json;
} ExportFileJob;

static void export_file_teardown(napi_async_cleanup_hook_handle handle, void* data) {
    (void)handle;
    ((ExportFileJob*)data)->closing = true;
}

static void export_file_execute(napi_env env, void* data) {
    (void)env;
    ExportFileJob* job = (ExportFileJob*)data;
    atomic_fetch_add_explicit(&g_active_file_ops, 1, memory_order_acq_rel);
    if (!strcmp(job->kind, "save")) {
        job->json = do_export_saves(&job->paths, job->fd, false, job->target_json);
    } else if (!strcmp(job->kind, "allSaves")) {
        job->json = do_export_saves(&job->paths, job->fd, true, job->target_json);
    } else if (!strcmp(job->kind, "backup")) {
        job->json = do_export_backup(&job->paths, job->fd);
    } else {
        job->json = hf_json_error("unsupportedKind", "不支持的文件导出类型");
    }
    if (job->fd >= 0) {
        close(job->fd);
        job->fd = -1;
    }
    atomic_fetch_sub_explicit(&g_active_file_ops, 1, memory_order_acq_rel);
}

static void export_file_complete(napi_env env, napi_status status, void* data) {
    ExportFileJob* job = (ExportFileJob*)data;
    if (job->fd >= 0) {
        close(job->fd);
        job->fd = -1;
    }
    if (!job->closing) {
        char* fallback = NULL;
        const char* out = job->json;
        if (status != napi_ok || !out) {
            fallback = hf_json_error("error", "文件导出任务异常中止");
            out = fallback;
        }
        napi_value val = hf_napi_json_string(env, out);
        if (val) napi_resolve_deferred(env, job->deferred, val);
        free(fallback);
    }
    napi_delete_async_work(env, job->work);
    napi_remove_async_cleanup_hook(job->cleanup);
    hf_paths_free(&job->paths);
    free(job->target_json);
    free(job->json);
    free(job);
}

napi_value gui_harmony_export_file(napi_env env, napi_callback_info info) {
    napi_value args[3];
    size_t argc = 3;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 2 || argc > 3) {
        napi_throw_error(env, NULL, "exportFile expects (kind, fd, targetJson?)");
        return NULL;
    }
    char kind[32] = {0};
    int source_fd = -1;
    char* target_json = NULL;

    if (!hf_napi_get_string(env, args[0], kind, sizeof kind) || !hf_napi_get_int(env, args[1], &source_fd) ||
        source_fd < 0) {
        napi_throw_error(env, NULL, "exportFile argument types are invalid");
        return NULL;
    }
    if (argc == 3) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, args[2], &t) != napi_ok) {
            napi_throw_error(env, NULL, "exportFile targetJson type check failed");
            return NULL;
        }
        if (t != napi_undefined && t != napi_null) {
            if (t != napi_string || !hf_napi_get_string_alloc(env, args[2], &target_json, 65536)) {
                napi_throw_error(env, NULL, "exportFile targetJson must be a string");
                return NULL;
            }
        }
    }

    if (!hf_is_initialized()) {
        free(target_json);
        char* err = hf_json_error("notInitialized", "前端尚未初始化");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }

    ExportFileJob* job = (ExportFileJob*)calloc(1, sizeof *job);
    if (!job) {
        free(target_json);
        char* err = hf_json_error("error", "内存不足");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    job->fd = fcntl(source_fd, F_DUPFD_CLOEXEC, 3);
    if (job->fd < 0) {
        free(target_json);
        free(job);
        char* err = hf_json_error("ioError", "无法复制导出文件描述符");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    if (!hf_clone_paths(&job->paths)) {
        close(job->fd);
        free(target_json);
        free(job);
        char* err = hf_json_error("notInitialized", "前端路径尚未就绪");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    snprintf(job->kind, sizeof job->kind, "%s", kind);
    job->target_json = target_json;

    napi_value promise = NULL, work_name = NULL;
    napi_status st = napi_create_promise(env, &job->deferred, &promise);
    if (st == napi_ok) st = napi_create_string_utf8(env, "ScarletNX exportFile", NAPI_AUTO_LENGTH, &work_name);
    if (st == napi_ok)
        st = napi_create_async_work(env, NULL, work_name, export_file_execute, export_file_complete, job, &job->work);
    if (st == napi_ok) st = napi_add_async_cleanup_hook(env, export_file_teardown, job, &job->cleanup);
    if (st == napi_ok) st = napi_queue_async_work(env, job->work);
    if (st != napi_ok) {
        if (job->work) napi_delete_async_work(env, job->work);
        if (job->cleanup) napi_remove_async_cleanup_hook(job->cleanup);
        close(job->fd);
        hf_paths_free(&job->paths);
        free(job->target_json);
        free(job);
        char* err = hf_json_error("error", "无法启动文件导出任务");
        napi_value p = hf_napi_resolved_json(env, err);
        free(err);
        return p;
    }
    return promise;
}
