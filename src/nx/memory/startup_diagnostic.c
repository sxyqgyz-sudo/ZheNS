/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _POSIX_C_SOURCE 200809L
#include "startup_diagnostic.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

typedef struct {
    char* text;
    size_t capacity, used;
} Report;

static void append(Report* report, const char* format, ...) {
    if (report->used >= report->capacity - 1) return;
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(report->text + report->used, report->capacity - report->used, format, ap);
    va_end(ap);
    if (n < 0) return;
    size_t available = report->capacity - report->used;
    report->used += (size_t)n < available ? (size_t)n : available - 1;
}

static void limit_value(rlim_t value, char* out, size_t capacity) {
    if (value == RLIM_INFINITY) snprintf(out, capacity, "unlimited");
    else snprintf(out, capacity, "%ju bytes", (uintmax_t)value);
}

static void report_limit(Report* report, int resource, const char* name) {
    struct rlimit limit;
    if (getrlimit(resource, &limit)) {
        int code = errno;
        append(report, "memory startup: getrlimit(%s) failed: %s (errno=%d)\n", name, strerror(code), code);
        return;
    }
    char soft[48], hard[48];
    limit_value(limit.rlim_cur, soft, sizeof soft);
    limit_value(limit.rlim_max, hard, sizeof hard);
    append(report, "memory startup: %s soft=%s hard=%s\n", name, soft, hard);
}

enum { STATUS_FIELDS = 4, STATUS_SCAN_LIMIT = 16384, STATUS_READ_LIMIT = 64 };
static const char* const status_names[STATUS_FIELDS] = {"VmSize", "VmRSS", "VmPeak", "VmHWM"};

/* Values are kept as the kernel reports them, in kB. Refuse malformed or
   overflowing values instead of reporting zero as a successful measurement. */
static void status_line(const char* line, uint64_t values[STATUS_FIELDS], unsigned* seen, unsigned* malformed) {
    for (unsigned i = 0; i < STATUS_FIELDS; ++i) {
        size_t n = strlen(status_names[i]);
        if (strncmp(line, status_names[i], n) || line[n] != ':') continue;
        if (*seen & (1u << i)) return;
        const char* p = line + n + 1;
        while (*p == ' ' || *p == '\t') ++p;
        uint64_t value = 0;
        if (*p < '0' || *p > '9') { *malformed |= 1u << i; return; }
        do {
            unsigned digit = (unsigned)(*p++ - '0');
            if (value > (UINT64_MAX - digit) / 10) { *malformed |= 1u << i; return; }
            value = value * 10 + digit;
        } while (*p >= '0' && *p <= '9');
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, "kB", 2)) { *malformed |= 1u << i; return; }
        p += 2;
        while (*p == ' ' || *p == '\t' || *p == '\r') ++p;
        if (*p) { *malformed |= 1u << i; return; }
        values[i] = value;
        *seen |= 1u << i;
        return;
    }
}

static void report_status(Report* report) {
    int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        int code = errno;
        append(report, "memory startup: open(/proc/self/status) failed: %s (errno=%d)\n", strerror(code), code);
        return;
    }
    char input[512], line[128];
    uint64_t values[STATUS_FIELDS] = {0};
    size_t bytes = 0, length = 0;
    unsigned seen = 0, malformed = 0, reads = 0, interrupted = 0;
    int read_error = 0, discarded = 0, ended = 0;
    while (seen != (1u << STATUS_FIELDS) - 1 && bytes < STATUS_SCAN_LIMIT && reads < STATUS_READ_LIMIT) {
        size_t count = STATUS_SCAN_LIMIT - bytes;
        if (count > sizeof input) count = sizeof input;
        ++reads;
        ssize_t n = read(fd, input, count);
        if (n < 0) {
            if (errno == EINTR && ++interrupted < 4) continue;
            read_error = errno;
            break;
        }
        interrupted = 0;
        if (!n) {
            if (length && !discarded) {
                line[length] = 0;
                status_line(line, values, &seen, &malformed);
            }
            ended = 1;
            break;
        }
        bytes += (size_t)n;
        for (ssize_t i = 0; i < n; ++i) {
            if (input[i] == '\n') {
                if (!discarded) {
                    line[length] = 0;
                    status_line(line, values, &seen, &malformed);
                }
                length = 0;
                discarded = 0;
            } else if (!discarded) {
                if (length < sizeof line - 1) line[length++] = input[i];
                else discarded = 1;
            }
        }
    }
    int close_error = close(fd) ? errno : 0;
    if (read_error)
        append(report, "memory startup: read(/proc/self/status) failed: %s (errno=%d)\n",
               strerror(read_error), read_error);
    if (close_error)
        append(report, "memory startup: close(/proc/self/status) failed: %s (errno=%d)\n",
               strerror(close_error), close_error);
    if (!read_error && !ended && seen != (1u << STATUS_FIELDS) - 1)
        append(report, "memory startup: /proc/self/status scan stopped at its bound (%zu bytes, %u reads)\n", bytes, reads);
    for (unsigned i = 0; i < STATUS_FIELDS; ++i) {
        if (seen & (1u << i))
            append(report, "memory startup: %s=%" PRIu64 " kB\n", status_names[i], values[i]);
        else
            append(report, "memory startup: %s=unavailable (%s)\n", status_names[i],
                   malformed & (1u << i) ? "unrecognized field format" : "field not read");
    }
}

void snx_memory_startup_report(const char* phase, uintptr_t guest_base, uint64_t guest_span,
                               char* out, size_t capacity) {
    int caller_errno = errno;
    if (!out || !capacity) return;
    out[0] = 0;
    Report report = {out, capacity, 0};
    char stage[33];
    size_t n = 0;
    if (!phase) phase = "unknown";
    for (; phase[n] && n < sizeof stage - 1; ++n) {
        unsigned char c = (unsigned char)phase[n];
        stage[n] = c >= 32 && c < 127 ? (char)c : '_';
    }
    stage[n] = 0;
    append(&report, "memory startup [%s]: guest_virtual_base=%#" PRIxPTR
                   " guest_virtual_span=%" PRIu64 " bytes (%" PRIu64 " GiB); caller_errno=%d\n",
           stage, guest_base, guest_span, guest_span >> 30, caller_errno);
    append(&report, "memory startup: virtual reservation size is not resident RAM\n");
    report_limit(&report, RLIMIT_AS, "RLIMIT_AS");
    report_limit(&report, RLIMIT_RSS, "RLIMIT_RSS");
    report_limit(&report, RLIMIT_DATA, "RLIMIT_DATA");
    report_status(&report);
    errno = caller_errno;
}
