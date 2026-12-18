/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The HarmonyOS side of ohos_perf.h: the topology read from sysfs, the pin and the nice of the threads registered, the
   keeper that re-applies them every 500 ms, and GameServiceKit's scene report, loaded by dlsym so a phone without
   libgame_performance.z.so still runs. Ported from the ZheWiiU runtime's OhosCpuAffinityScheduler.cpp and
   performance_monitor450.cpp, whose behaviour on the phones it was tuned on this keeps. */
#define _GNU_SOURCE
#include "nx/runtime/platform/ohos_perf.h"
#include <stddef.h>
#include <string.h>

/* ---- the topology: no system call, so the host's tests run it as it is ---- */
static int snx_popcount64(uint64_t bits) {
    int n = 0;
    while (bits) {
        bits &= bits - 1;
        ++n;
    }
    return n;
}

SnxOhosTopoMasks snx_ohos_compute_topology(int ncpu, const unsigned* cap) {
    SnxOhosTopoMasks out;
    memset(&out, 0, sizeof out);
    if (ncpu <= 0 || !cap) return out;
    if (ncpu > 64) ncpu = 64;

    unsigned hi = 0, lo = ~0u;
    for (int c = 0; c < ncpu; ++c) {
        out.all_online_mask |= 1ull << c;
        if (!cap[c]) continue;
        if (cap[c] > hi) hi = cap[c];
        if (cap[c] < lo) lo = cap[c];
    }
    unsigned second_hi = 0;
    for (int c = 0; c < ncpu; ++c)
        if (cap[c] > lo && cap[c] < hi && cap[c] > second_hi) second_hi = cap[c];
    for (int c = 0; c < ncpu; ++c)
        if (cap[c] && cap[c] == hi) out.prime_mask |= 1ull << c;
    if (second_hi)
        for (int c = 0; c < ncpu; ++c)
            if (cap[c] && cap[c] == second_hi) out.upper_big_mask |= 1ull << c;
    if (!out.upper_big_mask) out.upper_big_mask = out.prime_mask; /* one capacity only: it is both */

    /* Never isolate hot threads onto prime cores alone when upper-big performance cores exist (AGENTS.md redline). */
    out.big_cluster_mask = out.prime_mask | out.upper_big_mask;
    out.big_cluster_count = snx_popcount64(out.big_cluster_mask);
    for (int c = 0; c < ncpu; ++c)
        if (cap[c] > lo) out.non_little_mask |= 1ull << c;
    if (!out.non_little_mask) out.non_little_mask = out.all_online_mask;
    return out;
}

uint64_t snx_ohos_resolve_target_mask(SnxOhosThreadRole role, const SnxOhosTopoMasks* topo) {
    if (!topo || topo->big_cluster_count < 2) return 0; /* one big core is no cluster: monitor only */
    switch (role) {
    case SNX_OHOS_THREAD_GPU_RENDERER:
    case SNX_OHOS_THREAD_VK_RECORDER:
    case SNX_OHOS_THREAD_GPU_FRONTEND:
    case SNX_OHOS_THREAD_GUEST_MAIN:
        return topo->big_cluster_count >= 4 ? topo->big_cluster_mask : topo->non_little_mask;
    default:
        return 0;
    }
}

static uint32_t snx_expanded_uclamp(SnxOhosThreadRole role, int ncpu, const unsigned* cap,
                                    const SnxOhosTopoMasks* topo) {
    if (role == SNX_OHOS_THREAD_GPU_RENDERER || role == SNX_OHOS_THREAD_VK_RECORDER)
        return 1024; /* both the draw producer and command recorder need full big/prime residency */
    if (role == SNX_OHOS_THREAD_GUEST_MAIN && topo && topo->big_cluster_count >= 4)
        return 1024; /* 4+ big-core clusters hold guest main alongside GPU threads; frontend uses dynamic floor */
    if (role != SNX_OHOS_THREAD_GPU_FRONTEND && role != SNX_OHOS_THREAD_GUEST_MAIN)
        return 0;
    if (ncpu <= 0 || !cap || !topo || !topo->big_cluster_mask) return 880;
    if (ncpu > 64) ncpu = 64;

    /* the mid cores' share of the fastest core's capacity, plus a margin: below the mid cores' own top the EAS
       scheduler has no reason to move the thread up a cluster */
    unsigned big_max = 0, mid_max = 0;
    for (int c = 0; c < ncpu; ++c) {
        if (!cap[c]) continue;
        if (topo->big_cluster_mask & (1ull << c)) {
            if (cap[c] > big_max) big_max = cap[c];
        } else if (cap[c] > mid_max) {
            mid_max = cap[c];
        }
    }
    uint32_t target = 160;
    if (big_max && mid_max) {
        const uint64_t scaled = (uint64_t)mid_max * 1024u / big_max;
        target += scaled > 1024u ? 1024u : (uint32_t)scaled;
    }
    if (target < 880) target = 880;
    if (target > 1024) target = 1024;
    return target;
}

static uint32_t snx_shrunk_uclamp(SnxOhosThreadRole role, int ncpu, const unsigned* cap,
                                  const SnxOhosTopoMasks* topo, uint64_t actual_mask) {
    if (role == SNX_OHOS_THREAD_GPU_RENDERER || role == SNX_OHOS_THREAD_VK_RECORDER) return 1024;
    if (role == SNX_OHOS_THREAD_GUEST_MAIN && topo && topo->big_cluster_count >= 4)
        return 1024;
    if (role != SNX_OHOS_THREAD_GPU_FRONTEND && role != SNX_OHOS_THREAD_GUEST_MAIN)
        return 0;
    if (ncpu > 0 && cap && actual_mask) {
        if (ncpu > 64) ncpu = 64;
        unsigned peak_max = 0, actual_max = 0;
        for (int c = 0; c < ncpu; ++c) {
            if (!cap[c]) continue;
            if (cap[c] > peak_max) peak_max = cap[c];
            if ((actual_mask & (1ull << c)) && cap[c] > actual_max) actual_max = cap[c];
        }
        if (peak_max && actual_max && actual_max < peak_max) {
            const uint64_t scaled = (uint64_t)actual_max * 1024u / peak_max;
            uint32_t target = (uint32_t)(scaled > 1024u ? 1024u : scaled) + 160;
            if (target < 880) target = 880;
            if (target > 1024) target = 1024;
            return target;
        }
    }
    return snx_expanded_uclamp(role, ncpu, cap, topo);
}

uint32_t snx_ohos_compute_uclamp_min(SnxOhosThreadRole role, int ncpu, const unsigned* cap,
                                     const SnxOhosTopoMasks* topo, uint64_t actual_mask) {
    if (!topo)
        return (role == SNX_OHOS_THREAD_GPU_RENDERER || role == SNX_OHOS_THREAD_VK_RECORDER) ? 1024 : 0;
    const uint64_t target = snx_ohos_resolve_target_mask(role, topo);
    /* the kernel cut the fastest cores out of the pin only when what it left is inside the target */
    if (target && actual_mask && actual_mask != target && !(actual_mask & ~target))
        return snx_shrunk_uclamp(role, ncpu, cap, topo, actual_mask);
    return snx_expanded_uclamp(role, ncpu, cap, topo);
}

#if defined(__OHOS__)

#include "nx/runtime/platform/log.h"
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum {
    PERF_MAX_CPU = 64,
    PERF_MAX_SLOTS = 16,
    PERF_KTHREAD_MAX = 256,
    PERF_NICE = -10,
    PERF_NICE_GUEST_MAIN = -8,
    /* qos/qos.h's OH_QoS_SetThreadQoS levels, and -99 for a phone without libqos.so */
    PERF_QOS_DEFAULT = 2,
    PERF_QOS_USER_INITIATED = 3,
    PERF_QOS_DEADLINE_REQUEST = 4,
    PERF_QOS_USER_INTERACTIVE = 5,
    PERF_QOS_NONE = -99,
};

int kernel_thread_host_tid(uint32_t ix);
[[gnu::weak]] int kernel_thread_host_tid(uint32_t ix) { return (void)ix, -1; }

/* 200 ms between two looks at the slots, 2 s between guest hotspot Top-2 TID checks, 10 s between two scene reports */
enum { PERF_GUEST_HOT_SLOTS = 2 };
static const int64_t PERF_PIN_CHECK_NS = 200 * 1000 * 1000LL;
static const int64_t PERF_HOTSPOT_SCAN_NS = 6 * 1000 * 1000 * 1000LL;
static const int64_t PERF_SCENE_REFRESH_NS = 10 * 1000 * 1000 * 1000LL;
static const int64_t PERF_DEFICIT_REFRESH_NS = 2 * 1000 * 1000 * 1000LL;
static const int64_t PERF_REPROBE_NS = 60 * 1000 * 1000 * 1000LL;
static const int64_t PERF_DISJOINT_REPROBE_NS = 10 * 1000 * 1000 * 1000LL;
static const int64_t PERF_RESIDENCY_LOG_NS = 10 * 1000 * 1000 * 1000LL;

/* sched_setattr's flags (include/uapi/linux/sched/types.h): keep the policy and the parameters the thread has, so the
   nice setpriority gave it is not zeroed by this call, and set both clamps */
enum {
    SCHED_FLAG_KEEP_ALL = 0x18, /* SCHED_FLAG_KEEP_POLICY | SCHED_FLAG_KEEP_PARAMS */
    SCHED_FLAG_UTIL_CLAMP_MIN = 0x20,
    SCHED_FLAG_UTIL_CLAMP_MAX = 0x40,
};

/* struct sched_attr, which <linux/sched/types.h> does not exist to include: this is its ABI as the kernel reads it */
typedef struct {
    uint32_t size;
    uint32_t policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime;
    uint64_t deadline;
    uint64_t period;
    uint32_t util_min;
    uint32_t util_max;
} PerfSchedAttr;

typedef struct {
    int tid;
    SnxOhosThreadRole role;
    int dynamic_guest; /* a slot the stats window gave to a busiest guest thread, not one a thread took at its start */
    uint64_t target_mask;
    uint64_t effective_mask; /* what sched_getaffinity gave after the pin: the target, or what the kernel left */
    int active;
    int pinned;
    int kernel_expanded; /* the kernel widened the pin towards the mid cores */
    int kernel_shrunk;   /* ... or cut the fastest cores out of it */
    int kernel_disjoint; /* actual mask returned by kernel shares no CPU with target_mask */
    int affinity_errno;  /* last sched_setaffinity errno when non-zero */
    int uclamp_stopped;  /* set what it asked for, or was refused: no more attempts */
    int uclamp_applied;  /* the clamp it asked for was read back: it stays until the target changes */
    uint32_t uclamp_target;
    int64_t last_reprobe_ns; /* when the pin was last re-probed, for a thread the kernel moved off the target */
    int force_reprobe;       /* re-probe at once: set when the session opens, so a thread registered early moves up */
    int last_cpu;            /* the cpu the thread last ran on, -1 until the keeper reads it */
    uint32_t samp_prime, samp_big, samp_mid, samp_little; /* the cpus this window's samples landed on */
} PerfSlot;

/* The thread QoS call of libqos.so, resolved once so a phone without the library runs as it did */
typedef int (*PerfSetQos)(int level);
static PerfSetQos g_perf_set_qos;

