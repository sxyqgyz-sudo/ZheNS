/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* OHOS AArch64 executable-code publication. HongMeng 1.13 on the tested phone reports QUERY=0x19: it implements
   ordinary PRIVATE_EXPEDITED, but neither SYNC_CORE nor its registration. A data-memory barrier, mprotect, or an
   ISB on the writer alone cannot replace an instruction synchronization event on every executing thread.

   The fallback reserves an otherwise unused APPLICATION realtime signal (46 or higher, per Huawei's native C/C++
   rules). Every thread executes ISB in the handler and stays parked until publication finishes. /proc/task is NOT
   a snapshot: a disappearing directory cursor can skip a live old thread. We therefore count acknowledged, parked
   threads A BEFORE opening and reading /proc/self/status afresh, and accept only Threads == A + 1. Those A threads
   cannot exit or create children while parked; the +1 is the publisher. Equality proves that no unknown thread
   remains able to execute or create one. New threads after release necessarily have a synchronized parent.

   After the first thread is parked the publisher has the same constraints as a signal handler: fixed storage and
   raw syscalls only, with no malloc, stdio, directory streams, or additional pthread locks. Kernel signal disposition
   is queried through the public rt_sigaction syscall: OHOS's public libc sigaction may enter its sigchain/logging
   runtime and may report a logical user handler while the actual kernel handler is a framework trampoline.
   A one-second deadline, malformed proc data, blocked/replaced signals, or an exhausted slot table fail CLOSED.
   Every exit releases all parked handlers before formatting a diagnostic. Slots and the handler live until process
   exit: delayed queued signals must never see a freed slot or a restored default (fatal) signal disposition.

   Cooperative signal ownership is necessary, as with any application signal: no other component may subsequently
   claim the selected signal. We verify its disposition before sending and after the complete rendezvous. No public
   sigaction API provides atomic compare-and-install against an uncooperative simultaneous installer.
   This is a publication barrier, not an in-place code patcher: previously reachable instructions remain unchanged. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "common/cpu/recompiler/loader/code_publish_ohos.h"
#include "common/cpu/recompiler/loader/code_memory_ohos.h"
#include "common/utilities/common.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#if !defined(__OHOS__) && !defined(SNX_OHOS_PUBLISH_TEST)
#error This source is for the OHOS native target or its explicitly marked host fault-injection tests.
#endif
#if !defined(__aarch64__) && !defined(SNX_OHOS_PUBLISH_TEST)
#error OHOS executable publication currently requires AArch64.
#endif

/* OHOS's libc syscall entry can itself enter tracing hooks. The publisher and parked handlers must not depend on
   locks in those hooks. Use the PUBLIC AArch64 syscall ABI directly; the kernel still applies all its normal
   permissions and every error remains an error. Tests retain libc syscall so the host can inject failures. */
#if defined(__aarch64__) && !defined(SNX_OHOS_PUBLISH_TEST)
static long publication_syscall6(long number, long a, long b, long c, long d, long e, long f) {
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    register long x8 __asm__("x8") = number;
    __asm__ __volatile__("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                         : "memory", "cc");
    if ((unsigned long)x0 >= (unsigned long)-4095) {
        errno = -(int)x0;
        return -1;
    }
    return x0;
}
#define SNX_SYS0(n) publication_syscall6((n), 0, 0, 0, 0, 0, 0)
#define SNX_SYS1(n, a) publication_syscall6((n), (long)(a), 0, 0, 0, 0, 0)
#define SNX_SYS2(n, a, b) publication_syscall6((n), (long)(a), (long)(b), 0, 0, 0, 0)
#define SNX_SYS3(n, a, b, c) publication_syscall6((n), (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define SNX_SYS4(n, a, b, c, d) publication_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define SNX_SYS5(n, a, b, c, d, e) publication_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define SNX_SYS6(n, a, b, c, d, e, f) \
    publication_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))
#define SNX_SELECT_SYS(_n, _a, _b, _c, _d, _e, _f, selected, ...) selected
#define syscall(...) \
    SNX_SELECT_SYS(__VA_ARGS__, SNX_SYS6, SNX_SYS5, SNX_SYS4, SNX_SYS3, SNX_SYS2, SNX_SYS1, SNX_SYS0, unused)(__VA_ARGS__)
#endif

enum { SYNC_CORE = 1 << 5, REGISTER_SYNC_CORE = 1 << 6, SLOT_BITS = 12, SLOTS = 1 << SLOT_BITS };
#define ACK_BIT (UINT64_C(1) << 63)
#define EPOCH_MAX ((ACK_BIT - 1) >> SLOT_BITS)
#ifndef SNX_OHOS_PUBLISH_TIMEOUT_NS
#define SNX_OHOS_PUBLISH_TIMEOUT_NS UINT64_C(1000000000)
#endif
#define FUTEX_WAIT_PRIVATE_VALUE 128
#define FUTEX_WAKE_PRIVATE_VALUE 129
/* These are the TARGET libc's flags. In particular O_DIRECTORY is 0x4000 on OHOS/AArch64 but 0x10000 on x86-64;
   the latter is O_DIRECT on AArch64, which makes opening a proc directory fail with EINVAL. Never freeze their
   host numeric values even though the openat call below uses the public raw syscall ABI. */
