/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host execution of the real first-start directory initializer. All files are synthetic. */
#define _POSIX_C_SOURCE 200809L
#include "gui/harmony_storage.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Link with -Wl,--wrap=setenv,--wrap=unsetenv. Failure injection is used only
   inside a forked test process; the host test's inherited environment is never
   changed. These values and all files below are synthetic. */
static const char* fail_set_name;
static const char* fail_unset_name;
int __real_setenv(const char*, const char*, int);
int __real_unsetenv(const char*);
int __wrap_setenv(const char* name, const char* value, int overwrite) {
    if (fail_set_name && !strcmp(name, fail_set_name)) {
        fail_set_name = NULL;
        errno = ENOMEM;
        return -1;
    }
    return __real_setenv(name, value, overwrite);
}
int __wrap_unsetenv(const char* name) {
    if (fail_unset_name && !strcmp(name, fail_unset_name)) {
        fail_unset_name = NULL;
        errno = EACCES;
        return -1;
    }
    return __real_unsetenv(name);
}

static const char* env_names[] = {
    "HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME"
};
enum { env_count = sizeof env_names / sizeof env_names[0] };

static int checks;
static void check(bool good, const char* why) {
    ++checks;
    if (!good) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}
static void put(const char* path, const char* text) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    check(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text), "write synthetic sentinel");
    close(fd);
}
static void same(const char* path, const char* expected) {
    char data[100] = {0};
    int fd = open(path, O_RDONLY);
    check(fd >= 0, "open preserved sentinel");
    ssize_t n = read(fd, data, sizeof data);
    check(n == (ssize_t)strlen(expected) && !memcmp(data, expected, (size_t)n), "preserve existing bytes");
    close(fd);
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

static void environment_matches(const char* const* expected) {
    for (size_t i = 0; i < env_count; ++i) {
        const char* value = getenv(env_names[i]);
        check(expected[i] ? value && !strcmp(value, expected[i]) : !value, env_names[i]);
    }
}

static void exercise_environment(const char* files, const char* root) {
    const char* public_values[] = {"/storage/Users/currentUser", "/tmp/public-runtime", "/public/data",
                                   "/public/config", "/public/state", "/public/cache"};
    for (size_t i = 0; i < env_count; ++i)
        check(!setenv(env_names[i], public_values[i], 1), "seed synthetic inherited public environment");

    char private_root[4096], error[1024];
    check(!gui_harmony_prepare_storage(files, private_root, sizeof private_root, error, sizeof error),
          "prepare private directories with public environment inherited");
    environment_matches(public_values);
    check(!strcmp(private_root, root), "directory preparation does not depend on public HOME or XDG");

    char private_values[env_count][4096];
    const char* expected[env_count];
    const char* suffixes[] = {"", "/tmp", "/xdg/data", "/xdg/config", "/xdg/state", "/xdg/cache"};
    for (size_t i = 0; i < env_count; ++i) {
        snprintf(private_values[i], sizeof private_values[i], "%s%s", i ? root : files, suffixes[i]);
        expected[i] = private_values[i];
    }
    check(!gui_harmony_configure_environment(files, root, error, sizeof error) && !*error,
          "replace inherited public paths with app-private paths");
    environment_matches(expected);

    char trailing[4096];
    snprintf(trailing, sizeof trailing, "%s///", files);
    check(!gui_harmony_configure_environment(trailing, root, error, sizeof error), "normalize HOME trailing slash");
    environment_matches(expected);
    check(gui_harmony_configure_environment("relative/path", root, error, sizeof error) && errno == EINVAL &&
              strstr(error, "errno=22"), "invalid environment path fails with errno before mutation");
    environment_matches(expected);
    check(gui_harmony_configure_environment(files, "/tmp/foreign-root", error, sizeof error) && errno == EINVAL &&
              strstr(error, "does not match"), "reject root outside supplied private files directory");
    environment_matches(expected);
    char overlong[4200];
    memset(overlong, 'x', sizeof overlong - 1);
    overlong[0] = '/';
    overlong[sizeof overlong - 1] = 0;
    check(gui_harmony_configure_environment(overlong, root, error, sizeof error) && errno == ENAMETOOLONG,
          "reject too-long environment paths before mutation");
    environment_matches(expected);

    const char* rollback_values[env_count];
    for (size_t i = 0; i < env_count; ++i) {
        rollback_values[i] = (i == 1 || i == 2) ? NULL : public_values[i];
        check(rollback_values[i] ? !setenv(env_names[i], rollback_values[i], 1) : !unsetenv(env_names[i]),
              "seed set and absent values for rollback");
    }
    fail_set_name = "XDG_STATE_HOME";
    check(gui_harmony_configure_environment(files, root, error, sizeof error) && errno == ENOMEM &&
              strstr(error, "XDG_STATE_HOME") && strstr(error, "setenv") && strstr(error, "errno=12"),
          "setenv failure reports the exact variable, operation, and errno");
    environment_matches(rollback_values);
    fail_set_name = "XDG_STATE_HOME";
    fail_unset_name = "TMPDIR";
    check(gui_harmony_configure_environment(files, root, error, sizeof error) && errno == ENOMEM &&
              strstr(error, "XDG_STATE_HOME") && strstr(error, "errno=12") &&
              strstr(error, "cannot restore TMPDIR (unsetenv)") && strstr(error, "errno=13"),
          "rollback failure is explicit and does not hide the original error");
    rollback_values[1] = expected[1];
    environment_matches(rollback_values);
    check(!gui_harmony_configure_environment(files, root, error, sizeof error), "configuration retry succeeds");
    environment_matches(expected);
}

static void environment_subprocess(const char* files, const char* root) {
    char* parent_values[env_count] = {0};
    for (size_t i = 0; i < env_count; ++i) {
        const char* value = getenv(env_names[i]);
        if (value) {
            parent_values[i] = strdup(value);
            check(parent_values[i] != NULL, "snapshot parent environment without changing it");
        }
    }
    int descriptors[2];
    check(!pipe(descriptors), "create child result pipe");
    pid_t child = fork();
    check(child >= 0, "fork isolated environment test process");
    if (!child) {
        close(descriptors[0]);
        checks = 0;
        exercise_environment(files, root);
        int child_checks = checks;
        if (write(descriptors[1], &child_checks, sizeof child_checks) != sizeof child_checks) _exit(1);
        close(descriptors[1]);
        _exit(0);
    }
    close(descriptors[1]);
    int status = 0, child_checks = 0;
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "isolated environment tests complete successfully");
    check(read(descriptors[0], &child_checks, sizeof child_checks) == sizeof child_checks,
          "receive isolated environment check count");
    close(descriptors[0]);
    checks += child_checks;
    environment_matches((const char* const*)parent_values);
    for (size_t i = 0; i < env_count; ++i) free(parent_values[i]);
}