static pthread_mutex_t g_perf_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_perf_wake; /* the keeper's 200 ms tick, ended early by a stop; on CLOCK_MONOTONIC, set below */
static pthread_once_t g_perf_once = PTHREAD_ONCE_INIT;
static PerfSlot g_perf_slots[PERF_MAX_SLOTS];
static _Atomic bool g_perf_hw_pending;
static _Atomic int g_perf_thermal_level = -1;
static _Atomic int g_perf_thermal_trend = 0;
static int g_perf_ncpu;
static unsigned g_perf_cap[PERF_MAX_CPU];
static const char* g_perf_cap_source = "cpu_capacity";
static SnxOhosTopoMasks g_perf_topo;
static pthread_t g_perf_keeper_thread;
static int g_perf_keeper_started;
static int g_perf_session_active;
/* Runtime load-tier self-sensing: 0 = heavy/full-speed (default), 1 = sustained light load (2D/indie/menus). */
static _Atomic int g_perf_light_load;
static uint32_t g_perf_light_streak;
/* Epoch counter bumped when GameServiceKit / OpenGTX activate or refresh cgroups so threads registered early at boot
   (VkRec at 0.56s, guest_main/frontend at 15.7s) re-issue OH_QoS_SetThreadQoS(QOS_USER_INTERACTIVE) in their own
   thread context after the gaming session is live, matching guest_busy's proven big-cluster admission. */
static _Atomic uint32_t g_perf_qos_epoch = 1u;
/* Lock-free Top-3 guest hotspot TID table for guest self-context QoS elevation, plus real-time FPS/draw deficit metrics. */
static _Atomic int g_perf_hot_guest_tids[PERF_GUEST_HOT_SLOTS];
static _Atomic uint32_t g_perf_hot_guest_gen;
static _Atomic int64_t g_perf_cur_fps = 30;
static _Atomic int64_t g_perf_cur_draws = 2000;
static _Thread_local SnxOhosThreadRole t_perf_self_role = SNX_OHOS_THREAD_NONE;
static _Thread_local int t_perf_self_qos_light = -1;
static _Thread_local uint32_t t_perf_self_qos_epoch = 0;
static _Thread_local int t_perf_guest_tid = 0;
static _Thread_local uint32_t t_perf_guest_gen = ~0u;
static _Thread_local int t_perf_guest_qos_state = -1;
enum {
    PERF_LIGHT_ENTER_STREAK = 120,
    PERF_LIGHT_UCLAMP_CAP = 384,
};

/* Must be called in the target thread's own context: OH_QoS_SetThreadQoS applies solely to the calling thread.
   Empirical Mate XT 2 (OpenHarmony 7.0) residency logs proved that QOS_USER_INTERACTIVE(5) traps VkRec, guest_main,
   and GPU frontend onto mid cores (mid=49..50) under load/thermal throttling, whereas untagged threads with OpenGTX
   gameKeyThreadIds + uclamp=1024 (guest_busy) freely run on big cores (big=10..31). Restrict QOS_USER_INTERACTIVE
   strictly to GPU_RENDERER (paired with GameServiceKit render|GPU renderer, proven prime=47 big=3 mid=0). */
static int perf_sync_self_qos(SnxOhosThreadRole role) {
    if (!g_perf_set_qos) return PERF_QOS_NONE;
    if (role != SNX_OHOS_THREAD_GPU_RENDERER) return PERF_QOS_NONE;
    const int light = atomic_load_explicit(&g_perf_light_load, memory_order_acquire) ? 1 : 0;
    const uint32_t epoch = atomic_load_explicit(&g_perf_qos_epoch, memory_order_acquire);
    if (__builtin_expect(t_perf_self_qos_light == light && t_perf_self_qos_epoch == epoch, 1)) return 0;
    int rc = g_perf_set_qos(light ? PERF_QOS_DEFAULT : PERF_QOS_USER_INTERACTIVE);
    if (rc != 0 && !light) rc = g_perf_set_qos(PERF_QOS_USER_INITIATED);
    if (rc == 0) {
        t_perf_self_qos_light = light;
        t_perf_self_qos_epoch = epoch;
    }
    return rc;
}

void snx_ohos_perf_sync_guest_self(void) {
    /* Guest threads rely on OpenGTX gameKeyThreadIds + uclamp=1024 rather than QOS_USER_INTERACTIVE, which
       constrains sustained compute threads to mid cores on OpenHarmony 7.0. */
    (void)g_perf_hot_guest_tids;
    (void)g_perf_hot_guest_gen;
    (void)t_perf_guest_tid;
    (void)t_perf_guest_gen;
    (void)t_perf_guest_qos_state;
}

/* ---- sysfs, affinity and the thread attributes ---- */
static int64_t perf_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static unsigned perf_read_uint(const char* path) {
    FILE* f = fopen(path, "r");
    unsigned value = 0;
    if (!f) return 0;
    if (fscanf(f, "%u", &value) != 1) value = 0;
    fclose(f);
    return value;
}

static void perf_mask_text(uint64_t mask, char* out, size_t cap) {
    size_t n = 0;
    if (!cap) return;
    for (int c = 0; c < PERF_MAX_CPU; ++c) {
        if (!(mask & (1ull << c))) continue;
        char digits[2];
        size_t len = 0;
        for (int v = c; v; v /= 10) digits[len++] = (char)('0' + v % 10);
        if (!len) digits[len++] = '0';
        if (n + len + 2 > cap) break;
        if (n) out[n++] = ',';
        while (len) out[n++] = digits[--len];
    }
    out[n] = 0;
    if (!n && cap >= 5) memcpy(out, "none", 5);
}

static void perf_fill_set(uint64_t mask, cpu_set_t* set) {
    CPU_ZERO(set);
    const int limit = g_perf_ncpu < CPU_SETSIZE ? g_perf_ncpu : CPU_SETSIZE;
    for (int c = 0; c < limit; ++c)
        if (mask & (1ull << c)) CPU_SET(c, set);
}

static uint64_t perf_read_mask(int tid) {
    cpu_set_t cur;
    uint64_t mask = 0;
    if (sched_getaffinity(tid, sizeof cur, &cur) != 0) return 0;
    const int limit = g_perf_ncpu < CPU_SETSIZE ? g_perf_ncpu : CPU_SETSIZE;
    for (int c = 0; c < limit; ++c)
        if (CPU_ISSET(c, &cur)) mask |= 1ull << c;
    return mask;
}

static int perf_read_attr(int tid, PerfSchedAttr* attr) {
    memset(attr, 0, sizeof *attr);
    attr->size = sizeof *attr;
#if defined(SYS_sched_getattr)
    return syscall(SYS_sched_getattr, tid, attr, sizeof *attr, 0) == 0;
#else
    (void)tid;
    (void)attr;
    return 0;
#endif
}

static const char* perf_role_name(SnxOhosThreadRole role) {
    switch (role) {
    case SNX_OHOS_THREAD_GPU_RENDERER: return "renderer";
    case SNX_OHOS_THREAD_VK_RECORDER: return "recorder";
    case SNX_OHOS_THREAD_GPU_FRONTEND: return "frontend";
    case SNX_OHOS_THREAD_GUEST_MAIN: return "guest_main";
    default: return "none";
    }
}

/* applies target_mask to tid (with the EINVAL fallback to what the pin overlaps), then records what the kernel left */
static int perf_apply_affinity(PerfSlot* s, int tid, uint64_t cur) {
    cpu_set_t set;
    perf_fill_set(s->target_mask, &set);
    int rc = sched_setaffinity(tid, sizeof set, &set);
    if (rc != 0 && errno == EINVAL && cur && (cur & s->target_mask)) {
        const uint64_t fallback = cur & s->target_mask;
        perf_fill_set(fallback, &set);
        rc = sched_setaffinity(tid, sizeof set, &set);
    }
    if (rc != 0) {
        s->affinity_errno = errno;
        return 0;
    }
    s->affinity_errno = 0;
    s->pinned = 1;
    uint64_t actual = perf_read_mask(tid);
    if (actual && (actual & s->target_mask) == 0) {
        /* When the thread's cgroup cpuset has not yet admitted big_cluster_mask, sched_setaffinity({10..15}) gets
           intersected down to the mid-core cpuset ({2..8}), welding a mid-only user affinity mask onto the thread even
           after QoS / GameServiceKit / OpenGTX upgrades its cpuset. Widen user affinity to non_little_mask so the
           scheduler can migrate onto big+prime cores immediately once the cpuset admits them. */
        const uint64_t wide = g_perf_topo.non_little_mask ? g_perf_topo.non_little_mask : g_perf_topo.all_online_mask;
        if (wide) {
            perf_fill_set(wide, &set);
            (void)sched_setaffinity(tid, sizeof set, &set);
            const uint64_t after_wide = perf_read_mask(tid);
            if (after_wide) actual = after_wide;
        }
    }
    if (actual) {
        s->effective_mask = actual;
        s->kernel_disjoint = (actual & s->target_mask) == 0;
        s->kernel_expanded = (actual & ~s->target_mask) != 0;
        s->kernel_shrunk = !s->kernel_expanded && (s->target_mask & ~actual) != 0;
    } else {
        s->effective_mask = s->target_mask;
        s->kernel_disjoint = 0;
        s->kernel_expanded = 0;
        s->kernel_shrunk = 0;
    }
    return 1;
}

/* The pin, and what the kernel made of it. A kernel that keeps the thread where it wants it is not fought with: the
   mask it chose is the effective one, and uclamp asks for the clock instead (perf_boost). Disjoint slots (0 overlap
   with big_cluster_mask) re-probe every 5 s so threads move onto 10..15 promptly once GameServiceKit/QoS settles. */
static void perf_pin_slot(PerfSlot* s, int tid, int64_t now_ns) {
    if (s->target_mask == 0) return;
    const uint64_t cur = perf_read_mask(tid);
    if ((s->kernel_disjoint || s->kernel_expanded || s->kernel_shrunk) && cur == s->effective_mask) {
        const int64_t wait_ns = s->kernel_disjoint ? PERF_DISJOINT_REPROBE_NS : PERF_REPROBE_NS;
        if (!s->force_reprobe && (now_ns - s->last_reprobe_ns < wait_ns)) return;
        const uint64_t prev_mask = s->effective_mask;
        s->last_reprobe_ns = now_ns;
        s->force_reprobe = 0;
        /* Re-arm uclamp retry on periodic reprobes so an early startup refusal before QoS/OpenGTX activation never
           permanently disables util_min=1024 for the rest of the gaming session. */
        if (!s->uclamp_applied) s->uclamp_stopped = 0;
        if (!perf_apply_affinity(s, tid, cur)) return;
        if (s->effective_mask != prev_mask) { /* the phone moved it: the clamp it had no longer holds */
            s->uclamp_stopped = 0;
            s->uclamp_applied = 0;
            char prev[96], moved[96];
            perf_mask_text(prev_mask, prev, sizeof prev);
            perf_mask_text(s->effective_mask, moved, sizeof moved);
            LOG("ohos-perf: reprobe %s tid=%d mask=%s -> %s expanded=%d shrunk=%d disjoint=%d\n",
                perf_role_name(s->role), tid, prev, moved, s->kernel_expanded, s->kernel_shrunk, s->kernel_disjoint);
        }
        return;
    }
    if (s->pinned && cur == s->target_mask) return;
    if (perf_apply_affinity(s, tid, cur)) s->last_reprobe_ns = now_ns;
}

/* nice -10 (the game's own main thread -5) always, since the phone's scheduler reads it for the threads it does not put
   on a big core itself; uclamp only where the kernel took the pin over, and once: a refusal is not retried every 200 ms */
/* Role-hierarchy & thermal-aware scheduler tiering on 4+6+6 HarmonyOS EAS:
   - GPU_RENDERER (critical path #1): nice -10, uclamp_min 1024 (exclusive top claim on Prime/Big cores).
   - VK_RECORDER  (critical path #2): nice -10, uclamp_min 928 (800 under temp_lvl>=3) so VkRec always outranks
     GPU_FRONTEND and Guest Workers on the 6 Big cores without fighting GPU_RENDERER for Prime cores under throttling.
   - GUEST_MAIN   (fixed main):       nice -8,  uclamp_min 672 (544 under temp_lvl>=3).
   - GPU_FRONTEND (command parser):   nice -6,  uclamp_min 544 (416 under temp_lvl>=3).
   - Dynamic Top-2 guest_busy:        nice -5,  uclamp_min 480 (320 under temp_lvl>=3 or rising temp_lvl>=2) to cut
     package thermal power and delay temp_lvl=3..4 frequency walls. */
