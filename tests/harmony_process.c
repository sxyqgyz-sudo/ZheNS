/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Host test of process_posix.c's real OHOS thread path, with a synthetic driver; link --wrap=dup2. */
#define _POSIX_C_SOURCE 200809L
#include "gui/gui_process.h"
#include "gui/i18n.h"
#include "common/utilities/common.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static struct { _Atomic int abort, dup_calls, fail_dup; int checks; } test;
int __real_dup2(int old, int target);
int __wrap_dup2(int old, int target);
int snx_driver(int argc, char** argv);
int __wrap_dup2(int old, int target) {
    int n = atomic_fetch_add(&test.dup_calls, 1) + 1;
    if (n == atomic_load(&test.fail_dup)) { errno = EBADF; return -1; }
    return __real_dup2(old, target);
}
const char* snx_tr(const char* text) { return text; }
void snx_abort_request(int on) { atomic_store(&test.abort, on); }
int snx_abort_requested(void) { return atomic_load(&test.abort); }
int snx_driver(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "wait")) {
        puts("driver started");
        fflush(stdout);
        while (!snx_abort_requested()) { struct timespec pause = {.tv_nsec = 1000000}; nanosleep(&pause, NULL); }
        puts("driver canceled");
        return 9;
    }
    for (int i = 0; i < 10000; ++i) puts("synthetic driver output to fill the pipe");
    fputs("driver completed\n", stderr);
    return 7;
}
static void check(bool good, const char* why) {
    ++test.checks;
    if (!good) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}
static int finish(GuiProcess* process, size_t* bytes) {
    time_t until = time(NULL) + 5;
    int status = -1;
    char buffer[8192];
    *bytes = 0;
    while (!gui_process_finished(process, &status)) {
        int n = gui_process_read(process, buffer, sizeof buffer);
        if (n > 0) *bytes += (size_t)n;
        if (time(NULL) > until) { fputs("driver test timeout\n", stderr); exit(2); }
        struct timespec pause = {.tv_nsec = 1000000};
        nanosleep(&pause, NULL);
    }
    return status;
}
static bool same_fd(int fd, const struct stat* original) {
    struct stat now;
    return !fstat(fd, &now) && now.st_dev == original->st_dev && now.st_ino == original->st_ino;
}
int main(void) {
    struct stat out, err;
    check(!fstat(STDOUT_FILENO, &out) && !fstat(STDERR_FILENO, &err), "record original stdio");
    GuiProcess *a = gui_process_create(), *b = gui_process_create();
    check(a && b, "create driver slots");
    const char* wait[] = {"scarletnx", "wait", NULL};
    const char* run[] = {"scarletnx", "output", NULL};
    char why[512];
    check(gui_process_start(a, wait, why, sizeof why), "start embedded driver");
    check(!gui_process_start(b, run, why, sizeof why), "serialize independent driver slots");
    gui_process_terminate(b);
    check(!snx_abort_requested(), "terminating an idle slot leaves the active driver running");
    gui_process_terminate(a);
    size_t bytes;
    check(finish(a, &bytes) == 9 && bytes, "cancel and drain active driver");
    check(same_fd(1, &out) && same_fd(2, &err), "stdio restored after cancellation");
    check(gui_process_start(b, run, why, sizeof why), "start after cancellation");
    check(finish(b, &bytes) == 7 && bytes > 300000, "drain more than the pipe capacity and keep exit code");
    check(same_fd(1, &out) && same_fd(2, &err), "stdio restored after normal completion");
    atomic_store(&test.dup_calls, 0);
    atomic_store(&test.fail_dup, 2);
    check(!gui_process_start(a, run, why, sizeof why), "handle second dup2 failure");
    atomic_store(&test.fail_dup, 0);
    check(same_fd(1, &out) && same_fd(2, &err), "restore first dup2 after partial redirect failure");
    check(gui_process_start(a, wait, why, sizeof why), "failed setup releases global driver lock");
    gui_process_destroy(a);
    check(same_fd(1, &out) && same_fd(2, &err), "destroy waits for canceled driver and restores stdio");
    check(gui_process_start(b, run, why, sizeof why), "destroy releases global driver lock");
    check(finish(b, &bytes) == 7, "new driver works after destroy");
    gui_process_destroy(b);
    printf("PASS: %d HarmonyOS driver-thread checks (synthetic driver on host)\n", test.checks);
    return 0;
}
