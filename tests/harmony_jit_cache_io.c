/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host regression of the actual cache_open implementation. The native compiler key alone is synthetic;
   all cache parsing, publication and platform replacement code is real. Unused JIT execution sections are
   discarded with --gc-sections. Link --wrap=fopen,fwrite,fflush,fclose,rename,remove. */
#define _GNU_SOURCE
#ifndef SNX_TEST_JIT_SOURCE
#define SNX_TEST_JIT_SOURCE "../src/common/cpu/recompiler/jit/jit_service.c"
#endif
#include SNX_TEST_JIT_SOURCE
#include <sys/stat.h>

static const char synthetic_key[] = "synthetic-native-key";
char* snx_jit_cache_key(char opt, int hook, int svc, SnxU64 guest) {
    (void)opt; (void)hook; (void)svc; (void)guest;
    return strdup(synthetic_key);
}

enum { NO_FAULT, WRITE_FAULT, FLUSH_FAULT, CLOSE_FAULT, RENAME_FAULT };
static int fault, failure_errno, checks, rename_calls, removed_previous, close_failures;
static const char *cache_path, *staged_path;
static FILE* staging;
FILE* __real_fopen(const char*, const char*);
size_t __real_fwrite(const void*, size_t, size_t, FILE*);
int __real_fflush(FILE*);
int __real_fclose(FILE*);
int __real_rename(const char*, const char*);
int __real_remove(const char*);

FILE* __wrap_fopen(const char* path, const char* mode) {
    FILE* f = __real_fopen(path, mode);
    if (staged_path && !strcmp(path, staged_path) && !strcmp(mode, "wb")) staging = f;
    return f;
}
size_t __wrap_fwrite(const void* data, size_t size, size_t count, FILE* f) {
    if (f == staging && fault == WRITE_FAULT) {
        size_t written = __real_fwrite(data, size, count / 2, f);
        errno = failure_errno;
        return written;
    }
    return __real_fwrite(data, size, count, f);
}
int __wrap_fflush(FILE* f) {
    if (f == staging && fault == FLUSH_FAULT) { errno = failure_errno; return EOF; }
    return __real_fflush(f);
}
int __wrap_fclose(FILE* f) {
    int fail = f == staging && fault == CLOSE_FAULT;
    if (f == staging) staging = NULL;
    int result = __real_fclose(f);
    if (fail) { ++close_failures; errno = failure_errno; return EOF; }
    return result;
}
int __wrap_rename(const char* from, const char* to) {
    if (staged_path && !strcmp(from, staged_path)) {
        ++rename_calls;
        if (fault == RENAME_FAULT) { errno = failure_errno; return -1; }
    }
    return __real_rename(from, to);
}
int __wrap_remove(const char* path) {
    if (cache_path && !strcmp(path, cache_path)) ++removed_previous;
    return __real_remove(path);
}
static void check(int yes, const char* why) {
    ++checks;
    if (!yes) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}
static int equal_file(const char* path, const void* data, size_t size) {
    size_t got = 0;
    unsigned char* bytes = snx_read_file(path, &got);
    int same = bytes && got == size && !memcmp(bytes, data, size);
    free(bytes);
    return same;
}
static void open_captured(SnxJitService* s, char* text, size_t size) {
    FILE* log = tmpfile();
    int console = dup(STDERR_FILENO);
    check(log && console >= 0, "capture diagnostic output");
    check(!fflush(stderr) && dup2(fileno(log), STDERR_FILENO) >= 0, "redirect diagnostic output");
    cache_open(s);
    fflush(stderr);
    check(dup2(console, STDERR_FILENO) >= 0 && !close(console), "restore diagnostic output");
    rewind(log);
    size_t n = fread(text, 1, size - 1, log);
    text[n] = 0;
    fclose(log);
}
int main(int argc, char** argv) {
    char root[] = "/tmp/snx-jit-cache-io-XXXXXX", path[1024], temporary[1032], diagnostic[4096];
    static const char previous[] = "previous complete cache with an obsolete synthetic key; preserve it if publication fails";
    check(mkdtemp(root) != NULL, "create private fixtures");
    snprintf(path, sizeof path, "%s/game.jitcache", root);
    snprintf(temporary, sizeof temporary, "%s.new", path);
    cache_path = path;
    staged_path = temporary;
    if (argc == 2 && !strcmp(argv[1], "--expect-baseline-loss")) {
        check(!snx_write_file(path, previous, sizeof previous), "seed previous cache");
        SnxJitService s = {.config = {.cache_path = path}};
        fault = RENAME_FAULT;
        failure_errno = EACCES;
        open_captured(&s, diagnostic, sizeof diagnostic);
        check(!s.cache.file && rename_calls == 1 && removed_previous == 1 && access(path, F_OK),
              "baseline deletes old cache before a denied rename");
        cache_close(&s.cache);
        fault = NO_FAULT;
        remove(temporary);
        rmdir(root);
        printf("PASS: reproduced baseline JIT cache loss on rename EACCES (%d checks)\n", checks);
        return 0;
    }
    const struct { int kind, error; const char* operation; } cases[] = {
        {WRITE_FAULT, ENOSPC, "write"}, {FLUSH_FAULT, EIO, "write"},
        {CLOSE_FAULT, EIO, "close"}, {RENAME_FAULT, EACCES, "replace"}, {RENAME_FAULT, EXDEV, "replace"}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        fault = NO_FAULT;
        check(!snx_write_file(path, previous, sizeof previous), "seed previous cache before each failure");
        SnxJitService s = {.config = {.cache_path = path}};
        fault = cases[i].kind;
        failure_errno = cases[i].error;
        rename_calls = removed_previous = 0;
        open_captured(&s, diagnostic, sizeof diagnostic);
        check(s.cache.file == NULL, "failed disk cache does not remain writable");
        check(equal_file(path, previous, sizeof previous), "failure preserves every byte of the old cache");
        check(!removed_previous, "no preemptive remove of the old cache");
        check(access(temporary, F_OK) != 0, "failed staging file is removed");
        check(rename_calls == (cases[i].kind == RENAME_FAULT), "only complete closed files reach publication");
        char error[32];
        snprintf(error, sizeof error, "errno=%d", cases[i].error);
        check(strstr(diagnostic, cases[i].operation) && strstr(diagnostic, error) &&
              strstr(diagnostic, "disk caching is disabled"), "diagnostic includes phase and exact errno");
        cache_close(&s.cache);
    }
    check(close_failures == 1, "injected close failure occurs once after the real close");
    fault = NO_FAULT;
    rename_calls = removed_previous = 0;
    SnxJitService first = {.config = {.cache_path = path}};
    open_captured(&first, diagnostic, sizeof diagnostic);
    check(first.cache.file && rename_calls == 1 && !removed_previous, "successful replacement reopens completed cache");
    cache_close(&first.cache);
    check(access(temporary, F_OK) != 0, "successful publication consumes staging file");
    SnxJitService again = {.config = {.cache_path = path}};
    rename_calls = 0;
    open_captured(&again, diagnostic, sizeof diagnostic);
    check(again.cache.file && again.cache.buffer && !rename_calls, "completed header is read and appended on the next open");
    cache_close(&again.cache);
    remove(path);
    check(!rmdir(root), "clean synthetic fixtures");
    printf("PASS: %d JIT cache publication checks (host file I/O; no guest execution)\n", checks);
    return 0;
}