#define TASK_OPEN_FLAGS (O_RDONLY | O_CLOEXEC | O_DIRECTORY)
#define STATUS_OPEN_FLAGS (O_RDONLY | O_CLOEXEC)

_Static_assert(sizeof(uintptr_t) == 8, "queued publication tokens require a 64-bit host");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2 && ATOMIC_LONG_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
               "publication signal handlers require always-lock-free 32/64-bit atomics");

typedef struct {
    _Atomic int tid;
    /* The queued token, then token | ACK_BIT. One CAS prevents a delayed old handler from overwriting a later ack. */
    _Atomic uint64_t state;
} PublishSlot;
static PublishSlot g_slots[SLOTS];
static int g_tids[SLOTS]; /* publisher's scratch, protected by g_publish_lock, never read by a handler */
static pthread_mutex_t g_publish_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_active_epoch, g_released_epoch;
static _Atomic unsigned g_wake_sequence;
static _Atomic int g_signal, g_process, g_handler_error;
static uint64_t g_epoch; /* under g_publish_lock */
static uint64_t g_io_deadline; /* under g_publish_lock; 0 outside a bounded enumeration */
static uint64_t g_publications; /* successful batches, used to bound routine logging */

static int disable_cancellation(int* previous) {
#if defined(SNX_OHOS_PUBLISH_TEST)
    return pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, previous);
#else
    /* The actual OHOS SDK declares/exports neither pthread_cancel nor pthread_setcancelstate. Do not import a
       private libc symbol. Native publishers use the kernel signal mask below; handlers block every maskable
       signal, including libc-private ones. The Linux host test DOES support pthread cancellation. */
    *previous = 0;
    return 0;
#endif
}
static void restore_cancellation(int previous) {
#if defined(SNX_OHOS_PUBLISH_TEST)
    (void)pthread_setcancelstate(previous, NULL);
#else
    (void)previous;
#endif
}

#ifndef SNX_OHOS_PUBLISH_ISB
#if defined(SNX_OHOS_PUBLISH_TEST) && !defined(__aarch64__)
/* A host test verifies the protocol and failure handling, not ARM instruction-cache behavior. */
#define SNX_OHOS_PUBLISH_ISB() atomic_thread_fence(memory_order_seq_cst)
#else
#define SNX_OHOS_PUBLISH_ISB() __asm__ __volatile__("isb" ::: "memory")
#endif
#endif

/* Numeric failure data only while peers are parked; formatting it may acquire libc's locks. */
typedef struct {
    const char* stage;
    int number, tid;
    unsigned acknowledged, threads;
    int file_flags;
    /* Only bounded proc paths, never a borrowed stack pointer or a user document URI. */
    char file_path[80];
} PublishFailure;
static int failed(PublishFailure* f, const char* stage, int number, int tid) {
    f->stage = stage;
    f->number = number;
    f->tid = tid;
    f->file_path[0] = 0;
    f->file_flags = 0;
    return -1;
}
static int failed_open(PublishFailure* f, const char* stage, int number, int tid, const char* path, int flags) {
    failed(f, stage, number, tid);
    size_t i = 0;
    while (i + 1 < sizeof f->file_path && path[i]) {
        f->file_path[i] = path[i];
        ++i;
    }
    f->file_path[i] = 0;
    f->file_flags = flags;
    return -1;
}
static int describe(const PublishFailure* f, char* error, size_t capacity) {
    if (error && capacity && f->file_path[0])
        snprintf(error, capacity,
                 "OHOS code publish %s failed: path=%s, open_flags=%#x, errno=%d (%s), signal=%d, tid=%d, "
                 "acknowledged=%u, Threads=%u; code is not published",
                 f->stage ? f->stage : "unknown", f->file_path, f->file_flags, f->number, strerror(f->number),
                 atomic_load_explicit(&g_signal, memory_order_relaxed), f->tid, f->acknowledged, f->threads);
    else if (error && capacity)
        snprintf(error, capacity,
                 "OHOS code publish %s failed: errno=%d (%s), signal=%d, tid=%d, acknowledged=%u, Threads=%u; "
                 "code is not published",
                 f->stage ? f->stage : "unknown", f->number, strerror(f->number),
                 atomic_load_explicit(&g_signal, memory_order_relaxed), f->tid, f->acknowledged, f->threads);
    return -1;
}
static int now_ns(uint64_t* now, PublishFailure* f) {
    struct timespec t;
    if (syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &t)) return failed(f, "clock_gettime", errno, 0);
    if (t.tv_sec < 0 || t.tv_nsec < 0 || t.tv_nsec >= 1000000000 ||
        (uint64_t)t.tv_sec > (UINT64_MAX - SNX_OHOS_PUBLISH_TIMEOUT_NS - UINT64_C(999999999)) /
                               UINT64_C(1000000000))
        return failed(f, "clock_gettime.invalid", EOVERFLOW, 0);
    *now = (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
    return 0;
}
static int deadline_passed(uint64_t deadline, PublishFailure* f) {
    uint64_t now;
    if (now_ns(&now, f)) return -1;
    return now >= deadline;
}
static int check_io_deadline(PublishFailure* f) {
    if (!g_io_deadline) return 0;
    int elapsed = deadline_passed(g_io_deadline, f);
    if (elapsed > 0) return failed(f, "proc.deadline", ETIMEDOUT, 0);
    return elapsed;
}

