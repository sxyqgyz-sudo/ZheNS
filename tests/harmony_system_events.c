/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host callback/storage tests with narrow public SDK stubs. No phone events. */
#define _POSIX_C_SOURCE 200809L
#include "gui/harmony_system_events.h"
#include "gui/harmony_log.h"
#include <bundle/native_interface_bundle.h>
#include <hiappevent/hiappevent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct HiAppEvent_Watcher { int fixture; };
static HiAppEvent_Watcher watcher;
static OH_HiAppEvent_OnReceive on_receive;
static const char* scenario;
static const char* fixture_root;
static int creates, filters, adds, destroys, partial_write;
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_condition = PTHREAD_COND_INITIALIZER;
static bool gate_entered, gate_release, block_sync;
#define CHECK(test) do { if (!(test)) { fprintf(stderr, "harmony_system_events:%d: %s\n", __LINE__, #test); exit(1); } } while (0)
ssize_t __real_write(int fd, const void* data, size_t size);
ssize_t __wrap_write(int fd, const void* data, size_t size);
int __real_fsync(int fd);
int __wrap_fsync(int fd);
int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
int __wrap_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
int __real_open(const char*, int, ...);
int __wrap_open(const char*, int, ...);
int __wrap_open(const char* path, int flags, ...) {
    char fixture[4096];
    if (!strcmp(path, "/")) {
        snprintf(fixture, sizeof fixture, "%s/os-sandbox", fixture_root);
        path = fixture;
    }
    if (flags & O_CREAT) {
        va_list args; va_start(args, flags); mode_t mode = va_arg(args, mode_t); va_end(args);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}
OH_NativeBundle_ApplicationInfo OH_NativeBundle_GetCurrentApplicationInfo(void) {
    return (OH_NativeBundle_ApplicationInfo){strdup("org.scarletnx.harmony"), strdup("")};
}
static void wait_at_gate(void) {
    pthread_mutex_lock(&gate_lock);
    gate_entered = true;
    pthread_cond_broadcast(&gate_condition);
    while (!gate_release) pthread_cond_wait(&gate_condition, &gate_lock);
    pthread_mutex_unlock(&gate_lock);
}
int __wrap_fsync(int fd) { if (block_sync) wait_at_gate(); return __real_fsync(fd); }
int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*start)(void*), void* data) {
    return !strcmp(scenario, "thread-failure") ? EAGAIN : __real_pthread_create(thread, attr, start, data);
}
ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (partial_write == 1) { partial_write = 2; return __real_write(fd, data, size / 2); }
    if (partial_write == 2) { partial_write = 0; errno = ENOSPC; return -1; }
    return __real_write(fd, data, size);
}
static void emit(const char* name, const char* params) {
    CHECK(on_receive != NULL);
    HiAppEvent_AppEventInfo info = {"OS", name, 1, params};
    HiAppEvent_AppEventGroup group = {name, &info, 1};
    on_receive("OS", &group, 1);
}
HiAppEvent_Watcher* OH_HiAppEvent_CreateWatcher(const char* name) {
    CHECK(!strcmp(name, "ScarletNXSystemEvents"));
    ++creates;
    return !strcmp(scenario, "create-failure") ? NULL : &watcher;
}
void OH_HiAppEvent_DestroyWatcher(HiAppEvent_Watcher* value) { CHECK(value == &watcher); ++destroys; }
int OH_HiAppEvent_SetAppEventFilter(HiAppEvent_Watcher* value, const char* domain, uint8_t types,
                                   const char* const* names, int count) {
    CHECK(value == &watcher && !strcmp(domain, "OS") && !types && count == 1);
    const char* expected[] = {"APP_CRASH", "APP_FREEZE", "RESOURCE_OVERLIMIT", "APP_KILLED"};
    CHECK(filters < 4 && !strcmp(names[0], expected[filters]));
    ++filters;
    return !strcmp(scenario, "filter-failure") && !strcmp(names[0], "APP_KILLED") ? -1 : 0;
}
int OH_HiAppEvent_SetWatcherOnReceive(HiAppEvent_Watcher* value, OH_HiAppEvent_OnReceive callback) {
    CHECK(value == &watcher && callback);
    on_receive = callback;
    return 0;
}
int OH_HiAppEvent_AddWatcher(HiAppEvent_Watcher* value) {
    CHECK(value == &watcher && filters == 4);
    ++adds;
    if (!strcmp(scenario, "add-failure")) return -5;
    if (!strcmp(scenario, "worker-pending")) wait_at_gate();
    /* Exercise synchronous backlog delivery without deadlocking registration. */
    emit("APP_KILLED", "{\"reason\":\"SYNTHETIC_BACKLOG\",\"last_exit_detail_info\":{\"pid\":\"7\",\"rss\":\"1234\"}}");
    return 0;
}
static void put(const char* path, const char* text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text) && !close(fd));
}
static void* concurrent_receive(void* unused) {
    (void)unused;
    for (int i = 0; i < 8; ++i) emit("APP_FREEZE", "{\"reason\":\"SYNTHETIC_CONCURRENT\"}");
    return NULL;
}
static void inspect_gate(const char* expected, const char* root) {
    pthread_mutex_lock(&gate_lock);
    while (!gate_entered) pthread_cond_wait(&gate_condition, &gate_lock);
    char status[768];
    gui_harmony_system_events_snapshot(status, sizeof status);
    CHECK(strstr(status, expected));
    /* A repeated configuration must also return while callback fsync holds
       the recorder lock; the callback is released only after this call. */
    gui_harmony_system_events_start(root);
    gate_release = true;
    pthread_cond_broadcast(&gate_condition);
    pthread_mutex_unlock(&gate_lock);
}
static void wait_ready(void) {
    const struct timespec pause = {0, 1000000};
    for (int i = 0; i < 5000; ++i) {
        char status[768];
        gui_harmony_system_events_snapshot(status, sizeof status);
        if (!strstr(status, "snapshot=busy") &&
            (strstr(status, "registration=complete") || strstr(status, "registration=worker_failed"))) return;
        nanosleep(&pause, NULL);
    }
    CHECK(!"registration never completed");
}
int main(int argc, char** argv) {
    CHECK(argc == 3);
    scenario = argv[1];
    const char* root = argv[2];
    fixture_root = root;
    char logs[4096], path[4096], status[768], error[512];
    CHECK(snprintf(logs, sizeof logs, "%s/logs", root) > 0);
    CHECK(!mkdir(logs, 0700) || errno == EEXIST);
    gui_harmony_logs_bind(root, logs);
    if (!strcmp(scenario, "symlink") || !strcmp(scenario, "hardlink")) {
        char victim[4096];
        snprintf(victim, sizeof victim, "%s/untouched.txt", root);
        put(victim, "KEEP_ME_UNCHANGED\n");
        snprintf(path, sizeof path, "%s/%s", logs, GUI_HARMONY_SYSTEM_EVENTS_CURRENT);
        CHECK(!strcmp(scenario, "symlink") ? !symlink(victim, path) : !link(victim, path));
    }
    gui_harmony_system_events_start(root);
    if (!strcmp(scenario, "worker-pending")) inspect_gate("registration=pending", root);
    wait_ready();
    gui_harmony_system_events_start(root); /* Idempotent, no lost subscription. */
    CHECK(creates == (strcmp(scenario, "thread-failure") != 0));
    if (!strcmp(scenario, "thread-failure") || !strcmp(scenario, "create-failure")) CHECK(!filters && !adds && !destroys);
    else CHECK(filters == 4 && adds == 1 && destroys == !strcmp(scenario, "add-failure"));
    if (!strcmp(scenario, "normal") || !strcmp(scenario, "restart")) {
        emit("APP_CRASH", "{\n\"reason\":\"SYNTHETIC_CRASH\",\"message\":\"quote \\\" and slash \\\\\"\n}");
        emit("RESOURCE_OVERLIMIT", "{\"reason\":\"SYNTHETIC_OVERLIMIT\"}");
        pthread_t threads[2];
        CHECK(!pthread_create(&threads[0], NULL, concurrent_receive, NULL));
        CHECK(!pthread_create(&threads[1], NULL, concurrent_receive, NULL));
        CHECK(!pthread_join(threads[0], NULL) && !pthread_join(threads[1], NULL));
        HiAppEvent_AppEventInfo wrong = {"not_OS", "APP_CRASH", 1, "PRIVATE_OTHER_EVENT"};
        HiAppEvent_AppEventGroup group = {"APP_CRASH", &wrong, 1};
        on_receive("OS", &group, 1);
        wrong.domain = "OS"; wrong.name = "UNREQUESTED_EVENT";
        on_receive("OS", &group, 1);
        CHECK(!gui_harmony_logs_prepare(root, logs, error, sizeof error));
        CHECK(!gui_harmony_logs_prepare(root, logs, error, sizeof error));
    } else if (!strcmp(scenario, "rotate")) {
        char* params = malloc(65536 + 16);
        CHECK(params != NULL);
        memset(params, 'a', 65536 + 15); params[65536 + 15] = 0;
        /* Truncate inside a UTF-8 character: the enclosing record stays valid. */
        memcpy(params + 65535, "\xe4\xb8\xad", 3);
        for (int i = 0; i < 20; ++i) emit("APP_CRASH", params);
        free(params);
        emit("APP_KILLED", "{\"reason\":\"SYNTHETIC_LAST_AFTER_ROTATION\"}");
    } else if (!strcmp(scenario, "partial-write")) {
        partial_write = 1;
        emit("APP_KILLED", "{\"reason\":\"SYNTHETIC_PARTIAL_MUST_BE_REMOVED\"}");
        CHECK(!partial_write);
        emit("APP_KILLED", "{\"reason\":\"SYNTHETIC_RECOVERED_WRITE\"}");
    } else if (!strcmp(scenario, "batch")) {
        HiAppEvent_AppEventInfo events[65];
        for (int i = 0; i < 65; ++i)
            events[i] = (HiAppEvent_AppEventInfo){"OS", "APP_FREEZE", 1, "{\"reason\":\"SYNTHETIC_BATCH\"}"};
        HiAppEvent_AppEventGroup group = {"APP_FREEZE", events, 65};
        on_receive("OS", &group, 1);
    } else if (!strcmp(scenario, "callback-busy")) {
        block_sync = true;
        pthread_t thread;
        CHECK(!pthread_create(&thread, NULL, concurrent_receive, NULL));
        inspect_gate("snapshot=busy", root); /* Must return before fsync is released. */
        CHECK(!pthread_join(thread, NULL));
        block_sync = false;
    } else if (!strncmp(scenario, "core-", 5) || !strncmp(scenario, "report-", 7)) {
        snprintf(path, sizeof path, "%s/event-input.json", root);
        int fd = open(path, O_RDONLY);
        struct stat file;
        CHECK(fd >= 0 && !fstat(fd, &file) && file.st_size > 0 && file.st_size < 3 * 1024 * 1024);
        char* params = malloc((size_t)file.st_size + 1);
        CHECK(params && read(fd, params, (size_t)file.st_size) == file.st_size && !close(fd));
        params[file.st_size] = 0;
        emit("APP_CRASH", params);
        free(params);
    }
    gui_harmony_system_events_snapshot(status, sizeof status);
    snprintf(path, sizeof path, "%s/status.txt", root); put(path, status);
    if (!strcmp(scenario, "normal") || !strcmp(scenario, "restart") || !strcmp(scenario, "rotate") ||
        !strncmp(scenario, "report-", 7) || !strncmp(scenario, "core-", 5)) {
        snprintf(path, sizeof path, "%s/export.txt", root);
        int fd = open(path, O_RDWR | O_CREAT, 0600);
        uint64_t written;
        CHECK(fd >= 0 && !gui_harmony_logs_export(fd, status, &written, error, sizeof error) && written && !close(fd));
        snprintf(path, sizeof path, "%s/%s", logs, GUI_HARMONY_SYSTEM_EVENTS_CURRENT);
        fd = open(path, O_RDWR);
        struct stat before, after;
        CHECK(fd >= 0 && !fstat(fd, &before));
        CHECK(gui_harmony_logs_export(fd, status, &written, error, sizeof error) && !fstat(fd, &after));
        CHECK(before.st_size == after.st_size && !close(fd));
        /* Export header remains large enough for a full native job diagnostic. */
        char large[8192]; memset(large, 'x', sizeof large - 1); large[sizeof large - 1] = 0;
        snprintf(path, sizeof path, "%s/large-export.txt", root);
        fd = open(path, O_RDWR | O_CREAT, 0600);
        CHECK(fd >= 0 && !gui_harmony_logs_export(fd, large, &written, error, sizeof error) && !close(fd));
    }
    puts("harmony_system_events: synthetic SDK callback/storage checks passed");
    return 0;
}
