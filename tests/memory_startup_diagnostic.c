/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host tests of the real bounded startup diagnostic. Proc fixtures are synthetic;
   the final smoke check only reads the host's process status and resource limits.
   Link with --wrap=getrlimit,--wrap=open,--wrap=read,--wrap=close. */
#define _POSIX_C_SOURCE 200809L
#include "nx/memory/startup_diagnostic.h"
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

enum { FIXTURE_FD = 700001 };
static bool fixtures = true;
static const char* fixture;
static size_t fixture_length, position, chunk, fail_after;
static int open_error, read_error, close_error, limit_failure;
static unsigned opens, reads, closes, limits;
static int checks;

int __real_getrlimit(int resource, struct rlimit* limit);
int __real_open(const char* path, int flags, ...);
ssize_t __real_read(int fd, void* bytes, size_t length);
int __real_close(int fd);

int __wrap_getrlimit(int resource, struct rlimit* limit) {
    if (!fixtures) return __real_getrlimit(resource, limit);
    ++limits;
    if (resource == limit_failure) { errno = EINVAL; return -1; }
    if (resource == RLIMIT_AS) *limit = (struct rlimit){192ull << 30, RLIM_INFINITY};
    else if (resource == RLIMIT_RSS) *limit = (struct rlimit){4ull << 30, 6ull << 30};
    else if (resource == RLIMIT_DATA) *limit = (struct rlimit){0, 0};
    else { errno = ENOSYS; return -1; }
    return 0;
}

int __wrap_open(const char* path, int flags, ...) {
    if (!fixtures) return __real_open(path, flags);
    ++opens;
    if (strcmp(path, "/proc/self/status") || flags != (O_RDONLY | O_CLOEXEC)) { errno = EPERM; return -1; }
    if (open_error) { errno = open_error; return -1; }
    return FIXTURE_FD;
}

ssize_t __wrap_read(int fd, void* bytes, size_t length) {
    if (!fixtures) return __real_read(fd, bytes, length);
    ++reads;
    if (fd != FIXTURE_FD) { errno = EBADF; return -1; }
    if (read_error && position >= fail_after) { errno = read_error; return -1; }
    size_t n = fixture_length - position;
    if (n > length) n = length;
    if (chunk && n > chunk) n = chunk;
    if (read_error && n > fail_after - position) n = fail_after - position;
    memcpy(bytes, fixture + position, n);
    position += n;
    return (ssize_t)n;
}

int __wrap_close(int fd) {
    if (!fixtures) return __real_close(fd);
    ++closes;
    if (fd != FIXTURE_FD) { errno = EBADF; return -1; }
    if (close_error) { errno = close_error; return -1; }
    return 0;
}

static void check(bool condition, const char* why) {
    ++checks;
    if (!condition) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}

static void reset(const char* data) {
    fixtures = true;
    fixture = data;
    fixture_length = strlen(data);
    position = chunk = 0;
    fail_after = SIZE_MAX;
    open_error = read_error = close_error = 0;
    limit_failure = -1;
    opens = reads = closes = limits = 0;
}

static void capture(char* out, size_t size) {
    errno = ENOMEM;
    snx_memory_startup_report("before-module-load", UINT64_C(0x2000000000), UINT64_C(128) << 30, out, size);
    check(errno == ENOMEM, "diagnostic preserves the incoming errno on success and failure");
}

