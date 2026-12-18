/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _POSIX_C_SOURCE 200809L
#include "harmony_system_events.h"
#include "harmony_log.h"
#include <bundle/native_interface_bundle.h>
#include <hiappevent/hiappevent.h>
#include <hiappevent/hiappevent_event.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* API12 watcher functions also work on the app's API16 minimum. APP_KILLED is
   an API20 event name, not a call to an API20 function; its newer optional
   fields (including API26 last_exit_detail_info) are retained without assuming
   their presence. The OS scopes this public subscription to the current app. */
static const char* const event_names[] = {
    EVENT_APP_CRASH, EVENT_APP_FREEZE, EVENT_RESOURCE_OVERLIMIT, "APP_KILLED"
};
enum { PARAM_LIMIT = 64 * 1024, CORE_LIMIT = 16 * 1024, PARAM_SCAN_LIMIT = 2 * 1024 * 1024,
       REPORT_SCAN_LIMIT = 5 * 1024 * 1024, CALLBACK_EVENTS = 64, CALLBACK_GROUPS = 32 };
enum { REG_NOT_STARTED, REG_PENDING, REG_COMPLETE, REG_WORKER_FAILED };
static _Atomic int registration = REG_NOT_STARTED;
static struct {
    pthread_mutex_t lock;
    HiAppEvent_Watcher* watcher;
    char root[4096], bundle[256];
    int directory, create, filters[4], receive, add, last_io_error, worker_error;
    uint64_t callbacks, received, saved, omitted, truncated, io_errors, rotations;
    uint64_t reports_saved, reports_failed;
} state = {.lock = PTHREAD_MUTEX_INITIALIZER, .directory = -1, .create = -999,
           .filters = {-999, -999, -999, -999}, .receive = -999, .add = -999};

