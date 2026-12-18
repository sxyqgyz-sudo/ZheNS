/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host fault-injection regression for the actual atomic data-copy implementation. All files are synthetic.
   Link with --wrap for fopen,fread,ferror,fwrite,fflush,fsync,fclose,rename,link,linkat,chmod. */
#define _POSIX_C_SOURCE 200809L
#include "common/utilities/common.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { NO_FAULT, READ_FAULT, WRITE_FAULT, FLUSH_FAULT, SYNC_FAULT, CLOSE_OUT_FAULT, CLOSE_IN_FAULT, RENAME_FAULT,
       MODE_FAULT };
static int fault, fault_errno, read_count, read_failed, hardlink_calls, checks;
static FILE *copy_in, *copy_out;
static const char* source_path;
static size_t largest_read;
static char last_error[2048];
static void capture(const char* line) { snprintf(last_error, sizeof last_error, "%s", line); }

FILE* __real_fopen(const char*, const char*);
size_t __real_fread(void*, size_t, size_t, FILE*);
int __real_ferror(FILE*);
size_t __real_fwrite(const void*, size_t, size_t, FILE*);
int __real_fflush(FILE*);
int __real_fsync(int);
int __real_fclose(FILE*);
int __real_rename(const char*, const char*);
int __real_link(const char*, const char*);
int __real_chmod(const char*, mode_t);

