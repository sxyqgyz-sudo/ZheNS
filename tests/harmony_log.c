/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Standalone host tests; wrap write, pread, openat, fsync. No real device identifiers, games or keys. */
#define _POSIX_C_SOURCE 200809L
#include "gui/harmony_log.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct {
    int checks, fail_write, append_fd, deny_log_open, deny_runtime_open, deny_read, fail_sync;
    bool append, truncate;
} test = {.append_fd = -1};
ssize_t __real_write(int fd, const void* data, size_t size);
ssize_t __real_pread(int fd, void* data, size_t size, off_t offset);
int __real_openat(int fd, const char* path, int flags, ...);
int __real_fsync(int fd);
int __wrap_openat(int fd, const char* path, int flags, ...) {
    if (test.deny_log_open && !strcmp(path, "driver-current.log")) { errno = EACCES; return -1; }
    if (test.deny_runtime_open && !strcmp(path, "test.log")) { errno = EACCES; return -1; }
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode_t mode = va_arg(args, mode_t);
        va_end(args);
        return __real_openat(fd, path, flags, mode);
    }
    return __real_openat(fd, path, flags);
}
int __wrap_fsync(int fd) {
    if (test.fail_sync) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (test.fail_write) { errno = ENOSPC; return -1; }
    return __real_write(fd, data, size);
}
ssize_t __wrap_pread(int fd, void* data, size_t size, off_t offset) {
    if (test.deny_read) { errno = EIO; return -1; }
    if (test.truncate && size >= 1024 * 1024) {
        test.truncate = false;
        if (ftruncate(test.append_fd, 0)) abort();
    }
    if (test.append && size >= 1024 * 1024) {
        test.append = false;
        const char* extra = "APPENDED_AFTER_SIZE_SNAPSHOT";
        if (__real_write(test.append_fd, extra, strlen(extra)) != (ssize_t)strlen(extra)) abort();
    }
    return __real_pread(fd, data, size, offset);
}
static void check(bool good, const char* why) {
    ++test.checks;
    if (!good) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}
