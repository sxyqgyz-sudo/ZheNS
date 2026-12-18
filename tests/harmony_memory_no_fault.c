/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Run the real HarmonyOS platform branches on the host with actual mmap/mprotect and signal delivery. This
   verifies the compatibility path, not HarmonyOS's kernel or its system signal chain. Link with section GC. */
#define _GNU_SOURCE
#define __OHOS__ 1
#include "nx/runtime/platform/plat_posix.c"
#include <stdarg.h>
#include <stdio.h>

Settings g_settings;
static unsigned checks, callbacks;
static volatile sig_atomic_t faults;
static void* protected_page;
static size_t page_size;

/* This fixture starts no runtime threads and never uses SDL; keep those constructor dependencies out. */
void plat_thread_hooks(const PThreadHooks* hooks) { (void)hooks; }
u32 plat_tid(void) { return (u32)syscall(SYS_gettid); }
void SDLCALL SDL_CleanupTLS(void) {}

void logf_(int level, const char* format, ...) {
    (void)level;
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
}
void fatal(const char* format, ...) {
    (void)format;
    abort();
}
static void check(int condition, const char* why) {
    ++checks;
    if (!condition) { fprintf(stderr, "FAIL: %s\n", why); exit(1); }
}
static void existing_handler(int signal, siginfo_t* info, void* context) {
    (void)context;
    if (signal != SIGSEGV || info->si_addr != protected_page ||
        mprotect(protected_page, page_size, PROT_READ | PROT_WRITE)) _exit(90);
    ++faults;
}
static void on_written(u8* address, u64 size) {
    (void)address;
    (void)size;
    ++callbacks;
}
static void on_trap(u8* address, int write, u32 tid) {
    (void)address;
    (void)write;
    (void)tid;
    ++callbacks;
}

int main(void) {
    const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    struct sigaction action = {0}, previous[5], after;
    action.sa_sigaction = existing_handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    for (unsigned i = 0; i < 5; ++i)
        check(!sigaction(signals[i], &action, &previous[i]), "install test's existing handler");
    plat_install_crash_handler();
    for (unsigned i = 0; i < 5; ++i) {
        check(!sigaction(signals[i], NULL, &after) && after.sa_sigaction == existing_handler,
              "HarmonyOS branch must retain system crash handlers");
    }
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    volatile u8* pages = mmap(NULL, 2 * page_size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(pages != MAP_FAILED, "map writable guest pages");
    for (int mode = 0; mode <= 2; ++mode) {
        g_settings.write_tracking = mode;
        g_settings.memory_traps = mode;
        plat_vm_track((u8*)pages, 2 * page_size);
        check(plat_ww_scan((u8*)pages, 2 * page_size, on_written) == -1,
              "unavailable tracking must request content comparison, never report clean pages");
        pages[0] = (u8)(mode + 1);
        pages[page_size] = (u8)(mode + 7);
        check(pages[0] == mode + 1 && pages[page_size] == mode + 7 && !faults,
              "writes after a scan must stay accessible without intentional SIGSEGV");
        errno = 0;
        check(plat_trap_init(on_trap) == -1 && errno == ENOTSUP,
              "ownership must fall back to fence readback even with protection explicitly requested");
    }
    check(!callbacks, "unavailable tracking must not invent written-page or fault callbacks");
    protected_page = (void*)pages;
    check(!mprotect(protected_page, page_size, PROT_NONE), "protect control page");
    pages[0] = 42;
    check(faults == 1 && pages[0] == 42, "real protection fault still reaches existing handler");
    check(!munmap((void*)pages, 2 * page_size), "unmap test pages");
    for (unsigned i = 0; i < 5; ++i)
        check(!sigaction(signals[i], &previous[i], NULL), "restore test handler");
    printf("HarmonyOS memory fallback: %u checks passed\n", checks);
    return 0;
}
