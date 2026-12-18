/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The production helper with real host mappings and injected syscall/procfs failures. This checks diagnostic
   fidelity and unchanged W^X decisions, not HarmonyOS policy, permission grants or phone execution. */
#define _GNU_SOURCE
#include "common/cpu/recompiler/loader/code_memory_ohos.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int checks, failures, denied, protect_calls, rwx, page_failure;
enum { MAPS_REAL, MAPS_DENIED, MAPS_INTERRUPTED, MAPS_LONG };
static int maps_mode, maps_fd = -1, maps_balance, map_reads;

static void check(int condition, const char* message) {
    ++checks;
    if (!condition) { ++failures; fprintf(stdout, "FAIL: %s\n", message); }
}
long __real_sysconf(int name);
long __wrap_sysconf(int name) {
    if (name == _SC_PAGESIZE && page_failure) { errno = ERANGE; return -1; }
    return __real_sysconf(name);
}
int __real_mprotect(void* at, size_t bytes, int protection);
int __wrap_mprotect(void* at, size_t bytes, int protection) {
    ++protect_calls;
    if ((protection & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC)) ++rwx;
    if (denied) { errno = denied; return -1; }
    return __real_mprotect(at, bytes, protection);
}
int __real_open(const char* path, int flags, ...);
int __wrap_open(const char* path, int flags, ...) {
    int proc = !strcmp(path, "/proc/self/maps");
    if (proc && maps_mode == MAPS_DENIED) { errno = EACCES; return -1; }
    int fd = __real_open(path, flags);
    if (proc && fd >= 0) { maps_fd = fd; ++maps_balance; }
    return fd;
}
ssize_t __real_read(int fd, void* data, size_t bytes);
ssize_t __wrap_read(int fd, void* data, size_t bytes) {
    if (fd == maps_fd) {
        ++map_reads;
        if (maps_mode == MAPS_INTERRUPTED) { errno = EINTR; return -1; }
        if (maps_mode == MAPS_LONG) {
            memset(data, ' ', bytes);
            static const char entry[] = "1-2 rw-p 00000000 00:00 0 /private/name-not-exported";
            if (bytes > sizeof entry) memcpy(data, entry, sizeof entry - 1);
            if (bytes) ((char*)data)[bytes - 1] = '\n';
            return (ssize_t)bytes;
        }
    }
    return __real_read(fd, data, bytes);
}
int __real_close(int fd);
int __wrap_close(int fd) {
    int proc = fd == maps_fd;
    if (proc) { maps_fd = -1; --maps_balance; }
    int result = __real_close(fd);
    if (proc && !result) errno = ERANGE; /* Logging cleanup must not replace mprotect's real failure. */
    return result;
}

static FILE* capture;
static int saved_stderr;
static void capture_begin(void) {
    capture = tmpfile();
    if (!capture || fflush(stderr) || (saved_stderr = dup(STDERR_FILENO)) < 0 ||
        dup2(fileno(capture), STDERR_FILENO) < 0) abort();
}
static void capture_end(char* text, size_t size) {
    if (fflush(stderr) || dup2(saved_stderr, STDERR_FILENO) < 0 || close(saved_stderr)) abort();
    rewind(capture);
    size_t count = fread(text, 1, size - 1, capture);
    text[count] = 0;
    if (!feof(capture)) abort();
    fclose(capture);
}