static uint64_t milliseconds(void) {
    struct timespec now;
    return !clock_gettime(CLOCK_REALTIME, &now) ? (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 : 0;
}
static const char* registration_name(void) {
    int phase = atomic_load_explicit(&registration, memory_order_relaxed);
    return phase == REG_NOT_STARTED ? "not_started" : phase == REG_PENDING ? "pending" :
           phase == REG_COMPLETE ? "complete" : "worker_failed";
}
static void io_error(const char* operation, int error) {
    /* Called under our mutex; the log exporter never takes this mutex while
       holding its own. Keep the failure visible even if the file is unwritable. */
    state.last_io_error = error;
    ++state.io_errors;
    gui_harmony_log_io_error(operation, GUI_HARMONY_SYSTEM_EVENTS_CURRENT, error);
}
static int event_index(const char* name) {
    if (name) for (unsigned i = 0; i < 4; ++i) if (!strcmp(name, event_names[i])) return (int)i;
    return -1;
}
static int current_file(void) {
    int fd = openat(state.directory, GUI_HARMONY_SYSTEM_EVENTS_CURRENT,
                    O_WRONLY | O_CREAT | O_APPEND | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct stat file;
    int result = fstat(fd, &file);
    if (result || !S_ISREG(file.st_mode) || file.st_nlink != 1 || file.st_size < 0) {
        int error = result ? errno : EINVAL;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}
/* One complete NDJSON record, serialized against other callbacks. Retention
   rotates only by size, never on restart; late OS events survive log startup. */
static bool persist(const char* record, size_t size) {
    if (state.directory < 0) { io_error("persist OS event: private directory unavailable", EBADF); return false; }
    int fd = current_file();
    if (fd < 0) { io_error("open OS event log", errno); return false; }
    struct stat file;
    if (fstat(fd, &file)) { int error = errno; close(fd); io_error("inspect OS event log", error); return false; }
    if (size > GUI_HARMONY_SYSTEM_EVENTS_LIMIT) { close(fd); io_error("OS event record exceeds bound", EFBIG); return false; }
    if ((uint64_t)file.st_size + size > GUI_HARMONY_SYSTEM_EVENTS_LIMIT) {
        close(fd);
        if (renameat(state.directory, GUI_HARMONY_SYSTEM_EVENTS_CURRENT,
                     state.directory, GUI_HARMONY_SYSTEM_EVENTS_PREVIOUS)) {
            io_error("rotate OS event log", errno); return false;
        }
        ++state.rotations;
        fd = current_file();
        if (fd < 0) { io_error("create rotated OS event log", errno); return false; }
        file.st_size = 0;
    }
    size_t used = 0;
    while (used < size) {
        ssize_t written = write(fd, record + used, size - used);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            int error = written ? errno : EIO;
            /* Preserve complete earlier records when storage fills midway. */
            if (ftruncate(fd, file.st_size)) io_error("rollback partial OS event record", errno);
            close(fd);
            io_error("write OS event record", error);
            return false;
        }
        used += (size_t)written;
    }
    bool ok = true;
    if (fsync(fd)) { io_error("sync OS event log", errno); ok = false; }
    if (close(fd)) { io_error("close OS event log", errno); ok = false; }
    if (fsync(state.directory)) { io_error("sync OS event log directory", errno); ok = false; }
    return ok;
}
static void snapshot_locked(char* output, size_t size) {
    snprintf(output, size,
        "HiAppEvent: receiver_pid=%ld; registration=%s; worker_error=%d; create=%d; "
        "filters[crash,freeze,overlimit,killed]=%d,%d,%d,%d; "
        "on_receive=%d; add=%d; callbacks=%" PRIu64 "; received=%" PRIu64 "; saved=%" PRIu64
        "; omitted=%" PRIu64 "; truncated=%" PRIu64 "; io_errors=%" PRIu64 "; last_errno=%d; rotations=%" PRIu64
        "; reports_saved=%" PRIu64 "; reports_failed=%" PRIu64
        "; -999=not_called; async_delivery; APP_KILLED_requires_API20; no_event_does_not_establish_no_fault",
        (long)getpid(), registration_name(), state.worker_error, state.create,
        state.filters[0], state.filters[1], state.filters[2], state.filters[3],
        state.receive, state.add, state.callbacks, state.received, state.saved, state.omitted, state.truncated,
        state.io_errors, state.last_io_error, state.rotations, state.reports_saved, state.reports_failed);
}
void gui_harmony_system_events_snapshot(char* output, size_t size) {
    if (!output || !size) return;
    int result = pthread_mutex_trylock(&state.lock);
    if (result) {
        /* This snapshot is called before queuing the N-API export worker. Do
           not make the UI wait behind callback disk writes or fsync. */
        snprintf(output, size, "HiAppEvent: receiver_pid=%ld; registration=%s; snapshot=busy; lock_result=%d; "
                 "counters_unavailable; async_delivery; no_event_does_not_establish_no_fault",
                 (long)getpid(), registration_name(), result);
        return;
    }
    snapshot_locked(output, size);
    pthread_mutex_unlock(&state.lock);
}
/* Escape the SDK's JSON text as a JSON string. This preserves nested fields
   verbatim while preventing newlines/quotes from forging diagnostic records. */
static size_t escaped(char* output, const char* input, size_t size) {
    static const char hex[] = "0123456789abcdef";
    size_t used = 0;
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)input[i];
        if (c == '"' || c == '\\') { output[used++] = '\\'; output[used++] = (char)c; }
        else if (c < 32 || c == 127) {
            memcpy(output + used, "\\u00", 4); used += 4;
            output[used++] = hex[c >> 4]; output[used++] = hex[c & 15];
        } else output[used++] = (char)c;
    }
    return used;
}

/* A bounded JSON scanner, not a substring search: strings, nesting and value
   boundaries are checked before selected values become a new JSON object.
   Bulk thread/hilog arrays are skipped, so late PID/time/uuid fields survive
   the separate 64 KiB raw-prefix limit. No SDK callback pointer is retained. */