static void perf_boost_slot(PerfSlot* s, int tid) {
    const int thm = atomic_load_explicit(&g_perf_thermal_level, memory_order_relaxed);
    const int trend = atomic_load_explicit(&g_perf_thermal_trend, memory_order_relaxed);
    const int hot = thm >= 3;
    const int warm_rising = thm >= 2 && trend >= 30;
    int want_nice = PERF_NICE;
    if (s->dynamic_guest)
        want_nice = PERF_NICE_GUEST_MAIN; /* -5 */
    else if (s->role == SNX_OHOS_THREAD_GUEST_MAIN)
        want_nice = -8;
    else if (s->role == SNX_OHOS_THREAD_GPU_FRONTEND)
        want_nice = -6;
    errno = 0;
    const int nice = getpriority(PRIO_PROCESS, (id_t)tid);
    if (nice != want_nice || errno) (void)setpriority(PRIO_PROCESS, (id_t)tid, want_nice);

    if (!s->kernel_expanded && !s->kernel_shrunk) return;
    if (s->uclamp_stopped) return;
    uint32_t desired =
        snx_ohos_compute_uclamp_min(s->role, g_perf_ncpu, g_perf_cap, &g_perf_topo, s->effective_mask);
    if (g_perf_topo.big_cluster_count >= 4) {
        if (s->dynamic_guest)
            desired = (hot || warm_rising) ? 320u : 480u;
        else if (s->role == SNX_OHOS_THREAD_GPU_RENDERER)
            desired = 1024u;
        else if (s->role == SNX_OHOS_THREAD_VK_RECORDER)
            desired = hot ? 800u : 928u;
        else if (s->role == SNX_OHOS_THREAD_GUEST_MAIN)
            desired = hot ? 544u : 672u;
        else if (s->role == SNX_OHOS_THREAD_GPU_FRONTEND)
            desired = hot ? 416u : 544u;
    }
    if (!s->dynamic_guest && s->role != SNX_OHOS_THREAD_GUEST_MAIN &&
        atomic_load_explicit(&g_perf_light_load, memory_order_acquire) && desired > PERF_LIGHT_UCLAMP_CAP)
        desired = PERF_LIGHT_UCLAMP_CAP;
    /* the clamp holds once set: the kernel keeps it until it is changed, so only a new target asks again */
    if (s->uclamp_applied && s->uclamp_target == desired) return;
    s->uclamp_target = desired;
#if defined(SYS_sched_setattr)
    PerfSchedAttr attr;
    memset(&attr, 0, sizeof attr);
    attr.size = sizeof attr;
    attr.flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN | SCHED_FLAG_UTIL_CLAMP_MAX;
    attr.util_min = desired;
    attr.util_max = 1024;
    const int rc = syscall(SYS_sched_setattr, tid, &attr, 0) == 0 ? 0 : -errno;
    PerfSchedAttr back;
    const int read_ok = rc == 0 && perf_read_attr(tid, &back);
    s->uclamp_applied = read_ok && back.util_min >= desired;
    s->uclamp_stopped = !s->uclamp_applied;
#else
    s->uclamp_stopped = 1; /* a kernel without sched_setattr (syscall): the nice is all there is */
#endif
}

/* the cpu a thread last ran on: /proc/self/task/<tid>/stat's processor field, the 39th overall. The thread's name is
   between the first '(' and the last ')', and may hold spaces or parentheses, so the fields after it are taken from
   the last ')' (ZheWiiU's LastCpuOf reads it the same way) */
static int perf_read_last_cpu(int tid) {
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE* f = fopen(path, "r");
    if (!f) return -1;
    char buf[512];
    const size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char* rp = strrchr(buf, ')');
    if (!rp || !rp[1]) return -1;
    char* p = rp + 2; /* field 3, the state */
    for (int i = 0; i < 36 && *p; ++i) { /* skip to field 39, the processor */
        while (*p == ' ') ++p;
        while (*p && *p != ' ') ++p;
    }
    while (*p == ' ') ++p;
    if (!*p) return -1;
    char* end = NULL;
    const long cpu = strtol(p, &end, 10);
    if (end == p) return -1;
    return (int)cpu;
}

/* ---- the host's threads over a stats window: the top 10 by processor time, from /proc/self/task ---- */
enum {
    HOST_THREADS_MAX = 256, /* a phone game's process stays well inside: past it, the busiest are still first seen */
    HOST_THREADS_TOP = 10,
};

typedef struct {
    int tid;
    unsigned long long ticks, system; /* utime + stime, and stime alone, in clock ticks */
    char comm[24];            /* the kernel's name, cut to 23 bytes */
} HostThreadSample;

/* Its own lock: the 200 ms keeper and the thread that reads the stats window must not wait on each other for this */
static pthread_mutex_t g_host_threads_lock = PTHREAD_MUTEX_INITIALIZER;
static HostThreadSample g_host_threads_prev[HOST_THREADS_MAX];
static int g_host_threads_prev_n;

/* one pass over /proc/self/task: a numeric name is a tid, and its stat's fields 14 and 15 are utime and stime. The
   name sits between the first '(' and the last ')', may hold spaces or parentheses (perf_read_last_cpu's reading) */
static int host_threads_scan(HostThreadSample* out, int cap) {
    DIR* dir = opendir("/proc/self/task");
    if (!dir) return 0;
    int n = 0;
    struct dirent* ent;
    while (n < cap && (ent = readdir(dir)) != NULL) {
        char* end = NULL;
        const long tid = strtol(ent->d_name, &end, 10);
        if (end == ent->d_name || *end || tid <= 0) continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/self/task/%ld/stat", tid);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        char buf[512];
        const size_t len = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[len] = 0;
        const char* lp = strchr(buf, '(');
        const char* rp = strrchr(buf, ')');
        if (!lp || !rp || rp <= lp || !rp[1]) continue;
        size_t clen = (size_t)(rp - lp - 1);
        if (clen > sizeof out[n].comm - 1) clen = sizeof out[n].comm - 1;
        if (clen) memcpy(out[n].comm, lp + 1, clen);
        out[n].comm[clen] = 0;
        if (!clen) { /* a name the kernel left empty: say so rather than print nothing between the quotes */
            out[n].comm[0] = '?';
            out[n].comm[1] = 0;
        }
        /* field 3 (the state) is at rp + 2: 3=state, 4=ppid, 5=pgrp, 6=session, 7=tty_nr, 8=tpgid, 9=flags,
           10=minflt, 11=cminflt, 12=majflt, 13=cmajflt, so utime (14) and stime (15) come after 11 fields */
        const char* p = rp + 2;
        int ok = 1;
        for (int i = 0; i < 11 && ok; ++i) {
            while (*p == ' ') ++p;
            if (!*p) { ok = 0; break; }
            while (*p && *p != ' ') ++p;
        }
        unsigned long long utime = 0, stime = 0;
        if (!ok || sscanf(p, "%llu %llu", &utime, &stime) != 2) continue;
        out[n].tid = (int)tid;
        out[n].ticks = utime + stime;
        out[n].system = stime;
        ++n;
    }
    closedir(dir);
    return n;
}

/* The window's baseline, taken when the session opens: then the first 600 present window is the game's own time,
   without the process's start up in it */
static void host_threads_take_baseline(void) {
    HostThreadSample now[HOST_THREADS_MAX];
    const int n = host_threads_scan(now, HOST_THREADS_MAX);
    pthread_mutex_lock(&g_host_threads_lock);
    g_host_threads_prev_n = n > 0 ? n : 0;
    if (n > 0) memcpy(g_host_threads_prev, now, (size_t)n * sizeof now[0]);
    pthread_mutex_unlock(&g_host_threads_lock);
}

void snx_ohos_perf_log_host_threads(uint64_t window_ns, uint64_t presents) {
    /* Coalesce window requests until the keeper's next tick, without taking its lock on the present path. */
    atomic_store_explicit(&g_perf_hw_pending, true, memory_order_relaxed);
    HostThreadSample now[HOST_THREADS_MAX];
    const int n = host_threads_scan(now, HOST_THREADS_MAX);
    if (n <= 0) return;

    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;

    HostThreadSample top[HOST_THREADS_TOP];
    int ntop = 0;
    pthread_mutex_lock(&g_host_threads_lock);
    if (g_host_threads_prev_n <= 0) { /* the first look, with no baseline: it only sets the one for the next */
        memcpy(g_host_threads_prev, now, (size_t)n * sizeof now[0]);
        g_host_threads_prev_n = n;
        pthread_mutex_unlock(&g_host_threads_lock);
        return;
    }
    for (int i = 0; i < n; ++i) {
        unsigned long long prev = 0, system = 0;
        int found = 0;
        for (int j = 0; j < g_host_threads_prev_n; ++j)
            if (g_host_threads_prev[j].tid == now[i].tid) {
                prev = g_host_threads_prev[j].ticks;
                system = g_host_threads_prev[j].system;
                found = 1;
                break;
            }
        /* a tid the last window had not seen is a new thread: it began here, so its whole time is the window's */
        const unsigned long long delta = found ? (now[i].ticks >= prev ? now[i].ticks - prev : 0) : now[i].ticks;
        if (!delta) continue; /* only a thread that ran in this window is ranked */
        HostThreadSample cand = now[i];
        cand.ticks = delta;
        cand.system = cand.system >= system ? cand.system - system : 0;
        int at = ntop;
        while (at > 0 && top[at - 1].ticks < cand.ticks) --at;
        if (ntop < HOST_THREADS_TOP) {
            memmove(&top[at + 1], &top[at], (size_t)(ntop - at) * sizeof top[0]);
            top[at] = cand;
            ++ntop;
        } else if (at < HOST_THREADS_TOP) {
            memmove(&top[at + 1], &top[at], (size_t)(HOST_THREADS_TOP - 1 - at) * sizeof top[0]);
            top[at] = cand;
        }
    }
    memcpy(g_host_threads_prev, now, (size_t)n * sizeof now[0]);
    g_host_threads_prev_n = n;
    pthread_mutex_unlock(&g_host_threads_lock);

    /* one line where it fits, two when it does not: the log's line buffer is 512 bytes */
    char line[512];
    int at = snprintf(line, sizeof line, "ohos-perf: ct host_threads (%.2fs, %lluf):", (double)window_ns / 1e9,
                      (unsigned long long)presents);
    if (!ntop) at += snprintf(line + at, sizeof line - (size_t)at, " idle");
    for (int i = 0; i < ntop; ++i) {
        const double sec = (double)top[i].ticks / (double)hz;
        const double ms_per_f = presents ? sec * 1000.0 / (double)presents : 0.0;
        char ent[96];
        const int el = snprintf(ent, sizeof ent, "%s #%d '%s'(%d) %.2fs (%.2fms/f)", i ? "," : "", i + 1, top[i].comm,
                                top[i].tid, sec, ms_per_f);
        if (el < 0) continue;
        if (at > 0 && at + el + 1 > (int)sizeof line) {
            LOG("%s\n", line);
            at = snprintf(line, sizeof line, "ohos-perf: ct host_threads (cont):");
        }
        if (at + el + 1 <= (int)sizeof line) {
            memcpy(line + at, ent, (size_t)el);
            at += el;
            line[at] = 0;
        }
    }
    LOG("%s\n", line);
    if (!presents) return;
    at = snprintf(line, sizeof line, "ohos-perf: ct system_ms/f (tid=ms):");
    for (int i = 0; i < ntop; ++i)
        at += snprintf(line + at, sizeof line - (size_t)at, " %d=%.2f", top[i].tid,
                       (double)top[i].system * 1000.0 / (double)hz / (double)presents);
    LOG("%s\n", line);
}

