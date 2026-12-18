/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "harmony_log.h"
#include "harmony_system_events.h"
#if defined(__OHOS__)
#include "common/utilities/common.h"
#include <dlfcn.h>
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define LOG_LIMIT (16 * 1024 * 1024)
#define LOG_HEAD (512 * 1024)
#define GPU_CAPTURE_LIMIT (512 * 1024)
#define GPU_CAPTURE_SLOTS 64
#define BASE_LOG_COUNT 12
#define ARCHIVE_DIR_NAME "archive"
#define ARCHIVE_KEEP_COUNT 5
static struct {
    pthread_mutex_t lock;
    char root[4096], logs[4096], runtime[4096], previous_runtime[4096], threads[4096];
    char io_errors[8192];
    size_t io_used;
    unsigned io_dropped;
    unsigned long manifest_serial;
    time_t started_at;
    time_t archive_sec;
    unsigned archive_seq;
} state = {.lock = PTHREAD_MUTEX_INITIALIZER};

#if defined(__OHOS__)
static int write_all(int fd, const void* bytes, size_t size, uint64_t* count);
#define OHOS_HILOG_HEAD_BYTES (32u * 1024u)
#define OHOS_HILOG_TAIL_BYTES (96u * 1024u)
typedef void (*OhosLogCallbackFn)(int type, int level, unsigned int domain, const char* tag, const char* msg);
typedef void (*OhosLogSetCallbackFn)(OhosLogCallbackFn callback);
typedef void (*OhosLogSetLevelFn)(int level, int prefer);

static struct {
    pthread_mutex_t lock;
    pthread_once_t once;
    int installed;
    int level_api;
    char head[OHOS_HILOG_HEAD_BYTES];
    size_t head_used;
    int head_full;
    char tail[OHOS_HILOG_TAIL_BYTES];
    size_t tail_write;
    size_t tail_used;
    uint64_t tail_overwritten_bytes;
    unsigned lines;
    unsigned dropped;
    unsigned next_layer_seen;
    unsigned next_layer_folded;
    unsigned gpu_fifo_seen;
    unsigned gpu_fifo_folded;
    uint64_t t0_ns;
} g_hilog = {.lock = PTHREAD_MUTEX_INITIALIZER, .once = PTHREAD_ONCE_INIT};

static _Thread_local int t_in_hilog_cb;

static int hilog_strcasestr(const char* hay, const char* needle) {
    if (!hay || !needle || !*needle) return 0;
    const size_t n = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < n && p[i]) {
            unsigned char a = (unsigned char)p[i], b = (unsigned char)needle[i];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if (a != b) break;
            ++i;
        }
        if (i == n) return 1;
    }
    return 0;
}

static int hilog_is_noise(const char* tag, const char* msg) {
    static const char* const kNoiseTags[] = {
        "AudioLogUtils", "AceTheme", "Vsync", "RdbStoreManager", "SilentProxy", "ConnectionPool",
        "AppCrashPolicy", "EventPolicyUtils", "Store", "UIAbility", "Ability", "WMS", "WMSLife",
        "WMSLayout", "WMSAttribute", "WMSPc", "WindowSceneSessionImpl", "WindowSessionImpl",
        "ACE_UIContent", "Ace", "AceUIEvent", "AceAppBar", "DMS", "IPCWorkThread", "data_share_manager_impl",
        "load_hdi", "InputMethod", "Accessibility", "ResourceManager", "BundleMgr", "AppExecFwk"
    };
    if (!tag) tag = "";
    if (!msg) msg = "";
    for (size_t i = 0; i < sizeof kNoiseTags / sizeof kNoiseTags[0]; ++i)
        if (!strcmp(tag, kNoiseTags[i])) return 1;
    if (!strcmp(tag, "GameController") && strstr(msg, "discard system InputDeviceInfo")) return 1;
    if (!strcmp(tag, "GameSchedule_client") && strstr(msg, "GameScheduleProxy is nullptr")) return 1;
    if (!strcmp(tag, "CONCUR") && strstr(msg, "not set qoslevel")) return 1;
    if (strstr(msg, "Not supported sampleCount") || strstr(msg, "Vertex buffer binding is not continuous") ||
        strstr(msg, "The fence is nullptr") || strstr(msg, "Get a WQ entry not success") ||
        strstr(msg, "alloc work entry fail"))
        return 1;
    return 0;
}

static int hilog_is_interesting_tag(const char* tag, const char* msg) {
    static const char* const kTags[] = {
        "FrameGen", "Fgl", "Fusion", "GraphicsAccelerate", "RenderAccelerate", "XEngine", "XEG",
        "Vulkan", "Maleoon", "Mali", "GPU", "GamePerf", "GameService", "DisplaySync", "Hiai", "NPU",
        "ScarletNX", "OHOS_FG", "Layer"
    };
    if (tag && *tag) {
        for (size_t i = 0; i < sizeof kTags / sizeof kTags[0]; ++i)
            if (hilog_strcasestr(tag, kTags[i])) return 1;
    }
    if (msg && *msg) {
        if (hilog_strcasestr(msg, "FrameGen") || hilog_strcasestr(msg, "Fgl") ||
            hilog_strcasestr(msg, "FusionAware") || hilog_strcasestr(msg, "HMS_FG") ||
            hilog_strcasestr(msg, "100950"))
            return 1;
    }
    return 0;
}

static char hilog_level_char(int level) {
    switch (level) {
        case 3: return 'D';
        case 4: return 'I';
        case 5: return 'W';
        case 6: return 'E';
        case 7: return 'F';
        default: return '?';
    }
}