int main(void) {
    static const char valid[] =
        "Name:\tdo-not-export-this-name\n"
        "VmPeak:\t 999999 kB\n"
        "VmSize:\t 888888 kB\n"
        "VmHWM:\t 77777 kB\n"
        "VmRSS:\t 66666 kB\n"
        "Ignored:\tdo-not-export-other-proc-fields\n";
    char report[SNX_MEMORY_STARTUP_REPORT_SIZE];
    reset(valid);
    chunk = 7;
    capture(report, sizeof report);
    check(strstr(report, "guest_virtual_base=0x2000000000") && strstr(report, "guest_virtual_span=137438953472 bytes (128 GiB)"),
          "record the actual virtual reservation base and span");
    check(strstr(report, "caller_errno=12") && strstr(report, "virtual reservation size is not resident RAM"),
          "distinguish virtual reservation from resident memory and identify incoming errno");
    check(strstr(report, "RLIMIT_AS soft=206158430208 bytes hard=unlimited"), "report finite and unlimited AS limits");
    check(strstr(report, "RLIMIT_RSS soft=4294967296 bytes hard=6442450944 bytes"), "report RSS limits independently");
    check(strstr(report, "RLIMIT_DATA soft=0 bytes hard=0 bytes"), "zero is a valid measured limit");
    check(strstr(report, "VmSize=888888 kB") && strstr(report, "VmRSS=66666 kB") &&
          strstr(report, "VmPeak=999999 kB") && strstr(report, "VmHWM=77777 kB"), "parse all four fields across short reads");
    check(!strstr(report, "do-not-export") && !strstr(report, "Ignored:"), "do not export unrelated proc data");
    check(opens == 1 && closes == 1 && limits == 3, "only one read-only status open and the three specified limit queries");

    reset(valid);
    open_error = EACCES;
    capture(report, sizeof report);
    check(strstr(report, "open(/proc/self/status) failed") && strstr(report, "errno=13"), "identify status open failure");
    check(!reads && !closes && limits == 3, "do not read or close an unsuccessful open");

    reset(valid);
    limit_failure = RLIMIT_AS;
    capture(report, sizeof report);
    check(strstr(report, "getrlimit(RLIMIT_AS) failed") && strstr(report, "errno=22"), "identify unavailable AS resource limit");
    check(strstr(report, "RLIMIT_RSS soft=") && strstr(report, "VmRSS=66666 kB"), "continue other measurements after one fails");

    reset("VmSize: 234 kB\nVmRSS: 12 kB\n");
    read_error = EIO;
    fail_after = (size_t)(strchr(fixture, '\n') + 1 - fixture);
    capture(report, sizeof report);
    check(strstr(report, "read(/proc/self/status) failed") && strstr(report, "errno=5"), "identify read failure after a partial snapshot");
    check(strstr(report, "VmSize=234 kB") && strstr(report, "VmRSS=unavailable (field not read)"),
          "retain successfully read fields without inventing missing values");
    check(closes == 1, "close the status descriptor after a read failure");

    reset(valid);
    read_error = EINTR;
    fail_after = 0;
    capture(report, sizeof report);
    check(reads == 4 && closes == 1 && strstr(report, "errno=4"), "bound retries of interrupted reads");

    reset(valid);
    close_error = EINTR;
    capture(report, sizeof report);
    check(closes == 1 && strstr(report, "close(/proc/self/status) failed") && strstr(report, "errno=4"),
          "report close failure without retrying an ambiguously closed descriptor");

    reset("VmSize: -1 kB\nVmRSS: 18446744073709551616 kB\nVmPeak: 12 MB\nVmHWM: 23 kB hidden-suffix");
    capture(report, sizeof report);
    check(strstr(report, "VmSize=unavailable (unrecognized field format)") &&
          strstr(report, "VmRSS=unavailable (unrecognized field format)") &&
          strstr(report, "VmPeak=unavailable (unrecognized field format)") &&
          strstr(report, "VmHWM=unavailable (unrecognized field format)"), "reject negative, overflowing, and malformed status values");
    check(!strstr(report, "hidden-suffix"), "never print raw malformed status lines");

    reset("VmSize: 0 kB\nVmRSS: 1 kB\nVmPeak: 2 kB\nVmHWM: 3 kB");
    capture(report, sizeof report);
    check(strstr(report, "VmSize=0 kB") && strstr(report, "VmHWM=3 kB"), "accept zero and a final line without a newline");

    char large[18000];
    memset(large, 'x', sizeof large - 1);
    large[sizeof large - 1] = 0;
    reset(large);
    capture(report, sizeof report);
    check(position == 16384 && reads == 32 && closes == 1, "bound status bytes read even with one huge line");
    check(strstr(report, "scan stopped at its bound (16384 bytes, 32 reads)") && !strstr(report, "xxxxxxxx"),
          "report scan bounds without exporting the oversized line");

    reset(large);
    chunk = 1;
    capture(report, sizeof report);
    check(position == 64 && reads == 64 && strstr(report, "64 bytes, 64 reads"), "bound syscall count for pathological short reads");

    reset(valid);
    errno = E2BIG;
    snx_memory_startup_report("phase\nwith-control", 0, 0, report, sizeof report);
    check(errno == E2BIG && strstr(report, "[phase_with-control]"), "sanitize the bounded phase label and preserve errno");
    check(strstr(report, "guest_virtual_base=0 guest_virtual_span=0 bytes (0 GiB)"), "report no reservation without a fictitious default span");
    reset(valid);
    char small[65];
    memset(small, 'z', sizeof small);
    capture(small, sizeof small - 1);
    check(small[63] == 0 && small[64] == 'z', "terminate a truncated output without touching the following byte");
    reset(valid);
    char one[] = {'x', 'y'};
    capture(one, 1);
    check(one[0] == 0 && one[1] == 'y', "honor a one-byte output capacity");
    reset(valid);
    errno = EDOM;
    snx_memory_startup_report(NULL, 0, 0, NULL, 100);
    snx_memory_startup_report(NULL, 0, 0, report, 0);
    check(errno == EDOM && !opens && !limits, "null and zero-sized output are harmless and preserve errno");

    /* The only real-host calls in this test are reads. Verify the diagnostic does
       not change resource limits, and does not rely solely on the synthetic fixture. */
    fixtures = false;
    struct rlimit before[3], after;
    int resources[] = {RLIMIT_AS, RLIMIT_RSS, RLIMIT_DATA};
    for (unsigned i = 0; i < 3; ++i) check(!__real_getrlimit(resources[i], &before[i]), "read host resource limit before diagnostic");
    errno = ERANGE;
    snx_memory_startup_report("host-read-only-smoke", 0, 0, report, sizeof report);
    check(errno == ERANGE && strstr(report, "VmSize=") && strstr(report, "VmRSS=") && !strstr(report, "unavailable"),
          "read the real host status without altering errno");
    for (unsigned i = 0; i < 3; ++i)
        check(!__real_getrlimit(resources[i], &after) && before[i].rlim_cur == after.rlim_cur && before[i].rlim_max == after.rlim_max,
              "host resource limits remain unchanged");
    printf("PASS: %d bounded startup memory diagnostic checks (host execution; no phone memory-limit claim)\n", checks);
    return 0;
}
