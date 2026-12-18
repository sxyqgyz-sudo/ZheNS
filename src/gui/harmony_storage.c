/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#define _POSIX_C_SOURCE 200809L
#include "harmony_storage.h"
#include "gui/i18n.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failed(char* error, size_t size, const char* operation, const char* name, int code) {
    if (error && size)
        snprintf(error, size, "%s %s: %s (errno=%d)", operation, name, strerror(code), code);
    errno = code;
    return -1;
}

static int private_directory(int parent, const char* name, const char* label, char* error, size_t size) {
    if (mkdirat(parent, name, 0700) && errno != EEXIST) {
        return failed(error, size, snx_tr("Cannot create private directory (mkdirat)"), label, errno);
    }
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return failed(error, size, snx_tr("Cannot open private directory (openat)"), label, errno);
    return fd;
}

static void close_directory(int fd) {
    int code = errno;
    close(fd);
    errno = code;
}

int gui_harmony_prepare_storage(const char* files, char* root, size_t root_size, char* error, size_t error_size) {
    if (error && error_size) error[0] = 0;
    if (root && root_size) root[0] = 0;
    char private_files[4096];
    size_t n = files ? strlen(files) : 0;
    while (n > 1 && files[n - 1] == '/') --n;
    if (!files || files[0] != '/' || n <= 1 || !root || !root_size)
        return failed(error, error_size, snx_tr("Invalid private storage configuration"), "(filesDir/root)", EINVAL);
    if (n >= sizeof private_files || n + sizeof "/.scarletnx" > root_size)
        return failed(error, error_size, snx_tr("Private storage path is too long"), "(filesDir/root)", ENAMETOOLONG);
    memcpy(private_files, files, n);
    private_files[n] = 0;
    int parent = open(private_files, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0)
        return failed(error, error_size, snx_tr("Cannot open app private files directory (open)"), private_files, errno);
    int directory = private_directory(parent, ".scarletnx", ".scarletnx", error, error_size);
    close_directory(parent);
    if (directory < 0) return -1;
    const char* children[] = {"dumps", "recompiled", "keys", "tmp", "system"};
    for (size_t i = 0; i < sizeof children / sizeof children[0]; ++i) {
        int child = private_directory(directory, children[i], children[i], error, error_size);
        if (child < 0) { close_directory(directory); return -1; }
        if (!strcmp(children[i], "system")) {
            int arch = private_directory(child, "archives", "system/archives", error, error_size);
            if (arch < 0) {
                close_directory(child);
                close_directory(directory);
                return -1;
            }
            close_directory(arch);
        }
        close_directory(child);
    }
    int xdg = private_directory(directory, "xdg", "xdg", error, error_size);
    close_directory(directory);
    if (xdg < 0) return -1;
    const char* xdg_children[] = {"data", "config", "state", "cache"};
    for (size_t i = 0; i < sizeof xdg_children / sizeof xdg_children[0]; ++i) {
        char label[32];
        snprintf(label, sizeof label, "xdg/%s", xdg_children[i]);
        int child = private_directory(xdg, xdg_children[i], label, error, error_size);
        if (child < 0) { close_directory(xdg); return -1; }
        close_directory(child);
    }
    close_directory(xdg);
    snprintf(root, root_size, "%.*s/.scarletnx", (int)n, files);
    return 0;
}

int gui_harmony_configure_environment(const char* files, const char* root, char* error, size_t error_size) {
    if (error && error_size) error[0] = 0;
    const char* names[] = {"HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME"};
    const char* suffixes[] = {"", "/tmp", "/xdg/data", "/xdg/config", "/xdg/state", "/xdg/cache"};
    enum { count = sizeof names / sizeof names[0] };
    char values[count][4096], expected[4096];
    char* previous[count] = {0};
    size_t n = files ? strlen(files) : 0;
    while (n > 1 && files[n - 1] == '/') --n;
    if (!files || files[0] != '/' || n <= 1 || !root || root[0] != '/')
        return failed(error, error_size, snx_tr("Invalid private environment configuration"), "(filesDir/root)", EINVAL);
    if (n + sizeof "/.scarletnx" > sizeof expected)
        return failed(error, error_size, snx_tr("Private environment path is too long"), "(filesDir/root)", ENAMETOOLONG);
    snprintf(expected, sizeof expected, "%.*s/.scarletnx", (int)n, files);
    if (strcmp(root, expected))
        return failed(error, error_size, snx_tr("Private environment root does not match"), "filesDir/.scarletnx", EINVAL);
    memcpy(values[0], files, n);
    values[0][n] = 0;
    for (size_t i = 1; i < count; ++i) {
        int length = snprintf(values[i], sizeof values[i], "%s%s", root, suffixes[i]);
        if (length < 0 || (size_t)length >= sizeof values[i])
            return failed(error, error_size, snx_tr("Private environment path is too long"), names[i], ENAMETOOLONG);
    }

    /* Configure is called before SDL starts. Snapshot every value before making
       any change, so an allocation or setenv failure cannot silently leave a
       partly configured process. Never put inherited values in diagnostics. */
    for (size_t i = 0; i < count; ++i) {
        const char* value = getenv(names[i]);
        if (value && !(previous[i] = strdup(value))) {
            int code = errno;
            for (size_t j = 0; j < i; ++j) free(previous[j]);
            return failed(error, error_size, snx_tr("Cannot save environment (strdup)"), names[i], code);
        }
    }
    int result = 0, code = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!setenv(names[i], values[i], 1)) continue;
        code = errno;
        result = failed(error, error_size, snx_tr("Cannot set private environment (setenv)"), names[i], code);
        for (size_t j = i; j > 0;) {
            --j;
            if (previous[j] ? setenv(names[j], previous[j], 1) : unsetenv(names[j])) {
                int restore_code = errno;
                if (error && error_size) {
                    size_t used = strlen(error);
                    if (used < error_size)
                        snprintf(error + used, error_size - used, snx_tr("; cannot restore %s (%s): %s (errno=%d)"),
                                 names[j], previous[j] ? "setenv" : "unsetenv", strerror(restore_code), restore_code);
                }
            }
        }
        break;
    }
    for (size_t i = 0; i < count; ++i) free(previous[i]);
    if (result) errno = code;
    return result;
}