/* libqos.so's OH_QoS_SetThreadQoS, resolved once: RTLD_DEFAULT first for a phone that already has the library loaded,
   then a fresh handle by name. A phone without it keeps g_perf_set_qos null, and every thread runs as it did */
static void perf_qos_load(void) {
    void* sym = dlsym(RTLD_DEFAULT, "OH_QoS_SetThreadQoS");
    if (!sym) {
        void* lib = dlopen("libqos.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return;
        sym = dlsym(lib, "OH_QoS_SetThreadQoS");
    }
    g_perf_set_qos = (PerfSetQos)sym;
}

/* the masks once, from cpu_capacity (the scheduler's own 0..1024 scale) or, where that is all zeroes, the top clock */
static void perf_init_once(void) {
    /* the keeper's wait is on the monotonic clock, as the due time it is given is: a wall clock change moves neither */
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_perf_wake, &attr);
    pthread_condattr_destroy(&attr);

    int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    if (ncpu > PERF_MAX_CPU) ncpu = PERF_MAX_CPU;
    if (ncpu <= 0) ncpu = 1;
    g_perf_ncpu = ncpu;

    int known = 1;
    for (int c = 0; c < ncpu; ++c) {
        char path[64];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        g_perf_cap[c] = perf_read_uint(path);
        if (!g_perf_cap[c]) known = 0;
    }
    if (!known) {
        g_perf_cap_source = "cpuinfo_max_freq";
        for (int c = 0; c < ncpu; ++c) {
            char path[64];
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
            g_perf_cap[c] = perf_read_uint(path);
        }
    }
    g_perf_topo = snx_ohos_compute_topology(ncpu, g_perf_cap);
    perf_qos_load();
}

/* ---- GameServiceKit: the scene, so the phone knows a game is running and holds the clocks up ---- */
/* The constants and the signatures of game_performance.h, inlined: the SDK the runtime compiles against on a build
   host without GameServiceKit's sysroot still needs them, and the library is loaded by name at run time */
enum {
    GAME_PERFORMANCE_SUCCESS = 0,
    GAME_PERFORMANCE_ENGINE_TYPE_OTHERS = 200,
    GAME_PERFORMANCE_GAME_TYPE_RPG = 2,
    GAME_PERFORMANCE_PQL_UHD = 5,
    GAME_PERFORMANCE_SIL_LEVEL1 = 1,
    GAME_PERFORMANCE_SIL_LEVEL5 = 5,
    GAME_PERFORMANCE_CPU_LEVEL_LOW = 1,
    GAME_PERFORMANCE_CPU_LEVEL_HIGH = 3,
    GAME_PERFORMANCE_GPU_LEVEL_LOW = 1,
    GAME_PERFORMANCE_GPU_LEVEL_HIGH = 3,
    GAME_PERFORMANCE_DDR_LEVEL_LOW = 1,
    GAME_PERFORMANCE_DDR_LEVEL_HIGH = 3,
};

#define SNX_PERF_BUNDLE_NAME "org.zhens.app"
#define SNX_PERF_APP_VERSION "1.0.0"
/* GameServiceKit classifies "logic", "load", and "net" categories onto mid-core cpusets (cpus 2..8) on Kirin 9020 /
   Mate XT 2, which trapped VkRec (mid=49) and guest_main (mid=49) off big cores while untagged guest_busy threads
   reached big=20 mid=0 via OpenGTX + self-context QOS_USER_INTERACTIVE. Report only "render|GPU renderer" to
   GameServiceKit, and elevate VkRec, guest_main, GPU frontend, and guest_busy via OpenGTX + post-session QoS. */
#define SNX_PERF_KEY_THREADS_RENDER "render|GPU renderer"

typedef int32_t (*PerfObjFn)(void**); /* the Create and Destroy calls, which take their object's address */
typedef int32_t (*PerfSetStr)(void*, const char*);
typedef int32_t (*PerfSetInt)(void*, int32_t);
typedef int32_t (*PerfSetI64)(void*, int64_t);
typedef int32_t (*PerfSetBool)(void*, bool);
typedef int32_t (*PerfUpdate)(void*);
typedef int32_t (*PerfGetI32)(void*, int32_t*);
typedef int32_t (*PerfQueryThermal)(void*, void**);

typedef struct {
    void* lib;
    int loaded;
    int tried; /* Init is asked once: a refused authentication is not asked again each session */
    int ready;
    int32_t init_rc;
    PerfObjFn create_init, destroy_init;
    PerfSetStr init_set_bundle, init_set_version;
    PerfUpdate init;
    PerfObjFn create_pkg, destroy_pkg;
    PerfSetStr pkg_set_bundle, pkg_set_version;
    PerfSetInt pkg_set_engine, pkg_set_game;
    PerfSetBool pkg_set_vulkan;
    PerfUpdate update_pkg;
    PerfObjFn create_cfg, destroy_cfg;
    PerfSetInt cfg_set_max_pql, cfg_set_cur_pql;
    PerfSetI64 cfg_set_max_fps, cfg_set_cur_fps;
    PerfSetBool cfg_set_shadow, cfg_set_threads, cfg_set_hd;
    PerfUpdate update_cfg;
    PerfObjFn create_scene, destroy_scene;
    PerfSetI64 scene_set_id, scene_set_max_fps, scene_set_cur_fps, scene_set_draws;
    PerfSetInt scene_set_importance, scene_set_cpu, scene_set_gpu, scene_set_ddr;
    PerfSetStr scene_set_threads;
    PerfUpdate update_scene;
    PerfObjFn query_gpu;
    PerfObjFn destroy_gpu;
    PerfGetI32 gpu_get[6];
    PerfObjFn create_thermal_params;
    PerfObjFn destroy_thermal_params;
    PerfSetBool thermal_set_predict;
    PerfSetInt thermal_set_target;
    PerfQueryThermal query_thermal;
    PerfObjFn destroy_thermal;
    PerfGetI32 thermal_get[3];
    void* thermal_params;
    int thermal_predict;
    int thermal_target;
} PerfGame;
static PerfGame g_perf_game;

typedef struct {
    int32_t init_rc, pkg_rc, cfg_rc, scene_rc, key_rc;
} PerfReport;

/* The library is never unloaded: a phone's GameServiceKit keeps a static state of its own, and the second load in a
   process that unloaded it once is what crashes at a game's exit (ZheWiiU's note) */