/* These helpers are deliberately locale-free and bounded; they do not call strtol/sscanf or directory APIs. */
static int decimal(const char* s, size_t length, unsigned* value) {
    unsigned n = 0;
    if (!length) return -1;
    for (size_t i = 0; i < length; ++i) {
        unsigned digit = (unsigned)(unsigned char)s[i] - '0';
        if (digit > 9 || n > ((unsigned)INT_MAX - digit) / 10) return -1;
        n = n * 10 + digit;
    }
    *value = n;
    return 0;
}
static size_t append_decimal(char* out, unsigned number) {
    char reversed[16];
    size_t n = 0;
    do {
        reversed[n++] = (char)('0' + number % 10);
        number /= 10;
    } while (number);
    for (size_t i = 0; i < n; ++i) out[i] = reversed[n - 1 - i];
    return n;
}
static int same_prefix(const char* text, size_t length, const char* prefix, size_t n) {
    if (length < n) return 0;
    for (size_t i = 0; i < n; ++i)
        if (text[i] != prefix[i]) return 0;
    return 1;
}

typedef struct {
    uint64_t inode;
    int64_t offset;
    unsigned short record_length;
    unsigned char type;
    char name[];
} KernelDirent;
static int scan_threads(size_t* count, PublishFailure* f) {
    int fd = (int)syscall(SYS_openat, AT_FDCWD, "/proc/self/task", TASK_OPEN_FLAGS, 0);
    if (fd < 0) return failed_open(f, "task.open", errno, 0, "/proc/self/task", TASK_OPEN_FLAGS);
    *count = 0;
    int result = 0;
    unsigned calls = 0;
    for (;;) {
        if (++calls > 128 || check_io_deadline(f)) {
            result = calls > 128 ? failed(f, "task.syscall-budget", ELOOP, 0) : -1;
            break;
        }
        /* uint64_t alignment is required before interpreting kernel records. */
        uint64_t buffer[1024];
        long bytes = syscall(SYS_getdents64, fd, buffer, sizeof buffer);
        if (bytes < 0) {
            if (errno == EINTR) continue;
            result = failed(f, "task.getdents64", errno, 0);
            break;
        }
        if (!bytes) break;
        if ((size_t)bytes > sizeof buffer) {
            result = failed(f, "task.invalid-record", EIO, 0);
            break;
        }
        size_t offset = 0;
        while (offset < (size_t)bytes) {
            const KernelDirent* d = (const KernelDirent*)((const unsigned char*)buffer + offset);
            size_t header = offsetof(KernelDirent, name), remaining = (size_t)bytes - offset;
            if (remaining < header + 1 || d->record_length < header + 1 || d->record_length > remaining ||
                (d->record_length & 7)) {
                result = failed(f, "task.invalid-record", EIO, 0);
                break;
            }
            size_t n = 0, available = d->record_length - header;
            while (n < available && d->name[n]) ++n;
            unsigned tid;
            if (n == available) {
                result = failed(f, "task.invalid-name", EIO, 0);
                break;
            }
            if (n && d->name[0] != '.') {
                if (decimal(d->name, n, &tid) || !tid) {
                    result = failed(f, "task.invalid-tid", EIO, 0);
                    break;
                }
                size_t j;
                for (j = 0; j < *count && g_tids[j] != (int)tid; ++j) {}
                if (j == *count) {
                    if (*count == SLOTS) {
                        result = failed(f, "task.capacity", E2BIG, (int)tid);
                        break;
                    }
                    g_tids[(*count)++] = (int)tid;
                }
            }
            offset += d->record_length;
        }
        if (result) break;
    }
    int saved = errno;
    if (syscall(SYS_close, fd) && !result) result = failed(f, "task.close", errno, 0);
    errno = saved;
    return result;
}