static const char* json_space(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
    return p;
}
static int hex_digit(unsigned char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
static const char* json_string(const char* p, const char* end) {
    if (p == end || *p++ != '"') return NULL;
    while (p < end) {
        unsigned char c = (unsigned char)*p++;
        if (c == '"') return p;
        if (c < 32) return NULL;
        if (c != '\\') continue;
        if (p == end) return NULL;
        c = (unsigned char)*p++;
        if (c == 'u') {
            for (int i = 0; i < 4; ++i) if (p == end || hex_digit((unsigned char)*p++) < 0) return NULL;
        } else if (!strchr("\"\\/bfnrt", c)) return NULL;
    }
    return NULL;
}
static const char* json_value(const char* p, const char* end, unsigned depth) {
    p = json_space(p, end);
    if (p == end || depth > 48) return NULL;
    if (*p == '"') return json_string(p, end);
    if (*p == '{' || *p == '[') {
        bool object = *p == '{';
        char close = object ? '}' : ']';
        p = json_space(p + 1, end);
        if (p < end && *p == close) return p + 1;
        for (;;) {
            if (object) {
                p = json_string(p, end);
                if (!p) return NULL;
                p = json_space(p, end);
                if (p == end || *p++ != ':') return NULL;
            }
            p = json_value(p, end, depth + 1);
            if (!p) return NULL;
            p = json_space(p, end);
            if (p == end) return NULL;
            if (*p == close) return p + 1;
            if (*p++ != ',') return NULL;
            p = json_space(p, end);
        }
    }
    const char* words[] = {"true", "false", "null"};
    for (unsigned i = 0; i < 3; ++i) {
        size_t n = strlen(words[i]);
        if ((size_t)(end - p) >= n && !memcmp(p, words[i], n)) return p + n;
    }
    if (*p == '-') ++p;
    if (p == end) return NULL;
    if (*p == '0') ++p;
    else {
        if (*p < '1' || *p > '9') return NULL;
        do ++p; while (p < end && *p >= '0' && *p <= '9');
    }
    if (p < end && *p == '.') {
        ++p;
        if (p == end || *p < '0' || *p > '9') return NULL;
        do ++p; while (p < end && *p >= '0' && *p <= '9');
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        ++p;
        if (p < end && (*p == '+' || *p == '-')) ++p;
        if (p == end || *p < '0' || *p > '9') return NULL;
        do ++p; while (p < end && *p >= '0' && *p <= '9');
    }
    return p;
}
static bool json_key(const char* start, const char* end, const char* key) {
    size_t size = strlen(key);
    return (size_t)(end - start) == size + 2 && !memcmp(start + 1, key, size);
}
static bool json_ascii(const char* p, const char* end, char* output, size_t capacity) {
    size_t size = 0;
    if (p == end || *p++ != '"' || end[-1] != '"') return false;
    --end;
    while (p < end) {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            if (p == end) return false;
            c = (unsigned char)*p++;
            if (c == 'u') {
                unsigned value = 0;
                for (int i = 0; i < 4; ++i) {
                    if (p == end) return false;
                    int digit = hex_digit((unsigned char)*p++);
                    if (digit < 0) return false;
                    value = value * 16 + (unsigned)digit;
                }
                if (value > 127) return false;
                c = (unsigned char)value;
            } else if (c != '\\' && c != '/' && c != '"') return false;
        }
        if (c < 32 || c >= 127 || size + 1 >= capacity) return false;
        output[size++] = (char)c;
    }
    output[size] = 0;
    return true;
}
typedef struct {
    char json[CORE_LIMIT], bundle[256], report[512];
    size_t size, scanned;
    unsigned omitted;
    int pid;
    bool complete, scan_limited, native_crash;
} EventCore;
static void collect_core(const char* params, EventCore* core) {
    memset(core, 0, sizeof *core);
    core->json[core->size++] = '{';
    size_t observed = strnlen(params, PARAM_SCAN_LIMIT + 1);
    core->scan_limited = observed > PARAM_SCAN_LIMIT;
    const char* end = params + (core->scan_limited ? PARAM_SCAN_LIMIT : observed);
    const char* p = json_space(params, end);
    if (p < end && *p == '{') {
        p = json_space(p + 1, end);
        for (;;) {
            if (p == end) break;
            if (*p == '}') { core->complete = !core->scan_limited && json_space(p + 1, end) == end; break; }
            const char* key = p;
            const char* key_end = json_string(p, end);
            if (!key_end) break;
            p = json_space(key_end, end);
            if (p == end || *p++ != ':') break;
            const char* value = json_space(p, end);
            p = json_value(value, end, 0);
            if (!p) break;
            const char* names[] = {"app_running_unique_id", "bundle_name", "bundle_version", "cpu_abi", "crash_type",
                "exception", "external_log", "foreground", "last_exit_detail_info", "level", "log_over_limit",
                "memory", "pid", "process_life_time", "process_name", "reason", "release_type", "resource_type",
                "time", "uid", "uuid"};
            for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) if (json_key(key, key_end, names[i])) {
                size_t key_size = (size_t)(key_end - key), value_size = (size_t)(p - value);
                if (core->size + key_size + value_size + 4 < sizeof core->json) {
                    if (core->size > 1) core->json[core->size++] = ',';
                    memcpy(core->json + core->size, key, key_size); core->size += key_size;
                    core->json[core->size++] = ':';
                    memcpy(core->json + core->size, value, value_size); core->size += value_size;
                } else ++core->omitted;
                break;
            }
            if (json_key(key, key_end, "bundle_name")) {
                if (!json_ascii(value, p, core->bundle, sizeof core->bundle)) core->bundle[0] = 0;
            }
            else if (json_key(key, key_end, "crash_type")) {
                char type[32];
                core->native_crash = json_ascii(value, p, type, sizeof type) && !strcmp(type, "NativeCrash");
            } else if (json_key(key, key_end, "pid")) {
                uint64_t pid = 0;
                const char* at = value;
                while (at < p && *at >= '0' && *at <= '9' && pid <= INT_MAX) pid = pid * 10 + (unsigned)(*at++ - '0');
                if (at == p && pid > 0 && pid <= INT_MAX) core->pid = (int)pid;
            } else if (json_key(key, key_end, "external_log") && value < p && *value == '[') {
                const char* item = json_space(value + 1, p);
                for (unsigned i = 0; i < 4 && item < p && *item == '"'; ++i) {
                    const char* after = json_string(item, p);
                    char path[sizeof core->report];
                    if (!after) break;
                    if (json_ascii(item, after, path, sizeof path)) {
                        size_t n = strlen(path);
                        if (n > 4 && !strcmp(path + n - 4, ".log") && !*core->report)
                            memcpy(core->report, path, n + 1);
                    }
                    item = json_space(after, p);
                    if (item == p || *item++ != ',') break;
                    item = json_space(item, p);
                }
            }
            core->scanned = (size_t)(p - params);
            p = json_space(p, end);
            if (p == end || *p == '}') continue;
            if (*p++ != ',') break;
            p = json_space(p, end);
            if (p < end && *p == '}') break; /* No trailing comma. */
        }
    }
    core->json[core->size++] = '}';
    core->json[core->size] = 0;
}