static void perf_game_load(void) {
    if (g_perf_game.loaded) return;
    g_perf_game.loaded = 1;
    g_perf_game.init_rc = -1;
    void* lib = dlopen("libgame_performance.z.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return; /* no GameServiceKit: the pin and the nice still stand */
    g_perf_game.lib = lib;
    PerfGame* g = &g_perf_game;
    g->create_init = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_CreateInitParameters");
    g->destroy_init = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroyInitParameters");
    g->init_set_bundle = (PerfSetStr)dlsym(lib, "HMS_GamePerformance_InitParameters_SetBundleName");
    g->init_set_version = (PerfSetStr)dlsym(lib, "HMS_GamePerformance_InitParameters_SetAppVersion");
    g->init = (PerfUpdate)dlsym(lib, "HMS_GamePerformance_Init");
    g->create_pkg = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_CreatePackageInfo");
    g->destroy_pkg = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroyPackageInfo");
    g->pkg_set_bundle = (PerfSetStr)dlsym(lib, "HMS_GamePerformance_PackageInfo_SetBundleName");
    g->pkg_set_version = (PerfSetStr)dlsym(lib, "HMS_GamePerformance_PackageInfo_SetAppVersion");
    g->pkg_set_engine = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_PackageInfo_SetEngineType");
    g->pkg_set_game = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_PackageInfo_SetGameType");
    g->pkg_set_vulkan = (PerfSetBool)dlsym(lib, "HMS_GamePerformance_PackageInfo_SetVulkanSupported");
    g->update_pkg = (PerfUpdate)dlsym(lib, "HMS_GamePerformance_UpdatePackageInfo");
    g->create_cfg = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_CreateConfigInfo");
    g->destroy_cfg = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroyConfigInfo");
    g->cfg_set_max_pql = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetMaxPictureQualityLevel");
    g->cfg_set_cur_pql = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetCurrentPictureQualityLevel");
    g->cfg_set_max_fps = (PerfSetI64)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetMaxFrameRate");
    g->cfg_set_cur_fps = (PerfSetI64)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetCurrentFrameRate");
    g->cfg_set_shadow = (PerfSetBool)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetShadowEnabled");
    g->cfg_set_threads = (PerfSetBool)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetMultithreadingEnabled");
    g->cfg_set_hd = (PerfSetBool)dlsym(lib, "HMS_GamePerformance_ConfigInfo_SetHdModeEnabled");
    g->update_cfg = (PerfUpdate)dlsym(lib, "HMS_GamePerformance_UpdateConfigInfo");
    g->create_scene = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_CreateSceneInfo");
    g->destroy_scene = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroySceneInfo");
    g->scene_set_id = (PerfSetI64)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetSceneID");
    g->scene_set_importance = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetImportanceLevel");
    g->scene_set_cpu = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetRecommendedCpuLevel");
    g->scene_set_gpu = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetRecommendedGpuLevel");
    g->scene_set_ddr = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetRecommendedDdrLevel");
    g->scene_set_max_fps = (PerfSetI64)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetMaxFrameRate");
    g->scene_set_cur_fps = (PerfSetI64)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetCurrentFrameRate");
    g->scene_set_draws = (PerfSetI64)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetDrawCallCount");
    g->scene_set_threads = (PerfSetStr)dlsym(lib, "HMS_GamePerformance_SceneInfo_SetKeyThread");
    g->update_scene = (PerfUpdate)dlsym(lib, "HMS_GamePerformance_UpdateSceneInfo");
    g->query_gpu = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_QueryGpuInfo");
    g->destroy_gpu = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroyGpuInfo");
    g->gpu_get[0] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_GpuInfo_GetGpuLoadLevel");
    g->gpu_get[1] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_GpuInfo_GetVertexLoadLevel");
    g->gpu_get[2] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_GpuInfo_GetFragmentLoadLevel");
    g->gpu_get[3] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_GpuInfo_GetTextureLoadLevel");
    g->gpu_get[4] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_GpuInfo_GetBandwidthLoadLevel");
    g->gpu_get[5] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_GpuInfo_GetCurrentFrequency");
    g->create_thermal_params = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_CreateThermalInfoQueryParameters");
    g->destroy_thermal_params = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroyThermalInfoQueryParameters");
    g->thermal_set_predict = (PerfSetBool)dlsym(lib, "HMS_GamePerformance_ThermalInfoQueryParameters_SetNeedsPrediction");
    g->thermal_set_target = (PerfSetInt)dlsym(lib, "HMS_GamePerformance_ThermalInfoQueryParameters_SetTargetThermalLevel");
    g->query_thermal = (PerfQueryThermal)dlsym(lib, "HMS_GamePerformance_QueryThermalInfo");
    g->destroy_thermal = (PerfObjFn)dlsym(lib, "HMS_GamePerformance_DestroyThermalInfo");
    g->thermal_get[0] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_ThermalInfo_GetThermalLevel");
    g->thermal_get[1] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_ThermalInfo_GetThermalMargin");
    g->thermal_get[2] = (PerfGetI32)dlsym(lib, "HMS_GamePerformance_ThermalInfo_GetThermalTrend");
}

static void perf_game_init(void) {
    perf_game_load();
    PerfGame* g = &g_perf_game;
    if (g->tried || !g->lib) return;
    g->tried = 1;
    if (!g->create_init || !g->destroy_init || !g->init_set_bundle || !g->init_set_version || !g->init) {
        g->init_rc = -1;
        return;
    }
    void* params = NULL;
    if (g->create_init(&params) != GAME_PERFORMANCE_SUCCESS || !params) {
        g->init_rc = -1;
        return;
    }
    const int32_t bundle_rc = g->init_set_bundle(params, SNX_PERF_BUNDLE_NAME);
    const int32_t version_rc = g->init_set_version(params, SNX_PERF_APP_VERSION);
    g->init_rc = bundle_rc == GAME_PERFORMANCE_SUCCESS && version_rc == GAME_PERFORMANCE_SUCCESS ? g->init(params) : -1;
    g->destroy_init(&params);
    g->ready = g->init_rc == GAME_PERFORMANCE_SUCCESS;
    if (g->ready && !g->thermal_params && g->create_thermal_params) {
        void* tp = NULL;
        if (g->create_thermal_params(&tp) == GAME_PERFORMANCE_SUCCESS && tp) {
            g->thermal_params = tp;
            g->thermal_target = 2;
            g->thermal_predict = g->thermal_set_predict && g->thermal_set_target &&
                                 g->thermal_set_predict(tp, true) == GAME_PERFORMANCE_SUCCESS &&
                                 g->thermal_set_target(tp, g->thermal_target) == GAME_PERFORMANCE_SUCCESS;
            if (!g->thermal_predict && g->thermal_set_predict) g->thermal_set_predict(tp, false);
        }
    }
}

static void perf_log_hw_state(void) {
    PerfGame* g = &g_perf_game;
    if (!g->ready) return;
    int32_t gpu[6] = {-1, -1, -1, -1, -1, -1};
    int32_t thm[3] = {-1, -9, -999};
    int got_g = 0, got_t = 0;
    const int64_t start_ns = perf_now_ns();
    if (g->query_gpu && g->destroy_gpu) {
        void* gi = NULL;
        if (g->query_gpu(&gi) == GAME_PERFORMANCE_SUCCESS && gi) {
            for (int i = 0; i < 6; i++)
                if (g->gpu_get[i]) g->gpu_get[i](gi, &gpu[i]);
            g->destroy_gpu(&gi);
            got_g = 1;
        }
    }
    const int64_t gpu_done_ns = perf_now_ns();
    if (g->query_thermal && g->destroy_thermal && g->thermal_params) {
        void* ti = NULL;
        int32_t rt = g->query_thermal(g->thermal_params, &ti);
        if (rt != GAME_PERFORMANCE_SUCCESS && g->thermal_predict && g->thermal_set_predict) {
            g->thermal_predict = 0;
            g->thermal_set_predict(g->thermal_params, false);
            rt = g->query_thermal(g->thermal_params, &ti);
        }
        if (rt == GAME_PERFORMANCE_SUCCESS && ti) {
            for (int i = 0; i < 3; i++)
                if (g->thermal_get[i]) g->thermal_get[i](ti, &thm[i]);
            g->destroy_thermal(&ti);
            got_t = 1;
            atomic_store_explicit(&g_perf_thermal_level, thm[0], memory_order_relaxed);
            atomic_store_explicit(&g_perf_thermal_trend, thm[2], memory_order_relaxed);
            if (g->thermal_predict && thm[0] >= 1 && thm[0] < 6 && thm[0] + 1 != g->thermal_target &&
                g->thermal_set_target && g->thermal_set_target(g->thermal_params, thm[0] + 1) == GAME_PERFORMANCE_SUCCESS) {
                g->thermal_target = thm[0] + 1;
            }
        }
    }
    if (got_g || got_t) {
        LOG("ohos-perf: hw temp_lvl=%d margin=%ds trend=%d | gpu=%dkHz load=%d (vtx=%d frag=%d tex=%d bw=%d) "
            "gpu_query_ms=%.2f thermal_query_ms=%.2f\n",
            (int)thm[0], (int)thm[1], (int)thm[2], (int)gpu[5], (int)gpu[0], (int)gpu[1], (int)gpu[2], (int)gpu[3],
            (int)gpu[4], (double)(gpu_done_ns - start_ns) / 1e6, (double)(perf_now_ns() - gpu_done_ns) / 1e6);
    }
}

/* the scene: id 7 with the top importance, the clocks and the draw calls of a game running, and the threads to clock
   for. Idle is id 4 at the lowest importance and the lowest levels, so the phone can let the clocks fall */
static int32_t perf_game_scene(int active, int32_t* out_key_rc) {
    PerfGame* g = &g_perf_game;
    int32_t key_rc = -1;
    if (!g->create_scene || !g->destroy_scene || !g->update_scene) return -1;
    void* scene = NULL;
    if (g->create_scene(&scene) != GAME_PERFORMANCE_SUCCESS || !scene) return -1;
    if (g->scene_set_id) g->scene_set_id(scene, active ? 7 : 4);
    if (g->scene_set_importance)
        g->scene_set_importance(scene, active ? GAME_PERFORMANCE_SIL_LEVEL5 : GAME_PERFORMANCE_SIL_LEVEL1);
    if (g->scene_set_cpu)
        g->scene_set_cpu(scene, active ? GAME_PERFORMANCE_CPU_LEVEL_HIGH : GAME_PERFORMANCE_CPU_LEVEL_LOW);
    if (g->scene_set_gpu)
        g->scene_set_gpu(scene, active ? GAME_PERFORMANCE_GPU_LEVEL_HIGH : GAME_PERFORMANCE_GPU_LEVEL_LOW);
    if (g->scene_set_ddr)
        g->scene_set_ddr(scene, active ? GAME_PERFORMANCE_DDR_LEVEL_HIGH : GAME_PERFORMANCE_DDR_LEVEL_LOW);
    if (active) {
        const int light = atomic_load_explicit(&g_perf_light_load, memory_order_relaxed);
        int64_t cur_fps = atomic_load_explicit(&g_perf_cur_fps, memory_order_relaxed);
        int64_t cur_draws = atomic_load_explicit(&g_perf_cur_draws, memory_order_relaxed);
        if (cur_fps < 5) cur_fps = 5;
        if (cur_fps > 60) cur_fps = 60;
        if (cur_draws < 64) cur_draws = 64;
        if (cur_draws > 20000) cur_draws = 20000;
        if (light) cur_fps = 60;
        if (g->scene_set_max_fps) g->scene_set_max_fps(scene, 60);
        if (g->scene_set_cur_fps) g->scene_set_cur_fps(scene, cur_fps);
        if (g->scene_set_draws) g->scene_set_draws(scene, cur_draws);
        if (g->scene_set_threads) {
            key_rc = g->scene_set_threads(scene, SNX_PERF_KEY_THREADS_RENDER);
        }
    }
    const int32_t rc = g->update_scene(scene);
    g->destroy_scene(&scene);
    if (out_key_rc) *out_key_rc = key_rc;
    return rc;
}

/* the package and the config say what the game is and what it can be asked for: once, as the session opens */
static int32_t perf_game_package(void) {
    PerfGame* g = &g_perf_game;
    if (!g->create_pkg || !g->destroy_pkg || !g->update_pkg) return -1;
    void* pkg = NULL;
    if (g->create_pkg(&pkg) != GAME_PERFORMANCE_SUCCESS || !pkg) return -1;
    if (g->pkg_set_bundle) g->pkg_set_bundle(pkg, SNX_PERF_BUNDLE_NAME);
    if (g->pkg_set_version) g->pkg_set_version(pkg, SNX_PERF_APP_VERSION);
    if (g->pkg_set_engine) g->pkg_set_engine(pkg, GAME_PERFORMANCE_ENGINE_TYPE_OTHERS);
    if (g->pkg_set_game) g->pkg_set_game(pkg, GAME_PERFORMANCE_GAME_TYPE_RPG);
    if (g->pkg_set_vulkan) g->pkg_set_vulkan(pkg, true);
    const int32_t rc = g->update_pkg(pkg);
    g->destroy_pkg(&pkg);
    return rc;
}

static int32_t perf_game_config(void) {
    PerfGame* g = &g_perf_game;
    if (!g->create_cfg || !g->destroy_cfg || !g->update_cfg) return -1;
    void* cfg = NULL;
    if (g->create_cfg(&cfg) != GAME_PERFORMANCE_SUCCESS || !cfg) return -1;
    if (g->cfg_set_max_pql) g->cfg_set_max_pql(cfg, GAME_PERFORMANCE_PQL_UHD);
    if (g->cfg_set_cur_pql) g->cfg_set_cur_pql(cfg, GAME_PERFORMANCE_PQL_UHD);
    int64_t cur_fps = atomic_load_explicit(&g_perf_cur_fps, memory_order_relaxed);
    if (cur_fps < 5) cur_fps = 5;
    if (cur_fps > 60) cur_fps = 60;
    if (g->cfg_set_max_fps) g->cfg_set_max_fps(cfg, 60);
    if (g->cfg_set_cur_fps) g->cfg_set_cur_fps(cfg, cur_fps);
    if (g->cfg_set_shadow) g->cfg_set_shadow(cfg, true);
    if (g->cfg_set_threads) g->cfg_set_threads(cfg, true);
    if (g->cfg_set_hd) g->cfg_set_hd(cfg, true);
    const int32_t rc = g->update_cfg(cfg);
    g->destroy_cfg(&cfg);
    return rc;
}

static PerfReport perf_game_report(int active) {
    PerfReport r;
    memset(&r, 0, sizeof r);
    r.init_rc = g_perf_game.init_rc;
    r.pkg_rc = r.cfg_rc = r.scene_rc = r.key_rc = -1;
    if (!g_perf_game.ready) return r;
    if (active) {
        r.pkg_rc = perf_game_package();
        r.cfg_rc = perf_game_config();
    }
    r.scene_rc = perf_game_scene(active, &r.key_rc);
    return r;
}

/* ---- OpenGTX (libopengtx.so, API 12): HEAVY_LOAD scene & key-thread boost for Maleoon GPU clocks ----
   Struct layouts mirror hms/native/sysroot/usr/include/graphics_game_sdk/opengtx_base.h on aarch64.
   Library handle and context stay resident for the process lifetime (never dlclose closed-source vendor libs). */
typedef struct {
    int32_t height, width;
} SnxGtxRes;

typedef struct {
    int mode;
    int32_t targetFPS;
    char* packageName;
    char* appVersion;
    int engineType;
    char* engineVersion;
    int gameType;
    int pictureQualityMaxLevel;
    SnxGtxRes resolutionMaxValue;
    int32_t gameMainThreadId;
    int32_t gameRenderThreadId;
    int32_t gameKeyThreadIds[5];
    bool vulkanSupport;
} SnxGtxConfig;

typedef struct {
    int sceneID;
    char* description;
    int32_t recommendFPS;
    int32_t minFPS;
    int32_t maxFPS;
    SnxGtxRes resolutionCurValue;
} SnxGtxScene;

_Static_assert(sizeof(SnxGtxConfig) == 88 && sizeof(SnxGtxScene) == 40, "OpenGTX struct size");
_Static_assert(offsetof(SnxGtxConfig, engineType) == 24 && offsetof(SnxGtxConfig, engineVersion) == 32 &&
                   offsetof(SnxGtxConfig, resolutionMaxValue) == 48 &&
                   offsetof(SnxGtxConfig, gameMainThreadId) == 56 &&
                   offsetof(SnxGtxConfig, gameKeyThreadIds) == 64 && offsetof(SnxGtxConfig, vulkanSupport) == 84 &&
                   offsetof(SnxGtxScene, description) == 8 && offsetof(SnxGtxScene, recommendFPS) == 16 &&
                   offsetof(SnxGtxScene, resolutionCurValue) == 28,
               "OpenGTX field offsets");

typedef void* (*GtxCreateFn)(void (*)(int));
typedef int (*GtxConfigFn)(void*, const SnxGtxConfig*);
typedef int (*GtxCtxFn)(void*);
typedef int (*GtxSceneFn)(void*, const SnxGtxScene*);

typedef struct {
    void* lib;
    int loaded;
    void* ctx;
    int active;
    int session_tried;
    GtxCreateFn create;
    GtxConfigFn set_config;
    GtxCtxFn activate;
    GtxCtxFn deactivate;
    GtxSceneFn dispatch_scene;
} PerfOpenGtx;

static PerfOpenGtx g_opengtx;
static _Atomic int g_opengtx_enabled = 1;

static void perf_opengtx_temp_cb(int level) {
    LOG("ohos-perf: opengtx thermal callback level=%d\n", level);
}

static int32_t perf_find_tid_by_comm(const char* name) {
    DIR* d = opendir("/proc/self/task");
    if (!d) return 0;
    int32_t found = 0;
    struct dirent* de;
    char path[64], comm[32];
    while ((de = readdir(d))) {
        int tid = atoi(de->d_name);
        if (tid <= 0) continue;
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        if (fgets(comm, sizeof comm, f)) {
            comm[strcspn(comm, "\n")] = '\0';
            if (strcmp(comm, name) == 0) found = tid;
        }
        fclose(f);
        if (found) break;
    }
    closedir(d);
    return found;
}

static void perf_opengtx_load(void) {
    if (g_opengtx.loaded) return;
    g_opengtx.loaded = 1;
    void* lib = dlopen("libopengtx.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        LOG("ohos-perf: opengtx libopengtx.so unavailable (%s)\n", dlerror() ? dlerror() : "none");
        return;
    }
    g_opengtx.lib = lib;
    g_opengtx.create = (GtxCreateFn)dlsym(lib, "HMS_OpenGTX_CreateContext");
    g_opengtx.set_config = (GtxConfigFn)dlsym(lib, "HMS_OpenGTX_SetConfiguration");
    g_opengtx.activate = (GtxCtxFn)dlsym(lib, "HMS_OpenGTX_Activate");
    g_opengtx.deactivate = (GtxCtxFn)dlsym(lib, "HMS_OpenGTX_Deactivate");
    g_opengtx.dispatch_scene = (GtxSceneFn)dlsym(lib, "HMS_OpenGTX_DispatchGameSceneInfo");
    if (g_opengtx.create && g_opengtx.set_config && g_opengtx.activate && g_opengtx.dispatch_scene) {
        g_opengtx.ctx = g_opengtx.create(perf_opengtx_temp_cb);
        if (!g_opengtx.ctx) LOG("ohos-perf: opengtx CreateContext returned NULL\n");
    } else {
        LOG("ohos-perf: opengtx missing required symbols\n");
    }
}

static int perf_opengtx_dispatch_scene(int heavy) {
    if (!g_opengtx.ctx || !g_opengtx.active || !g_opengtx.dispatch_scene) return -1;
    SnxGtxScene s;
    memset(&s, 0, sizeof s);
    s.sceneID = heavy ? 7 : 1; /* 7 = HEAVY_LOAD (gaming), 1 = startup/light */
    s.description = heavy ? (char*)"open world" : (char*)"light scene";
    s.recommendFPS = 60;
    s.minFPS = heavy ? 30 : 0;
    s.maxFPS = 60;
    s.resolutionCurValue = (SnxGtxRes){1080, 1920};
    return g_opengtx.dispatch_scene(g_opengtx.ctx, &s);
}

static void perf_opengtx_apply_config(int32_t main_tid, int32_t render_tid, const int32_t key_tids[5],
                                      int is_refresh) {
    if (!atomic_load_explicit(&g_opengtx_enabled, memory_order_relaxed)) {
        if (!is_refresh) LOG("ohos-perf: opengtx disabled by setting (ohos_opengtx=0)\n");
        return;
    }
    perf_opengtx_load();
    if (!g_opengtx.ctx) return;

    int32_t keys[5] = {0, 0, 0, 0, 0};
    int nk = 0;
    for (int i = 0; i < 5 && nk < 5; ++i)
        if (key_tids[i] > 0) keys[nk++] = key_tids[i];
    if (nk < 5) {
        int32_t gws = perf_find_tid_by_comm("gpu-work-server");
        if (gws > 0) keys[nk++] = gws;
    }

    SnxGtxConfig c;
    memset(&c, 0, sizeof c);
    c.mode = 0x0001;
    c.targetFPS = 60;
    c.packageName = (char*)SNX_PERF_BUNDLE_NAME;
    c.appVersion = (char*)SNX_PERF_APP_VERSION;
    c.engineType = 100; /* OTHERS_ENGINE */
    c.engineVersion = (char*)"1.0.0";
    c.gameType = 2; /* RPG */
    c.pictureQualityMaxLevel = 3; /* FHD */
    c.resolutionMaxValue = (SnxGtxRes){1080, 1920};
    c.gameMainThreadId = main_tid > 0 ? main_tid : render_tid;
    c.gameRenderThreadId = render_tid;
    for (int i = 0; i < 5; ++i) c.gameKeyThreadIds[i] = keys[i];
    c.vulkanSupport = true;

    const int rc = g_opengtx.set_config(g_opengtx.ctx, &c);
    int ra = 0;
    if (!g_opengtx.active) {
        ra = g_opengtx.activate(g_opengtx.ctx);
        g_opengtx.active = (ra == 0);
    }
    const int heavy = !atomic_load_explicit(&g_perf_light_load, memory_order_relaxed);
    const int rs = g_opengtx.active ? perf_opengtx_dispatch_scene(heavy) : -1;
    LOG("ohos-perf: opengtx %s cfg=%d act=%d scene=%d(id=%d) main=%d render=%d keys=[%d,%d,%d,%d,%d]\n",
        is_refresh ? "refresh" : "start", rc, ra, rs, heavy ? 7 : 1,
        (int)c.gameMainThreadId, (int)c.gameRenderThreadId,
        (int)keys[0], (int)keys[1], (int)keys[2], (int)keys[3], (int)keys[4]);
}

static void perf_opengtx_stop_session(void) {
    if (g_opengtx.ctx && g_opengtx.active && g_opengtx.deactivate) {
        const int rd = g_opengtx.deactivate(g_opengtx.ctx);
        LOG("ohos-perf: opengtx deactivate=%d\n", rd);
    }
    g_opengtx.active = 0;
}

void snx_ohos_perf_set_opengtx(int enabled) {
    atomic_store_explicit(&g_opengtx_enabled, enabled ? 1 : 0, memory_order_relaxed);
}

typedef struct {
    int tid;
    unsigned long long ticks;
} GuestTickHist;

static int perf_read_tid_ticks(int tid, unsigned long long* out_ticks) {
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    const size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = 0;
    const char* rp = strrchr(buf, ')');
    if (!rp || !rp[1]) return 0;
    const char* p = rp + 2;
    for (int i = 0; i < 11; ++i) {
        while (*p == ' ') ++p;
        if (!*p) return 0;
        while (*p && *p != ' ') ++p;
    }
    unsigned long long utime = 0, stime = 0;
    if (sscanf(p, "%llu %llu", &utime, &stime) != 2) return 0;
    *out_ticks = utime + stime;
    return 1;
}

/* Updates dynamic Top-3 guest slots under g_perf_lock; returns 1 when the active Top-3 guest TID set changed. */
static int perf_apply_busy_guest_tids_locked(const int* tids, int count, int64_t now) {
    int wanted[PERF_GUEST_HOT_SLOTS] = {0};
    int nwanted = 0;
    const int limit = count < PERF_GUEST_HOT_SLOTS ? count : PERF_GUEST_HOT_SLOTS;
    for (int i = 0; i < limit; ++i) {
        const int tid = tids[i];
        if (tid <= 0) continue;
        int skip = 0;
        for (int j = 0; j < nwanted && !skip; ++j)
            if (wanted[j] == tid) skip = 1;
        for (int s = 0; s < PERF_MAX_SLOTS && !skip; ++s)
            if (g_perf_slots[s].active && !g_perf_slots[s].dynamic_guest && g_perf_slots[s].tid == tid) skip = 1;
        if (!skip) wanted[nwanted++] = tid;
    }
    int changed = 0;
    for (int s = 0; s < PERF_MAX_SLOTS; ++s) {
        PerfSlot* slot = &g_perf_slots[s];
        if (!slot->active || !slot->dynamic_guest) continue;
        int keep = 0;
        for (int j = 0; j < nwanted && !keep; ++j)
            if (wanted[j] == slot->tid) keep = 1;
        if (!keep) {
            memset(slot, 0, sizeof *slot);
            changed = 1;
        }
    }
    for (int j = 0; j < nwanted; ++j) {
        int have = 0;
        for (int s = 0; s < PERF_MAX_SLOTS && !have; ++s)
            if (g_perf_slots[s].active && g_perf_slots[s].dynamic_guest && g_perf_slots[s].tid == wanted[j]) have = 1;
        if (have) continue;
        int slot = -1;
        for (int s = 0; s < PERF_MAX_SLOTS; ++s)
            if (!g_perf_slots[s].active) {
                slot = s;
                break;
            }
        if (slot < 0) break;
        PerfSlot* s = &g_perf_slots[slot];
        memset(s, 0, sizeof *s);
        s->tid = wanted[j];
        s->role = SNX_OHOS_THREAD_GUEST_MAIN;
        s->dynamic_guest = 1;
        s->target_mask = snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GUEST_MAIN, &g_perf_topo);
        s->last_cpu = -1;
        s->active = 1;
        if (s->target_mask) perf_pin_slot(s, wanted[j], now);
        perf_boost_slot(s, wanted[j]);
        char target[96], actual[96];
        perf_mask_text(s->target_mask, target, sizeof target);
        perf_mask_text(s->effective_mask, actual, sizeof actual);
        LOG("ohos-perf: busy_guest tid=%d target=%s actual=%s expanded=%d shrunk=%d disjoint=%d err=%d uclamp=%u\n",
            wanted[j], target, actual, s->kernel_expanded, s->kernel_shrunk, s->kernel_disjoint, s->affinity_errno,
            s->uclamp_target);
        changed = 1;
    }
    if (changed) {
        for (int j = 0; j < PERF_GUEST_HOT_SLOTS; ++j)
            atomic_store_explicit(&g_perf_hot_guest_tids[j], j < nwanted ? wanted[j] : 0, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_hot_guest_gen, 1u, memory_order_release);
    }
    return changed;
}