typedef struct {
    uint64_t blocked, pending, shared_pending;
    unsigned threads;
    unsigned fields;
} ThreadStatus;
enum { STATUS_THREADS = 1, STATUS_BLOCKED = 2, STATUS_PENDING = 4, STATUS_SHARED_PENDING = 8 };
static int hexadecimal(const char* text, size_t n, uint64_t* value) {
    if (!n || n > 16) return -1;
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)text[i];
        unsigned d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                                          : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
        if (d > 15) return -1;
        v = (v << 4) | d;
    }
    *value = v;
    return 0;
}
static int read_status(int tid, unsigned required, ThreadStatus* status, PublishFailure* f) {
    char path[80];
    static const char base[] = "/proc/self/task/";
    static const char suffix[] = "/status";
    if (tid) {
        size_t n = 0;
        for (size_t i = 0; i < sizeof base - 1; ++i) path[n++] = base[i];
        n += append_decimal(path + n, (unsigned)tid);
        for (size_t i = 0; i < sizeof suffix; ++i) path[n++] = suffix[i];
    } else {
        static const char self[] = "/proc/self/status";
        for (size_t i = 0; i < sizeof self; ++i) path[i] = self[i];
    }
    int fd = (int)syscall(SYS_openat, AT_FDCWD, path, STATUS_OPEN_FLAGS, 0);
    if (fd < 0) return failed_open(f, "status.open", errno, tid, path, STATUS_OPEN_FLAGS);
    char buffer[16384];
    size_t used = 0;
    int result = 0;
    unsigned calls = 0;
    for (;;) {
        if (++calls > 128 || check_io_deadline(f)) {
            result = calls > 128 ? failed(f, "status.syscall-budget", ELOOP, tid) : -1;
            break;
        }
        if (used == sizeof buffer) {
            result = failed(f, "status.too-large", EOVERFLOW, tid);
            break;
        }
        long n = syscall(SYS_read, fd, buffer + used, sizeof buffer - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            result = failed(f, "status.read", errno, tid);
            break;
        }
        if (!n) break;
        if ((size_t)n > sizeof buffer - used) {
            result = failed(f, "status.invalid-read", EIO, tid);
            break;
        }
        used += (size_t)n;
    }
    if (syscall(SYS_close, fd) && !result) result = failed(f, "status.close", errno, tid);
    if (result) return result;
    status->blocked = status->pending = status->shared_pending = 0;
    status->threads = status->fields = 0;
    size_t at = 0;
    while (at < used) {
        size_t end = at;
        while (end < used && buffer[end] != '\n') ++end;
        const char* line = buffer + at;
        size_t length = end - at, prefix = 0;
        unsigned field = 0;
        if (same_prefix(line, length, "Threads:", 8)) prefix = 8, field = STATUS_THREADS;
        else if (same_prefix(line, length, "SigBlk:", 7)) prefix = 7, field = STATUS_BLOCKED;
        else if (same_prefix(line, length, "SigPnd:", 7)) prefix = 7, field = STATUS_PENDING;
        else if (same_prefix(line, length, "ShdPnd:", 7)) prefix = 7, field = STATUS_SHARED_PENDING;
        if (field) {
            if (status->fields & field) return failed(f, "status.duplicate-field", EIO, tid);
            while (prefix < length && (line[prefix] == ' ' || line[prefix] == '\t')) ++prefix;
            while (length > prefix && (line[length - 1] == ' ' || line[length - 1] == '\r')) --length;
            int bad;
            if (field == STATUS_THREADS)
                bad = decimal(line + prefix, length - prefix, &status->threads) || !status->threads;
            else {
                uint64_t* value = field == STATUS_BLOCKED ? &status->blocked
                                      : field == STATUS_PENDING ? &status->pending : &status->shared_pending;
                bad = hexadecimal(line + prefix, length - prefix, value);
            }
            if (bad) return failed(f, "status.invalid-field", EIO, tid);
            status->fields |= field;
        }
        at = end + (end < used);
    }
    if ((status->fields & required) != required) return failed(f, "status.missing-field", EIO, tid);
    return 0;
}

static void publish_handler(int signo, siginfo_t* information, void* context) {
    (void)context;
    int saved_errno = errno;
    if (!information || information->si_code != SI_QUEUE ||
        signo != atomic_load_explicit(&g_signal, memory_order_relaxed) ||
        information->si_pid != atomic_load_explicit(&g_process, memory_order_relaxed))
        goto done;
    uint64_t token = (uint64_t)(uintptr_t)information->si_value.sival_ptr;
    uint64_t epoch = token >> SLOT_BITS;
    size_t slot = (size_t)(token & (SLOTS - 1));
    if (!epoch || (token & ACK_BIT) || atomic_load_explicit(&g_active_epoch, memory_order_acquire) != epoch ||
        atomic_load_explicit(&g_slots[slot].state, memory_order_acquire) != token ||
        atomic_load_explicit(&g_slots[slot].tid, memory_order_relaxed) != (int)syscall(SYS_gettid))
        goto done;
    SNX_OHOS_PUBLISH_ISB();
    uint64_t expected = token;
    if (!atomic_compare_exchange_strong_explicit(&g_slots[slot].state, &expected, token | ACK_BIT,
                                                 memory_order_release, memory_order_relaxed))
        goto done;
    /* The release epoch never resets. Even a delayed handler from an earlier publication cannot park on a later
       publication's gate. The short timed wait also bounds a missed/interrupted/failing FUTEX_WAKE. */
    while (atomic_load_explicit(&g_released_epoch, memory_order_acquire) < epoch) {
        unsigned sequence = atomic_load_explicit(&g_wake_sequence, memory_order_relaxed);
        if (atomic_load_explicit(&g_released_epoch, memory_order_acquire) >= epoch) break;
        struct timespec short_wait = {0, 10000000};
        if (syscall(SYS_futex, &g_wake_sequence, FUTEX_WAIT_PRIVATE_VALUE, sequence, &short_wait, NULL, 0) < 0 &&
            errno != EINTR && errno != EAGAIN && errno != ETIMEDOUT) {
            int empty = 0;
            (void)atomic_compare_exchange_strong_explicit(&g_handler_error, &empty, errno,
                                                         memory_order_release, memory_order_relaxed);
            /* Never return merely because waiting failed: doing so would count a running thread as parked. */
        }
    }
done:
    errno = saved_errno;
}