/* The only external file source is the APP_CRASH path supplied by HiAppEvent
   for this bundle and PID. Walk the documented sandbox directory without
   following links; never enumerate /data/log or arbitrary metadata paths. */
static const char* report_leaf(const EventCore* core) {
    static const char prefix[] = "/data/storage/el2/log/hiappevent/APP_CRASH_";
    if (!*state.bundle || strcmp(core->bundle, state.bundle) || !core->native_crash || core->pid <= 0 ||
        (!core->complete && !core->scan_limited) || strncmp(core->report, prefix, sizeof prefix - 1)) return NULL;
    const char* p = core->report + sizeof prefix - 1;
    unsigned digits = 0;
    while (*p >= '0' && *p <= '9') { ++p; ++digits; }
    if (digits < 10 || digits > 20) return NULL;
    char pid_part[32];
    int pid_len = snprintf(pid_part, sizeof pid_part, "_%d", core->pid);
    if (pid_len <= 1 || strncmp(p, pid_part, (size_t)pid_len)) return NULL;
    p += pid_len;
    if (*p == '_') {
        ++p;
        unsigned seq_digits = 0;
        while (*p >= '0' && *p <= '9') { ++p; ++seq_digits; }
        if (seq_digits < 1 || seq_digits > 6) return NULL;
    }
    if (strcmp(p, ".log")) return NULL;
    return strrchr(core->report, '/') + 1;
}
static int open_report(const char* leaf) {
    static const char dir_path[] = "/data/storage/el2/log/hiappevent";
    static const char dir_prefix[] = "/data/storage/el2/log/hiappevent/";
    if (!leaf || !*leaf) { errno = EINVAL; return -1; }
    if (!strncmp(leaf, dir_prefix, sizeof dir_prefix - 1)) {
        leaf += sizeof dir_prefix - 1;
    }
    size_t len = strlen(leaf);
    if (len < 15 || strchr(leaf, '/') || strchr(leaf, '\\') ||
        !strcmp(leaf, ".") || !strcmp(leaf, "..") ||
        strncmp(leaf, "APP_CRASH_", 10) != 0 || strcmp(leaf + len - 4, ".log") != 0) {
        errno = EINVAL;
        return -1;
    }
    /* Open the app-readable terminal sandbox log directory directly: HarmonyOS denies
       O_RDONLY on ancestor mount points (/data, /data/storage, /data/storage/el2 -> EACCES). */
    int directory = open(dir_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return -1;
    struct stat dir_st;
    if (fstat(directory, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
        int error = errno ? errno : ENOTDIR;
        close(directory);
        errno = error;
        return -1;
    }
    int fd = openat(directory, leaf, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC), error = errno;
    close(directory);
    errno = error;
    return fd;
}
static bool report_publish(const char* bytes, size_t size) {
    const char* staging = "system-crash-staging.txt";
    if (state.directory < 0) { errno = EBADF; return false; }
    if (unlinkat(state.directory, staging, 0) && errno != ENOENT) return false;
    int fd = openat(state.directory, staging, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t used = 0;
    while (used < size) {
        ssize_t n = write(fd, bytes + used, size - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (!n) errno = EIO; break; }
        used += (size_t)n;
    }
    bool ok = used == size && !fsync(fd);
    int error = errno;
    if (close(fd) && ok) { ok = false; error = errno; }
    if (ok && renameat(state.directory, GUI_HARMONY_SYSTEM_CRASH_CURRENT,
                       state.directory, GUI_HARMONY_SYSTEM_CRASH_PREVIOUS) && errno != ENOENT) {
        ok = false; error = errno;
    }
    if (ok && renameat(state.directory, staging, state.directory, GUI_HARMONY_SYSTEM_CRASH_CURRENT)) {
        ok = false; error = errno;
    }
    if (ok && fsync(state.directory)) { ok = false; error = errno; }
    if (!ok) { unlinkat(state.directory, staging, 0); errno = error; }
    return ok;
}
typedef struct {
    char* bytes;
    size_t used, section_bytes[5];
    unsigned section, found;
    uint64_t policy_omitted, limit_omitted, long_lines;
    bool pid_ok, process_ok;
} ReportText;
static void report_line(ReportText* text, const EventCore* core, const char* line, size_t size) {
    const char* headings[] = {"", "Fault thread info:", "Registers:", "Maps:"};
    bool heading = false;
    for (unsigned i = 1; i < 4; ++i) if (!strncmp(line, headings[i], strlen(headings[i]))) {
        text->section = i; text->found |= 1u << i; heading = true; break;
    }
    const char* skipped[] = {"Other thread info:", "Memory near registers:", "FaultStack:", "ExtraCrashInfo:",
                            "OpenFiles:", "HiLog:", "MergeLog:", "[truncated]"};
    for (unsigned i = 0; i < sizeof skipped / sizeof skipped[0]; ++i)
        if (!strncmp(line, skipped[i], strlen(skipped[i]))) { text->section = 4; heading = true; break; }
    if (text->section == 0) {
        if (!strncmp(line, "Pid:", 4)) {
            const char* p = line + 4;
            while (*p == ' ') ++p;
            char expected[32]; snprintf(expected, sizeof expected, "%d", core->pid);
            size_t n = strlen(expected);
            text->pid_ok = !strncmp(p, expected, n) && (p[n] == '\r' || p[n] == '\n' || !p[n]);
        }
        if (!strncmp(line, "Process name:", 13)) {
            const char* p = line + 13;
            while (*p == ' ') ++p;
            size_t n = strlen(state.bundle);
            text->process_ok = !strncmp(p, state.bundle, n) && (p[n] == '\r' || p[n] == '\n' || !p[n]);
        }
    } else if (!heading && size > 1 && line[size - 2] == ':' && line[0] != ' ')
        text->section = 4; /* Unknown future section: never treat it as register/map data. */
    if (text->section == 4) { text->policy_omitted += size; return; }
    const size_t limits[] = {16 * 1024, 32 * 1024, 16 * 1024, 440 * 1024};
    unsigned s = text->section;
    if (text->section_bytes[s] + size > limits[s] || text->used + size + 2048 > GUI_HARMONY_SYSTEM_CRASH_LIMIT) {
        text->limit_omitted += size; return;
    }
    memcpy(text->bytes + text->used, line, size);
    text->used += size;
    text->section_bytes[s] += size;
}
/* Returns an explicit status string for the event record. Registers and Maps
   belong to this text report, not the brief APP_CRASH JSON. Read at most 5 MiB
   and retain only bounded header/fault-stack/register/map sections (512 KiB).
   Raw memory near registers, other-thread stacks and open-file lists are not copied. */
static const char* collect_report(const EventCore* core, int* report_error) {
    *report_error = 0;
    if (!*core->report) return "not_reported";
    const char* leaf = report_leaf(core);
    if (!leaf) { ++state.reports_failed; return "rejected_identity_or_path"; }
    int fd = open_report(leaf);
    if (fd < 0) { *report_error = errno; ++state.reports_failed; return "unavailable"; }
    struct stat file;
    int result = fstat(fd, &file);
    if (result || !S_ISREG(file.st_mode) || file.st_nlink != 1 || file.st_size <= 0) {
        *report_error = result ? errno : EINVAL;
        close(fd); ++state.reports_failed; return "unavailable";
    }
    ReportText text = {.bytes = malloc(GUI_HARMONY_SYSTEM_CRASH_LIMIT)};
    if (!text.bytes) { close(fd); *report_error = ENOMEM; ++state.reports_failed; return "unavailable"; }
    int n = snprintf(text.bytes, 1024,
        "ScarletNX selected OS crash report v1\nreceiver_pid=%ld; target_pid=%d; received_unix_ms=%" PRIu64 "\n"
        "source=%s; source_bytes=%" PRIu64 "\n"
        "Selection: header, fault thread, Registers, Maps only. Other sections are omitted.\n"
        "Bounds: source scan 5 MiB; selected output 512 KiB. No raw Memory near registers is copied.\n\n",
        (long)getpid(), core->pid, milliseconds(), core->report, (uint64_t)file.st_size);
    text.used = (size_t)n;
    uint64_t observed = (uint64_t)file.st_size, limit = observed > REPORT_SCAN_LIMIT ? REPORT_SCAN_LIMIT : observed;
    uint64_t offset = 0;
    char chunk[16384], line[4096];
    size_t line_size = 0;
    bool line_long = false;
    int read_error = 0;
    while (offset < limit) {
        size_t need = limit - offset < sizeof chunk ? (size_t)(limit - offset) : sizeof chunk;
        ssize_t count = pread(fd, chunk, need, (off_t)offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { read_error = count ? errno : EIO; break; }
        offset += (size_t)count;
        for (ssize_t i = 0; i < count; ++i) {
            char c = chunk[i];
            if (line_size + 1 < sizeof line) line[line_size++] = c;
            else { line_long = true; ++text.limit_omitted; }
            if (c == '\n') {
                line[line_size] = 0;
                if (line_long) { ++text.long_lines; text.limit_omitted += line_size; }
                else report_line(&text, core, line, line_size);
                line_size = 0; line_long = false;
            }
        }
    }
    close(fd);
    if (line_size) {
        line[line_size] = 0;
        if (line_long || offset < observed) { ++text.long_lines; text.limit_omitted += line_size; }
        else report_line(&text, core, line, line_size);
    }
    const char* status = "selected_sections_saved";
    if (!text.pid_ok || !text.process_ok) status = "rejected_report_header_identity";
    else {
        n = snprintf(text.bytes + text.used, GUI_HARMONY_SYSTEM_CRASH_LIMIT - text.used,
            "\n[OS report selection: source_bytes=%" PRIu64 "; scanned_bytes=%" PRIu64 "; unscanned_bytes=%" PRIu64
            "; policy_omitted_bytes=%" PRIu64 "; limit_omitted_bytes=%" PRIu64 "; overlong_lines=%" PRIu64
            "; read_errno=%d; fault_thread=%d; registers=%d; maps=%d]\n",
            observed, offset, observed - offset, text.policy_omitted, text.limit_omitted, text.long_lines, read_error,
            !!(text.found & 2), !!(text.found & 4), !!(text.found & 8));
        text.used += (size_t)n;
        if (!report_publish(text.bytes, text.used)) { *report_error = errno; status = "save_failed"; }
        else {
            ++state.reports_saved;
            if (offset < observed || text.limit_omitted || read_error || (text.found & 14) != 14)
                status = "selected_sections_saved_incomplete";
        }
    }
    if (strcmp(status, "selected_sections_saved") && strcmp(status, "selected_sections_saved_incomplete"))
        ++state.reports_failed;
    free(text.bytes);
    return status;
}
static void save_event(const HiAppEvent_AppEventInfo* event, int index) {
    uint64_t received_ms = milliseconds();
    const char* params = event->params ? event->params : "";
    EventCore core;
    collect_core(params, &core);
    if (*state.bundle && *core.bundle && strcmp(state.bundle, core.bundle)) {
        ++state.omitted;
        char rejected[256];
        int n = snprintf(rejected, sizeof rejected,
            "{\"schema\":1,\"kind\":\"event_scope_rejected\",\"receiver_pid\":%ld,"
            "\"received_unix_ms\":%" PRIu64 ",\"reason\":\"bundle_mismatch\"}\n", (long)getpid(), milliseconds());
        persist(rejected, (size_t)n);
        return;
    }
    const char* report_status = index == 0 ? (*core.report ? "pending" : "not_reported") : "not_app_crash";
    size_t observed = strnlen(params, PARAM_LIMIT + 1), size = observed;
    bool truncated = size > PARAM_LIMIT;
    if (truncated) {
        size = PARAM_LIMIT;
        /* Do not cut a valid SDK UTF-8 sequence in the middle. */
        while (size && ((unsigned char)params[size] & 0xc0) == 0x80) --size;
        ++state.truncated;
    }
    char* record = malloc(size * 6 + core.size + 2048);
    if (!record) { io_error("allocate OS event record", ENOMEM); return; }
    int prefix = snprintf(record, 1024,
        "{\"schema\":1,\"kind\":\"os_event\",\"receiver_pid\":%ld,\"received_unix_ms\":%" PRIu64
        ",\"domain\":\"OS\",\"name\":\"%s\",\"event_type\":%d,\"params_present\":%s,"
        "\"params_bytes_captured\":%zu,\"params_bytes_at_least\":%zu,\"params_truncated\":%s,"
        "\"external_report_content\":\"%s\","
        "\"core_parse_complete\":%s,\"core_scan_limited\":%s,\"core_complete_prefix_bytes\":%zu,"
        "\"core_fields_omitted\":%u,\"core\":",
        (long)getpid(), received_ms, event_names[index], event->type, event->params ? "true" : "false",
        size, observed, truncated ? "true" : "false", report_status,
        core.complete ? "true" : "false", core.scan_limited ? "true" : "false", core.scanned, core.omitted);
    size_t used = (size_t)prefix;
    memcpy(record + used, core.json, core.size); used += core.size;
    memcpy(record + used, ",\"params_json\":\"", sizeof ",\"params_json\":\"" - 1); used += sizeof ",\"params_json\":\"" - 1;
    used += escaped(record + used, params, size);
    memcpy(record + used, "\"}\n", 3); used += 3;
    if (persist(record, used)) ++state.saved;
    free(record);
    /* Persist the core before external I/O: the crashing process can exit
       while its asynchronously delivered event is being processed. */
    if (index == 0 && *core.report) {
        int report_error;
        report_status = collect_report(&core, &report_error);
        char result[4096];
        int n = snprintf(result, 1024,
            "{\"schema\":1,\"kind\":\"os_report_result\",\"receiver_pid\":%ld,\"event_received_unix_ms\":%" PRIu64
            ",\"target_pid\":%d,\"external_report_content\":\"%s\",\"external_report_errno\":%d,\"source\":\"",
            (long)getpid(), received_ms, core.pid, report_status, report_error);
        size_t result_size = (size_t)n;
        result_size += escaped(result + result_size, core.report, strlen(core.report));
        memcpy(result + result_size, "\"}\n", 3); result_size += 3;
        persist(result, result_size);
    }
}
static void received(const char* domain, const HiAppEvent_AppEventGroup* groups, uint32_t count) {
    pthread_mutex_lock(&state.lock);
    ++state.callbacks;
    if (!domain || strcmp(domain, DOMAIN_OS) || !groups) {
        ++state.omitted;
        pthread_mutex_unlock(&state.lock);
        return;
    }
    unsigned examined = 0;
    uint64_t omitted = 0;
    for (uint32_t i = 0; i < count && i < CALLBACK_GROUPS; ++i) {
        if (!groups[i].appEventInfos) { omitted += groups[i].infoLen; continue; }
        uint32_t j = 0;
        for (; j < groups[i].infoLen && examined < CALLBACK_EVENTS; ++j, ++examined) {
            const HiAppEvent_AppEventInfo* event = &groups[i].appEventInfos[j];
            int index = event_index(event->name);
            if (index < 0 || !event->domain || strcmp(event->domain, DOMAIN_OS)) { ++omitted; continue; }
            ++state.received;
            save_event(event, index);
        }
        omitted += groups[i].infoLen - j;
    }
    state.omitted += omitted;
    if (omitted || count > CALLBACK_GROUPS) {
        char record[384];
        int n = snprintf(record, sizeof record,
            "{\"schema\":1,\"kind\":\"callback_gap\",\"receiver_pid\":%ld,\"received_unix_ms\":%" PRIu64
            ",\"omitted_events\":%" PRIu64 ",\"unexamined_groups\":%u}\n", (long)getpid(), milliseconds(),
            omitted, count > CALLBACK_GROUPS ? count - CALLBACK_GROUPS : 0);
        persist(record, (size_t)n);
    }
    pthread_mutex_unlock(&state.lock);
}
static void* register_worker(void* unused) {
    (void)unused;
    /* Same public API9 bundle identity already used by execution diagnostics.
       A missing identity disables external-report reads, not ordinary logging. */
    OH_NativeBundle_ApplicationInfo app = OH_NativeBundle_GetCurrentApplicationInfo();
    pthread_mutex_lock(&state.lock);
    if (app.bundleName && strlen(app.bundleName) < sizeof state.bundle)
        snprintf(state.bundle, sizeof state.bundle, "%s", app.bundleName);
    free(app.bundleName);
    free(app.fingerprint);
    int directory = open(state.root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory >= 0) {
        state.directory = openat(directory, "logs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int error = errno;
        close(directory);
        errno = error;
    }
    /* SDL redirects stdout/stderr later. Never retain one of their numbers. */
    if (state.directory >= 0 && state.directory < 3) {
        int replacement = fcntl(state.directory, F_DUPFD_CLOEXEC, 3), error = errno;
        close(state.directory);
        state.directory = replacement;
        errno = error;
    }
    if (state.directory < 0) io_error("open private OS event directory", errno);
    char begin[256];
    int begin_size = snprintf(begin, sizeof begin,
        "{\"schema\":1,\"kind\":\"watcher_register_begin\",\"receiver_pid\":%ld,\"received_unix_ms\":%" PRIu64 "}\n",
        (long)getpid(), milliseconds());
    persist(begin, (size_t)begin_size);
    pthread_mutex_unlock(&state.lock);
    /* Do not hold our lock across SDK calls: AddWatcher may deliver backlog
       synchronously, and OnReceive has its own serialization. */
    HiAppEvent_Watcher* watcher = OH_HiAppEvent_CreateWatcher("ScarletNXSystemEvents");
    int filters[4] = {-999, -999, -999, -999}, callback = -999, added = -999;
    unsigned accepted = 0;
    if (watcher) {
        for (unsigned i = 0; i < 4; ++i) {
            filters[i] = OH_HiAppEvent_SetAppEventFilter(watcher, DOMAIN_OS, 0, &event_names[i], 1);
            accepted += filters[i] == 0;
        }
        callback = OH_HiAppEvent_SetWatcherOnReceive(watcher, received);
        if (accepted && !callback) added = OH_HiAppEvent_AddWatcher(watcher);
        if (added) { OH_HiAppEvent_DestroyWatcher(watcher); watcher = NULL; }
    }
    pthread_mutex_lock(&state.lock);
    state.watcher = watcher; /* Retain this process-lifetime subscription. */
    state.create = accepted || callback != -999 ? 0 : -1;
    memcpy(state.filters, filters, sizeof filters);
    state.receive = callback;
    state.add = added;
    atomic_store_explicit(&registration, REG_COMPLETE, memory_order_relaxed);
    char status[768], record[1792];
    snapshot_locked(status, sizeof status);
    int n = snprintf(record, sizeof record,
        "{\"schema\":1,\"kind\":\"watcher_start\",\"receiver_pid\":%ld,\"received_unix_ms\":%" PRIu64
        ",\"status\":\"", (long)getpid(), milliseconds());
    size_t used = (size_t)n;
    used += escaped(record + used, status, strlen(status));
    memcpy(record + used, "\"}\n", 3); used += 3;
    persist(record, used);
    pthread_mutex_unlock(&state.lock);
    return NULL;
}
void gui_harmony_system_events_start(const char* root) {
    int expected = REG_NOT_STARTED;
    if (!atomic_compare_exchange_strong_explicit(&registration, &expected, REG_PENDING,
                                                 memory_order_relaxed, memory_order_relaxed)) return;
    pthread_mutex_lock(&state.lock);
    if (!root || *root != '/' || strlen(root) >= sizeof state.root) state.worker_error = EINVAL;
    else {
        snprintf(state.root, sizeof state.root, "%s", root);
        pthread_attr_t attributes;
        int result = pthread_attr_init(&attributes);
        if (!result) {
            result = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
            if (!result) {
                pthread_t thread;
                result = pthread_create(&thread, &attributes, register_worker, NULL);
            }
            pthread_attr_destroy(&attributes);
        }
        state.worker_error = result;
    }
    if (state.worker_error) atomic_store_explicit(&registration, REG_WORKER_FAILED, memory_order_relaxed);
    /* Only scheduling occurs on the ArkTS configure thread. Directory I/O,
       fsync, registration and any synchronous backlog run on this worker. */
    pthread_mutex_unlock(&state.lock);
}
