/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Real Linux host signals, threads, futexes, proc reads and executable aliases, with the OHOS kernel capability
   result injected. SNX_OHOS_PUBLISH_TEST substitutes a host fence for ARM64 ISB; these are not device tests.
   Run each scenario in a fresh process: the production backend deliberately keeps its signal for life. */
#define _GNU_SOURCE
#include "common/cpu/recompiler/loader/code_publish_ohos.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#if !defined(__linux__) || !defined(__x86_64__)
#error This test executes synthetic x86-64 functions on a Linux host.
#endif

enum { F_NONE, F_OPEN_TASK, F_DENTS, F_STATUS, F_SEND, F_SYNC, F_NO_LIST, F_BAD_COUNT,
       F_DENTS_EINTR, F_STATUS_EINTR, F_WAIT, F_WAKE, F_LATE, F_QUERY, F_REGISTER, F_PROBE_EXEC, F_FILE_EXEC };
enum { TEST_ERROR_CAPACITY = 2048 };
static _Atomic int fault, unexpected, sent, status_fd = -1, task_fd = -1, fault_hits;
static _Atomic int flushes, flush_bad, registrations, syncs, queries;
static int has_sync_core;
static void *expected_write, *expected_exec;
static size_t expected_size;
static int checks, failures;
static _Atomic int late_tid, late_request, late_blocked, status_injected;
static int hide_signal_owner, unexpected_install;
/* A controlled procfs view in an outer PID namespace, backed by real host threads. The real signal syscalls
   receive the production arguments unchanged; they therefore reject a leaked outer ID with ESRCH. */
enum { P_NONE, P_NAMESPACE, P_SAME, P_MISSING_NS, P_BAD_TGID, P_BAD_HEAD, P_BAD_DEPTH, P_AMBIGUOUS,
       P_BAD_THREAD_SELF, P_DUPLICATE, P_DISAPPEARING, P_SELF_ONLY, P_EMPTY, P_PARTIAL,
       P_DROP, P_REJECT_PID, P_REJECT_CODE, P_REJECT_TOKEN,
       P_ZERO_PID, P_ZERO_CODE, P_ZERO_TOKEN, P_ZERO_EPOCH, P_ZERO_TID, P_ZERO_PROCESS };
enum { PROC_ID_OFFSET = 100000000 };
static int proc_model, proc_pid, proc_self, proc_alias_from, proc_alias_to, proc_hidden;
static int proc_file = -1, proc_file_tid, proc_file_ready;
static int proc_file_thread_self;
static size_t proc_file_size, proc_file_offset;
static char proc_file_data[16384];
static _Atomic unsigned proc_rewrites, proc_entries, proc_queue_requests, proc_queue_outer, proc_queue_delivered;
static _Atomic unsigned proc_fault_hits;
static unsigned proc_task_opens;
#ifdef SNX_OHOS_FILE_ABI_ADAPTER
static _Atomic int abi_task_open, abi_status_open, abi_rejected, abi_last_flags, abi_expected_flags;
static int proc_status_path(const char* path) {
    if (!strcmp(path, "/proc/self/status") || !strcmp(path, "/proc/thread-self/status")) return 1;
    static const char prefix[] = "/proc/self/task/";
    if (strncmp(path, prefix, sizeof prefix - 1)) return 0;
    const char* p = path + sizeof prefix - 1;
    if (*p < '0' || *p > '9') return 0;
    do { ++p; } while (*p >= '0' && *p <= '9');
    return !strcmp(p, "/status");
}
static void report_file_abi(void) {
    /* This runs only after the publisher returned and all parked peers have been released. */
    printf("target file ABI: task_opens=%d status_opens=%d rejected=%d last_flags=0x%x expected=0x%x\n",
           atomic_load(&abi_task_open), atomic_load(&abi_status_open), atomic_load(&abi_rejected),
           atomic_load(&abi_last_flags), atomic_load(&abi_expected_flags));
}
#endif

int __real_sigaction(int signal, const struct sigaction* action, struct sigaction* old);
int __wrap_sigaction(int signal, const struct sigaction* action, struct sigaction* old) {
    int result = __real_sigaction(signal, action, old);
    if (hide_signal_owner && signal >= 46) {
        if (action) ++unexpected_install;
        if (!result && old && !action) {
            memset(old, 0, sizeof *old);
            old->sa_handler = SIG_DFL; /* A framework can report a logical disposition distinct from the kernel. */
        }
    }
    return result;
}
void* __real_mmap(void* at, size_t size, int prot, int flags, int fd, off_t offset);
void* __wrap_mmap(void* at, size_t size, int prot, int flags, int fd, off_t offset) {
    if ((prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC)) atomic_fetch_add(&unexpected, 1);
    if ((atomic_load(&fault) == F_PROBE_EXEC || (atomic_load(&fault) == F_FILE_EXEC && fd >= 0)) && (prot & PROT_EXEC)) {
        atomic_fetch_add(&fault_hits, 1); errno = EACCES; return MAP_FAILED;
    }
    return __real_mmap(at, size, prot, flags, fd, offset);
}
int __real_mprotect(void* at, size_t size, int prot);
int __wrap_mprotect(void* at, size_t size, int prot) {
    if ((prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC)) atomic_fetch_add(&unexpected, 1);
    if (atomic_load(&fault) == F_PROBE_EXEC && (prot & PROT_EXEC)) {
        atomic_fetch_add(&fault_hits, 1); errno = EACCES; return -1;
    }
    return __real_mprotect(at, size, prot);
}
static int descriptor_count(void) {
    DIR* directory = opendir("/proc/self/fd");
    if (!directory) abort();
    int count = 0;
    struct dirent* entry;
    while ((entry = readdir(directory))) if (entry->d_name[0] != '.') ++count;
    closedir(directory);
    return count;
}

static void check(int yes, const char* message) {
    ++checks;
    if (!yes) { ++failures; fprintf(stdout, "FAIL: %s\n", message); }
}
static double seconds(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) abort();
    return t.tv_sec + t.tv_nsec / 1e9;
}
static void inject(int which) {
    atomic_store(&fault_hits, 0);
    atomic_store(&sent, 0);
    atomic_store(&fault, which);
}