/* The OHOS AArch64 Linux-compatible kernel signal ABI, also used by the Linux x86-64 fault-injection host.
   This is NOT libc's larger sigaction/sigset_t layout. Queries are read-only; installation remains libc's job. */
typedef struct {
    uintptr_t handler;
    unsigned long flags;
    uintptr_t restorer;
    uint64_t mask;
} KernelSignalAction;
static int kernel_action(int signo, KernelSignalAction* action, PublishFailure* f) {
    if (syscall(SYS_rt_sigaction, signo, NULL, action, sizeof action->mask))
        return failed(f, "signal.kernel-inspect", errno, 0);
    return 0;
}
static int owns_signal(int signo, PublishFailure* f) {
    KernelSignalAction action;
    if (kernel_action(signo, &action, f)) return -1;
    uintptr_t handler_address;
    void (*handler)(int, siginfo_t*, void*) = publish_handler;
    _Static_assert(sizeof handler == sizeof handler_address, "signal handler addresses require a host pointer");
    memcpy(&handler_address, &handler, sizeof handler_address);
    if (!(action.flags & SA_SIGINFO) || action.handler != handler_address ||
        (action.flags & (SA_NODEFER | SA_RESETHAND)))
        return failed(f, "signal.replaced", EBUSY, 0);
    /* Includes libc's reserved cancellation signals, which sigfillset may deliberately leave out. */
    uint64_t required = UINT64_MAX & ~(UINT64_C(1) << (SIGKILL - 1)) & ~(UINT64_C(1) << (SIGSTOP - 1));
    if ((action.mask & required) != required) return failed(f, "signal.mask-changed", EBUSY, 0);
    return 0;
}

static int choose_signal(PublishFailure* f) {
    int reserved = atomic_load_explicit(&g_signal, memory_order_relaxed);
    if (reserved) return owns_signal(reserved, f);
    size_t count;
    if (scan_threads(&count, f)) return -1;
    uint64_t unavailable = 0;
    for (size_t i = 0; i < count; ++i) {
        ThreadStatus status;
        if (read_status(g_tids[i], STATUS_BLOCKED | STATUS_PENDING | STATUS_SHARED_PENDING, &status, f)) {
            /* A thread that has gone cannot own or block our signal. Other errors are not permission to skip it. */
            if (f->number == ENOENT || f->number == ESRCH) continue;
            return -1;
        }
        unavailable |= status.blocked | status.pending | status.shared_pending;
    }
    int minimum = SIGRTMIN > 46 ? SIGRTMIN : 46;
    int maximum = SIGRTMAX < 64 ? SIGRTMAX : 64;
    for (int signo = maximum; signo >= minimum; --signo) {
        if (unavailable & (UINT64_C(1) << (signo - 1))) continue;
        KernelSignalAction kernel;
        if (kernel_action(signo, &kernel, f)) return -1;
        if (kernel.handler) continue; /* SIG_DFL is 0 in this kernel ABI; never take a hidden sigchain slot */
        struct sigaction old, action;
        if (sigaction(signo, NULL, &old)) return failed(f, "signal.inspect", errno, 0);
        if (old.sa_handler != SIG_DFL) continue;
        memset(&action, 0, sizeof action);
        action.sa_sigaction = publish_handler;
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        /* OHOS/Linux uses a 64-signal kernel mask at the start of sigset_t. libc's sigfillset intentionally omits
           its private cancellation/setxid signals on some hosts. Those MUST also be blocked while acknowledged
           and parked, so pass an all-one mask; the kernel removes only unmaskable SIGKILL/SIGSTOP. */
        memset(&action.sa_mask, 0xff, sizeof action.sa_mask);
        atomic_store_explicit(&g_process, (int)syscall(SYS_getpid), memory_order_relaxed);
        atomic_store_explicit(&g_signal, signo, memory_order_release);
        if (sigaction(signo, &action, &old)) {
            atomic_store_explicit(&g_signal, 0, memory_order_release);
            return failed(f, "signal.install", errno, 0);
        }
        if (old.sa_handler != SIG_DFL) {
            /* A cooperating component should never race this reservation. Restore what we actually replaced and
               reject the operation instead of taking somebody else's handler. */
            (void)sigaction(signo, &old, NULL);
            atomic_store_explicit(&g_signal, 0, memory_order_release);
            return failed(f, "signal.install-race", EBUSY, 0);
        }
        return owns_signal(signo, f);
    }
    return failed(f, "signal.no-unblocked-application-signal", EBUSY, 0);
}