static void put(const char* path, const void* text, size_t size) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    check(fd >= 0 && write(fd, text, size) == (ssize_t)size, "write synthetic log");
    close(fd);
}
static char* get(int fd, uint64_t bytes) {
    check(bytes < 40 * 1024 * 1024, "bounded synthetic export size");
    char* data = malloc((size_t)bytes + 1);
    check(data && pread(fd, data, (size_t)bytes, 0) == (ssize_t)bytes, "read exported report");
    data[bytes] = 0;
    struct stat file;
    check(!fstat(fd, &file) && (uint64_t)file.st_size == bytes, "returned byte count matches output");
    return data;
}
static void remove_tree(const char* path) {
    DIR* dir = opendir(path);
    if (!dir) return;
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[4096];
        snprintf(child, sizeof child, "%s/%s", path, entry->d_name);
        struct stat st;
        if (!lstat(child, &st) && S_ISDIR(st.st_mode)) remove_tree(child);
        else unlink(child);
    }
    closedir(dir);
    rmdir(path);
}
static int compare_name(const void* a, const void* b) {
    return strcmp(*(const char* const*)a, *(const char* const*)b);
}
static size_t collect_regular_archives(const char* dir_path, const char* prefix, char names[][256], size_t max_names) {
    DIR* dir = opendir(dir_path);
    check(dir != NULL, "open archive directory for verification");
    char* sorted[32];
    size_t count = 0;
    size_t plen = strlen(prefix);
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        const char* name = entry->d_name;
        size_t len = strlen(name);
        if (len <= plen + 5 || strncmp(name, prefix, plen) || name[plen] != '-' || strcmp(name + len - 4, ".log")) continue;
        char full[4096];
        snprintf(full, sizeof full, "%s/%s", dir_path, name);
        struct stat st;
        if (lstat(full, &st) || !S_ISREG(st.st_mode)) continue;
        check(count < max_names && count < 32 && len < 256, "bounded archive count");
        snprintf(names[count], 256, "%s", name);
        sorted[count] = names[count];
        ++count;
    }
    closedir(dir);
    if (count > 1) {
        qsort(sorted, count, sizeof sorted[0], compare_name);
        char ordered[32][256];
        for (size_t i = 0; i < count; ++i) snprintf(ordered[i], sizeof ordered[i], "%s", sorted[i]);
        for (size_t i = 0; i < count; ++i) snprintf(names[i], 256, "%s", ordered[i]);
    }
    return count;
}
static void test_archive_retention(int fd) {
    char aroot[] = "/tmp/snx-archive-test-XXXXXX", alogs[4096], agame[4096], adir[4096], apath[4096], error[512];
    uint64_t written = 0;
    check(mkdtemp(aroot) != NULL, "create archive test root");
    snprintf(alogs, sizeof alogs, "%s/logs", aroot);
    snprintf(agame, sizeof agame, "%s/state", aroot);
    snprintf(adir, sizeof adir, "%s/archive", alogs);
    check(!mkdir(alogs, 0700) && !mkdir(agame, 0700), "create archive test directories");
    check(!gui_harmony_logs_prepare(aroot, alogs, error, sizeof error), "prepare empty archive test session");
    check(!gui_harmony_logs_export(fd, "empty archive", &written, error, sizeof error), "export before any archive exists");
    char* report = get(fd, written);
    check(strstr(report, "----- archived-logs (index) -----") && strstr(report, "No archived session/runtime logs yet."),
          "empty archive index is explicitly reported");
    free(report);
    snprintf(apath, sizeof apath, "%s/secret.txt", aroot);
    put(apath, "ARCHIVE_SYMLINK_SECRET\n", 23);
    check(!mkdir(adir, 0700), "precreate archive directory for safety fixtures");
    snprintf(apath, sizeof apath, "%s/session-00000000-000000-000.log", adir);
    check(!symlink("../secret.txt", apath), "create symlink inside archive directory");
    snprintf(apath, sizeof apath, "%s/keep-me.txt", adir);
    put(apath, "UNMATCHED_ARCHIVE_FILE\n", 23);
    snprintf(apath, sizeof apath, "%s/runtime-00000000-000000-000.log", adir);
    check(!mkdir(apath, 0700), "create subdirectory with matching archive name");
    for (int round = 1; round <= 7; ++round) {
        char body[64];
        int n = snprintf(body, sizeof body, "ARCHIVE_SESSION_ROUND_%d\n", round);
        snprintf(apath, sizeof apath, "%s/session-current.log", alogs);
        put(apath, body, (size_t)n);
        n = snprintf(body, sizeof body, "ARCHIVE_RUNTIME_ROUND_%d\n", round);
        snprintf(apath, sizeof apath, "%s/arch.log", agame);
        put(apath, body, (size_t)n);
        gui_harmony_game_log(agame, "arch");
        check(!gui_harmony_logs_prepare(aroot, alogs, error, sizeof error), "rotate and archive multi-round logs");
    }
    char session_names[16][256], runtime_names[16][256];
    size_t scount = collect_regular_archives(adir, "session", session_names, 16);
    size_t rcount = collect_regular_archives(adir, "runtime", runtime_names, 16);
    check(scount == 5 && rcount == 5, "retain at most 5 archived session logs and 5 archived runtime logs");
    for (size_t i = 0; i < 5; ++i) {
        char expected[64], actual[128] = {0};
        snprintf(expected, sizeof expected, "ARCHIVE_SESSION_ROUND_%zu\n", i + 3);
        snprintf(apath, sizeof apath, "%s/%s", adir, session_names[i]);
        int afd = open(apath, O_RDONLY);
        check(afd >= 0 && read(afd, actual, sizeof actual - 1) == (ssize_t)strlen(expected) && !close(afd) &&
              !strcmp(actual, expected), "archived session logs retain the latest 5 rounds in order");
        memset(actual, 0, sizeof actual);
        snprintf(expected, sizeof expected, "ARCHIVE_RUNTIME_ROUND_%zu\n", i + 3);
        snprintf(apath, sizeof apath, "%s/%s", adir, runtime_names[i]);
        afd = open(apath, O_RDONLY);
        check(afd >= 0 && read(afd, actual, sizeof actual - 1) == (ssize_t)strlen(expected) && !close(afd) &&
              !strcmp(actual, expected), "archived runtime logs retain the latest 5 rounds in order");
    }
    struct stat st;
    snprintf(apath, sizeof apath, "%s/session-00000000-000000-000.log", adir);
    check(!lstat(apath, &st) && S_ISLNK(st.st_mode), "archive cleanup skips symlinks safely");
    snprintf(apath, sizeof apath, "%s/keep-me.txt", adir);
    check(!lstat(apath, &st) && S_ISREG(st.st_mode), "archive cleanup skips non-matching files safely");
    snprintf(apath, sizeof apath, "%s/runtime-00000000-000000-000.log", adir);
    check(!lstat(apath, &st) && S_ISDIR(st.st_mode), "archive cleanup skips subdirectories safely");
    check(!gui_harmony_logs_export(fd, "archive index", &written, error, sizeof error), "export report with archive index");
    report = get(fd, written);
    const char* index_pos = strstr(report, "----- archived-logs (index) -----");
    const char* summary_pos = strstr(report, "Export summary:");
    check(index_pos && summary_pos && index_pos < summary_pos, "archive index appears before export summary");
    check(strstr(index_pos, session_names[4]) && strstr(index_pos, runtime_names[4]),
          "archive index lists latest archived session and runtime filenames");
    check(!strstr(report, "ARCHIVE_SYMLINK_SECRET") && !strstr(report, "keep-me.txt") &&
          !strstr(report, "ARCHIVE_SESSION_ROUND_3") && !strstr(report, "ARCHIVE_RUNTIME_ROUND_3"),
          "archive index excludes symlinks, non-matching files and full archived bodies");
    free(report);
    remove_tree(aroot);
}
int main(void) {
    char root[] = "/tmp/snx-log-test-XXXXXX", logs[4096], game[4096], path[4096], output[] = "/tmp/snx-log-output-XXXXXX";
    char error[512];
    uint64_t written = 0;
    int fd = mkstemp(output);
    check(fd >= 0, "create export destination");
    unlink(output);
    int owned = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    check(owned >= 0, "duplicate destination descriptor");
    check(!gui_harmony_logs_export(owned, "startupError: synthetic configure failure", &written, error, sizeof error),
          "export startup diagnostic before native configuration");
    close(owned);
    char* report = get(fd, written);
    check(strstr(report, "synthetic configure failure") && strstr(report, "System:") && strstr(report, "Compiler:"),
          "startup failure and environment appear without existing logs");
    free(report);
    check(fcntl(fd, F_GETFD) >= 0, "original ArkTS descriptor remains valid");
    check(mkdtemp(root) != NULL, "create private test data");
    snprintf(logs, sizeof logs, "%s/logs", root);
    snprintf(game, sizeof game, "%s/state", root);
    check(!mkdir(logs, 0700) && !mkdir(game, 0700), "create private log directories");
    check(!gui_harmony_logs_prepare(root, logs, error, sizeof error), "start first session");
    snprintf(path, sizeof path, "%s/session-current.log", logs);
    put(path, "session one\n", 12);
    gui_harmony_log_driver("prepare first game\n", 19);
    snprintf(path, sizeof path, "%s/test.log", game);
    put(path, "runtime from session one\n", 25);
    char runtime_directory[4096];
    snprintf(runtime_directory, sizeof runtime_directory, "%s/", game); /* g_statedir has this form */
    gui_harmony_game_log(runtime_directory, "test");
    snprintf(path, sizeof path, "%s/threads.txt", game);
    put(path, "synthetic thread report\n", 24);
    snprintf(path, sizeof path, "%s/prod.keys", root);
    put(path, "DO_NOT_EXPORT_SYNTHETIC_KEY_FILE", 32);
    char captures[4096], capture[4096];
    snprintf(captures, sizeof captures, "%s/gpu-diagnostics", game);
    check(!mkdir(captures, 0700), "create GPU diagnostic root");
    snprintf(captures, sizeof captures, "%s/gpu-diagnostics/current", game);
    check(!mkdir(captures, 0700), "create current GPU diagnostics");
    snprintf(path, sizeof path, "%s/session.txt", captures);
    put(path, "GPU_SESSION_SYNTHETIC\n", 22);
    snprintf(capture, sizeof capture, "%s/capture-003.txt", captures);
    const char* shader = "pipeline=76261ff913d63f28\nstatus=BEGIN\nSPIRV-BYTES-HEX=03022307\n";
    put(capture, shader, strlen(shader));
    snprintf(path, sizeof path, "%s/capture-004.txt", captures);
    check(!symlink("../../../prod.keys", path), "create a diagnostic symlink outside the allowlist");
    snprintf(path, sizeof path, "%s/unlisted.txt", captures);
    put(path, "DO_NOT_EXPORT_UNLISTED_CAPTURE", 29);
    check(!gui_harmony_logs_export(fd, "test device", &written, error, sizeof error), "export current session and game logs");
    report = get(fd, written);
    check(strstr(report, "session one") && strstr(report, "prepare first game") && strstr(report, "runtime from session one"),
          "include console, piped driver output and runtime logs");
    check(strstr(report, "synthetic thread report") && !strstr(report, "DO_NOT_EXPORT"), "include threads and exclude key file");
    check(strstr(report, "GPU_SESSION_SYNTHETIC") && strstr(report, shader) && strstr(report, "GPU_captures=1"),
          "export actual named GPU capture bytes and mark the retained capture count");
    check(strstr(report, "capture-004.txt (unavailable)") && strstr(report, "Source snapshot: observed="),
          "reject diagnostic symlinks and include exact source snapshot metadata");
    free(report);
    int capture_fd = open(capture, O_RDWR);
    struct stat capture_before, capture_after;
    check(capture_fd >= 0 && !fstat(capture_fd, &capture_before), "open GPU source alias fixture");
    check(gui_harmony_logs_export(capture_fd, "capture alias", &written, error, sizeof error) &&
          !fstat(capture_fd, &capture_after) && capture_before.st_size == capture_after.st_size,
          "reject export over a GPU capture before truncating it");
    close(capture_fd);
    /* Model a new process on its ArkTS welcome page: configure binds old paths but SDL never starts. */
    gui_harmony_logs_bind("/nonexistent-snx-test", "/nonexistent-snx-test/logs");
    gui_harmony_logs_bind(root, logs);
    check(!gui_harmony_logs_export(fd, "welcome page before SDL", &written, error, sizeof error),
          "recover previous crash logs before SDL starts");
    report = get(fd, written);
    check(strstr(report, "welcome page before SDL") && strstr(report, "session one") &&
          strstr(report, "prepare first game") && strstr(report, "runtime from session one") &&
          strstr(report, "synthetic thread report"), "read-only binding restores all previous session log paths");
    check(strstr(report, "session-previous.log (unavailable)") && strstr(report, "GPU_SESSION_SYNTHETIC"),
          "welcome export reports absent previous text and preserves the crashed GPU capture");
    free(report);
    test.deny_runtime_open = 1;
    check(!gui_harmony_logs_prepare(root, logs, error, sizeof error), "rotate while the prior runtime cannot be read");
    test.deny_runtime_open = 0;
    check(!gui_harmony_logs_export(fd, "prior source denied", &written, error, sizeof error),
          "export a failed previous-log snapshot diagnostic");
    report = get(fd, written);
    check(strstr(report, "operation=open previous log snapshot;") && strstr(report, "errno=13"),
          "preserve source-open EACCES when unlink of the absent previous snapshot sets ENOENT");
    free(report);
    gui_harmony_game_log(game, "test");
    snprintf(path, sizeof path, "%s/threads.txt", game);
    put(path, "STALE_THREADS_FROM_EARLIER_RUN\n", sizeof "STALE_THREADS_FROM_EARLIER_RUN\n" - 1);
    check(!gui_harmony_logs_prepare(root, logs, error, sizeof error), "rotate to the next app session");
    snprintf(path, sizeof path, "%s/test.log", game);
    put(path, "runtime from session two\n", 25);
    gui_harmony_game_log(game, "test");
    check(!gui_harmony_logs_export(fd, "test", &written, error, sizeof error), "export previous and current sessions");
    report = get(fd, written);
    check(strstr(report, "session-previous.log") && strstr(report, "session one") && strstr(report, "runtime from session one") &&
          strstr(report, "runtime from session two"), "previous game survives runtime file reuse");
    snprintf(path, sizeof path, "%s/threads.txt", game);
    int thread_fd = open(path, O_RDONLY);
    char pending[512] = {0};
    check(thread_fd >= 0 && read(thread_fd, pending, sizeof pending - 1) > 0 && !close(thread_fd) &&
          strstr(pending, "Thread snapshot: status=pending; pid=") && !strstr(pending, "STALE_THREADS") &&
          strstr(report, "STALE_THREADS_FROM_EARLIER_RUN"),
          "new run has a PID-stamped pending marker while the previous thread snapshot is preserved");
    free(report);
    snprintf(path, sizeof path, "%s/session-current.log", logs);
    const size_t large_size = 32 * 1024 * 1024;
    unsigned char* large = malloc(large_size);
    check(large != NULL, "allocate bounded synthetic log fixture");
    memset(large, 'x', large_size);
    memcpy(large, "STARTUP_SURVIVES\n", 17);
    memcpy(large + large_size - 128, "FATAL_SURVIVES\n", 15);
    large[large_size - 2] = 0xe4;
    large[large_size - 1] = 0xb8;
    put(path, large, large_size);
    free(large);
    test.append_fd = open(path, O_WRONLY | O_APPEND);
    check(test.append_fd >= 0, "open live append fixture");
    test.append = true;
    check(!gui_harmony_logs_export(fd, "live", &written, error, sizeof error), "export while a source is appended");
    check(!test.append, "append occurred during source copy");
    close(test.append_fd);
    report = get(fd, written);
    check(strstr(report, "EXPORT GAP: omitted=16777216 bytes") && !strstr(report, "APPENDED_AFTER_SIZE_SNAPSHOT"),
          "head plus tail uses observed size despite a concurrent append");
    check(strstr(report, "STARTUP_SURVIVES") && strstr(report, "FATAL_SURVIVES") &&
          strstr(report, "INCOMPLETE SNAPSHOT") && strstr(report, "clipped=1"),
          "retain startup and failure evidence while explicitly counting the omitted middle");
    check(strstr(report, "xx??\n") != NULL, "repair trailing interrupted UTF-8 without losing an unfinished line");
    free(report);
    int source = open(path, O_RDWR);
    struct stat before, after;
    check(source >= 0 && !fstat(source, &before), "open source alias fixture");
    check(gui_harmony_logs_export(source, "alias", &written, error, sizeof error) && !fstat(source, &after) &&
          before.st_size == after.st_size, "reject exporting over a source log before truncating it");
    test.append_fd = source;
    test.truncate = true;
    check(!gui_harmony_logs_export(fd, "source rotated while exporting", &written, error, sizeof error) && !test.truncate,
          "finish a bounded export when a live source shrinks during copying");
    report = get(fd, written);
    check(strstr(report, "short_read=1") && strstr(report, "size_after=0") && strstr(report, "short_reads=1"),
          "report the incomplete read and observed truncation instead of claiming complete evidence");
    free(report);
    close(source);
    test.fail_write = 1;
    int result = gui_harmony_logs_export(fd, "failure", &written, error, sizeof error);
    test.fail_write = 0;
    check(result && strstr(error, "write") && fcntl(fd, F_GETFD) >= 0, "report ENOSPC without closing caller descriptor");
    check(!gui_harmony_logs_export(fd, "retry", &written, error, sizeof error), "export succeeds after a storage failure");
    report = get(fd, written);
    free(report);
    /* Log-file failures must themselves remain exportable, without recording attempted file contents. */
    test.deny_log_open = 1;
    gui_harmony_log_driver("DO_NOT_EXPORT_FAILED_WRITE", 26);
    check(!gui_harmony_logs_export(fd, "denied source", &written, error, sizeof error),
          "export the available logs when one source cannot be opened");
    test.deny_log_open = 0;
    report = get(fd, written);
    check(strstr(report, "operation=open driver-current.log") && strstr(report, "operation=open log;") &&
          strstr(report, "errno=13") && !strstr(report, "DO_NOT_EXPORT_FAILED_WRITE"),
          "report denied log open both in memory and as an unavailable source without content");
    free(report);
    test.deny_read = 1;
    check(!gui_harmony_logs_export(fd, "unreadable tail", &written, error, sizeof error),
          "export marks unreadable source tails instead of inventing a rotation cause");
    test.deny_read = 0;
    report = get(fd, written);
    check(strstr(report, "operation=read log snapshot; errno=5") && !strstr(report, "unavailable during rotation"),
          "tail failure includes actual EIO");
    free(report);
    test.fail_write = 1;
    gui_harmony_log_driver("DO_NOT_EXPORT_FAILED_WRITE", 26);
    test.fail_write = 0;
    /* A failed manifest update retains the previous game's on-disk path for a restart. */
    test.fail_sync = 1;
    gui_harmony_game_log(game, "new-failed-game");
    test.fail_sync = 0;
    gui_harmony_logs_bind(root, logs);
    check(!gui_harmony_logs_export(fd, "log failures", &written, error, sizeof error), "export log-write failure records");
    report = get(fd, written);
    check(strstr(report, "operation=write driver-current.log") && strstr(report, "errno=28") &&
          strstr(report, "operation=fsync game-current.path staging") && strstr(report, "runtime from session two"),
          "ENOSPC and manifest fsync error remain available; previous game manifest was preserved");
    free(report);
    char other_game[4096];
    snprintf(other_game, sizeof other_game, "%s/other-state", root);
    check(!mkdir(other_game, 0700), "create a second game's private state");
    snprintf(path, sizeof path, "%s/other.log", other_game);
    put(path, "runtime from another game\n", 26);
    gui_harmony_game_log(other_game, "other");
    gui_harmony_logs_bind(root, logs);
    check(!gui_harmony_logs_export(fd, "different game", &written, error, sizeof error),
          "export after switching games and rebinding the persisted manifests");
    report = get(fd, written);
    check(strstr(report, "runtime from another game") && strstr(report, "previous-game/gpu-diagnostics/current/capture-003.txt") &&
          strstr(report, shader), "previous game's actual GPU capture survives a different game launch");
    free(report);
    snprintf(path, sizeof path, "%s/threads.txt", other_game);
    check(!unlink(path) && !mkfifo(path, 0600), "replace the pending marker with a non-regular diagnostic source");
    alarm(5);
    check(!gui_harmony_logs_export(fd, "FIFO source", &written, error, sizeof error),
          "a FIFO source cannot block diagnostic export before its type is checked");
    alarm(0);
    report = get(fd, written);
    check(strstr(report, "----- threads-current.txt (unavailable) -----\noperation=read log snapshot; errno=22"),
          "report non-regular source EINVAL explicitly");
    free(report);
    unlink(path);
    char previous_manifest[4096], saved_manifest[4096];
    snprintf(previous_manifest, sizeof previous_manifest, "%s/game-previous.path", logs);
    snprintf(saved_manifest, sizeof saved_manifest, "%s/saved-previous.path", logs);
    check(!rename(previous_manifest, saved_manifest) && !mkfifo(previous_manifest, 0600),
          "create a non-regular previous manifest");
    alarm(5);
    gui_harmony_logs_bind(root, logs);
    alarm(0);
    check(!gui_harmony_logs_export(fd, "FIFO manifest", &written, error, sizeof error),
          "manifest binding rejects a FIFO without blocking app startup");
    report = get(fd, written);
    check(strstr(report, "operation=invalid log manifest size/type; path=game-previous.path; errno=22"),
          "report the manifest file type error");
    free(report);
    unlink(previous_manifest);
    check(!rename(saved_manifest, previous_manifest), "restore the synthetic regular manifest");
    gui_harmony_logs_bind(root, logs);
    for (int i = 0; i < 100; ++i) gui_harmony_log_io_error("synthetic repeated failure", path, EIO);
    check(!gui_harmony_logs_export(fd, "bounded errors", &written, error, sizeof error), "bound repeated in-memory errors");
    report = get(fd, written);
    check(!strstr(report, "current process; omitted=0"), "report how many diagnostics were omitted at the memory limit");
    free(report);
    test_archive_retention(fd);
    close(fd);
    remove_tree(root);
    printf("PASS: %d HarmonyOS log export checks (host execution, synthetic diagnostics)\n", test.checks);
    return 0;
}