static void perf_collect_report_tids_locked(int32_t* out_main, int32_t* out_render, int32_t out_keys[5]) {
    int32_t main_tid = 0, render_tid = 0, rec_tid = 0, fe_tid = 0, dyn[PERF_GUEST_HOT_SLOTS] = {0};
    int ndyn = 0;
    for (int i = 0; i < PERF_MAX_SLOTS; ++i) {
        const PerfSlot* s = &g_perf_slots[i];
        if (!s->active || s->tid <= 0) continue;
        if (s->role == SNX_OHOS_THREAD_GPU_RENDERER && !render_tid)
            render_tid = s->tid;
        else if (s->role == SNX_OHOS_THREAD_VK_RECORDER && !rec_tid)
            rec_tid = s->tid;
        else if (s->role == SNX_OHOS_THREAD_GPU_FRONTEND && !fe_tid)
            fe_tid = s->tid;
        else if (s->role == SNX_OHOS_THREAD_GUEST_MAIN && !s->dynamic_guest && !main_tid)
            main_tid = s->tid;
        else if (s->dynamic_guest && ndyn < PERF_GUEST_HOT_SLOTS)
            dyn[ndyn++] = s->tid;
    }
    memset(out_keys, 0, 5 * sizeof(int32_t));
    int nk = 0;
    if (rec_tid > 0) out_keys[nk++] = rec_tid;
    if (fe_tid > 0 && nk < 5) out_keys[nk++] = fe_tid;
    for (int j = 0; j < ndyn && nk < 5; ++j) out_keys[nk++] = dyn[j];
    *out_main = main_tid;
    *out_render = render_tid;
}