long __real_syscall(long number, ...);
static int proc_translated(void) {
    return proc_model >= P_NAMESPACE && proc_model <= P_DISAPPEARING && proc_model != P_SAME;
}
static size_t test_decimal(char* out, unsigned value) {
    char reversed[16]; size_t n = 0;
    do { reversed[n++] = (char)('0' + value % 10); value /= 10; } while (value);
    for (size_t i = 0; i < n; ++i) out[i] = reversed[n - 1 - i];
    return n;
}
static int test_number(const char* text, size_t n) {
    unsigned result = 0;
    if (!n) return -1;
    for (size_t i = 0; i < n; ++i) {
        unsigned c = (unsigned)(unsigned char)text[i] - '0';
        if (c > 9 || result > (2147483647u - c) / 10) return -1;
        result = result * 10 + c;
    }
    return (int)result;
}
/* Returns 1 for a status path, 0 for another path, -1 when the requested task is invisible in this proc view. */
static int proc_status_name(const char* path, char replacement[80], int* tid) {
    if (!strcmp(path, "/proc/self/status")) { *tid = proc_pid; return 1; }
    if (!strcmp(path, "/proc/thread-self/status")) { *tid = proc_self; return 1; }
    static const char prefix[] = "/proc/self/task/", suffix[] = "/status";
    if (strncmp(path, prefix, sizeof prefix - 1)) return 0;
    const char* name = path + sizeof prefix - 1;
    size_t n = 0;
    while (name[n] >= '0' && name[n] <= '9') ++n;
    if (strcmp(name + n, suffix)) return 0;
    int id = test_number(name, n);
    if (id <= 0) return -1;
    if (proc_translated()) {
        if (id <= PROC_ID_OFFSET) return -1;
        id -= PROC_ID_OFFSET;
        memcpy(replacement, prefix, sizeof prefix - 1);
        size_t used = sizeof prefix - 1 + test_decimal(replacement + sizeof prefix - 1, (unsigned)id);
        memcpy(replacement + used, suffix, sizeof suffix);
    }
    *tid = id;
    return 1;
}
static int test_line(char* output, size_t* used, const char* label, const unsigned* values, size_t count) {
    size_t label_size = strlen(label);
    if (*used + label_size + count * 12 + 1 >= sizeof proc_file_data) return -1;
    memcpy(output + *used, label, label_size); *used += label_size;
    for (size_t i = 0; i < count; ++i) {
        output[(*used)++] = '\t';
        *used += test_decimal(output + *used, values[i]);
    }
    output[(*used)++] = '\n';
    return 0;
}
static int build_proc_status(int fd) {
    char original[16384]; size_t used = 0;
    for (unsigned calls = 0; calls < 128; ++calls) {
        if (used == sizeof original) { errno = EOVERFLOW; return -1; }
        long n = __real_syscall(SYS_read, fd, original + used, sizeof original - used);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (!n) break;
        used += (size_t)n;
        if (calls == 127) { errno = ELOOP; return -1; }
    }
    size_t at = 0, output = 0;
    int translated = proc_translated(), peer = proc_file_tid != proc_pid;
    while (at < used) {
        size_t end = at;
        while (end < used && original[end] != '\n') ++end;
        size_t length = end - at, next = end + (end < used);
        const char* line = original + at;
        int is_pid = length >= 4 && !memcmp(line, "Pid:", 4);
        int is_tgid = length >= 5 && !memcmp(line, "Tgid:", 5);
        int is_nspid = length >= 6 && !memcmp(line, "NSpid:", 6);
        int is_nstgid = length >= 7 && !memcmp(line, "NStgid:", 7);
        if ((translated && (is_pid || is_tgid || is_nspid || is_nstgid)) ||
            (proc_model == P_SAME && is_nspid)) {
            if (is_nspid && (proc_model == P_SAME || (proc_model == P_MISSING_NS && peer))) {
                atomic_fetch_add(&proc_fault_hits, 1);
            } else {
                unsigned values[3]; size_t count = 1;
                int identity = is_pid || is_nspid ? proc_file_tid : proc_pid;
                values[0] = (unsigned)(identity + PROC_ID_OFFSET);
                if (is_tgid && peer && proc_model == P_BAD_TGID) {
                    ++values[0]; atomic_fetch_add(&proc_fault_hits, 1);
                }
                if (is_nspid || is_nstgid) {
                    values[1] = (unsigned)identity; count = 2;
                    if (is_nspid && peer && proc_model == P_BAD_HEAD) {
                        ++values[0]; atomic_fetch_add(&proc_fault_hits, 1);
                    }
                    if (is_nspid && peer && proc_model == P_BAD_DEPTH) {
                        count = 1; atomic_fetch_add(&proc_fault_hits, 1);
                    }
                    if (is_nspid && proc_model == P_AMBIGUOUS) {
                        values[2] = values[1]; count = 3; atomic_fetch_add(&proc_fault_hits, 1);
                    }
                    if (is_nspid && proc_model == P_BAD_THREAD_SELF && proc_file_thread_self) {
                        ++values[1]; atomic_fetch_add(&proc_fault_hits, 1);
                    }
                    if (is_nspid && proc_model == P_DUPLICATE && proc_file_tid == proc_alias_from) {
                        values[1] = (unsigned)proc_alias_to; atomic_fetch_add(&proc_fault_hits, 1);
                    }
                }
                const char* label = is_pid ? "Pid:" : is_tgid ? "Tgid:" : is_nspid ? "NSpid:" : "NStgid:";
                if (test_line(proc_file_data, &output, label, values, count)) { errno = EOVERFLOW; return -1; }
            }
        } else {
            size_t bytes = next - at;
            if (output + bytes > sizeof proc_file_data) { errno = EOVERFLOW; return -1; }
            memcpy(proc_file_data + output, line, bytes); output += bytes;
        }
        at = next;
    }
    proc_file_offset = 0; proc_file_size = output; proc_file_ready = 1;
    atomic_fetch_add(&proc_rewrites, 1);
    return 0;
}
typedef struct { uint64_t inode; int64_t offset; unsigned short length; unsigned char type; char name[]; } TestDirent;
static long model_getdents(int fd, void* data, size_t size) {
    uint64_t original[1024];
    long bytes = __real_syscall(SYS_getdents64, fd, original, size < sizeof original ? size : sizeof original);
    if (bytes <= 0) return bytes;
    if (proc_model == P_EMPTY) { atomic_fetch_add(&proc_fault_hits, 1); return 0; }
    size_t at = 0, output = 0;
    int added_gone = 0;
    while (at < (size_t)bytes) {
        const TestDirent* record = (const TestDirent*)((const unsigned char*)original + at);
        size_t length = strlen(record->name);
        int tid = record->name[0] == '.' ? -1 : test_number(record->name, length);
        if (proc_model == P_DISAPPEARING && proc_task_opens > 1 && tid > 0 && tid != proc_self && !added_gone) {
            /* A directory record can outlive its task. Insert it before the first real peer, exactly where
               the previous scan stored that peer's resolved ID; stale scratch would falsely find a duplicate. */
            const char gone[] = "150000000";
            size_t gone_size = (offsetof(TestDirent, name) + sizeof gone + 7) & ~(size_t)7;
            if (output + gone_size > size) { errno = EOVERFLOW; return -1; }
            TestDirent* ghost = (TestDirent*)((unsigned char*)data + output);
            memset(ghost, 0, gone_size); ghost->length = (unsigned short)gone_size; ghost->type = DT_DIR;
            memcpy(ghost->name, gone, sizeof gone); output += gone_size; added_gone = 1;
            atomic_fetch_add(&proc_fault_hits, 1);
        }
        if ((proc_model == P_SELF_ONLY && tid > 0 && tid != proc_self) ||
            (proc_model == P_PARTIAL && tid == proc_hidden)) {
            atomic_fetch_add(&proc_fault_hits, 1); at += record->length; continue;
        }
        char name[32];
        if (tid > 0 && proc_translated()) {
            length = test_decimal(name, (unsigned)(tid + PROC_ID_OFFSET)); name[length] = 0;
        } else memcpy(name, record->name, length + 1);
        size_t new_size = (offsetof(TestDirent, name) + length + 1 + 7) & ~(size_t)7;
        if (output + new_size > size) { errno = EOVERFLOW; return -1; }
        TestDirent* destination = (TestDirent*)((unsigned char*)data + output);
        memset(destination, 0, new_size);
        destination->inode = record->inode; destination->offset = record->offset;
        destination->type = record->type; destination->length = (unsigned short)new_size;
        memcpy(destination->name, name, length + 1);
        if (tid > 0) atomic_fetch_add(&proc_entries, 1);
        output += new_size; at += record->length;
    }
    return (long)output;
}
long __wrap_syscall(long number, ...) {
    va_list ap;
    va_start(ap, number);
    long r = -1;
    int f = atomic_load_explicit(&fault, memory_order_relaxed);
    if (number == SYS_membarrier) {
        int command = va_arg(ap, int);
        unsigned flags = va_arg(ap, unsigned);
        if (flags) atomic_fetch_add(&unexpected, 1);
        if (command == 0) {
            atomic_fetch_add(&queries, 1);
            if (f == F_QUERY) { atomic_fetch_add(&fault_hits, 1); errno = ENOSYS; }
            else r = has_sync_core ? 0x79 : 0x19;
        } else if (command == 64) {
            atomic_fetch_add(&registrations, 1);
            if (f == F_REGISTER) { atomic_fetch_add(&fault_hits, 1); errno = EPERM; }
            else if (has_sync_core) r = 0;
            else errno = EINVAL;
        } else if (command == 32) {
            atomic_fetch_add(&syncs, 1);
            if (f == F_SYNC) { atomic_fetch_add(&fault_hits, 1); errno = EINVAL; }
            else r = 0;
        } else { atomic_fetch_add(&unexpected, 1); errno = EINVAL; }
    } else if (number == SYS_getpid || number == SYS_gettid || number == SYS_getuid) {
        r = __real_syscall(number);
        if (number == SYS_gettid && proc_model == P_ZERO_TID && (int)r != proc_self) {
            ++r; /* Delivery is real, but the handler cannot validate its receiving thread identity. */
            atomic_fetch_add(&proc_fault_hits, 1);
        }
        if (number == SYS_getpid && proc_model == P_ZERO_PROCESS &&
            (int)__real_syscall(SYS_gettid) != proc_self) {
            ++r; /* Only the receiving worker's raw process identity is inconsistent. */
            atomic_fetch_add(&proc_fault_hits, 1);
        }
    } else if (number == SYS_memfd_create) {
        const char* name = va_arg(ap, const char*);
        unsigned flags = va_arg(ap, unsigned);
        r = __real_syscall(number, name, flags);
    } else if (number == SYS_openat) {
        int fd = va_arg(ap, int);
        const char* path = va_arg(ap, const char*);
        int flags = va_arg(ap, int);
#ifdef SNX_OHOS_FILE_ABI_ADAPTER
        int mode = va_arg(ap, int);
        int is_task = !strcmp(path, "/proc/self/task");
        int expected_flags = O_RDONLY | O_CLOEXEC | (is_task ? O_DIRECTORY : 0);
        /* Validate the unmodified target arguments FIRST. A bitwise "best effort" translation would
           turn the old x86 O_DIRECTORY into a successful host directory open and hide the regression. */
        if (fd != AT_FDCWD || mode || flags != expected_flags || (!is_task && !proc_status_path(path))) {
            atomic_fetch_add(&abi_rejected, 1);
            atomic_store(&abi_last_flags, flags);
            atomic_store(&abi_expected_flags, expected_flags);
            atomic_fetch_add(&unexpected, 1);
            errno = EINVAL;
            va_end(ap);
            return -1;
        }
        if (is_task) atomic_fetch_add(&abi_task_open, 1);
        else atomic_fetch_add(&abi_status_open, 1);
        flags = SNX_HOST_O_RDONLY | SNX_HOST_O_CLOEXEC | (is_task ? SNX_HOST_O_DIRECTORY : 0);
        fd = SNX_HOST_AT_FDCWD;
#endif
        if (f == F_OPEN_TASK && !strcmp(path, "/proc/self/task")) {
            atomic_fetch_add(&fault_hits, 1); errno = EACCES;
        } else {
            char replacement[80] = "";
            int model_tid = 0, is_model_status = proc_model ? proc_status_name(path, replacement, &model_tid) : 0;
            if (is_model_status < 0) { errno = ENOENT; va_end(ap); return -1; }
            r = __real_syscall(number, fd, replacement[0] ? replacement : path, flags, 0);
            if (r >= 0 && is_model_status) {
                proc_file = (int)r; proc_file_tid = model_tid; proc_file_ready = 0;
                proc_file_thread_self = !strcmp(path, "/proc/thread-self/status");
                proc_file_size = proc_file_offset = 0;
            }
            if (r >= 0 && !strcmp(path, "/proc/self/status")) {
                atomic_store(&status_fd, (int)r); atomic_store(&status_injected, 0);
            }
            if (r >= 0 && !strcmp(path, "/proc/self/task")) {
                atomic_store(&task_fd, (int)r);
                if (proc_model) ++proc_task_opens;
            }
        }
    } else if (number == SYS_getdents64) {
        int fd = va_arg(ap, int);
        void* data = va_arg(ap, void*);
        size_t size = va_arg(ap, size_t);
        if (f == F_DENTS || f == F_DENTS_EINTR) {
            atomic_fetch_add(&fault_hits, 1); errno = f == F_DENTS ? EIO : EINTR;
        }
        else if (f == F_NO_LIST) { atomic_fetch_add(&fault_hits, 1); r = 0; }
        else if (proc_model) r = model_getdents(fd, data, size);
        else r = __real_syscall(number, fd, data, size);
    } else if (number == SYS_read) {
        int fd = va_arg(ap, int);
        void* data = va_arg(ap, void*);
        size_t size = va_arg(ap, size_t);
        if (fd == atomic_load(&status_fd) && (f == F_STATUS || f == F_STATUS_EINTR)) {
            atomic_fetch_add(&fault_hits, 1); errno = f == F_STATUS ? EIO : EINTR;
        } else if (fd == atomic_load(&status_fd) && f == F_BAD_COUNT) {
            static const char bad[] = "Name:\ttest\nThreads:\tbogus\n";
            atomic_fetch_add(&fault_hits, 1);
            size_t n = atomic_exchange(&status_injected, 1) ? 0 : (sizeof bad - 1 < size ? sizeof bad - 1 : size);
            memcpy(data, bad, n); r = (long)n;
        } else if (proc_model && fd == proc_file) {
            if (!proc_file_ready && build_proc_status(fd)) r = -1;
            else {
                size_t n = proc_file_size - proc_file_offset;
                if (n > size) n = size;
                memcpy(data, proc_file_data + proc_file_offset, n);
                proc_file_offset += n; r = (long)n;
            }
        } else r = __real_syscall(number, fd, data, size);
    } else if (number == SYS_close) {
        int fd = va_arg(ap, int);
        if (fd == atomic_load(&status_fd)) atomic_store(&status_fd, -1);
        if (fd == atomic_load(&task_fd)) atomic_store(&task_fd, -1);
        if (fd == proc_file) proc_file = -1;
        r = __real_syscall(number, fd);
    } else if (number == SYS_rt_tgsigqueueinfo) {
        int group = va_arg(ap, int), tid = va_arg(ap, int), sig = va_arg(ap, int);
        const siginfo_t* info = va_arg(ap, const siginfo_t*);
        if (f == F_LATE && tid == atomic_load(&late_tid)) {
            atomic_store(&late_request, 1);
            /* This deliberately races the target's mask after production read SigBlk but before queuing. */
            for (unsigned i = 0; i < 1000000 && !atomic_load(&late_blocked); ++i) sched_yield();
            if (atomic_load(&late_blocked)) atomic_fetch_add(&fault_hits, 1);
        }
        if (sig && f == F_SEND && atomic_fetch_add(&sent, 1) >= 1) {
            atomic_fetch_add(&fault_hits, 1); errno = EPERM;
        } else {
            if (proc_model) {
                atomic_fetch_add(&proc_queue_requests, 1);
                if (tid > PROC_ID_OFFSET) atomic_fetch_add(&proc_queue_outer, 1);
            }
            if (proc_model == P_DROP) {
                atomic_fetch_add(&proc_fault_hits, 1); r = 0;
            } else {
                siginfo_t changed;
                if (proc_model >= P_REJECT_PID && proc_model <= P_ZERO_PROCESS) {
                    changed = *info;
                    if (proc_model == P_REJECT_PID) changed.si_pid = group + 1;
                    else if (proc_model == P_REJECT_CODE) changed.si_code = -3; /* SI_MESGQ, an allowed queued code */
                    else if (proc_model == P_REJECT_TOKEN)
                        changed.si_value.sival_ptr = (void*)((uintptr_t)changed.si_value.sival_ptr ^ (UINT64_C(1) << 63));
                    else {
                        /* Real host kernel delivery with the sender field cleared, as in both device sessions.
                           Corrupt one other invariant independently; zero metadata alone must never yield ACK. */
                        changed.si_pid = 0;
                        if (proc_model == P_ZERO_CODE) changed.si_code = -3;
                        else if (proc_model == P_ZERO_TOKEN)
                            changed.si_value.sival_ptr = (void*)((uintptr_t)changed.si_value.sival_ptr ^ (UINT64_C(1) << 63));
                        else if (proc_model == P_ZERO_EPOCH)
                            changed.si_value.sival_ptr = (void*)((uintptr_t)changed.si_value.sival_ptr + (UINT64_C(1) << 12));
                    }
                    info = &changed;
                    atomic_fetch_add(&proc_fault_hits, 1);
                }
                r = __real_syscall(number, group, tid, sig, info);
                if (proc_model && !r) atomic_fetch_add(&proc_queue_delivered, 1);
            }
        }
    } else if (number == SYS_tgkill) {
        int group = va_arg(ap, int), tid = va_arg(ap, int), sig = va_arg(ap, int);
        if (sig && f == F_SEND && atomic_fetch_add(&sent, 1) >= 1) {
            atomic_fetch_add(&fault_hits, 1); errno = EPERM;
        } else r = __real_syscall(number, group, tid, sig);
    } else if (number == SYS_futex) {
        void* at = va_arg(ap, void*);
        int op = va_arg(ap, int);
        unsigned value = va_arg(ap, unsigned);
        if ((op & 127) == 0) {
            const struct timespec* timeout = va_arg(ap, const struct timespec*);
            if (f == F_WAIT) { atomic_fetch_add(&fault_hits, 1); errno = EIO; }
            else r = __real_syscall(number, at, op, value, timeout, NULL, 0);
        } else if ((op & 127) == 1) {
            if (f == F_WAKE) { atomic_fetch_add(&fault_hits, 1); errno = EIO; }
            else r = __real_syscall(number, at, op, value, NULL, NULL, 0);
        } else { atomic_fetch_add(&unexpected, 1); errno = ENOSYS; }
    } else if (number == SYS_clock_gettime) {
        int clock = va_arg(ap, int);
        struct timespec* t = va_arg(ap, struct timespec*);
        r = __real_syscall(number, clock, t);
    } else if (number == SYS_rt_sigprocmask) {
        int how = va_arg(ap, int);
        const void* set = va_arg(ap, const void*);
        void* old = va_arg(ap, void*);
        size_t size = va_arg(ap, size_t);
        r = __real_syscall(number, how, set, old, size);
    } else if (number == SYS_rt_sigaction) {
        int signal = va_arg(ap, int);
        const void* action = va_arg(ap, const void*);
        void* old = va_arg(ap, void*);
        size_t size = va_arg(ap, size_t);
        if (action) atomic_fetch_add(&unexpected, 1); /* Kernel disposition inspection must remain read-only. */
        r = __real_syscall(number, signal, action, old, size);
    } else if (number == SYS_sched_yield) {
        r = __real_syscall(number);
    } else if (number == SYS_nanosleep) {
        const struct timespec* delay = va_arg(ap, const struct timespec*);
        struct timespec* rest = va_arg(ap, struct timespec*);
        r = __real_syscall(number, delay, rest);
    } else {
        atomic_fetch_add(&unexpected, 1);
        errno = ENOSYS;
    }
    va_end(ap);
    return r;
}