static void ohos_hilog_cb(int type, int level, unsigned int domain, const char* tag, const char* msg) {
    (void)type;
    if (t_in_hilog_cb) return;
    const char* t = tag ? tag : "";
    const char* m = msg ? msg : "";
    if (hilog_is_noise(t, m)) return;
    /* Capture all matching graphics/FG/XEngine/Vulkan/NPU tags at INFO+ and any non-noise WARN/ERROR/FATAL. */
    const int keep = (level >= 5) || (level >= 4 && hilog_is_interesting_tag(t, m));
    if (!keep) return;

    t_in_hilog_cb = 1;
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;

    pthread_mutex_lock(&g_hilog.lock);
    if (hilog_strcasestr(t, "FrameGeneration") && strstr(m, "NextLayerLoaderFunction")) {
        g_hilog.next_layer_seen++;
        if (g_hilog.next_layer_seen > 5u) {
            if (g_hilog.next_layer_folded != UINT_MAX) g_hilog.next_layer_folded++;
            pthread_mutex_unlock(&g_hilog.lock);
            t_in_hilog_cb = 0;
            return;
        }
    }
    if (hilog_strcasestr(t, "HW_GPU_CPL") && strstr(m, "sched_setscheduler set FIFO failed")) {
        g_hilog.gpu_fifo_seen++;
        if (g_hilog.gpu_fifo_seen > 3u) {
            if (g_hilog.gpu_fifo_folded != UINT_MAX) g_hilog.gpu_fifo_folded++;
            pthread_mutex_unlock(&g_hilog.lock);
            t_in_hilog_cb = 0;
            return;
        }
    }
    if (!g_hilog.t0_ns) g_hilog.t0_ns = now_ns;
    const uint64_t rel_ms = now_ns >= g_hilog.t0_ns ? (now_ns - g_hilog.t0_ns) / 1000000ull : 0;
    char line[768];
    int n = snprintf(line, sizeof line, "[+%6llu.%03llus] %c/%04x/%s: %.640s\n",
                     (unsigned long long)(rel_ms / 1000ull), (unsigned long long)(rel_ms % 1000ull),
                     hilog_level_char(level), domain & 0xffffu, t, m);
    if (n > 0) {
        size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
        for (size_t i = 0; i + 1 < len; ++i)
            if ((unsigned char)line[i] < 32 && line[i] != '\t') line[i] = ' ';
        line[len - 1] = '\n';
        if (!g_hilog.head_full) {
            if (len <= OHOS_HILOG_HEAD_BYTES - g_hilog.head_used) {
                memcpy(g_hilog.head + g_hilog.head_used, line, len);
                g_hilog.head_used += len;
                if (g_hilog.lines != UINT_MAX) g_hilog.lines++;
                pthread_mutex_unlock(&g_hilog.lock);
                t_in_hilog_cb = 0;
                return;
            }
            g_hilog.head_full = 1;
        }
        if (len <= OHOS_HILOG_TAIL_BYTES) {
            if (g_hilog.tail_used + len > OHOS_HILOG_TAIL_BYTES) {
                size_t over = (g_hilog.tail_used + len) - OHOS_HILOG_TAIL_BYTES;
                g_hilog.tail_overwritten_bytes += (uint64_t)over;
                g_hilog.tail_used = OHOS_HILOG_TAIL_BYTES;
            } else {
                g_hilog.tail_used += len;
            }
            size_t first = OHOS_HILOG_TAIL_BYTES - g_hilog.tail_write;
            if (first >= len) {
                memcpy(g_hilog.tail + g_hilog.tail_write, line, len);
                g_hilog.tail_write = (g_hilog.tail_write + len) % OHOS_HILOG_TAIL_BYTES;
            } else {
                memcpy(g_hilog.tail + g_hilog.tail_write, line, first);
                memcpy(g_hilog.tail, line + first, len - first);
                g_hilog.tail_write = len - first;
            }
            if (g_hilog.lines != UINT_MAX) g_hilog.lines++;
        } else if (g_hilog.dropped != UINT_MAX) {
            g_hilog.dropped++;
        }
    }
    pthread_mutex_unlock(&g_hilog.lock);
    t_in_hilog_cb = 0;
}

static void ohos_hilog_install_once(void) {
    void* sym_cb = dlsym(RTLD_DEFAULT, "OH_LOG_SetCallback");
    void* sym_lvl = dlsym(RTLD_DEFAULT, "OH_LOG_SetLogLevel");
    if (!sym_cb) {
        void* h = dlopen("libhilog_ndk.z.so", RTLD_NOW | RTLD_LOCAL);
        if (h) {
            sym_cb = dlsym(h, "OH_LOG_SetCallback");
            if (!sym_lvl) sym_lvl = dlsym(h, "OH_LOG_SetLogLevel");
        }
    }
    if (sym_lvl) {
        OhosLogSetLevelFn fn_lvl = NULL;
        memcpy(&fn_lvl, &sym_lvl, sizeof fn_lvl);
        if (fn_lvl) {
            /* LOG_INFO = 4, PREFER_OPEN_LOG = 2 (hilog/log.h, API 21+) */
            fn_lvl(4, 2);
            g_hilog.level_api = 1;
        }
    }
    if (sym_cb) {
        OhosLogSetCallbackFn fn_cb = NULL;
        memcpy(&fn_cb, &sym_cb, sizeof fn_cb);
        if (fn_cb) {
            fn_cb(ohos_hilog_cb);
            g_hilog.installed = 1;
        }
    }
}

static void ohos_hilog_capture_install(void) { pthread_once(&g_hilog.once, ohos_hilog_install_once); }