int snx_ohos_code_publish_signal(void) { return atomic_load_explicit(&g_signal, memory_order_acquire); }

int snx_ohos_code_publish_prepare(char* error, size_t error_size) {
    PublishFailure failure = {0};
    int old_cancel_state;
    int cancel_error = disable_cancellation(&old_cancel_state);
    if (cancel_error) {
        failed(&failure, "publisher.disable-cancel", cancel_error, 0);
        describe(&failure, error, error_size);
        return 0;
    }
    int lock_error = pthread_mutex_lock(&g_publish_lock);
    if (lock_error) {
        restore_cancellation(old_cancel_state);
        failed(&failure, "publisher.lock", lock_error, 0);
        describe(&failure, error, error_size);
        return 0;
    }
    errno = 0;
    long query = syscall(SYS_membarrier, 0, 0, 0);
    int query_errno = query < 0 ? errno : 0;
    int strategy = 0, registration_errno = 0;
    if (query >= 0 && (query & (SYNC_CORE | REGISTER_SYNC_CORE)) == (SYNC_CORE | REGISTER_SYNC_CORE)) {
        if (!syscall(SYS_membarrier, REGISTER_SYNC_CORE, 0, 0)) strategy = SNX_OHOS_PUBLISH_SYNC_CORE;
        else registration_errno = errno;
    }
    if (!strategy) {
        uint64_t now;
        if (!now_ns(&now, &failure)) {
            g_io_deadline = now + SNX_OHOS_PUBLISH_TIMEOUT_NS;
            if (!choose_signal(&failure)) strategy = SNX_OHOS_PUBLISH_RENDEZVOUS;
            g_io_deadline = 0;
        }
    }
    pthread_mutex_unlock(&g_publish_lock);
    restore_cancellation(old_cancel_state);
    fprintf(stderr,
            "HarmonyOS code publish: QUERY mask=%#lx, query_errno=%d, register_errno=%d, backend=%s, signal=%d, "
            "task_open_flags=%#x, status_open_flags=%#x, O_DIRECTORY=%#x, O_DIRECT=%#x\n",
            query, query_errno, registration_errno,
            strategy == SNX_OHOS_PUBLISH_SYNC_CORE ? "SYNC_CORE"
                  : strategy == SNX_OHOS_PUBLISH_RENDEZVOUS ? "signal-rendezvous" : "unavailable",
            snx_ohos_code_publish_signal(), TASK_OPEN_FLAGS, STATUS_OPEN_FLAGS, O_DIRECTORY, O_DIRECT);
    if (!strategy) describe(&failure, error, error_size);
    return strategy;
}

