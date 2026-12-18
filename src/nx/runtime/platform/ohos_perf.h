/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The phone's scheduler, for the threads a present runs on: the GPU's front end, the Vulkan recorder and the GPU
   renderer go on the big cores at nice -10, and the game's own main thread goes there at nice -5; the keeper re-applies
   the pins every 200 ms and the session tells GameServiceKit the scene it is in so the phone keeps the clocks up
   (ohos_perf.c). The topology is a pure function of the per core capacities, so the decisions are tested on the host
   (tests/ohos_perf_topo.c); everywhere but HarmonyOS the rest is an empty stub. */
#ifndef SNX_OHOS_PERF_H
#define SNX_OHOS_PERF_H
#include <stdint.h>

/* The threads this pins, by the name they are given (SNX_THREAD_NAME). None is what a slot holds when it is free */
typedef enum {
    SNX_OHOS_THREAD_NONE = 0,
    SNX_OHOS_THREAD_GPU_RENDERER = 1,
    SNX_OHOS_THREAD_VK_RECORDER = 2,
    SNX_OHOS_THREAD_GPU_FRONTEND = 3,
    SNX_OHOS_THREAD_GUEST_MAIN = 4,
} SnxOhosThreadRole;

/* The clusters of one phone, each a set of cpu indices. prime is the fastest capacity, upper_big the one below it (0
   where every core has the same capacity), big_cluster what the hot threads are pinned to, non_little every core that
   is not of the slowest capacity */
typedef struct {
    uint64_t all_online_mask;
    uint64_t prime_mask;
    uint64_t upper_big_mask;
    uint64_t big_cluster_mask;
    int big_cluster_count;
    uint64_t non_little_mask;
} SnxOhosTopoMasks;

/* The clusters of ncpu cores of the given capacities (cpu_capacity, or cpuinfo_max_freq where that is unreadable). A
   highest cluster of 4 or more cores stands alone: a 2+8+6 or 4+6+6 phone must not have its render threads run on the
   cores below it, while a 1+3+4 phone has too few fastest cores and the next cluster joins them */
SnxOhosTopoMasks snx_ohos_compute_topology(int ncpu, const unsigned* cap);
/* The cpus a role is pinned to, 0 when the phone has fewer than 2 big cores (or the role is None): nothing is pinned
   then, and only the nice is set */
uint64_t snx_ohos_resolve_target_mask(SnxOhosThreadRole role, const SnxOhosTopoMasks* topo);
/* The uclamp_min floor (0..1024) that pushes a thread off the mid cores when the kernel widened its affinity to them,
   or raises its clock when the kernel cut the fastest cores out of it. actual_mask is what sched_getaffinity reports
   after the pin: the target itself, or 0, means the kernel left the pin alone, and the widened case's floor is what
   comes back then */
uint32_t snx_ohos_compute_uclamp_min(SnxOhosThreadRole role, int ncpu, const unsigned* cap,
                                     const SnxOhosTopoMasks* topo, uint64_t actual_mask);

#if defined(__OHOS__)
/* Pins the calling thread now and gives it a slot the keeper revisits every 200 ms, -1 when the slot table is full or
   the tid cannot be read. A thread calls it once, at its start */
int snx_ohos_perf_register_thread(SnxOhosThreadRole role);
void snx_ohos_perf_unregister_thread(int slot);
/* The game's session: GameServiceKit is told the scene is a heavy one and the keeper starts (or stops, and the scene
   goes back to idle). Both are safe to call twice and from the thread that runs the game */
void snx_ohos_perf_session_start(void);
void snx_ohos_perf_session_stop(void);
/* Dynamically track up to 3 busiest guest host tids on the big cluster (nice -8, uclamp floor), replacing any stale
   dynamic guest slots from the previous stats window. The tids are the host threads of the busiest guest threads, so a
   game's own logic/worker threads, not only the initial boot thread, get the pin. Call it from the thread that reads
   the window (guest_stats_log). Fixed slots (renderer, recorder, front end, the boot guest_main) are left alone */
void snx_ohos_perf_update_busy_guest_tids(const int* tids, int count);
/* Lock-free self-thread QoS check invoked periodically by guest interpreter threads in their own context: promotes
   currently tracked hotspot guest TIDs to QOS_USER_INTERACTIVE in heavy tier and lowers evicted/light threads to
   QOS_DEFAULT. */
void snx_ohos_perf_sync_guest_self(void);
/* Snapshot /proc/self/task/<tid>/stat and log the top 10 busiest host threads over this stats window. */
void snx_ohos_perf_log_host_threads(uint64_t window_ns, uint64_t presents);
/* Report per-present GPU work (draws + dispatches, GPU renderer thread busy ns) for light/heavy load detection and
   dynamic FPS/draw-deficit reporting to GameServiceKit and OpenGTX. */
void snx_ohos_perf_report_frame(uint64_t draws_and_dispatches, uint64_t gpu_thread_busy_ns);
/* Mean draws and dispatches per present over the most recent completed reporting window. */
int64_t snx_ohos_perf_recent_work(void);
/* Non-zero when the game has been in sustained light load (e.g. 2D/indie/menus): skip short busy-spins and lower uclamp. */
int snx_ohos_perf_is_light_load(void);
/* Enable or disable OpenGTX (libopengtx.so) HEAVY_LOAD GPU boost for the upcoming session. */
void snx_ohos_perf_set_opengtx(int enabled);
#else
static inline int snx_ohos_perf_register_thread(SnxOhosThreadRole role) {
    (void)role;
    return -1;
}
static inline void snx_ohos_perf_unregister_thread(int slot) { (void)slot; }
static inline void snx_ohos_perf_session_start(void) {}
static inline void snx_ohos_perf_session_stop(void) {}
static inline void snx_ohos_perf_update_busy_guest_tids(const int* tids, int count) {
    (void)tids;
    (void)count;
}
static inline void snx_ohos_perf_sync_guest_self(void) {}
static inline void snx_ohos_perf_log_host_threads(uint64_t window_ns, uint64_t presents) {
    (void)window_ns;
    (void)presents;
}
static inline void snx_ohos_perf_report_frame(uint64_t draws_and_dispatches, uint64_t gpu_thread_busy_ns) {
    (void)draws_and_dispatches;
    (void)gpu_thread_busy_ns;
}
static inline int snx_ohos_perf_is_light_load(void) { return 0; }
static inline void snx_ohos_perf_set_opengtx(int enabled) { (void)enabled; }
#endif
#endif