static int ohos_hilog_capture_export(int fd, uint64_t* written) {
    char* head_copy = NULL;
    char* tail_copy = NULL;
    size_t head_used = 0, tail_used = 0;
    uint64_t overwritten = 0;
    unsigned lines = 0, dropped = 0, next_folded = 0, gpu_fifo_folded = 0;
    int installed = 0, level_api = 0;
    pthread_mutex_lock(&g_hilog.lock);
    installed = g_hilog.installed;
    level_api = g_hilog.level_api;
    head_used = g_hilog.head_used;
    tail_used = g_hilog.tail_used;
    overwritten = g_hilog.tail_overwritten_bytes;
    lines = g_hilog.lines;
    dropped = g_hilog.dropped;
    next_folded = g_hilog.next_layer_folded;
    gpu_fifo_folded = g_hilog.gpu_fifo_folded;
    if (head_used > 0) {
        head_copy = (char*)malloc(head_used);
        if (head_copy) memcpy(head_copy, g_hilog.head, head_used);
    }
    if (tail_used > 0) {
        tail_copy = (char*)malloc(tail_used);
        if (tail_copy) {
            if (tail_used < OHOS_HILOG_TAIL_BYTES) {
                memcpy(tail_copy, g_hilog.tail, tail_used);
            } else {
                size_t first = OHOS_HILOG_TAIL_BYTES - g_hilog.tail_write;
                memcpy(tail_copy, g_hilog.tail + g_hilog.tail_write, first);
                memcpy(tail_copy + first, g_hilog.tail, g_hilog.tail_write);
            }
        }
    }
    pthread_mutex_unlock(&g_hilog.lock);

    size_t tail_start = 0;
    uint64_t ring_omitted = overwritten;
    if (overwritten > 0 && tail_copy && tail_used > 0) {
        const char* nl = (const char*)memchr(tail_copy, '\n', tail_used);
        if (nl) {
            tail_start = (size_t)(nl - tail_copy) + 1u;
            ring_omitted += (uint64_t)tail_start;
        }
    }

    char hdr[640];
    int n = snprintf(hdr, sizeof hdr,
                     "\nOHOS capability probe: ai_frame_gen=%d hilog_cb=%d hilog_level_api=%d "
                     "captured_lines=%u dropped=%u ring_overwritten_bytes=%" PRIu64 " "
                     "next_layer_folded=%u gpu_fifo_folded=%u\n"
                     "----- hilog-system-capture (current process: 32 KiB head + 96 KiB live tail) -----\n",
                     snx_ohos_probe_ai_frame_gen(), installed, level_api, lines, dropped,
                     ring_omitted, next_folded, gpu_fifo_folded);
    int rc = 0;
    if (n > 0 && write_all(fd, hdr, (size_t)n, written)) rc = -1;
    if (!rc) {
        bool wrote_any = false;
        if (head_copy && head_used > 0) {
            if (write_all(fd, head_copy, head_used, written)) rc = -1;
            wrote_any = true;
        }
        if (!rc && ring_omitted > 0) {
            char gap[256];
            int gn = snprintf(gap, sizeof gap,
                              "[HILOG RING GAP: %" PRIu64 " bytes overwritten between 32 KiB startup head "
                              "and 96 KiB live tail; gpu_fifo_folded=%u]\n",
                              ring_omitted, gpu_fifo_folded);
            if (gn > 0 && write_all(fd, gap, (size_t)gn, written)) rc = -1;
            wrote_any = true;
        }
        if (!rc && tail_copy && tail_used > tail_start) {
            if (write_all(fd, tail_copy + tail_start, tail_used - tail_start, written)) rc = -1;
            wrote_any = true;
        }
        if (!rc && !wrote_any) {
            static const char empty[] = "No matching system HiLog entries captured yet.\n";
            if (write_all(fd, empty, sizeof empty - 1, written)) rc = -1;
        }
    }
    free(tail_copy);
    free(head_copy);
    return rc;
}
#else
static void ohos_hilog_capture_install(void) {}
static int ohos_hilog_capture_export(int fd, uint64_t* written) {
    (void)fd;
    (void)written;
    return 0;
}
#endif