/* Samples active guest threads via kernel_thread_host_tid and returns up to Top-3 busiest guest host TIDs. */
static int perf_scan_top_guest_hotspots(GuestTickHist hist[PERF_KTHREAD_MAX], int fixed_tids[PERF_MAX_SLOTS],
                                        int nfixed, int top_out[PERF_GUEST_HOT_SLOTS]) {
    for (int k = 0; k < PERF_GUEST_HOT_SLOTS; ++k) top_out[k] = 0;
    unsigned long long top_delta[PERF_GUEST_HOT_SLOTS] = {0};
    GuestTickHist next_hist[PERF_KTHREAD_MAX];
    memset(next_hist, 0, sizeof next_hist);
    for (uint32_t ix = 1; ix <= PERF_KTHREAD_MAX; ++ix) {
        const int tid = kernel_thread_host_tid(ix);
        if (tid <= 0) continue;
        unsigned long long ticks = 0;
        if (!perf_read_tid_ticks(tid, &ticks)) continue;
        next_hist[ix - 1].tid = tid;
        next_hist[ix - 1].ticks = ticks;
        int is_fixed = 0;
        for (int f = 0; f < nfixed; ++f)
            if (fixed_tids[f] == tid) { is_fixed = 1; break; }
        if (is_fixed) continue;
        unsigned long long delta = 0;
        if (hist[ix - 1].tid == tid) {
            delta = ticks >= hist[ix - 1].ticks ? (ticks - hist[ix - 1].ticks) : 0;
        } else {
            delta = ticks;
        }
        if (!delta) continue;
        int dup = 0;
        for (int k = 0; k < PERF_GUEST_HOT_SLOTS; ++k)
            if (top_out[k] == tid) dup = 1;
        if (dup) continue;
        for (int k = 0; k < PERF_GUEST_HOT_SLOTS; ++k) {
            if (delta > top_delta[k]) {
                for (int m = PERF_GUEST_HOT_SLOTS - 1; m > k; --m) {
                    top_delta[m] = top_delta[m - 1];
                    top_out[m] = top_out[m - 1];
                }
                top_delta[k] = delta;
                top_out[k] = tid;
                break;
            }
        }
    }
    memcpy(hist, next_hist, sizeof next_hist);
    int n = 0;
    for (int k = 0; k < PERF_GUEST_HOT_SLOTS; ++k)
        if (top_out[k] > 0) ++n;
    return n;
}

/* One clock snapshot per distinct last CPU, outside the slot lock. scaling_cur_freq can be a governor request. */
static void perf_log_residency(const PerfSlot* slots) {
    char clocks[PERF_MAX_CPU][48] = {{0}};
    for (int i = 0; i < PERF_MAX_SLOTS; ++i) {
        const PerfSlot* s = &slots[i];
        if (!s->active) continue;
        const int cpu = s->last_cpu;
        const char* clock_text = "unknown";
        if (cpu >= 0) {
            if (!clocks[cpu][0]) {
                char path[80];
                const char* source = "cpuinfo_cur_freq";
                snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/%s", cpu, source);
                unsigned khz = perf_read_uint(path);
                if (!khz) {
                    source = "scaling_cur_freq";
                    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/%s", cpu, source);
                    khz = perf_read_uint(path);
                }
                if (khz)
                    snprintf(clocks[cpu], sizeof clocks[cpu], "%u freq_src=%s", khz, source);
                else
                    strcpy(clocks[cpu], "unknown");
            }
            clock_text = clocks[cpu];
        }
        errno = 0;
        const int cur_nice = getpriority(PRIO_PROCESS, (id_t)s->tid);
        LOG("ohos-perf: residency %s tid=%d last_cpu=%d prime=%u big=%u mid=%u little=%u nice=%d uclamp=%u "
            "freq_khz=%s\n", s->dynamic_guest ? "guest_busy" : perf_role_name(s->role), s->tid, cpu, s->samp_prime,
            s->samp_big, s->samp_mid, s->samp_little, errno ? 99 : cur_nice, s->uclamp_target, clock_text);
    }
}

/* ---- the keeper: the pin, the nice, Top-2 hotspot refresh, 10 s keepalive and residency, on one thread ---- */
static void* perf_keeper(void* arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "OHOSPerfKeep");
    const int64_t session_start_ns = perf_now_ns();
    int64_t last_hotspot_ns = session_start_ns;
    int64_t last_scene_ns = session_start_ns;
    int64_t last_residency_ns = session_start_ns;
    int opengtx_started = 0;
    int32_t reported_main = 0, reported_render = 0, reported_keys[5] = {0, 0, 0, 0, 0};
    int reported_heavy = -1;
    GuestTickHist guest_hist[PERF_KTHREAD_MAX];
    memset(guest_hist, 0, sizeof guest_hist);
    pthread_mutex_lock(&g_perf_lock);
    while (g_perf_session_active) {
        struct timespec due;
        clock_gettime(CLOCK_MONOTONIC, &due);
        due.tv_sec += (time_t)(PERF_PIN_CHECK_NS / 1000000000LL);
        due.tv_nsec += (long)(PERF_PIN_CHECK_NS % 1000000000LL);
        if (due.tv_nsec >= 1000000000L) {
            due.tv_sec += 1;
            due.tv_nsec -= 1000000000L;
        }
        (void)pthread_cond_timedwait(&g_perf_wake, &g_perf_lock, &due);
        if (!g_perf_session_active) break;
        const int64_t now = perf_now_ns();
        for (int i = 0; i < PERF_MAX_SLOTS; ++i) {
            PerfSlot* s = &g_perf_slots[i];
            if (!s->active) continue;
            perf_pin_slot(s, s->tid, now);
            perf_boost_slot(s, s->tid);
            const int cpu = perf_read_last_cpu(s->tid);
            s->last_cpu = -1;
            if (cpu >= 0 && cpu < g_perf_ncpu) {
                s->last_cpu = cpu;
                const uint64_t bit = 1ull << cpu;
                if (g_perf_topo.prime_mask & bit)
                    s->samp_prime++;
                else if ((g_perf_topo.big_cluster_mask & ~g_perf_topo.prime_mask) & bit)
                    s->samp_big++;
                else if ((g_perf_topo.non_little_mask & ~g_perf_topo.big_cluster_mask) & bit)
                    s->samp_mid++;
                else
                    s->samp_little++;
            }
        }
        if (now - last_residency_ns >= PERF_RESIDENCY_LOG_NS) {
            last_residency_ns = now;
            PerfSlot slots[PERF_MAX_SLOTS];
            memcpy(slots, g_perf_slots, sizeof slots);
            for (int i = 0; i < PERF_MAX_SLOTS; ++i) {
                PerfSlot* s = &g_perf_slots[i];
                s->samp_prime = s->samp_big = s->samp_mid = s->samp_little = 0;
            }
            pthread_mutex_unlock(&g_perf_lock);
            perf_log_residency(slots);
            pthread_mutex_lock(&g_perf_lock);
            if (!g_perf_session_active) break;
        }
        /* Periodically scan active guest hotspot threads (Top-2 TIDs) so dynamic worker shifts refresh even at log=0. */
        if (now - last_hotspot_ns >= PERF_HOTSPOT_SCAN_NS) {
            last_hotspot_ns = now;
            int fixed_tids[PERF_MAX_SLOTS];
            int nfixed = 0;
            for (int i = 0; i < PERF_MAX_SLOTS; ++i)
                if (g_perf_slots[i].active && !g_perf_slots[i].dynamic_guest && g_perf_slots[i].tid > 0)
                    fixed_tids[nfixed++] = g_perf_slots[i].tid;
            pthread_mutex_unlock(&g_perf_lock);
            int top_guest[PERF_GUEST_HOT_SLOTS] = {0};
            const int ntop = perf_scan_top_guest_hotspots(guest_hist, fixed_tids, nfixed, top_guest);
            pthread_mutex_lock(&g_perf_lock);
            if (!g_perf_session_active) break;
            if (ntop > 0) (void)perf_apply_busy_guest_tids_locked(top_guest, ntop, now);
        }
        /* Start or dynamically refresh OpenGTX & GameServiceKit whenever Top-2 guest / key TIDs or load tier change. */
        {
            int32_t main_tid = 0, render_tid = 0, key_tids[5] = {0, 0, 0, 0, 0};
            perf_collect_report_tids_locked(&main_tid, &render_tid, key_tids);
            const int heavy = !atomic_load_explicit(&g_perf_light_load, memory_order_relaxed);
            const int ready_to_start =
                (main_tid > 0 && render_tid > 0) || (now - session_start_ns >= 3 * 1000 * 1000 * 1000LL);
            const int tids_changed =
                main_tid != reported_main || render_tid != reported_render ||
                memcmp(key_tids, reported_keys, sizeof key_tids) != 0;
            const int tier_changed = (reported_heavy != heavy);
            if ((!opengtx_started && ready_to_start) || (opengtx_started && (tids_changed || tier_changed))) {
                const int is_refresh = opengtx_started;
                opengtx_started = 1;
                reported_main = main_tid;
                reported_render = render_tid;
                memcpy(reported_keys, key_tids, sizeof reported_keys);
                reported_heavy = heavy;
                last_scene_ns = now;
                pthread_mutex_unlock(&g_perf_lock);
                if (!is_refresh || tids_changed)
                    perf_opengtx_apply_config(main_tid, render_tid, key_tids, is_refresh);
                else if (g_opengtx.active)
                    (void)perf_opengtx_dispatch_scene(heavy);
                if (is_refresh && g_perf_game.ready)
                    (void)perf_game_scene(1, NULL);
                /* Bump QoS epoch and trigger immediate affinity/uclamp reprobe now that OpenGTX/GameServiceKit
                   updated thread cgroups, so VkRec, guest_main, frontend, and renderer re-apply QOS_USER_INTERACTIVE. */
                atomic_fetch_add_explicit(&g_perf_qos_epoch, 1u, memory_order_release);
                pthread_mutex_lock(&g_perf_lock);
                if (!g_perf_session_active) break;
                for (int i = 0; i < PERF_MAX_SLOTS; ++i) {
                    if (!g_perf_slots[i].active) continue;
                    g_perf_slots[i].force_reprobe = 1;
                    if (!g_perf_slots[i].uclamp_applied) g_perf_slots[i].uclamp_stopped = 0;
                }
            }
        }
        /* Refresh GameServiceKit every 2 s while FPS is under 50 in heavy load (so governor sees real FPS deficit
           instead of letting Maleoon idle at 335 MHz), and every 10 s as standard keepalive otherwise. */
        {
            const int heavy = !atomic_load_explicit(&g_perf_light_load, memory_order_relaxed);
            const int64_t cur_fps = atomic_load_explicit(&g_perf_cur_fps, memory_order_relaxed);
            const int64_t refresh_ns = (heavy && cur_fps < 50) ? PERF_DEFICIT_REFRESH_NS : PERF_SCENE_REFRESH_NS;
            if (now - last_scene_ns >= refresh_ns) {
                last_scene_ns = now;
                if (g_perf_game.ready || g_opengtx.active) {
                    pthread_mutex_unlock(&g_perf_lock);
                    if (g_perf_game.ready) (void)perf_game_scene(1, NULL);
                    if (g_opengtx.active) (void)perf_opengtx_dispatch_scene(heavy);
                    pthread_mutex_lock(&g_perf_lock);
                }
            }
        }
        if (g_perf_session_active && atomic_exchange_explicit(&g_perf_hw_pending, false, memory_order_relaxed)) {
            pthread_mutex_unlock(&g_perf_lock);
            perf_log_hw_state();
            pthread_mutex_lock(&g_perf_lock);
        }
    }
    pthread_mutex_unlock(&g_perf_lock);
    return NULL;
}