int main(void) {
    char files[] = "/tmp/snx-private-files-XXXXXX", root[1024], error[512], path[4096], expected[1024];
    check(mkdtemp(files) != NULL, "create synthetic private files directory");
    check(!gui_harmony_prepare_storage(files, root, sizeof root, error, sizeof error), "initialize first start");
    snprintf(expected, sizeof expected, "%s/.scarletnx", files);
    check(!strcmp(root, expected), "root is inside private files");
    const char* names[] = {"dumps", "recompiled", "keys", "tmp", "xdg", "xdg/data", "xdg/config", "xdg/state", "xdg/cache"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", root, names[i]);
        struct stat st;
        check(!lstat(path, &st) && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700,
              "create each default private directory with owner access");
    }
    snprintf(path, sizeof path, "%s/logs", root);
    check(access(path, F_OK) != 0, "welcome configuration does not create or rotate logs");
    check(!mkdir(path, 0700), "make synthetic prior-session logs");
    const char* sentinels[] = {"logs/session-current.log", "logs/session-previous.log", "keys/prod.keys",
                               "dumps/owned.nsp", "recompiled/owned-module", "tmp/existing-temp-file",
                               "xdg/data/existing-data", "xdg/config/existing-config", "xdg/state/existing-state",
                               "xdg/cache/existing-cache"};
    for (size_t i = 0; i < sizeof sentinels / sizeof sentinels[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", root, sentinels[i]);
        put(path, "synthetic existing data");
    }
    char trailing[4096];
    snprintf(trailing, sizeof trailing, "%s///", files);
    check(!gui_harmony_prepare_storage(trailing, root, sizeof root, error, sizeof error), "reopen with trailing slash");
    check(!strcmp(root, expected), "normalize private root path");
    for (size_t i = 0; i < sizeof sentinels / sizeof sentinels[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", root, sentinels[i]);
        same(path, "synthetic existing data");
    }
    environment_subprocess(files, root);
    for (size_t i = 0; i < sizeof sentinels / sizeof sentinels[0]; ++i) {
        snprintf(path, sizeof path, "%s/%s", root, sentinels[i]);
        same(path, "synthetic existing data");
    }
    char bad[] = "/tmp/snx-private-conflict-XXXXXX", badroot[1024], child[2048];
    check(mkdtemp(bad) != NULL, "create synthetic conflicting private files directory");
    snprintf(badroot, sizeof badroot, "%s/.scarletnx", bad);
    put(badroot, "existing ordinary file");
    check(gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error) && !*root && strstr(error, ".scarletnx"),
          "ordinary file at data root produces specific failure");
    same(badroot, "existing ordinary file");
    check(!unlink(badroot) && !symlink(expected, badroot), "place a data-root symlink");
    check(gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error) && !*root,
          "refuse linked data root");
    check(!unlink(badroot) && !mkdir(badroot, 0700), "restore data root directory");
    snprintf(child, sizeof child, "%s/recompiled", badroot);
    put(child, "not a directory");
    check(gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error) && !*root && strstr(error, "recompiled"),
          "specific default-directory conflict is reported");
    same(child, "not a directory");
    check(!unlink(child) && !symlink(expected, child), "place a default-directory symlink");
    check(gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error) && !*root && strstr(error, "recompiled"),
          "refuse linked default directory");
    check(!unlink(child), "remove only the synthetic symlink");
    check(!gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error), "retry after directory conflict succeeds");
    const char* runtime_dirs[] = {"tmp", "xdg/data", "xdg/config", "xdg/state", "xdg/cache", "xdg"};
    for (size_t i = 0; i < sizeof runtime_dirs / sizeof runtime_dirs[0]; ++i) {
        snprintf(child, sizeof child, "%s/%s", badroot, runtime_dirs[i]);
        remove_tree(child);
        put(child, "preserve conflicting runtime file");
        check(gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error) && !*root &&
                  errno == ENOTDIR && strstr(error, runtime_dirs[i]) && strstr(error, "openat") && strstr(error, "errno="),
              "runtime directory conflict reports operation and errno");
        same(child, "preserve conflicting runtime file");
        check(!unlink(child) && !symlink(expected, child), "place runtime-directory symlink");
        check(gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error) && !*root &&
                  strstr(error, runtime_dirs[i]) && strstr(error, "openat") && strstr(error, "errno="),
              "refuse linked runtime directory with a specific failure");
        snprintf(path, sizeof path, "%s/logs/session-current.log", expected);
        same(path, "synthetic existing data");
        check(!unlink(child), "remove only the synthetic runtime symlink");
        check(!gui_harmony_prepare_storage(bad, root, sizeof root, error, sizeof error),
              "runtime directory initialization succeeds after conflict removal");
    }
    check(gui_harmony_prepare_storage(files, root, 8, error, sizeof error) && !*root, "reject too-small output buffer");
    check(gui_harmony_prepare_storage("relative/path", root, sizeof root, error, sizeof error) && !*root,
          "reject relative context directory");
    check(gui_harmony_prepare_storage("/", root, sizeof root, error, sizeof error) && !*root,
          "refuse filesystem root as app context");
    snprintf(child, sizeof child, "%s/linked-files", bad);
    check(!symlink(files, child), "place a context-directory symlink");
    snprintf(trailing, sizeof trailing, "%s/", child);
    check(gui_harmony_prepare_storage(trailing, root, sizeof root, error, sizeof error) && !*root,
          "trailing slash must not bypass no-follow context check");
    remove_tree(bad);
    remove_tree(files);
    printf("PASS: %d HarmonyOS private storage/environment checks (host execution, synthetic files; environment isolated in child)\n", checks);
    return 0;
}