/* Called with g_publish_lock held, after both aliases' complete cache maintenance. */
static int rendezvous(PublishFailure* f, unsigned* synchronized) {
    int signo = atomic_load_explicit(&g_signal, memory_order_acquire);
    if (!signo) return failed(f, "signal.unprepared", EINVAL, 0);
    if (owns_signal(signo, f)) return -1;
    if (g_epoch == EPOCH_MAX) return failed(f, "generation.exhausted", EOVERFLOW, 0);
    uint64_t now;
    if (now_ns(&now, f)) return -1;
    uint64_t deadline = now + SNX_OHOS_PUBLISH_TIMEOUT_NS;
    g_io_deadline = deadline;
    uint64_t epoch = ++g_epoch;
    int self = (int)syscall(SYS_gettid), process = (int)syscall(SYS_getpid);
    if (self <= 0 || process <= 0) {
        g_io_deadline = 0;
        return failed(f, "publisher.identity", EIO, 0);
    }
    /* Everything reachable by handlers is initialized before active_epoch's release. */
    for (size_t i = 0; i < SLOTS; ++i) {
        atomic_store_explicit(&g_slots[i].state, 0, memory_order_relaxed);
        atomic_store_explicit(&g_slots[i].tid, 0, memory_order_relaxed);
    }
    atomic_store_explicit(&g_handler_error, 0, memory_order_relaxed);
    atomic_store_explicit(&g_active_epoch, epoch, memory_order_release);
    size_t slots_used = 0;
    int result = -1;
    for (;;) {
        int elapsed = deadline_passed(deadline, f);
        if (elapsed) {
            if (elapsed > 0) failed(f, "rendezvous.timeout", ETIMEDOUT, f->tid);
            break;
        }
        size_t count;
        if (scan_threads(&count, f)) break;
        for (size_t i = 0; i < count; ++i) {
            int tid = g_tids[i];
            if (tid == self) continue;
            size_t slot;
            for (slot = 0; slot < slots_used; ++slot)
                if (atomic_load_explicit(&g_slots[slot].tid, memory_order_relaxed) == tid) break;
            if (slot < slots_used) continue;
            if (slots_used == SLOTS) {
                failed(f, "rendezvous.capacity", E2BIG, tid);
                goto release;
            }
            /* A blocked signal is not a synchronized thread. Do not change another thread's mask or omit it. */
            ThreadStatus status;
            if (read_status(tid, STATUS_BLOCKED, &status, f)) {
                if (f->number == ENOENT || f->number == ESRCH) continue;
                goto release;
            }
            if (status.blocked & (UINT64_C(1) << (signo - 1))) {
                failed(f, "signal.blocked", EBUSY, tid);
                goto release;
            }
            uint64_t token = (epoch << SLOT_BITS) | slot;
            atomic_store_explicit(&g_slots[slot].tid, tid, memory_order_relaxed);
            atomic_store_explicit(&g_slots[slot].state, token, memory_order_release);
            ++slots_used;
            siginfo_t information;
            /* memset was already resolved by choose_signal before any peer could be parked. */
            memset(&information, 0, sizeof information);
            information.si_signo = signo;
            information.si_code = SI_QUEUE;
            information.si_pid = process;
            information.si_uid = (uid_t)syscall(SYS_getuid);
            information.si_value.sival_ptr = (void*)(uintptr_t)token;
            if (syscall(SYS_rt_tgsigqueueinfo, process, tid, signo, &information)) {
                if (errno == ESRCH) continue;
                failed(f, "signal.queue", errno, tid);
                goto release;
            }
        }
        /* This count MUST precede opening /proc/self/status: an earlier Threads snapshot combined with a later
           acknowledgement count could accept a thread that cloned two children and exited in between. */
        unsigned acknowledged = 0;
        int pending_tid = 0;
        for (size_t i = 0; i < slots_used; ++i) {
            uint64_t token = (epoch << SLOT_BITS) | i;
            if (atomic_load_explicit(&g_slots[i].state, memory_order_acquire) == (token | ACK_BIT))
                ++acknowledged;
            else {
                int tid = atomic_load_explicit(&g_slots[i].tid, memory_order_relaxed);
                if (syscall(SYS_tgkill, process, tid, 0)) {
                    if (errno != ESRCH) {
                        failed(f, "thread.live-check", errno, tid);
                        goto release;
                    }
                } else pending_tid = tid;
            }
        }
        f->acknowledged = acknowledged;
        f->tid = pending_tid;
        int handler_error = atomic_load_explicit(&g_handler_error, memory_order_acquire);
        if (handler_error) {
            failed(f, "handler.futex-wait", handler_error, pending_tid);
            break;
        }
        ThreadStatus process_status;
        if (read_status(0, STATUS_THREADS, &process_status, f)) break;
        f->threads = process_status.threads;
        if (process_status.threads == acknowledged + 1) {
            *synchronized = acknowledged;
            result = 0;
            break;
        }
        if (process_status.threads < acknowledged + 1) {
            failed(f, "rendezvous.inconsistent-thread-count", EIO, pending_tid);
            break;
        }
        /* A short raw wait permits the handlers to run without calling sched_yield's PLT or any framework code. */
        struct timespec pause = {0, 1000000};
        (void)syscall(SYS_nanosleep, &pause, NULL);
    }
release:
    atomic_store_explicit(&g_released_epoch, epoch, memory_order_release);
    atomic_store_explicit(&g_active_epoch, 0, memory_order_release);
    atomic_fetch_add_explicit(&g_wake_sequence, 1, memory_order_release);
    if (syscall(SYS_futex, &g_wake_sequence, FUTEX_WAKE_PRIVATE_VALUE, INT_MAX, NULL, NULL, 0) < 0) {
        /* The handler's timed wait still releases it. A failed wake is nevertheless a failed publication. */
        if (!result) result = failed(f, "rendezvous.wake", errno, 0);
    }
    g_io_deadline = 0;
    /* Check the real kernel handler, never the framework's logical sigaction view. */
    if (!result && owns_signal(signo, f)) result = -1;
    return result;
}

