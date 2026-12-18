/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Standalone host test. Link with --wrap=write,--wrap=fsync,--wrap=linkat,--wrap=renameat2 and -pthread.
   Hard links are always denied to reproduce the device policy; the importer must not need them. */
#define _GNU_SOURCE
#include "gui/harmony_import.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct {
    int checks, fail_write, fail_sync, calls, rename_error, parallel;
    _Atomic int link_calls, rename_calls, wrong_rename_flags;
    _Atomic uint64_t written;
    pthread_barrier_t commit_barrier;
} test;
ssize_t __real_write(int fd, const void* data, size_t size);
int __real_fsync(int fd);
int __real_renameat2(int olddir, const char* oldname, int newdir, const char* newname, unsigned flags);
ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (test.fail_write) { errno = ENOSPC; return -1; }
    ssize_t n = __real_write(fd, data, size);
    if (n > 0) atomic_fetch_add(&test.written, (uint64_t)n);
    return n;
}
int __wrap_fsync(int fd) {
    if (test.fail_sync && --test.fail_sync == 0) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
int __wrap_linkat(int olddir, const char* oldname, int newdir, const char* newname, int flags) {
    (void)olddir; (void)oldname; (void)newdir; (void)newname; (void)flags;
    atomic_fetch_add(&test.link_calls, 1);
    errno = EACCES;
    return -1;
}
int __wrap_renameat2(int olddir, const char* oldname, int newdir, const char* newname, unsigned flags) {
    atomic_fetch_add(&test.rename_calls, 1);
    if (flags != RENAME_NOREPLACE) atomic_fetch_add(&test.wrong_rename_flags, 1);
    if (test.rename_error) { errno = test.rename_error; return -1; }
    if (test.parallel && !strcmp(newname, "parallel.nsp")) pthread_barrier_wait(&test.commit_barrier);
    return __real_renameat2(olddir, oldname, newdir, newname, flags);
}
static void check(bool condition, const char* text) {
    ++test.checks;
    if (!condition) { fprintf(stderr, "FAIL: %s\n", text); exit(1); }
}
static int cancel(void* data) { (void)data; return ++test.calls > 1; }
static int entries(const char* root, const char* sub, bool partial) {
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", root, sub);
    DIR* dir = opendir(path);
    if (!dir) return 0;
    int count = 0;
    struct dirent* e;
    while ((e = readdir(dir)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && (!partial || strstr(e->d_name, ".part"))) ++count;
    closedir(dir);
    return count;
}
static void remove_tree(const char* path) {
    DIR* dir = opendir(path);
    if (dir) {
        struct dirent* e;
        while ((e = readdir(dir))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char child[4096];
            snprintf(child, sizeof child, "%s/%s", path, e->d_name);
            struct stat s;
            if (!lstat(child, &s) && S_ISDIR(s.st_mode)) remove_tree(child);
            else unlink(child);
        }
        closedir(dir);
        rmdir(path);
    }
}
static bool same_file(const char* path, int source, size_t size) {
    unsigned char *expected = malloc(size), *actual = malloc(size);
    int fd = open(path, O_RDONLY);
    bool same = expected && actual && fd >= 0 && pread(source, expected, size, 0) == (ssize_t)size &&
                read(fd, actual, size) == (ssize_t)size && !memcmp(expected, actual, size);
    if (fd >= 0) close(fd);
    free(expected); free(actual);
    return same;
}
typedef struct {
    const char* root;
    int fd, result;
    size_t size;
    char path[4096], error[512];
} Parallel;
static void* parallel_import(void* data) {
    Parallel* job = data;
    job->result = gui_harmony_import_fd(job->root, job->fd, "parallel.nsp", (int64_t)job->size, "game", NULL, NULL,
                                        job->path, sizeof job->path, job->error, sizeof job->error);
    return NULL;
}
int main(int argc, char** argv) {
    char root[] = "/tmp/snx-import-test-XXXXXX", path[4096], error[512], source[] = "/tmp/snx-import-source-XXXXXX";
    check(mkdtemp(root) != NULL, "create private test directory");
    int fd = mkstemp(source);
    check(fd >= 0, "create source");
    unlink(source);
    enum { size = 3 * 65536 + 17 };
    unsigned char* bytes = malloc(size);
    check(bytes != NULL, "allocate fixture");
    for (size_t i = 0; i < size; ++i) bytes[i] = (unsigned char)(i * 29);
    memcpy(bytes, "PFS0", 4);
    check(write(fd, bytes, size) == size, "write synthetic container");
    check(lseek(fd, 7, SEEK_SET) == 7, "set picker descriptor offset");
    atomic_store(&test.written, 0);
    int first = gui_harmony_import_fd(root, fd, "fixture.nsp", size, "game", NULL, NULL,
                                     path, sizeof path, error, sizeof error);
    check(atomic_load(&test.written) == size, "source bytes are copied exactly once before commit");
    if (argc == 2 && !strcmp(argv[1], "--expect-link-permission-failure")) {
        check(first != 0 && !*path && strstr(error, "Cannot commit the imported file: Permission denied"),
              "old importer reproduces the exact device error after a successful copy");
        check(atomic_load(&test.link_calls) == 1 && !atomic_load(&test.rename_calls),
              "old importer fails specifically at the denied hard-link commit");
        check(!entries(root, "dumps", false), "failed legacy commit removes its temporary file");
        check(lseek(fd, 0, SEEK_CUR) == 7, "failed legacy commit preserves source descriptor position");
        printf("PASS: reproduced baseline linkat EACCES: %s (%d checks)\n", error, test.checks);
        free(bytes); close(fd); remove_tree(root);
        return 0;
    }
    check(!first, "stream and atomically rename NSP while all hard links are denied");
    check(!atomic_load(&test.link_calls) && atomic_load(&test.rename_calls) == 1,
          "new importer never attempts a hard link");
    check(lseek(fd, 0, SEEK_CUR) == 7, "preserve picker descriptor offset");
    int imported = open(path, O_RDONLY);
    check(imported >= 0, "open imported file");
    unsigned char* copy = malloc(size);
    check(copy && read(imported, copy, size) == size && !memcmp(bytes, copy, size), "all streamed bytes match");
    struct stat mode;
    check(!fstat(imported, &mode) && (mode.st_mode & 0777) == 0600, "private file permissions");
    close(imported);
    free(copy);
    check(!gui_harmony_import_fd(root, fd, "fixture.nsp", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error) &&
          strstr(path, "fixture (1).nsp"), "collision gets a new leaf without replacement");
    check(entries(root, "dumps", false) == 2, "both committed files remain");
    const char* bad[] = {"../escape.nsp", "dir/game.nsp", "dir\\game.nsp", "C:game.nsp", "", ".", "..", "bad\n.nsp"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        check(gui_harmony_import_fd(root, fd, bad[i], -1, "game", NULL, NULL, path, sizeof path, error, sizeof error) && !*path,
              "reject unsafe import leaf");
    check(gui_harmony_import_fd(root, fd, "bad.zip", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "reject unrelated format");
    check(gui_harmony_import_fd(root, fd, "size.nsp", size - 1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "reject changed picker size");
    check(gui_harmony_import_fd(root, -1, "bad.nsp", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "reject invalid descriptor");
    test.calls = 0;
    check(gui_harmony_import_fd(root, fd, "cancel.nsp", -1, "game", cancel, NULL, path, sizeof path, error, sizeof error) &&
          strstr(error, "canceled"), "cancel between chunks");
    check(entries(root, "dumps", false) == 2 && !entries(root, "dumps", true), "cancellation removes partial file");
    test.fail_write = 1;
    int failed = gui_harmony_import_fd(root, fd, "full.nsp", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error);
    test.fail_write = 0;
    check(failed && strstr(error, "write") && !*path, "surface ENOSPC from a real write");
    check(entries(root, "dumps", false) == 2 && !entries(root, "dumps", true), "ENOSPC preserves existing files");
    for (int i = 1; i <= 2; ++i) {
        test.fail_sync = i;
        check(gui_harmony_import_fd(root, fd, "sync.nsp", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
              "report file or directory sync failure");
        check(entries(root, "dumps", false) == 2 && !entries(root, "dumps", true), "sync failure leaves no new file");
    }
    const int rename_errors[] = {EACCES, EPERM, ENOSYS, EOPNOTSUPP, EINVAL};
    for (size_t i = 0; i < sizeof rename_errors / sizeof rename_errors[0]; ++i) {
        test.rename_error = rename_errors[i];
        int result = gui_harmony_import_fd(root, fd, "denied.nsp", size, "game", NULL, NULL,
                                           path, sizeof path, error, sizeof error);
        test.rename_error = 0;
        char expected[32];
        snprintf(expected, sizeof expected, "errno=%d", rename_errors[i]);
        check(result != 0 && !*path && strstr(error, "renameat2/RENAME_NOREPLACE") && strstr(error, expected),
              "denied or unsupported atomic rename reports the operation and exact errno");
        check(entries(root, "dumps", false) == 2 && !entries(root, "dumps", true),
              "failed atomic rename preserves existing files and removes partial data");
        check(lseek(fd, 0, SEEK_CUR) == 7, "failed atomic rename preserves picker descriptor position");
    }
    unsigned char bad_header[4] = {0};
    check(pwrite(fd, bad_header, 4, 0) == 4, "change fixture header");
    check(gui_harmony_import_fd(root, fd, "bad.nsz", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "reject header mismatch");
    check(pwrite(fd, "HEAD", 4, 0x100) == 4, "set XCI header");
    check(!gui_harmony_import_fd(root, fd, "cart.xcz", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "accept XCZ outer XCI header for real driver parsing");
    check(pwrite(fd, "DXCI", 4, 0x100) == 4, "set decrypted XCI header");
    check(!gui_harmony_import_fd(root, fd, "plain.dxci", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "accept decrypted XCI header");
    check(pwrite(fd, "NRO0", 4, 0x10) == 4, "set NRO header");
    check(!gui_harmony_import_fd(root, fd, "homebrew.nro", -1, "game", NULL, NULL, path, sizeof path, error, sizeof error),
          "accept NRO for real driver parsing");
    check(pwrite(fd, "PFS0", 4, 0) == 4, "restore synthetic NSP header for collision cases");
    char occupied[4096], retained[4096], linked[4096];
    snprintf(occupied, sizeof occupied, "%s/dumps/protected.nsp", root);
    int saved = open(occupied, O_WRONLY | O_CREAT | O_EXCL, 0600);
    check(saved >= 0 && write(saved, "keep", 4) == 4 && !close(saved), "create pre-existing different content");
    check(!gui_harmony_import_fd(root, fd, "protected.nsp", size, "game", NULL, NULL,
                                 path, sizeof path, error, sizeof error) && strstr(path, "protected (1).nsp"),
          "existing file causes a numbered copy");
    char retained_bytes[8] = {0};
    saved = open(occupied, O_RDONLY);
    check(saved >= 0 && read(saved, retained_bytes, sizeof retained_bytes) == 4 && !memcmp(retained_bytes, "keep", 4),
          "atomic commit never overwrites existing file contents");
    close(saved);
    check(same_file(path, fd, size), "numbered copy has all source bytes");
    snprintf(occupied, sizeof occupied, "%s/dumps/directory.nsp", root);
    check(!mkdir(occupied, 0700), "create pre-existing directory target");
    check(!gui_harmony_import_fd(root, fd, "directory.nsp", size, "game", NULL, NULL,
                                 path, sizeof path, error, sizeof error) && strstr(path, "directory (1).nsp"),
          "existing directory is skipped without replacement");
    check(!lstat(occupied, &mode) && S_ISDIR(mode.st_mode), "pre-existing directory remains a directory");
    snprintf(retained, sizeof retained, "%s/victim", root);
    saved = open(retained, O_WRONLY | O_CREAT | O_EXCL, 0600);
    check(saved >= 0 && write(saved, "keep", 4) == 4 && !close(saved), "create symlink victim fixture");
    snprintf(linked, sizeof linked, "%s/dumps/linked.nsp", root);
    check(!symlink(retained, linked), "create pre-existing symlink target");
    check(!gui_harmony_import_fd(root, fd, "linked.nsp", size, "game", NULL, NULL,
                                 path, sizeof path, error, sizeof error) && strstr(path, "linked (1).nsp"),
          "existing symlink is skipped without following or replacing it");
    check(!lstat(linked, &mode) && S_ISLNK(mode.st_mode), "pre-existing symlink remains intact");
    saved = open(retained, O_RDONLY);
    check(saved >= 0 && read(saved, retained_bytes, sizeof retained_bytes) == 4 && !memcmp(retained_bytes, "keep", 4),
          "symlink victim content remains untouched");
    close(saved);
    Parallel jobs[2] = {{.root = root, .fd = fd, .size = size}, {.root = root, .fd = fd, .size = size}};
    pthread_t threads[2];
    check(!pthread_barrier_init(&test.commit_barrier, NULL, 2), "create simultaneous commit barrier");
    test.parallel = 1;
    atomic_store(&test.written, 0);
    check(!pthread_create(&threads[0], NULL, parallel_import, &jobs[0]) &&
          !pthread_create(&threads[1], NULL, parallel_import, &jobs[1]), "start same-name concurrent imports");
    check(!pthread_join(threads[0], NULL) && !pthread_join(threads[1], NULL), "join concurrent imports");
    test.parallel = 0;
    check(!pthread_barrier_destroy(&test.commit_barrier), "release commit barrier");
    check(!jobs[0].result && !jobs[1].result && strcmp(jobs[0].path, jobs[1].path),
          "simultaneous same-name commits both succeed with distinct paths");
    check(same_file(jobs[0].path, fd, size) && same_file(jobs[1].path, fd, size),
          "concurrent imports each retain complete source contents");
    check(atomic_load(&test.written) == (uint64_t)size * 2, "concurrent commit requires no second content copy");
    check(lseek(fd, 0, SEEK_CUR) == 7, "concurrent pread imports preserve shared source offset");
    check(!ftruncate(fd, 128) && pwrite(fd, "example = not-a-real-key\n", 25, 0) == 25, "create synthetic key text");
    check(!gui_harmony_import_fd(root, fd, "prod.keys", 128, "keys", NULL, NULL, path, sizeof path, error, sizeof error) &&
          strstr(path, "/imported_keys/"), "key import uses private staging directory");
    check(!gui_harmony_import_fd(root, fd, "prod.keys", 128, "keys", NULL, NULL, path, sizeof path, error, sizeof error) &&
          strstr(path, "/imported_keys/prod (1).keys"), "repeated key selection has the exact GUI-supported copy name");
    check(entries(root, "imported_keys", false) == 2, "repeated selection keeps both complete staged key copies");
    check(!ftruncate(fd, 16 * 1024 * 1024 + 1), "create oversized sparse key fixture");
    check(gui_harmony_import_fd(root, fd, "large.keys", -1, "keys", NULL, NULL, path, sizeof path, error, sizeof error),
          "bound key file size");
    char other[] = "/tmp/snx-import-link-XXXXXX", link[4096];
    check(mkdtemp(other) != NULL, "create symlink fixture directory");
    snprintf(link, sizeof link, "%s/imported_keys", other);
    check(!symlink(root, link) && !ftruncate(fd, 128), "create destination symlink");
    check(gui_harmony_import_fd(other, fd, "symlink.keys", -1, "keys", NULL, NULL, path, sizeof path, error, sizeof error),
          "refuse symlink destination directory");
    check(!entries(root, "dumps", true) && !entries(root, "imported_keys", true), "all partial files removed");
    check(!atomic_load(&test.link_calls) && !atomic_load(&test.wrong_rename_flags),
          "all new commits avoid hard links and require atomic no-replace");
    free(bytes);
    close(fd);
    remove_tree(other);
    remove_tree(root);
    printf("PASS: %d HarmonyOS file import checks (host execution; no device or game runtime claim)\n", test.checks);
    return 0;
}