int snx_ohos_perf_register_thread(SnxOhosThreadRole role) {
    if (role == SNX_OHOS_THREAD_NONE) return -1;
    pthread_once(&g_perf_once, perf_init_once);
    const int tid = (int)syscall(SYS_gettid);
    if (tid <= 0) return -1;

    pthread_mutex_lock(&g_perf_lock);
    int slot = -1;
    for (int i = 0; i < PERF_MAX_SLOTS; ++i) {
        if (g_perf_slots[i].active) continue;
        slot = i;
        break;
    }
    if (slot < 0) { /* 16 is every thread a present runs on and then some: past it, the pin is the slot's owner's */
        pthread_mutex_unlock(&g_perf_lock);
        return -1;
    }
    PerfSlot* s = &g_perf_slots[slot];
    memset(s, 0, sizeof *s);
    s->tid = tid;
    s->role = role;
    s->target_mask = snx_ohos_resolve_target_mask(role, &g_perf_topo);
    s->last_cpu = -1;
    s->active = 1;
    /* Apply QoS in the calling thread's own context BEFORE sched_setaffinity so the kernel upgrades the calling
       thread's cgroup cpuset to admit big_cluster_mask (10..15) before the pin is evaluated. */
    t_perf_self_role = role;
    t_perf_self_qos_light = -1;
    t_perf_self_qos_epoch = 0;
    const int qos = perf_sync_self_qos(role);
    if (s->target_mask) perf_pin_slot(s, tid, perf_now_ns());
    perf_boost_slot(s, tid);

    /* once per thread, at its start: the topology and what came of the pin, never every tick */
    char target[96], actual[96];
    perf_mask_text(s->target_mask, target, sizeof target);
    perf_mask_text(s->effective_mask, actual, sizeof actual);
    LOG("ohos-perf: %s tid=%d target=%s actual=%s expanded=%d shrunk=%d disjoint=%d err=%d uclamp=%u qos=%d\n",
        perf_role_name(role), tid, target, actual, s->kernel_expanded, s->kernel_shrunk, s->kernel_disjoint,
        s->affinity_errno, s->uclamp_target, qos);
    pthread_mutex_unlock(&g_perf_lock);
    return slot;
}

void snx_ohos_perf_unregister_thread(int slot) {
    if (slot < 0 || slot >= PERF_MAX_SLOTS) return;
    pthread_mutex_lock(&g_perf_lock);
    memset(&g_perf_slots[slot], 0, sizeof g_perf_slots[slot]);
    pthread_mutex_unlock(&g_perf_lock);
}

/* The stats window names the game's busiest threads by their host tid, and they take the big cluster like the threads
   registered at their start do: two slots at most, re-chosen each window. A tid a fixed slot already holds is skipped;
   a dynamic slot the new list still names keeps its history, and one it drops is freed. Called from the thread that
   reads the window, before the keeper's next tick */
void snx_ohos_perf_update_busy_guest_tids(const int* tids, int count) {
    if (!tids) count = 0;
    pthread_once(&g_perf_once, perf_init_once);
    pthread_mutex_lock(&g_perf_lock);
    /* Once perf_keeper is running, its /proc/self/task host-tick Top-2 scanner owns dynamic guest slot selection;
       ignoring partial 600-frame guest_stats updates once dynamic slots are seeded eliminates redundant OpenGTX
       SetConfiguration IPC ping-pong (~0.6 s apart). */
    int any_seeded = 0;
    for (int i = 0; i < PERF_MAX_SLOTS; ++i)
        if (g_perf_slots[i].active && g_perf_slots[i].dynamic_guest) {
            any_seeded = 1;
            break;
        }
    if (!(g_perf_keeper_started && g_perf_session_active && any_seeded)) {
        const int changed = perf_apply_busy_guest_tids_locked(tids, count, perf_now_ns());
        if (changed && g_perf_session_active) pthread_cond_broadcast(&g_perf_wake);
    }
    pthread_mutex_unlock(&g_perf_lock);
}

void snx_ohos_perf_session_start(void) {
    pthread_once(&g_perf_once, perf_init_once);
    perf_game_init();
    const PerfReport report = perf_game_report(1);

    char prime[96], big[96], non_little[96];
    perf_mask_text(g_perf_topo.prime_mask, prime, sizeof prime);
    perf_mask_text(g_perf_topo.big_cluster_mask, big, sizeof big);
    perf_mask_text(g_perf_topo.non_little_mask, non_little, sizeof non_little);
    LOG("ohos-perf: ncpu=%d cap_source=%s prime=%s big_cluster=%s non_little=%s\n", g_perf_ncpu, g_perf_cap_source,
        prime, big, non_little);

    /* the host thread snapshot starts here, so the first stats window's top 10 is the game's own time */
    host_threads_take_baseline();

    pthread_mutex_lock(&g_perf_lock);
    atomic_store_explicit(&g_perf_hw_pending, false, memory_order_relaxed);
    g_perf_session_active = 1;
    atomic_store_explicit(&g_perf_light_load, 0, memory_order_release);
    atomic_fetch_add_explicit(&g_perf_qos_epoch, 1u, memory_order_release);
    g_perf_light_streak = 0;
    /* a thread registered before GameServiceKit was ready (the recorder, at the present's start) is re-probed at once,
       now that the phone's scheduler state has settled, so it moves to the big cluster without waiting 60 s */
    for (int i = 0; i < PERF_MAX_SLOTS; ++i)
        if (g_perf_slots[i].active) {
            g_perf_slots[i].force_reprobe = 1;
            g_perf_slots[i].uclamp_stopped = 0;
            g_perf_slots[i].uclamp_applied = 0;
        }
    if (!g_perf_keeper_started && pthread_create(&g_perf_keeper_thread, NULL, perf_keeper, NULL) == 0)
        g_perf_keeper_started = 1;
    pthread_cond_broadcast(&g_perf_wake);
    pthread_mutex_unlock(&g_perf_lock);

    LOG("OHOS_GAME_PERF: ready=%d init_rc=%d pkg_rc=%d cfg_rc=%d scene_rc=%d key_rc=%d\n", g_perf_game.ready,
        report.init_rc, report.pkg_rc, report.cfg_rc, report.scene_rc, report.key_rc);
}

void snx_ohos_perf_session_stop(void) {
    pthread_mutex_lock(&g_perf_lock);
    const int was_active = g_perf_session_active;
    const int had_keeper = g_perf_keeper_started;
    g_perf_session_active = 0;
    atomic_store_explicit(&g_perf_hw_pending, false, memory_order_relaxed);
    g_perf_keeper_started = 0;
    atomic_store_explicit(&g_perf_light_load, 0, memory_order_release);
    for (int j = 0; j < PERF_GUEST_HOT_SLOTS; ++j)
        atomic_store_explicit(&g_perf_hot_guest_tids[j], 0, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_perf_hot_guest_gen, 1u, memory_order_release);
    g_perf_light_streak = 0;
    pthread_cond_broadcast(&g_perf_wake);
    pthread_mutex_unlock(&g_perf_lock);
    /* joined rather than left to unwind: the menu runs the next game in this process, and a keeper of this session must
       not be one more thread reading the slots of the next */
    if (had_keeper) pthread_join(g_perf_keeper_thread, NULL);
    perf_opengtx_stop_session();
    if (was_active) (void)perf_game_report(0);
}

void snx_ohos_perf_report_frame(uint64_t draws_and_dispatches, uint64_t gpu_thread_busy_ns) {
    static int64_t fps_win_start_ns;
    static uint32_t fps_win_frames;
    static uint64_t fps_win_draws;
    const int64_t now_ns = perf_now_ns();
    if (!fps_win_start_ns) fps_win_start_ns = now_ns;
    fps_win_frames++;
    fps_win_draws += draws_and_dispatches;
    const int64_t elapsed_ns = now_ns - fps_win_start_ns;
    if (elapsed_ns >= 500 * 1000 * 1000LL) {
        int64_t meas_fps = (int64_t)((uint64_t)fps_win_frames * 1000000000ULL / (uint64_t)elapsed_ns);
        int64_t avg_draws = (int64_t)(fps_win_draws / fps_win_frames);
        if (meas_fps < 5) meas_fps = 5;
        if (meas_fps > 120) meas_fps = 120;
        atomic_store_explicit(&g_perf_cur_fps, meas_fps, memory_order_relaxed);
        atomic_store_explicit(&g_perf_cur_draws, avg_draws > 0 ? avg_draws : 64, memory_order_relaxed);
        fps_win_start_ns = now_ns;
        fps_win_frames = 0;
        fps_win_draws = 0;
    }
    const int is_light_frame = (draws_and_dispatches < 350ULL) && (gpu_thread_busy_ns < 3000000ULL);
    const int is_heavy_frame = (draws_and_dispatches >= 500ULL) || (gpu_thread_busy_ns >= 5000000ULL);
    const int cur = atomic_load_explicit(&g_perf_light_load, memory_order_relaxed);
    if (is_heavy_frame) {
        g_perf_light_streak = 0;
        if (cur != 0) {
            atomic_store_explicit(&g_perf_light_load, 0, memory_order_release);
            LOG("ohos-perf: load tier light -> heavy (draws=%llu busy=%.2fms)\n",
                (unsigned long long)draws_and_dispatches, (double)gpu_thread_busy_ns / 1e6);
            pthread_mutex_lock(&g_perf_lock);
            if (g_perf_session_active) pthread_cond_broadcast(&g_perf_wake);
            pthread_mutex_unlock(&g_perf_lock);
        }
    } else if (is_light_frame) {
        if (g_perf_light_streak < PERF_LIGHT_ENTER_STREAK) g_perf_light_streak++;
        if (cur == 0 && g_perf_light_streak >= PERF_LIGHT_ENTER_STREAK) {
            atomic_store_explicit(&g_perf_light_load, 1, memory_order_release);
            LOG("ohos-perf: load tier heavy -> light (draws=%llu busy=%.2fms)\n",
                (unsigned long long)draws_and_dispatches, (double)gpu_thread_busy_ns / 1e6);
            pthread_mutex_lock(&g_perf_lock);
            if (g_perf_session_active) pthread_cond_broadcast(&g_perf_wake);
            pthread_mutex_unlock(&g_perf_lock);
        }
    } else if (cur == 0) {
        g_perf_light_streak = 0;
    }
    /* Update calling registered thread's QoS directly in its own thread context on load-tier or session-epoch transitions. */
    if (t_perf_self_role != SNX_OHOS_THREAD_NONE)
        (void)perf_sync_self_qos(t_perf_self_role);
}

int64_t snx_ohos_perf_recent_work(void) {
    return atomic_load_explicit(&g_perf_cur_draws, memory_order_relaxed);
}

int snx_ohos_perf_is_light_load(void) {
    const int light = atomic_load_explicit(&g_perf_light_load, memory_order_acquire);
    if (t_perf_self_role != SNX_OHOS_THREAD_NONE)
        (void)perf_sync_self_qos(t_perf_self_role);
    return light;
}

#endif /* __OHOS__ */