void __real_snx_vm_flush_code(void* at, size_t size);
void __wrap_snx_vm_flush_code(void* at, size_t size) {
    int n = atomic_fetch_add(&flushes, 1);
    if (expected_write && (at != (n & 1 ? expected_exec : expected_write) || size != expected_size))
        atomic_fetch_add(&flush_bad, 1);
    __real_snx_vm_flush_code(at, size);
}

typedef struct { unsigned char* write; unsigned char* exec; size_t size; } Code;
static Code make_code(void) {
    Code c = {.size = 4096};
    int fd = memfd_create("publish-test", 0);
    if (fd < 0 || ftruncate(fd, (off_t)c.size)) abort();
    c.write = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    c.exec = mmap(NULL, c.size, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    close(fd);
    if (c.write == MAP_FAILED || c.exec == MAP_FAILED) abort();
    return c;
}
static void code_at(Code c, size_t offset, int value) {
    const unsigned char body[] = {0xb8, (unsigned char)value, 0, 0, 0, 0xc3};
    memcpy(c.write + offset, body, sizeof body); /* mov eax,value; ret */
}
static int execute(void* at) {
    int (*f)(void);
    memcpy(&f, &at, sizeof f);
    return f();
}
static int publish(int strategy, Code c, size_t offset, char* error) {
    expected_write = c.write + offset; expected_exec = c.exec + offset; expected_size = 6;
    atomic_store(&flushes, 0); atomic_store(&flush_bad, 0);
    int r = snx_ohos_code_publish(strategy, expected_write, expected_exec, expected_size, error, TEST_ERROR_CAPACITY);
    check(atomic_load(&flushes) == 2 && !atomic_load(&flush_bad), "both cache aliases flushed in writer/executor order");
    expected_write = expected_exec = NULL;
    return r;
}

typedef struct {
    pthread_t thread;
    _Atomic int ready, stop, unblock, blocked, observed, errors, tid;
    _Atomic unsigned long ticks;
    _Atomic(void*) call;
    int signal, watch_late;
} Worker;
static void* work(void* opaque) {
    Worker* w = opaque;
    sigset_t mask;
    sigemptyset(&mask);
    if (w->signal) {
        sigaddset(&mask, w->signal);
        if (pthread_sigmask(SIG_BLOCK, &mask, NULL)) atomic_fetch_add(&w->errors, 1);
        atomic_store(&w->blocked, 1);
    }
    int tid = (int)__real_syscall(SYS_gettid);
    atomic_store(&w->tid, tid);
    if (w->watch_late) atomic_store(&late_tid, tid);
    atomic_store(&w->ready, 1);
    while (!atomic_load(&w->stop)) {
        if (w->watch_late && atomic_exchange(&late_request, 0)) {
            if (pthread_sigmask(SIG_BLOCK, &mask, NULL)) atomic_fetch_add(&w->errors, 1);
            atomic_store(&w->blocked, 1); atomic_store(&late_blocked, 1);
        }
        if (w->signal && atomic_exchange(&w->unblock, 0)) {
            if (pthread_sigmask(SIG_UNBLOCK, &mask, NULL)) atomic_fetch_add(&w->errors, 1);
            atomic_store(&w->blocked, 0);
        }
        void* p = atomic_load_explicit(&w->call, memory_order_acquire);
        if (p) atomic_store(&w->observed, execute(p));
        atomic_fetch_add(&w->ticks, 1);
        sched_yield();
    }
    return NULL;
}
static void start(Worker* w, int signal, int watch_late) {
    memset(w, 0, sizeof *w); w->signal = signal; w->watch_late = watch_late;
    if (pthread_create(&w->thread, NULL, work, w)) abort();
    double until = seconds() + 2;
    while (!atomic_load(&w->ready) && seconds() < until) sched_yield();
    check(atomic_load(&w->ready), "worker reached requested signal state");
}
static void stop(Worker* w) {
    atomic_store(&w->unblock, 1);
    atomic_store(&w->stop, 1);
    if (pthread_join(w->thread, NULL)) abort();
    check(!atomic_load(&w->errors), "worker signal operations succeeded");
}
static void observes(Worker* w, void* at, int value) {
    atomic_store_explicit(&w->call, at, memory_order_release);
    double until = seconds() + 2;
    while (atomic_load(&w->observed) != value && seconds() < until) sched_yield();
    check(atomic_load(&w->observed) == value, "another thread executes the newly published function");
}
static void resumed(Worker* w) {
    unsigned long before = atomic_load(&w->ticks);
    double until = seconds() + 2;
    while (atomic_load(&w->ticks) == before && seconds() < until) sched_yield();
    check(atomic_load(&w->ticks) != before, "all stopped threads resume after publication or refusal");
}
static void* unblock_soon(void* opaque) {
    Worker* w = opaque;
    struct timespec delay = {0, 30000000}; /* 30 ms transient signal block */
    nanosleep(&delay, NULL);
    atomic_store(&w->unblock, 1);
    return NULL;
}
static void other_handler(int signal) { (void)signal; }

typedef struct { _Atomic int stop; _Atomic unsigned children; } Churn;
static void* child(void* opaque) {
    Churn* c = opaque; atomic_fetch_add(&c->children, 1); return NULL;
}
static void* churn(void* opaque) {
    Churn* c = opaque;
    while (!atomic_load(&c->stop)) {
        pthread_t t;
        if (pthread_create(&t, NULL, child, c) || pthread_join(t, NULL)) abort();
    }
    return NULL;
}

static void proc_diagnostic(int model, const char* error) {
    const char* expected = model == P_MISSING_NS ? "identity.thread-namespace-missing" :
        model == P_BAD_TGID ? "identity.thread" : model == P_BAD_HEAD ? "identity.namespace-base" :
        model == P_BAD_DEPTH ? "identity.namespace-depth" : model == P_AMBIGUOUS ? "identity.namespace-ambiguous" :
        model == P_BAD_THREAD_SELF ? "identity.thread-self" :
        model == P_DUPLICATE ? "identity.duplicate-tid" : NULL;
    if (expected) check(strstr(error, expected) != NULL, "identity failure names the rejected consistency rule");
    /* Detailed counters are emitted on stderr after release. The shared Python runner validates that complete
       record instead of requiring the UI's intentionally shorter error buffer to contain every field. */
}
static void run_proc_scenario(const char* scenario) {
    int model = !strcmp(scenario, "proc_namespace") || !strcmp(scenario, "proc_namespace_thread") ? P_NAMESPACE :
        !strcmp(scenario, "proc_same_namespace") ? P_SAME :
        !strcmp(scenario, "proc_missing_namespace") ? P_MISSING_NS : !strcmp(scenario, "proc_bad_tgid") ? P_BAD_TGID :
        !strcmp(scenario, "proc_bad_namespace_head") ? P_BAD_HEAD : !strcmp(scenario, "proc_bad_namespace_depth") ? P_BAD_DEPTH :
        !strcmp(scenario, "proc_ambiguous_namespace") ? P_AMBIGUOUS : !strcmp(scenario, "proc_duplicate_tid") ? P_DUPLICATE :
        !strcmp(scenario, "proc_bad_thread_self") ? P_BAD_THREAD_SELF :
        !strcmp(scenario, "proc_disappearing_entry") ? P_DISAPPEARING :
        !strcmp(scenario, "proc_self_only") ? P_SELF_ONLY : !strcmp(scenario, "proc_empty") ? P_EMPTY :
        !strcmp(scenario, "proc_partial") ? P_PARTIAL : !strcmp(scenario, "proc_drop_delivery") ? P_DROP :
        !strcmp(scenario, "proc_reject_pid") ? P_REJECT_PID : !strcmp(scenario, "proc_reject_code") ? P_REJECT_CODE :
        !strcmp(scenario, "proc_reject_token") ? P_REJECT_TOKEN :
        !strcmp(scenario, "proc_zero_pid") ? P_ZERO_PID : !strcmp(scenario, "proc_zero_code") ? P_ZERO_CODE :
        !strcmp(scenario, "proc_zero_token") ? P_ZERO_TOKEN : !strcmp(scenario, "proc_zero_epoch") ? P_ZERO_EPOCH :
        !strcmp(scenario, "proc_zero_tid") ? P_ZERO_TID : !strcmp(scenario, "proc_zero_process") ? P_ZERO_PROCESS : P_NONE;
    check(model != P_NONE, "recognized proc identity scenario");
    if (!model) return;
    Worker a, b;
    proc_pid = (int)__real_syscall(SYS_getpid); proc_self = (int)__real_syscall(SYS_gettid);
    if (!strcmp(scenario, "proc_namespace_thread"))
        check(proc_self != proc_pid, "publisher is a real nonleader thread with its own thread-self identity");
    start(&a, 0, 0); start(&b, 0, 0);
    proc_alias_from = atomic_load(&b.tid); proc_alias_to = atomic_load(&a.tid); proc_hidden = atomic_load(&b.tid);
    proc_model = model;
    int descriptors = descriptor_count();
    char error[TEST_ERROR_CAPACITY] = "";
    Code c = make_code(); code_at(c, 0, 42); code_at(c, 64, 43);
    double began = seconds();
    int strategy = snx_ohos_code_publish_prepare(error, sizeof error);
    int result = strategy ? publish(strategy, c, 0, error) : -1;
    double elapsed = seconds() - began;
    printf("proc result: scenario=%s strategy=%d result=%d elapsed=%.6f error=%s\n",
           scenario, strategy, result, elapsed, result ? error : "none");
    int success = model == P_NAMESPACE || model == P_SAME || model == P_DISAPPEARING || model == P_ZERO_PID;
    if (success) {
        check(strategy == SNX_OHOS_PUBLISH_RENDEZVOUS, "namespace model prepares the signal fallback");
        check(!result, "validated proc identity resolves to the kernel thread ID and synchronizes real peers");
        check(!atomic_load(&proc_queue_outer), "no proc-namespace ID is passed to a signal syscall");
        check(atomic_load(&proc_queue_delivered) >= 2, "real signal syscalls delivered to both real worker threads");
        check(atomic_load(&proc_rewrites) >= 3, "real status files passed through the modeled proc view");
        if (model == P_SAME) check(atomic_load(&proc_fault_hits) > 0, "NSpid fields were actually removed from status files");
        if (model == P_DISAPPEARING) check(atomic_load(&proc_fault_hits) > 0, "a disappeared proc entry was actually inserted");
        if (model == P_ZERO_PID) check(atomic_load(&proc_fault_hits) >= 2, "both actual queued signals had sender metadata cleared");
        if (!result) {
            check(execute(c.exec) == 42, "publisher executes only successfully published namespace code");
            observes(&a, c.exec, 42); observes(&b, c.exec, 42);
            check(!publish(strategy, c, 64, error), "second namespace publication succeeds while old code executes");
            observes(&a, c.exec + 64, 43); observes(&b, c.exec + 64, 43);
        }
    } else {
        check(result < 0 && error[0], "inconsistent identity or incomplete synchronization fails closed");
        check(atomic_load(&proc_fault_hits) > 0, "the intended proc or delivery fault was actually exercised");
        check(elapsed < 4, "inconsistent proc model is refused within a bounded duration");
        if (result) proc_diagnostic(model, error);
    }
    check(descriptor_count() == descriptors && proc_file < 0, "proc-model operations close all descriptors");
    resumed(&a); resumed(&b);
    printf("proc model: mode=%d entries=%u rewrites=%u queue_requests=%u queue_outer=%u queue_delivered=%u faults=%u\n",
           model, atomic_load(&proc_entries), atomic_load(&proc_rewrites), atomic_load(&proc_queue_requests),
           atomic_load(&proc_queue_outer), atomic_load(&proc_queue_delivered), atomic_load(&proc_fault_hits));
    /* A refused generation must not strand its parked threads or prevent a later normal publication. */
    proc_model = P_NONE;
    strategy = snx_ohos_code_publish_prepare(error, sizeof error);
    check(strategy == SNX_OHOS_PUBLISH_RENDEZVOUS, "normal preparation remains usable after the proc model");
    int retried = strategy ? publish(strategy, c, 0, error) : -1;
    check(!retried, "normal publication succeeds after the modeled fault is removed");
    if (!retried) {
        check(execute(c.exec) == 42, "retry executes its actual generated function");
        observes(&a, c.exec, 42); observes(&b, c.exec, 42);
    }
    resumed(&a); resumed(&b); stop(&a); stop(&b);
    munmap(c.write, c.size); munmap(c.exec, c.size);
}
static void* run_proc_thread(void* opaque) {
    run_proc_scenario((const char*)opaque);
    return NULL;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const char* scenario = argv[1];
    char error[TEST_ERROR_CAPACITY] = "";
    alarm(15); /* A deadlock fails a test process; it never stalls the complete suite. */
    if (!strcmp(scenario, "proc_namespace_thread")) {
        pthread_t publisher;
        if (pthread_create(&publisher, NULL, run_proc_thread, (void*)scenario) || pthread_join(publisher, NULL)) abort();
        goto finish;
    }
    if (!strncmp(scenario, "proc_", 5)) { run_proc_scenario(scenario); goto finish; }
    if (!strcmp(scenario, "occupied") || !strcmp(scenario, "logical_handler")) {
        struct sigaction action = {.sa_handler = other_handler};
        sigemptyset(&action.sa_mask);
        for (int s = 46; s <= SIGRTMAX; ++s) if (sigaction(s, &action, NULL)) return 2;
        if (!strcmp(scenario, "logical_handler")) {
            hide_signal_owner = 1;
            struct sigaction logical;
            check(!sigaction(SIGRTMAX, NULL, &logical) && logical.sa_handler == SIG_DFL,
                  "test framework deliberately reports a misleading logical handler");
        }
        check(!snx_ohos_code_publish_prepare(error, sizeof error), "occupied application signals reject fallback");
        check(!unexpected_install, "real kernel handler ownership is checked before any installation");
        hide_signal_owner = 0;
        for (int s = 46; s <= SIGRTMAX; ++s) {
            struct sigaction current;
            check(!sigaction(s, NULL, &current) && current.sa_handler == other_handler,
                  "existing signal owner remains unchanged");
        }
    } else {
        has_sync_core = !strcmp(scenario, "sync_core") || !strcmp(scenario, "sync_failure") ||
                        !strcmp(scenario, "register_denied");
        int expect_sync = has_sync_core && strcmp(scenario, "register_denied");
        if (!strcmp(scenario, "query_unavailable")) inject(F_QUERY);
        if (!strcmp(scenario, "register_denied")) inject(F_REGISTER);
        int strategy = snx_ohos_code_publish_prepare(error, sizeof error);
        check(strategy == (expect_sync ? SNX_OHOS_PUBLISH_SYNC_CORE : SNX_OHOS_PUBLISH_RENDEZVOUS),
              "capability mask selects the correct publication strategy");
        if (!strcmp(scenario, "query_unavailable") || !strcmp(scenario, "register_denied"))
            check(atomic_load(&fault_hits) > 0, "capability failure was actually injected");
        if (!strategy) {
            fprintf(stdout, "prepare: %s\n", error);
#ifdef SNX_OHOS_FILE_ABI_ADAPTER
            report_file_abi();
#endif
            return 1;
        }
        int signal = snx_ohos_code_publish_signal();
        check(expect_sync ? !signal : signal >= 46 && signal <= SIGRTMAX, "only application realtime signals used");
        Code c = make_code(); code_at(c, 0, 42); code_at(c, 64, 43);
        if (!strcmp(scenario, "probe_execute_denied")) {
            int descriptors = descriptor_count();
            inject(F_PROBE_EXEC);
            check(snx_ohos_code_publish_probe(error, sizeof error) < 0 && atomic_load(&fault_hits),
                  "preflight reports denied executable mapping before a game launch");
            check(strstr(error, "backend=anonymous-wx") && strstr(error, "operation=seal.mprotect") &&
                  strstr(error, "errno=13"),
                  "preflight identifies the exact mapping operation and errno");
            check(descriptor_count() == descriptors, "failed preflight leaks no descriptors");
            inject(F_NONE);
            check(!snx_ohos_code_publish_probe(error, sizeof error), "preflight can retry after an executable mapping refusal");
        } else if (!strcmp(scenario, "probe_file_execute_denied")) {
            int descriptors = descriptor_count();
            inject(F_FILE_EXEC);
            int result = snx_ohos_code_publish_probe(error, sizeof error);
            if (result) printf("probe: %s\n", error);
            check(!result, "real preflight executes when all file-backed executable mappings are denied");
            check(!atomic_load(&fault_hits), "anonymous probe does not attempt a file-backed executable mapping");
            check(descriptor_count() == descriptors, "anonymous preflight does not create or leak backing descriptors");
            inject(F_NONE);
        } else if (!strcmp(scenario, "probe")) {
            check(!snx_ohos_code_publish_probe(error, sizeof error), "actual mapping/publish/execute preflight succeeds");
            check(!snx_ohos_code_publish_probe(error, sizeof error), "preflight can be retried in the same process");
        } else if (!strcmp(scenario, "replaced")) {
            struct sigaction action = {.sa_handler = other_handler}; sigemptyset(&action.sa_mask);
            check(!sigaction(signal, &action, NULL), "test changes signal ownership before publication");
            check(publish(strategy, c, 0, error) < 0 && error[0], "changed signal ownership prevents publication");
            struct sigaction current;
            check(!sigaction(signal, NULL, &current) && current.sa_handler == other_handler,
                  "refusal does not overwrite new signal owner");
        } else {
            Worker a, b;
            int late = !strcmp(scenario, "late_signal");
            int transient_blocked = !strcmp(scenario, "transient_blocked");
            start(&a, !strcmp(scenario, "blocked") || late || transient_blocked ? signal : 0, late); start(&b, 0, 0);
            if (late) {
                atomic_store(&a.unblock, 1);
                double until = seconds() + 2;
                while (atomic_load(&a.blocked) && seconds() < until) sched_yield();
                check(!atomic_load(&a.blocked), "late-signal target begins unblocked");
            }
            pthread_t unblocker;
            if (transient_blocked && pthread_create(&unblocker, NULL, unblock_soon, &a)) abort();
            int which = !strcmp(scenario, "task_denied") ? F_OPEN_TASK : !strcmp(scenario, "dents_error") ? F_DENTS :
                !strcmp(scenario, "status_error") ? F_STATUS : !strcmp(scenario, "send_error") ? F_SEND :
                !strcmp(scenario, "sync_failure") ? F_SYNC : !strcmp(scenario, "incomplete") ? F_NO_LIST :
                !strcmp(scenario, "bad_count") ? F_BAD_COUNT : !strcmp(scenario, "dents_eintr") ? F_DENTS_EINTR :
                !strcmp(scenario, "status_eintr") ? F_STATUS_EINTR : !strcmp(scenario, "wait_error") ? F_WAIT :
                !strcmp(scenario, "wake_error") ? F_WAKE : late ? F_LATE : F_NONE;
            inject(which);
            double began = seconds();
            int r = publish(strategy, c, 0, error);
            double elapsed = seconds() - began;
            if (transient_blocked && pthread_join(unblocker, NULL)) abort();
            if (which || !strcmp(scenario, "blocked")) {
                check(r < 0 && error[0], "incomplete synchronization returns a concrete failure");
                check(elapsed < 4, "failure has a bounded duration");
                if (which) check(atomic_load(&fault_hits) > 0, "requested fault was actually reached");
                if (which == F_OPEN_TASK) {
                    char flags[48];
                    snprintf(flags, sizeof flags, "open_flags=0x%x", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
                    check(strstr(error, "path=/proc/self/task") && strstr(error, flags),
                          "task.open diagnostic includes the exact requested path and ABI flags");
                }
                resumed(&b); resumed(&a);
                if (!strcmp(scenario, "blocked") || late) {
                    atomic_store(&a.unblock, 1);
                    double until = seconds() + 2;
                    while (atomic_load(&a.blocked) && seconds() < until) sched_yield();
                    check(!atomic_load(&a.blocked), "signal unblocks safely after a refused publication");
                }
                inject(F_NONE);
                check(!publish(strategy, c, 0, error), "retry succeeds after fault is removed");
            } else {
                check(!r, "real rendezvous publication succeeds");
                if (transient_blocked) check(!atomic_load(&a.blocked), "transiently blocked worker unblocked before success");
            }
            check(execute(c.exec) == 42, "publisher executes only after successful publication");
            observes(&a, c.exec, 42); observes(&b, c.exec, 42);
            check(!publish(strategy, c, 64, error), "later code can be published while old functions execute");
            observes(&a, c.exec + 64, 43); observes(&b, c.exec + 64, 43);
            if (!strcmp(scenario, "churn")) {
                Churn ch = {0}; pthread_t creator;
                if (pthread_create(&creator, NULL, churn, &ch)) abort();
                unsigned completed = 0, refused = 0;
                /* Newly written, unreachable functions only; never modify a function currently executing. */
                for (unsigned i = 2; i < 30; ++i) {
                    code_at(c, i * 64, 44);
                    int result = publish(strategy, c, i * 64, error);
                    if (!result) { ++completed; check(execute(c.exec + i * 64) == 44, "published code runs during thread churn"); }
                    else { ++refused; check(error[0] != 0, "thread-creation race is refused with a diagnostic"); }
                }
                atomic_store(&ch.stop, 1);
                if (pthread_join(creator, NULL)) abort();
                check(atomic_load(&ch.children) > 0, "real threads were created and exited during rendezvous checks");
                check(completed + refused == 28, "every churn publication completed or explicitly failed closed");
                code_at(c, 2048, 44);
                check(!publish(strategy, c, 2048, error), "publisher remains usable after thread churn");
                check(execute(c.exec + 2048) == 44, "fresh code executes after thread churn ends");
            }
            resumed(&a); resumed(&b);
            stop(&a); stop(&b);
        }
        munmap(c.write, c.size); munmap(c.exec, c.size);
    }
finish:
    check(!atomic_load(&unexpected), "no unsupported or incorrectly shaped syscalls occurred");
    check(atomic_load(&status_fd) < 0 && atomic_load(&task_fd) < 0, "proc descriptors are closed");
#ifdef SNX_OHOS_FILE_ABI_ADAPTER
    check(!atomic_load(&abi_rejected), "production openat arguments match the target SDK file ABI");
    report_file_abi();
#endif
    alarm(0);
    printf("%s: %s: %d checks, %d failures; host signals/futex/proc and x86 code execution, no ARM64 execution\n",
           failures ? "FAIL" : "PASS", scenario, checks, failures);
    return failures ? 1 : 0;
}