int main(void) {
    alarm(10);
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char* at = mmap(NULL, page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) return 2;
    char error[1024] = "unchanged", logs[4096];
    check(!snx_ohos_code_memory_begin(at, page, error, sizeof error), "normal NONE to RW succeeds");
    check(!map_reads, "successful ordinary begin does not inspect procfs");
    check(!strcmp(error, "unchanged"), "success leaves the caller's error untouched");
    at[0] = 42;
    int calls = protect_calls;
    const int errors[] = {EINVAL, EACCES};
    for (size_t i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        denied = errors[i];
        capture_begin();
        errno = ECHILD;
        snx_ohos_code_memory_log_mapping("probe.before-seal", at, page);
        int observation_errno = errno;
        int result = snx_ohos_code_memory_seal(at, page, 1, error, sizeof error);
        int number = errno;
        capture_end(logs, sizeof logs);
        check(observation_errno == ECHILD, "explicit preflight observation preserves the caller's errno");
        check(result == -1 && number == errors[i], "real syscall failure and errno survive diagnostic reads");
        check(protect_calls == ++calls, "one protection request, without a retry or fallback");
        check(strstr(error, "source=mprotect, rc=-1") && strstr(error, "address_aligned=1, length_aligned=1"),
              "aligned system refusal is distinguished from local range validation");
        check(strstr(error, "anonymous RX request rejected; code is not published") != NULL,
              "execution refusal does not claim the specific signing or policy cause");
        check(strstr(logs, "snapshot=probe.before-seal, status=matched") && strstr(logs, "snapshot=after, status=matched") &&
              strstr(logs, "permissions=rw-p, covers_request=1"), "failure records the actual containing RW mapping");
        check(at[0] == 42 && !maps_balance, "diagnostics preserve bytes and close proc descriptors");
    }
    denied = EINVAL;
    const int modes[] = {MAPS_DENIED, MAPS_INTERRUPTED, MAPS_LONG};
    const char* statuses[] = {"open-failed", "scan-limit", "scan-limit"};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        maps_mode = modes[i]; map_reads = 0;
        capture_begin();
        int result = snx_ohos_code_memory_seal(at, page, 1, error, sizeof error);
        int number = errno;
        capture_end(logs, sizeof logs);
        check(result == -1 && number == EINVAL, "proc unavailability cannot mask the execution refusal");
        check(strstr(logs, statuses[i]) && strstr(logs, "covers_request=unknown"),
              "incomplete map observation stays unknown instead of an absent mapping claim");
        check(map_reads <= 128 && !maps_balance, "proc reads and interruption retries are bounded");
        check(!strstr(logs, "private/name-not-exported"), "map paths are not exported");
    }
    maps_mode = MAPS_REAL;
    denied = 0;
    calls = protect_calls;
    check(snx_ohos_code_memory_seal(at + 1, page, 1, error, sizeof error) == -1 && errno == EINVAL &&
          strstr(error, "source=range-validation") && strstr(error, "address_aligned=0"),
          "misaligned address stays a local validation failure");
    check(snx_ohos_code_memory_seal(at, page - 1, 1, error, sizeof error) == -1 && errno == EINVAL &&
          strstr(error, "source=range-validation") && strstr(error, "length_aligned=0"),
          "misaligned length stays a local validation failure");
    page_failure = 1;
    check(snx_ohos_code_memory_begin(at, page, error, sizeof error) == -1 && errno == ERANGE &&
          strstr(error, "source=sysconf"), "page-size failure has its own source and errno");
    page_failure = 0;
    check(protect_calls == calls, "validation failure makes no protection request");
    strcpy(error, "untouched");
    check(!snx_ohos_code_memory_seal(NULL, 0, 1, error, sizeof error) && !strcmp(error, "untouched"),
          "zero-length calls remain unconditional no-ops");
    map_reads = 0;
    check(!snx_ohos_code_memory_seal(at, page, 1, error, sizeof error) && at[0] == 42,
          "normal RW to RX still succeeds with unchanged bytes");
    check(!snx_ohos_code_memory_discard(at, page, error, sizeof error), "unpublished-page discard still succeeds");
    check(!map_reads, "successful ordinary seal/discard do not inspect procfs");
    check(!rwx && !maps_balance && !munmap(at, page), "no RWX request or mapping/descriptor leak");
    printf("%s: OHOS code-memory diagnostics: %d checks, %d failures (host, not device)\n",
           failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