FILE* __wrap_fopen(const char* path, const char* mode) {
    FILE* f = __real_fopen(path, mode);
    if (f && source_path && !strcmp(path, source_path) && !strcmp(mode, "rb")) copy_in = f;
    size_t n = strlen(path);
    if (f && n >= 5 && !strcmp(path + n - 5, "/copy") && !strcmp(mode, "wb")) copy_out = f;
    return f;
}
size_t __wrap_fread(void* ptr, size_t size, size_t count, FILE* f) {
    if (f == copy_in && copy_out) {
        if (size * count > largest_read) largest_read = size * count;
        if (fault == READ_FAULT && ++read_count == 2) {
            read_failed = 1;
            errno = EIO;
            return 0;
        }
    }
    return __real_fread(ptr, size, count, f);
}
int __wrap_ferror(FILE* f) { return f == copy_in && read_failed ? 1 : __real_ferror(f); }
size_t __wrap_fwrite(const void* ptr, size_t size, size_t count, FILE* f) {
    if (f == copy_out && fault == WRITE_FAULT) {
        size_t written = __real_fwrite(ptr, size, count / 2, f);
        errno = ENOSPC;
        return written;
    }
    return __real_fwrite(ptr, size, count, f);
}
int __wrap_fflush(FILE* f) {
    if (f == copy_out && fault == FLUSH_FAULT) { errno = ENOSPC; return EOF; }
    return __real_fflush(f);
}
int __wrap_fsync(int fd) {
    if (copy_out && fd == fileno(copy_out) && fault == SYNC_FAULT) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
int __wrap_fclose(FILE* f) {
    int fail = (f == copy_out && fault == CLOSE_OUT_FAULT) || (f == copy_in && fault == CLOSE_IN_FAULT);
    if (f == copy_out) copy_out = NULL;
    if (f == copy_in) copy_in = NULL;
    int rc = __real_fclose(f);
    if (fail) { errno = EIO; return EOF; }
    return rc;
}
int __wrap_rename(const char* from, const char* to) {
    if (fault == RENAME_FAULT) { errno = fault_errno; return -1; }
    return __real_rename(from, to);
}
int __wrap_chmod(const char* path, mode_t mode) {
    if (fault == MODE_FAULT) { errno = EACCES; return -1; }
    return __real_chmod(path, mode);
}
int __wrap_link(const char* from, const char* to) {
    (void)from; (void)to; ++hardlink_calls; errno = EACCES; return -1;
}
int __wrap_linkat(int fromfd, const char* from, int tofd, const char* to, int flags) {
    (void)fromfd; (void)from; (void)tofd; (void)to; (void)flags;
    ++hardlink_calls; errno = EACCES; return -1;
}
static void check(int ok, const char* what) {
    ++checks;
    if (!ok) { fprintf(stderr, "FAIL: %s (errno=%d: %s)\n", what, errno, strerror(errno)); exit(1); }
}
static void contents(const char* path, const void* bytes, size_t size) {
    size_t got = 0;
    unsigned char* actual = snx_read_file(path, &got);
    check(actual && got == size && !memcmp(actual, bytes, size), "file contents preserved or fully replaced");
    free(actual);
}
static void no_staging(const char* root) {
    DIR* dir = opendir(root);
    check(dir != NULL, "inspect destination directory");
    struct dirent* ent;
    int found = 0;
    while ((ent = readdir(dir))) found |= !strncmp(ent->d_name, ".snx-", 5);
    closedir(dir);
    check(!found, "no abandoned staging directory");
}
static void reset(int kind, int error) {
    fault = kind; fault_errno = error; read_count = read_failed = 0;
    copy_in = copy_out = NULL;
    last_error[0] = 0;
}
int main(void) {
    char root[] = "/tmp/snx-file-io-XXXXXX";
    static const char old[] = "previous complete game data";
    enum { DATA_SIZE = 3 * 65536 + 193 };
    unsigned char* data = malloc(DATA_SIZE);
    check(data != NULL && mkdtemp(root) != NULL, "create isolated fixture directory");
    for (size_t i = 0; i < DATA_SIZE; i++) data[i] = (unsigned char)(i * 29 + i / 83);
    char *source = snx_path_join(root, "source.nro"), *target = snx_path_join(root, "main.nro");
    char *other = snx_path_join(root, "kept.nro"), *sparse = snx_path_join(root, "sparse.nro");
    check(!snx_write_file(source, data, DATA_SIZE), "create multi-chunk source");
    source_path = source;
    snx_error_sink(capture);
    for (int kind = READ_FAULT; kind <= RENAME_FAULT; ++kind) {
        static const char* const stages[] = {"", "read source", "write staging file", "flush staging file",
                                             "sync staging file", "close staging file", "close source",
                                             "replace destination"};
        reset(NO_FAULT, 0);
        check(!snx_write_file(target, old, sizeof old), "create existing complete target");
        reset(kind, EACCES);
        check(snx_copy_file_atomic(source, target) != 0, "injected copy operation fails");
        int expected = kind == WRITE_FAULT || kind == FLUSH_FAULT ? ENOSPC : kind == RENAME_FAULT ? EACCES : EIO;
        check(errno == expected, "first I/O error survives cleanup");
        check(strstr(last_error, stages[kind]) && strstr(last_error, source) && strstr(last_error, target) &&
              strstr(last_error, "errno="), "failure log contains operation, paths and errno");
        reset(NO_FAULT, 0);
        contents(target, old, sizeof old);
        contents(source, data, DATA_SIZE);
        no_staging(root);
    }
    reset(RENAME_FAULT, EXDEV);
    check(snx_copy_file_atomic(source, target) != 0 && errno == EXDEV, "cross-device commit fails without copying over target");
    reset(NO_FAULT, 0);
    contents(target, old, sizeof old);
    no_staging(root);
    check(!snx_copy_file_atomic(source, target), "complete copy succeeds while hard-link calls are denied");
    contents(target, data, DATA_SIZE);
    check(!snx_copy_file_atomic(source, source), "source and destination can be the same path");
    contents(source, data, DATA_SIZE);
    check(!snx_copy_file_range_atomic(source, 71, 1234, target), "range copy publishes only the requested bytes");
    contents(target, data + 71, 1234);
    check(snx_copy_file_range_atomic(source, DATA_SIZE - 10, 20, target) != 0 && errno == EIO,
          "truncated range fails without publishing partial data");
    contents(target, data + 71, 1234);
    check(!snx_copy_file_range_atomic(source, 71, 1234, source), "range copy can replace its own input safely");
    contents(source, data + 71, 1234);
    check(!snx_copy_file_range_atomic(source, 0, 0, target), "zero-byte range is valid");
    contents(target, "", 0);

    check(!snx_write_file(other, old, sizeof old) && !unlink(target) && !symlink(other, target), "create destination symbolic link");
    check(!snx_copy_file_atomic(source, target), "copy replaces a destination link rather than its referent");
    contents(other, old, sizeof old);
    contents(target, data + 71, 1234);
    check(!unlink(target) && !__real_link(other, target), "create synthetic destination hard link");
    check(!snx_copy_file_atomic(source, target), "copy detaches destination hard link without modifying old inode");
    contents(other, old, sizeof old);
    check(!snx_write_file(target, old, sizeof old) && !chmod(target, 0600), "create previous module cache copy");
    reset(MODE_FAULT, EACCES);
    check(snx_copy_executable_atomic(source, target) != 0 && errno == EACCES,
          "denied executable mode fails before replacing old module");
    check(strstr(last_error, "set executable mode") != NULL, "mode refusal is identified in the error log");
    reset(NO_FAULT, 0);
    contents(target, old, sizeof old);
    struct stat st;
    check(!stat(target, &st) && (st.st_mode & 0777) == 0600, "failed executable copy preserves old mode");
    no_staging(root);
    check(!snx_copy_executable_atomic(source, target), "executable cache copy succeeds");
    check(!stat(target, &st) && (st.st_mode & 0777) == 0755, "executable mode is present when copy is published");
    contents(target, data + 71, 1234);
    check(!unlink(target) && !mkdir(target, 0700), "create destination directory conflict");
    check(snx_copy_file_atomic(source, target) != 0 && snx_is_dir(target), "directory conflict is preserved");
    check(!rmdir(target), "remove synthetic directory conflict");

    int fd = open(sparse, O_WRONLY | O_CREAT | O_EXCL, 0600);
    off_t offset = ((off_t)1 << 32) + 29;
    check(fd >= 0 && lseek(fd, offset, SEEK_SET) == offset && write(fd, old, sizeof old) == sizeof old && !close(fd),
          "create sparse source with data beyond 4 GiB");
    source_path = sparse;
    check(!snx_copy_file_range_atomic(sparse, (SnxU64)offset, sizeof old, target), "64-bit source offset survives range copy");
    contents(target, old, sizeof old);
    check(largest_read <= 65536, "copy I/O requests are bounded to 64 KiB");
    check(!hardlink_calls, "atomic data copies issue no link or linkat");
    no_staging(root);
    source_path = NULL;
    free(source); free(target); free(other); free(sparse); free(data);
    check(!snx_remove_tree(root), "remove synthetic fixtures");
    snx_error_sink(NULL);
    printf("harmony_file_io: %d checks passed; fault injection, prior-data preservation, same-file/range and >4 GiB offsets\n", checks);
    return 0;
}