int snx_ohos_code_publish(int strategy, void* writable, void* executable, size_t size, char* error,
                          size_t error_size) {
    if (!size) return 0;
    PublishFailure failure = {0};
    if (!writable || !executable ||
        (strategy != SNX_OHOS_PUBLISH_SYNC_CORE && strategy != SNX_OHOS_PUBLISH_RENDEZVOUS)) {
        failed(&failure, "arguments", EINVAL, 0);
        return describe(&failure, error, error_size);
    }
    int old_cancel_state;
    int cancel_error = disable_cancellation(&old_cancel_state);
    if (cancel_error) {
        failed(&failure, "publisher.disable-cancel", cancel_error, 0);
        return describe(&failure, error, error_size);
    }
    int lock_error = pthread_mutex_lock(&g_publish_lock);
    if (lock_error) {
        restore_cancellation(old_cancel_state);
        failed(&failure, "publisher.lock", lock_error, 0);
        return describe(&failure, error, error_size);
    }
    /* A waiter on g_publish_lock must still be able to receive another publisher's rendezvous signal. Block
       signals only AFTER acquiring it, so a business handler cannot interrupt this publisher and acquire a lock
       held by a parked peer. Restore only AFTER unlocking. Kernel sigset size is 8 bytes on this target. */
    uint64_t all_signals = UINT64_MAX, old_signals;
    int reserved_signal = atomic_load_explicit(&g_signal, memory_order_acquire);
    /* Our own bounded handler is safe here. Leaving it unblocked also lets the next publisher synchronize this
       thread in the brief interval between unlocking and restoring the caller's normal signal mask. */
    if (reserved_signal > 0) all_signals &= ~(UINT64_C(1) << (reserved_signal - 1));
    if (syscall(SYS_rt_sigprocmask, SIG_SETMASK, &all_signals, &old_signals, sizeof all_signals)) {
        int number = errno;
        pthread_mutex_unlock(&g_publish_lock);
        restore_cancellation(old_cancel_state);
        failed(&failure, "publisher.block-signals", number, 0);
        return describe(&failure, error, error_size);
    }
    /* Clean through the actual writable alias, then invalidate through the executable VA. __clear_cache includes
       the DSB that completes those operations before signals are queued. This also covers VIPT I-cache aliases. */
    snx_vm_flush_code(writable, size);
    if (executable != writable) snx_vm_flush_code(executable, size);
    SNX_OHOS_PUBLISH_ISB();
    int result = 0;
    unsigned synchronized = 0;
    if (strategy == SNX_OHOS_PUBLISH_SYNC_CORE) {
        if (syscall(SYS_membarrier, SYNC_CORE, 0, 0))
            result = failed(&failure, "membarrier.SYNC_CORE", errno, 0);
    } else result = rendezvous(&failure, &synchronized);
    uint64_t publication = !result ? ++g_publications : 0;
    pthread_mutex_unlock(&g_publish_lock);
    if (syscall(SYS_rt_sigprocmask, SIG_SETMASK, &old_signals, NULL, sizeof old_signals) && !result)
        result = failed(&failure, "publisher.restore-signals", errno, 0);
    restore_cancellation(old_cancel_state);
    if (result) return describe(&failure, error, error_size);
    if (size >= 1048576 || publication <= 8 || !(publication & (publication - 1)))
        fprintf(stderr,
                "HarmonyOS code publish: backend=%s, batch=%llu, bytes=%zu, synchronized_threads=%u, complete\n",
                strategy == SNX_OHOS_PUBLISH_SYNC_CORE ? "SYNC_CORE" : "signal-rendezvous",
                (unsigned long long)publication, size, synchronized);
    return 0;
}

int snx_ohos_code_publish_probe(char* error, size_t error_size) {
    int strategy = snx_ohos_code_publish_prepare(error, error_size);
    if (!strategy) return -1;
    PublishFailure failure = {0};
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) {
        failed(&failure, "probe.page-size", EINVAL, 0);
        return describe(&failure, error, error_size);
    }
    void* memory = mmap(NULL, (size_t)page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        failed(&failure, "probe.reserve", errno, 0);
        return describe(&failure, error, error_size);
    }
    fprintf(stderr, "HarmonyOS code memory: probe backend=anonymous-wx, page=%ld, file_backed=0\n", page);
    int result = -1;
    if (!snx_ohos_code_memory_begin(memory, (size_t)page, error, error_size)) {
#if defined(SNX_OHOS_PUBLISH_TEST) && defined(__x86_64__)
        static const unsigned char code[] = {0xb8, 42, 0, 0, 0, 0xc3}; /* mov eax,42; ret */
#else
        /* BTI c (a hint on older CPUs); mov w0,#42; ret. No platform/runtime symbol is invoked by the probe. */
        static const uint32_t code[] = {0xd503245f, 0x52800540, 0xd65f03c0};
#endif
        memcpy(memory, code, sizeof code);
        if (!snx_ohos_code_memory_seal(memory, (size_t)page, 1, error, error_size) &&
            !snx_ohos_code_publish(strategy, memory, memory, sizeof code, error, error_size)) {
            int (*function)(void);
            _Static_assert(sizeof function == sizeof memory, "probe addresses require a host pointer");
            memcpy(&function, &memory, sizeof function);
            if (function() == 42) result = 0;
            else failed(&failure, "probe.return-value", EIO, 0);
        }
    }
    int number = errno;
    if (munmap(memory, (size_t)page) && !result) {
        failed(&failure, "probe.release", errno, 0);
        result = -1;
    }
    errno = number;
    if (result && failure.stage) return describe(&failure, error, error_size);
    return result;
}