static int fail(char* error, size_t size, const char* what) {
    if (size) snprintf(error, size, "%s: errno=%d (%s)", what, errno, strerror(errno));
    return -1;
}
void gui_harmony_log_io_error(const char* operation, const char* path, int error) {
    int saved = errno;
    char line[1024];
    int n = snprintf(line, sizeof line, "File I/O: operation=%.120s; path=%.720s; errno=%d (%s)\n",
                     operation ? operation : "unknown", path ? path : "", error, strerror(error));
    if (n < 0) { errno = saved; return; }
    size_t size = n > 0 && (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
    /* Paths are metadata; control characters must not manufacture extra diagnostic lines. */
    for (size_t i = 0; i + 1 < size; ++i)
        if ((unsigned char)line[i] < 32 || line[i] == 127) line[i] = '?';
    if (size) line[size - 1] = '\n';
    pthread_mutex_lock(&state.lock);
    if (size < sizeof state.io_errors - state.io_used) {
        memcpy(state.io_errors + state.io_used, line, size);
        state.io_used += size;
        state.io_errors[state.io_used] = 0;
    } else if (state.io_dropped != UINT_MAX) ++state.io_dropped;
    pthread_mutex_unlock(&state.lock);
    errno = saved;
}
static int write_all(int fd, const void* bytes, size_t size, uint64_t* count) {
    const unsigned char* data = bytes;
    while (size) {
        ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (!n) errno = EIO; return -1; }
        if (count) *count += (uint64_t)n;
        data += n;
        size -= (size_t)n;
    }
    return 0;
}
/* Repair interrupted UTF-8 and non-text bytes without expanding the bounded tail. */
static void clean_text(unsigned char* text, size_t size) {
    for (size_t i = 0; i < size;) {
        unsigned char a = text[i];
        if (a < 0x80) {
            if ((!a || a < 32) && a != '\n' && a != '\r' && a != '\t') text[i] = '?';
            if (a == 127) text[i] = '?';
            ++i;
            continue;
        }
        size_t n = a >= 0xc2 && a <= 0xdf ? 2 : a >= 0xe0 && a <= 0xef ? 3 : a >= 0xf0 && a <= 0xf4 ? 4 : 0;
        bool valid = n && n <= size - i;
        for (size_t j = 1; valid && j < n; ++j) valid = (text[i + j] & 0xc0) == 0x80;
        if (valid && n == 3) valid = (a != 0xe0 || text[i + 1] >= 0xa0) && (a != 0xed || text[i + 1] < 0xa0);
        if (valid && n == 4) valid = (a != 0xf0 || text[i + 1] >= 0x90) && (a != 0xf4 || text[i + 1] < 0x90);
        if (valid) i += n;
        else text[i++] = '?';
    }
}
typedef struct {
    uint64_t observed, captured, omitted, after;
    bool clipped, short_read;
} LogSnapshot;
static int read_part(int fd, unsigned char* data, size_t need, off_t offset, size_t* got) {
    *got = 0;
    while (*got < need) {
        ssize_t n = pread(fd, data + *got, need - *got, offset + (off_t)*got);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) break;
        *got += (size_t)n;
    }
    clean_text(data, *got);
    return 0;
}
/* Keep the startup/device information as well as the failure at the end. Never chase a live writer. */
static int snapshot(int fd, size_t limit, unsigned char** bytes, size_t* size, LogSnapshot* info) {
    *bytes = NULL;
    *size = 0;
    memset(info, 0, sizeof *info);
    struct stat file;
    if (fstat(fd, &file)) return -1;
    if (!S_ISREG(file.st_mode) || file.st_size < 0) { errno = EINVAL; return -1; }
    uint64_t total = (uint64_t)file.st_size;
    size_t need = total < limit ? (size_t)total : limit;
    info->observed = info->after = total;
    info->clipped = total > limit;
    unsigned char* data = malloc(need + 256);
    if (!data) return -1;
    size_t used = 0, got = 0;
    if (!info->clipped) {
        if (read_part(fd, data, need, 0, &got)) { free(data); return -1; }
        info->captured = used = got;
        info->short_read = got != need;
    } else {
        size_t head = limit / 4 < LOG_HEAD ? limit / 4 : LOG_HEAD;
        size_t end = limit - head;
        if (read_part(fd, data, head, 0, &got)) { free(data); return -1; }
        info->captured = used = got;
        info->short_read = got != head;
        info->omitted = total - need;
        int n = snprintf((char*)data + used, 256,
                         "\n[EXPORT GAP: omitted=%" PRIu64 " bytes; startup head and final tail retained; "
                         "tail_offset=%" PRIu64 "; boundary may split a line]\n",
                         info->omitted, total - end);
        used += (size_t)n;
        if (read_part(fd, data + used, end, (off_t)(total - end), &got)) { free(data); return -1; }
        info->captured += got;
        info->short_read |= got != end;
        used += got;
    }
    if (!fstat(fd, &file) && file.st_size >= 0) info->after = (uint64_t)file.st_size;
    *bytes = data;
    *size = used;
    return 0;
}
static bool private_path(const char* root, const char* path) {
    size_t n = strlen(root);
    return n && !strncmp(root, path, n) && path[n] == '/' && !strstr(path + n, "/../") &&
           !strstr(path + n, "/./") && !strchr(path, '\n') && !strchr(path, '\r');
}
/* Every path component is opened without following a link. */
static int open_private(const char* root, const char* path) {
    if (!private_path(root, path)) { errno = EPERM; return -1; }
    int directory = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return -1;
    char parts[4096];
    if (strlen(path + strlen(root) + 1) >= sizeof parts) { close(directory); errno = ENAMETOOLONG; return -1; }
    snprintf(parts, sizeof parts, "%s", path + strlen(root) + 1);
    char* at = parts;
    for (;;) {
        char* slash = strchr(at, '/');
        if (slash) *slash = 0;
        if (!*at || !strcmp(at, ".") || !strcmp(at, "..")) { close(directory); errno = EPERM; return -1; }
        int next = openat(directory, at, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (slash ? O_DIRECTORY : O_NONBLOCK));
        int error = errno;
        close(directory);
        errno = error;
        if (next < 0 || !slash) return next;
        directory = next;
        at = slash + 1;
    }
}
static bool read_manifest(const char* root, const char* logs, const char* name, char* output, size_t size) {
    output[0] = 0;
    int directory = open_private(root, logs);
    if (directory < 0) {
        if (errno != ENOENT) gui_harmony_log_io_error("open log manifest directory", logs, errno);
        return false;
    }
    int manifest = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    int open_error = errno;
    close(directory);
    if (manifest < 0) {
        if (open_error != ENOENT) gui_harmony_log_io_error("open log manifest", name, open_error);
        return false;
    }
    struct stat file;
    int status = fstat(manifest, &file);
    int status_error = errno;
    bool valid = !status && S_ISREG(file.st_mode) && file.st_size > 4 && (uint64_t)file.st_size < size;
    ssize_t n = -1;
    if (valid) {
        do { n = pread(manifest, output, (size_t)file.st_size, 0); } while (n < 0 && errno == EINTR);
    }
    int read_error = errno;
    close(manifest);
    if (status) gui_harmony_log_io_error("fstat log manifest", name, status_error);
    else if (!valid) gui_harmony_log_io_error("invalid log manifest size/type", name, EINVAL);
    else if (n < 0) gui_harmony_log_io_error("read log manifest", name, read_error);
    else if (n != file.st_size) gui_harmony_log_io_error("short read of log manifest", name, EIO);
    if (n > 4 && n == file.st_size) {
        output[n] = 0;
        if (strlen(output) == (size_t)n && !memcmp(output + n - 4, ".log", 4) && private_path(root, output)) return true;
        gui_harmony_log_io_error("invalid private log manifest path", name, EINVAL);
    }
    output[0] = 0;
    return false;
}
void gui_harmony_logs_bind(const char* root, const char* logs) {
    ohos_hilog_capture_install();
    if (!root || !logs || strlen(root) >= sizeof state.root || strlen(logs) >= sizeof state.logs || !private_path(root, logs))
        return;
    char runtime[4096], previous[4096], threads[4096] = {0};
    if (read_manifest(root, logs, "game-current.path", runtime, sizeof runtime)) {
        snprintf(threads, sizeof threads, "%s", runtime);
        char* leaf = strrchr(threads, '/');
        if (leaf && (size_t)(leaf - threads) + sizeof "/threads.txt" <= sizeof threads) strcpy(leaf, "/threads.txt");
        else threads[0] = 0;
    }
    read_manifest(root, logs, "game-previous.path", previous, sizeof previous);
    pthread_mutex_lock(&state.lock);
    if (!state.started_at) state.started_at = time(NULL);
    snprintf(state.root, sizeof state.root, "%s", root);
    snprintf(state.logs, sizeof state.logs, "%s", logs);
    snprintf(state.runtime, sizeof state.runtime, "%s", runtime);
    snprintf(state.previous_runtime, sizeof state.previous_runtime, "%s", previous);
    snprintf(state.threads, sizeof state.threads, "%s", threads);
    pthread_mutex_unlock(&state.lock);
}
typedef struct {
    char name[256];
    uint64_t size;
} ArchiveEntry;
static bool is_archive_match(const char* name, const char* prefix) {
    size_t plen = strlen(prefix);
    size_t len = strlen(name);
    return len > plen + 5 && !strncmp(name, prefix, plen) && name[plen] == '-' &&
           !strcmp(name + len - 4, ".log");
}
static int compare_archive_entry(const void* a, const void* b) {
    const ArchiveEntry* ea = a;
    const ArchiveEntry* eb = b;
    return strcmp(ea->name, eb->name);
}
static int open_archive_dir(int logs_dir, bool create) {
    if (create && mkdirat(logs_dir, ARCHIVE_DIR_NAME, 0700) && errno != EEXIST) return -1;
    return openat(logs_dir, ARCHIVE_DIR_NAME, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}
static void collect_archive_entries(int archive_dir, const char* prefix, ArchiveEntry** out_entries, size_t* out_count) {
    *out_entries = NULL;
    *out_count = 0;
    int scan_fd = openat(archive_dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (scan_fd < 0) return;
    DIR* dir = fdopendir(scan_fd);
    if (!dir) { close(scan_fd); return; }
    ArchiveEntry* entries = NULL;
    size_t count = 0, capacity = 0;
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        const char* name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || strlen(name) >= sizeof entries[0].name) continue;
        bool matched = prefix ? is_archive_match(name, prefix)
                              : (is_archive_match(name, "session") || is_archive_match(name, "runtime"));
        if (!matched) continue;
        struct stat st;
        if (fstatat(archive_dir, name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode) || st.st_size < 0) continue;
        if (count == capacity) {
            size_t next_cap = capacity ? capacity * 2 : 16;
            ArchiveEntry* grown = realloc(entries, next_cap * sizeof *grown);
            if (!grown) break;
            entries = grown;
            capacity = next_cap;
        }
        snprintf(entries[count].name, sizeof entries[count].name, "%s", name);
        entries[count].size = (uint64_t)st.st_size;
        ++count;
    }
    closedir(dir);
    if (count > 1) qsort(entries, count, sizeof entries[0], compare_archive_entry);
    *out_entries = entries;
    *out_count = count;
}
static void prune_archive(int archive_dir, const char* prefix, size_t keep) {
    ArchiveEntry* entries = NULL;
    size_t count = 0;
    collect_archive_entries(archive_dir, prefix, &entries, &count);
    if (count > keep) {
        for (size_t i = 0; i < count - keep; ++i) unlinkat(archive_dir, entries[i].name, 0);
    }
    free(entries);
}
static void archive_write_bytes(int logs_dir, const char* prefix, const unsigned char* bytes, size_t size) {
    if (!prefix || !bytes || !size) return;
    int archive_dir = open_archive_dir(logs_dir, true);
    if (archive_dir < 0) return;
    time_t now = time(NULL);
    struct tm utc = {0};
    if (!gmtime_r(&now, &utc)) { close(archive_dir); return; }
    unsigned seq;
    pthread_mutex_lock(&state.lock);
    if (now != state.archive_sec) {
        state.archive_sec = now;
        state.archive_seq = 0;
    }
    seq = state.archive_seq++;
    pthread_mutex_unlock(&state.lock);
    char name[96] = {0};
    int fd = -1;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        int n = snprintf(name, sizeof name, "%s-%04d%02d%02d-%02d%02d%02d-%03u.log", prefix,
                         utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                         utc.tm_hour, utc.tm_min, utc.tm_sec, seq + attempt);
        if (n < 0 || (size_t)n >= sizeof name) break;
        fd = openat(archive_dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd >= 0) {
        if (write_all(fd, bytes, size, NULL)) unlinkat(archive_dir, name, 0);
        close(fd);
        prune_archive(archive_dir, prefix, ARCHIVE_KEEP_COUNT);
    }
    close(archive_dir);
}
static void archive_file_at(int logs_dir, const char* file_name, const char* prefix) {
    int input = openat(logs_dir, file_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (input < 0) return;
    struct stat st;
    if (!fstat(input, &st) && S_ISREG(st.st_mode) && st.st_size > 0) {
        unsigned char* bytes = NULL;
        size_t size = 0;
        LogSnapshot info;
        if (!snapshot(input, LOG_LIMIT, &bytes, &size, &info) && size > 0)
            archive_write_bytes(logs_dir, prefix, bytes, size);
        free(bytes);
    }
    close(input);
}
static void previous_tail(int directory, const char* root, const char* source, const char* name,
                          const char* archive_prefix) {
    int input = open_private(root, source);
    int open_error = errno;
    unsigned char* bytes = NULL;
    size_t size = 0;
    LogSnapshot info;
    unlinkat(directory, name, 0);
    if (input < 0) {
        if (open_error != ENOENT) gui_harmony_log_io_error("open previous log snapshot", source, open_error);
        return;
    }
    if (!snapshot(input, LOG_LIMIT, &bytes, &size, &info)) {
        int output = openat(directory, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (output >= 0) {
            char meta[256];
            int n = snprintf(meta, sizeof meta,
                             "[Previous-session snapshot: observed=%" PRIu64 "; captured=%" PRIu64
                             "; omitted=%" PRIu64 "; short_read=%d; size_after=%" PRIu64 "]\n",
                             info.observed, info.captured, info.omitted, info.short_read, info.after);
            if (write_all(output, meta, (size_t)n, NULL) || write_all(output, bytes, size, NULL)) {
                gui_harmony_log_io_error("write previous log snapshot", source, errno);
                unlinkat(directory, name, 0);
            }
            if (close(output)) gui_harmony_log_io_error("close previous log snapshot", source, errno);
        } else gui_harmony_log_io_error("create previous log snapshot", source, errno);
        if (archive_prefix && info.observed > 0 && size > 0)
            archive_write_bytes(directory, archive_prefix, bytes, size);
    } else gui_harmony_log_io_error("read previous log snapshot", source, errno);
    free(bytes);
    close(input);
}
int gui_harmony_logs_prepare(const char* root, const char* logs, char* error, size_t error_size) {
    ohos_hilog_capture_install();
    if (!root || !logs || strlen(root) >= sizeof state.root || strlen(logs) >= sizeof state.logs || !private_path(root, logs)) {
        errno = EINVAL;
        return fail(error, error_size, "Invalid private log folder");
    }
    int directory = open_private(root, logs);
    if (directory < 0) return fail(error, error_size, "Cannot open the private log folder");
    /* The last game's log is copied before that game can rotate it in this session. */
    char previous[4096];
    if (read_manifest(root, logs, "game-current.path", previous, sizeof previous)) {
        previous_tail(directory, root, previous, "runtime-previous.log", "runtime");
        char thread_path[4096];
        snprintf(thread_path, sizeof thread_path, "%s", previous);
        char* leaf = strrchr(thread_path, '/');
        if (leaf && strlen(thread_path) - strlen(leaf) + sizeof "/threads.txt" < sizeof thread_path) {
            strcpy(leaf, "/threads.txt");
            previous_tail(directory, root, thread_path, "threads-previous.txt", NULL);
        }
        if (renameat(directory, "game-current.path", directory, "game-previous.path"))
            gui_harmony_log_io_error("preserve previous game manifest", logs, errno);
    } else read_manifest(root, logs, "game-previous.path", previous, sizeof previous);
    archive_file_at(directory, "session-current.log", "session");
    const char* names[][2] = {{"session-current.log", "session-previous.log"}, {"driver-current.log", "driver-previous.log"}};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
        if (renameat(directory, names[i][0], directory, names[i][1]) && errno != ENOENT) {
            close(directory);
            return fail(error, error_size, "Cannot rotate a session log");
        }
    close(directory);
    pthread_mutex_lock(&state.lock);
    if (!state.started_at) state.started_at = time(NULL);
    snprintf(state.root, sizeof state.root, "%s", root);
    snprintf(state.logs, sizeof state.logs, "%s", logs);
    state.runtime[0] = state.threads[0] = 0;
    snprintf(state.previous_runtime, sizeof state.previous_runtime, "%s", previous);
    pthread_mutex_unlock(&state.lock);
    return 0;
}
void gui_harmony_log_driver(const char* data, size_t size) {
    char logs[4096];
    pthread_mutex_lock(&state.lock);
    snprintf(logs, sizeof logs, "%s", state.logs);
    pthread_mutex_unlock(&state.lock);
    if (!*logs || !size) return;
    int directory = open(logs, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) { gui_harmony_log_io_error("open driver log directory", logs, errno); return; }
    int fd = openat(directory, "driver-current.log", O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    int error = errno;
    close(directory);
    if (fd < 0) { gui_harmony_log_io_error("open driver-current.log", logs, error); return; }
    if (write_all(fd, data, size, NULL)) gui_harmony_log_io_error("write driver-current.log", logs, errno);
    if (close(fd)) gui_harmony_log_io_error("close driver-current.log", logs, errno);
}
/* Previous-session snapshots have already been preserved by logs_prepare.
   A game that exits before its first periodic thread dump must not inherit a
   prior game's threads.txt. Replace it atomically with explicit provenance. */
static void begin_threads(const char* root, const char* folder, unsigned long serial) {
    int directory = !strcmp(root, folder) ? open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) :
                                          open_private(root, folder);
    if (directory < 0) { gui_harmony_log_io_error("open thread snapshot directory", folder, errno); return; }
    char temporary[128], marker[256];
    int fd = -1;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        snprintf(temporary, sizeof temporary, ".threads-pending.%ld.%lu.%u.tmp", (long)getpid(), serial, attempt);
        fd = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) gui_harmony_log_io_error("create thread snapshot marker", folder, errno);
    else {
        int n = snprintf(marker, sizeof marker,
            "Thread snapshot: status=pending; pid=%ld; unix_time=%lld; game_start_serial=%lu\n"
            "No guest thread snapshot has been captured for this run.\n", (long)getpid(), (long long)time(NULL), serial);
        const char* operation = NULL;
        int error = 0;
        if (write_all(fd, marker, (size_t)n, NULL)) { operation = "write thread snapshot marker"; error = errno; }
        if (!error && fsync(fd)) { operation = "sync thread snapshot marker"; error = errno; }
        if (close(fd) && !error) { operation = "close thread snapshot marker"; error = errno; }
        if (!error && renameat(directory, temporary, directory, "threads.txt")) {
            operation = "publish thread snapshot marker"; error = errno;
        }
        if (error) {
            gui_harmony_log_io_error(operation, folder, error);
            if (unlinkat(directory, temporary, 0)) gui_harmony_log_io_error("remove thread snapshot staging", folder, errno);
        } else if (fsync(directory)) gui_harmony_log_io_error("sync thread snapshot directory", folder, errno);
    }
    close(directory);
}
void gui_harmony_game_log(const char* directory, const char* name) {
    char path[4096], threads[4096], logs[4096], root[4096];
    unsigned long serial;
    if (!directory || !name || !*name || strchr(name, '/') || strchr(name, '\\') || strchr(name, '\n')) return;
    size_t length = strlen(directory);
    while (length && directory[length - 1] == '/') --length;
    if (!length || length > 4000) return;
    int n = snprintf(path, sizeof path, "%.*s/%s.log", (int)length, directory, name);
    int m = snprintf(threads, sizeof threads, "%.*s/threads.txt", (int)length, directory);
    if (n < 0 || (size_t)n >= sizeof path || m < 0 || (size_t)m >= sizeof threads) return;
    pthread_mutex_lock(&state.lock);
    snprintf(root, sizeof root, "%s", state.root);
    snprintf(logs, sizeof logs, "%s", state.logs);
    serial = ++state.manifest_serial;
    if (private_path(root, path)) {
        snprintf(state.runtime, sizeof state.runtime, "%s", path);
        snprintf(state.threads, sizeof state.threads, "%s", threads);
    }
    pthread_mutex_unlock(&state.lock);
    if (!private_path(root, path) || !*logs) return;
    char folder[4096];
    snprintf(folder, sizeof folder, "%.*s", (int)length, directory);
    begin_threads(root, folder, serial);
    int dir = open(logs, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) { gui_harmony_log_io_error("open game log manifest directory", logs, errno); return; }
    char temporary[128];
    int fd = -1;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        snprintf(temporary, sizeof temporary, ".game-current.%ld.%lu.%u.tmp", (long)getpid(), serial, attempt);
        fd = openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) gui_harmony_log_io_error("create game-current.path staging", logs, errno);
    else {
        const char* operation = NULL;
        int error = 0;
        if (write_all(fd, path, strlen(path), NULL)) { operation = "write game-current.path staging"; error = errno; }
        if (!error && fsync(fd)) { operation = "fsync game-current.path staging"; error = errno; }
        if (close(fd) && !error) { operation = "close game-current.path staging"; error = errno; }
        if (!error && renameat(dir, temporary, dir, "game-current.path")) {
            operation = "renameat game-current.path"; error = errno;
        }
        if (error) {
            gui_harmony_log_io_error(operation, logs, error);
            if (unlinkat(dir, temporary, 0)) gui_harmony_log_io_error("unlink game manifest staging", logs, errno);
        } else if (fsync(dir)) gui_harmony_log_io_error("fsync game manifest directory", logs, errno);
    }
    close(dir);
}
typedef struct {
    char root[4096], logs[4096], runtime[4096], previous_runtime[4096], threads[4096];
    char gpu[4][4096], gpu_label[4][80];
    unsigned gpu_count;
} ExportPaths;
static void capture_paths(ExportPaths* paths, const char* runtime, const char* owner, time_t started_at) {
    if (!*runtime) return;
    const char* slash = strrchr(runtime, '/');
    if (!slash) return;
    char path[4096];
    int n = snprintf(path, sizeof path, "%.*s/gpu-diagnostics/current", (int)(slash - runtime), runtime);
    if (n < 0 || (size_t)n >= sizeof path) return;
    if (started_at <= 0) return;
    char session_path[4096];
    int m = snprintf(session_path, sizeof session_path, "%s/session.txt", path);
    if (m < 0 || (size_t)m >= sizeof session_path) return;
    int fd = open_private(paths->root, session_path);
    if (fd < 0) return;
    struct stat st;
    if (!fstat(fd, &st) && st.st_mtime >= started_at) {
        unsigned j;
        for (j = 0; j < paths->gpu_count; ++j) if (!strcmp(path, paths->gpu[j])) break;
        if (j == paths->gpu_count) {
            snprintf(paths->gpu[j], sizeof paths->gpu[j], "%s", path);
            snprintf(paths->gpu_label[j], sizeof paths->gpu_label[j], "%s/gpu-diagnostics/current", owner);
            ++paths->gpu_count;
        }
    }
    close(fd);
}
/* Only these named diagnostics are exported: no recursive scan of a game, key or save directory. */
static bool export_source(const ExportPaths* paths, unsigned i, char* path, size_t path_size,
                          char* label, size_t label_size, size_t* limit) {
    const char* files[] = {"session-current.log", "session-previous.log", "driver-current.log", "driver-previous.log",
                          "runtime-previous.log", "threads-previous.txt", "runtime-current.log", "threads-current.txt",
                          GUI_HARMONY_SYSTEM_EVENTS_CURRENT, GUI_HARMONY_SYSTEM_EVENTS_PREVIOUS,
                          GUI_HARMONY_SYSTEM_CRASH_CURRENT, GUI_HARMONY_SYSTEM_CRASH_PREVIOUS};
    _Static_assert(sizeof files / sizeof files[0] == BASE_LOG_COUNT, "keep GPU capture indices after named logs");
    int n;
    if (i < BASE_LOG_COUNT) {
        *limit = i >= 10 ? GUI_HARMONY_SYSTEM_CRASH_LIMIT : i >= 8 ? GUI_HARMONY_SYSTEM_EVENTS_LIMIT : LOG_LIMIT;
        snprintf(label, label_size, "%s", files[i]);
        if (i < 6 || i >= 8) {
            if (!*paths->logs) return false;
            n = snprintf(path, path_size, "%s/%s", paths->logs, files[i]);
        } else n = snprintf(path, path_size, "%s", i == 6 ? paths->runtime : paths->threads);
    } else {
        unsigned group = (i - BASE_LOG_COUNT) / (GPU_CAPTURE_SLOTS + 1), slot = (i - BASE_LOG_COUNT) % (GPU_CAPTURE_SLOTS + 1);
        char leaf[40];
        if (!slot) snprintf(leaf, sizeof leaf, "session.txt");
        else snprintf(leaf, sizeof leaf, "capture-%03u.txt", slot - 1);
        *limit = GPU_CAPTURE_LIMIT;
        snprintf(label, label_size, "%s/%s", paths->gpu_label[group], leaf);
        n = snprintf(path, path_size, "%s/%s", paths->gpu[group], leaf);
    }
    return n > 0 && (size_t)n < path_size;
}
static int export_archive_index(int fd, const ExportPaths* paths, uint64_t* written) {
    static const char section[] = "\n----- archived-logs (index) -----\n";
    static const char empty[] = "No archived session/runtime logs yet.\n";
    if (write_all(fd, section, sizeof section - 1, written)) return -1;
    ArchiveEntry* entries = NULL;
    size_t count = 0;
    if (*paths->root && *paths->logs) {
        int logs_dir = open_private(paths->root, paths->logs);
        if (logs_dir >= 0) {
            int archive_dir = open_archive_dir(logs_dir, false);
            close(logs_dir);
            if (archive_dir >= 0) {
                collect_archive_entries(archive_dir, NULL, &entries, &count);
                close(archive_dir);
            }
        }
    }
    int status = 0;
    if (!count) {
        status = write_all(fd, empty, sizeof empty - 1, written);
    } else {
        for (size_t i = 0; i < count; ++i) {
            char line[320];
            int n = snprintf(line, sizeof line, "%s (%" PRIu64 " bytes)\n", entries[i].name, entries[i].size);
            if (n > 0 && (size_t)n < sizeof line && write_all(fd, line, (size_t)n, written)) {
                status = -1;
                break;
            }
        }
    }
    free(entries);
    return status;
}
int gui_harmony_logs_export(int fd, const char* diagnostic, uint64_t* written, char* error, size_t error_size) {
    ExportPaths paths = {0};
    char io_errors[8192];
    unsigned io_dropped;
    *written = 0;
    if (error_size) error[0] = 0;
    struct stat output;
    if (fstat(fd, &output)) return fail(error, error_size, "Cannot inspect the export destination");
    int output_flags = fcntl(fd, F_GETFL);
    if (output_flags < 0) return fail(error, error_size, "Cannot inspect export destination access");
    if (!S_ISREG(output.st_mode) || (output_flags & O_ACCMODE) == O_RDONLY) {
        errno = EINVAL;
        return fail(error, error_size, "The export destination must be a writable regular file");
    }
#if defined(__OHOS__)
    /* If single-frame probe is armed in settings while a game is presenting, capture the current frame first. */
    snx_ohos_frame_probe_trigger_and_wait(1500);
#endif
    pthread_mutex_lock(&state.lock);
    time_t started_at = state.started_at;
    snprintf(paths.root, sizeof paths.root, "%s", state.root);
    snprintf(paths.logs, sizeof paths.logs, "%s", state.logs);
    snprintf(paths.runtime, sizeof paths.runtime, "%s", state.runtime);
    snprintf(paths.previous_runtime, sizeof paths.previous_runtime, "%s", state.previous_runtime);
    snprintf(paths.threads, sizeof paths.threads, "%s", state.threads);
    memcpy(io_errors, state.io_errors, sizeof io_errors);
    io_dropped = state.io_dropped;
    pthread_mutex_unlock(&state.lock);
    capture_paths(&paths, paths.runtime, "current-game", started_at);
    capture_paths(&paths, paths.previous_runtime, "previous-game", started_at);
    unsigned sources = BASE_LOG_COUNT + paths.gpu_count * (GPU_CAPTURE_SLOTS + 1);
    /* Refuse a destination that aliases a source before truncating anything. */
    for (unsigned i = 0; i < sources; ++i) {
        char path[4096], label[160];
        size_t limit;
        if (!export_source(&paths, i, path, sizeof path, label, sizeof label, &limit)) continue;
        int input = open_private(paths.root, path);
        if (input < 0) continue;
        struct stat source;
        bool same = !fstat(input, &source) && source.st_dev == output.st_dev && source.st_ino == output.st_ino;
        close(input);
        if (same) { errno = EINVAL; return fail(error, error_size, "The destination is a source log"); }
    }
    if (lseek(fd, 0, SEEK_SET) < 0 || ftruncate(fd, 0)) return fail(error, error_size, "Cannot start the log export");
    struct utsname system = {0};
    uname(&system);
    char header[12288];
    int length = snprintf(header, sizeof header,
        "ScarletNX HarmonyOS diagnostic export v2\nCompiler: %s\nSystem: %s %s %s\nPage size: %ld\n"
        "Export process: pid=%ld; unix_time=%lld\n"
        "Log policy: 16 MiB per log; oversized logs keep a 512 KiB startup head and final tail, with explicit gaps.\n"
        "GPU capture policy: off by default; only when pipeline capture is enabled and generated a capture in this "
        "session, the current run is included; up to 64 captures per run, 512 KiB per capture; actual translated "
        "SPIR-V is hex encoded; up to 8 slots per run retain failed-translation inputs (Maxwell/SM86 code and "
        "translation context). No game containers, keys or saves are exported.\n"
        "OS event policy: own-app HiAppEvent metadata only; 512 KiB current + previous, rotated by size across restarts; "
        "core preserves selected complete JSON fields up to 16 KiB (2 MiB bounded input scan); "
        "params_json retains a 64 KiB raw prefix with explicit truncation. Receiver PID is not the failed PID. "
        "APP_CRASH reports: only the own-app reported sandbox file; header/fault-thread/Registers/Maps selected, "
        "512 KiB current + previous, 5 MiB source scan; missing sections and gaps are explicit. "
        "Raw register memory and unrelated report sections are not copied. "
        "Delivery is asynchronous; absent events do not establish no fault.\n"
        "Session/runtime text may repeat the same events; count by session and timestamp, not by copies.\n"
        "A snapshot can change while exporting; sizes, omitted bytes and short reads are reported per file.\n"
        "A successful build/import does not establish game compatibility.\n\nArkTS / device diagnostic:\n%s\n",
        __VERSION__, system.sysname, system.release, system.machine, sysconf(_SC_PAGESIZE), (long)getpid(),
        (long long)time(NULL), diagnostic ? diagnostic : "");
    if (length < 0 || (size_t)length >= sizeof header) { errno = EINVAL; return fail(error, error_size, "Diagnostic is too long"); }
    clean_text((unsigned char*)header, (size_t)length);
    if (write_all(fd, header, (size_t)length, written)) return fail(error, error_size, "Cannot write the export header");
    length = snprintf(header, sizeof header, "\nNative file-operation diagnostics (current process; omitted=%u):\n", io_dropped);
    if (write_all(fd, header, (size_t)length, written) ||
        write_all(fd, *io_errors ? io_errors : "No recorded log I/O errors.\n",
                  *io_errors ? strlen(io_errors) : sizeof "No recorded log I/O errors.\n" - 1, written))
        return fail(error, error_size, "Cannot write native file-operation diagnostics");
    if (ohos_hilog_capture_export(fd, written))
        return fail(error, error_size, "Cannot write system HiLog capture");
    unsigned present = 0, absent = 0, unused_slots = 0, unavailable = 0, clipped = 0, short_reads = 0, captures = 0;
    for (unsigned i = 0; i < sources; ++i) {
        char path[4096], label[160];
        size_t limit;
        if (!export_source(&paths, i, path, sizeof path, label, sizeof label, &limit)) continue;
        int input = open_private(paths.root, path);
        if (input < 0) {
            int source_error = errno;
            if (source_error == ENOENT) {
                /* Individual capture slots need not exist, but a missing session manifest is material. */
                if (i >= BASE_LOG_COUNT && (i - BASE_LOG_COUNT) % (GPU_CAPTURE_SLOTS + 1)) { ++unused_slots; continue; }
                ++absent;
            } else ++unavailable;
            length = snprintf(header, sizeof header,
                              "\n----- %s (unavailable) -----\noperation=open log; path=%s; errno=%d (%s)\n",
                              label, path, source_error, strerror(source_error));
            if (write_all(fd, header, (size_t)length, written)) return fail(error, error_size, "Cannot write a source-log diagnostic");
            continue;
        }
        struct stat source;
        if (fstat(input, &source)) {
            ++unavailable;
            int source_error = errno;
            close(input);
            length = snprintf(header, sizeof header,
                              "\n----- %s (unavailable) -----\noperation=fstat log; errno=%d (%s)\n",
                              label, source_error, strerror(source_error));
            if (write_all(fd, header, (size_t)length, written)) return fail(error, error_size, "Cannot write a source-log diagnostic");
            continue;
        }
        if (source.st_dev == output.st_dev && source.st_ino == output.st_ino) {
            close(input);
            errno = EINVAL;
            return fail(error, error_size, "A diagnostic source became the export destination");
        }
        unsigned char* bytes = NULL;
        size_t size = 0;
        LogSnapshot info;
        int result = snapshot(input, limit, &bytes, &size, &info);
        int source_error = errno;
        close(input);
        length = snprintf(header, sizeof header, "\n----- %s%s -----\n", label,
                          result ? " (unavailable)" : info.clipped || info.short_read ? " (INCOMPLETE SNAPSHOT)" : "");
        if (result) {
            ++unavailable;
            length += snprintf(header + length, sizeof header - (size_t)length,
                               "operation=read log snapshot; errno=%d (%s)\n", source_error, strerror(source_error));
        } else {
            ++present;
            clipped += info.clipped;
            short_reads += info.short_read;
            if (i >= BASE_LOG_COUNT && (i - BASE_LOG_COUNT) % (GPU_CAPTURE_SLOTS + 1)) ++captures;
            length += snprintf(header + length, sizeof header - (size_t)length,
                               "[Source snapshot: observed=%" PRIu64 "; captured=%" PRIu64 "; omitted=%" PRIu64
                               "; short_read=%d; size_after=%" PRIu64 "; source=%s]\n",
                               info.observed, info.captured, info.omitted, info.short_read, info.after, path);
        }
        if (write_all(fd, header, (size_t)length, written) || (!result && write_all(fd, bytes, size, written)) ||
            write_all(fd, "\n", 1, written)) {
            free(bytes);
            return fail(error, error_size, "Cannot write the log export");
        }
        free(bytes);
    }
    if (export_archive_index(fd, &paths, written)) return fail(error, error_size, "Cannot write archived log index");
    length = snprintf(header, sizeof header,
                      "\nExport summary: files=%u; GPU_captures=%u; absent_logs_or_manifests=%u; "
                      "unused_capture_slots=%u; unavailable=%u; "
                      "clipped=%u; short_reads=%u; bytes_before_summary=%" PRIu64 "\n"
                      "Capture absence, INCOMPLETE markers or missing completion records are diagnostic gaps, "
                      "not evidence that an operation succeeded.\n",
                      present, captures, absent, unused_slots, unavailable, clipped, short_reads, *written);
    if (write_all(fd, header, (size_t)length, written)) return fail(error, error_size, "Cannot write export summary");
    if (ftruncate(fd, (off_t)*written)) return fail(error, error_size, "Cannot finalize the log export size");
    if (fsync(fd)) return fail(error, error_size, "Cannot finish the log export");
    return 0;
}
