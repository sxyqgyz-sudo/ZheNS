/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Cached observations for the OHOS progress log. Sampling never calls Vulkan or waits for a writer. These records
   describe host calls and observed semaphore values, not pixels displayed or shader execution correctness. */
#ifndef SNX_VK_PROGRESS_DIAGNOSTICS_H
#define SNX_VK_PROGRESS_DIAGNOSTICS_H
#include <stdatomic.h>
#include <stdint.h>

enum {
    SNX_VK_DIAG_IDLE,
    SNX_VK_DIAG_DESCRIPTORS,
    SNX_VK_DIAG_END_UPLOAD,
    SNX_VK_DIAG_END_COMMANDS,
    SNX_VK_DIAG_FOREGROUND,
    SNX_VK_DIAG_SURFACE_LOCK,
    SNX_VK_DIAG_QUEUE_LOCK,
    SNX_VK_DIAG_LOG_BEGIN,
    SNX_VK_DIAG_DRIVER,
    SNX_VK_DIAG_RETURNED
};

typedef struct {
    _Atomic uint64_t revision, id, begin_ns, phase_ns, return_ns, return_id, elapsed_ns, begun, returned;
    _Atomic unsigned phase, tid;
    _Atomic int result;
} SnxVkDiagCall;
typedef struct {
    uint64_t id, begin_ns, phase_ns, return_ns, return_id, elapsed_ns, begun, returned;
    unsigned phase, tid;
    int result;
} SnxVkDiagCallView;

/* One writer per call record (the recorder, or the serialized immediate path). All record fields are atomic and
   sequentially consistent: a reader seeing the same even revision before and after has one coherent version.
   Three attempts at most; a thread stopped inside an update must not stop the frontend's diagnostics. */
static inline void snx_vk_diag_call_begin(SnxVkDiagCall* d, uint64_t id, uint64_t ns, unsigned tid, unsigned phase) {
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
    atomic_store_explicit(&d->id, id, memory_order_seq_cst);
    atomic_store_explicit(&d->begin_ns, ns, memory_order_seq_cst);
    atomic_store_explicit(&d->phase_ns, ns, memory_order_seq_cst);
    atomic_store_explicit(&d->tid, tid, memory_order_seq_cst);
    atomic_store_explicit(&d->phase, phase, memory_order_seq_cst);
    atomic_fetch_add_explicit(&d->begun, 1, memory_order_seq_cst);
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
}
static inline void snx_vk_diag_call_phase(SnxVkDiagCall* d, unsigned phase, uint64_t ns) {
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
    atomic_store_explicit(&d->phase_ns, ns, memory_order_seq_cst);
    atomic_store_explicit(&d->phase, phase, memory_order_seq_cst);
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
}
static inline void snx_vk_diag_call_return(SnxVkDiagCall* d, int result, uint64_t ns, uint64_t elapsed_ns) {
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
    atomic_store_explicit(&d->return_ns, ns, memory_order_seq_cst);
    atomic_store_explicit(&d->return_id, atomic_load_explicit(&d->id, memory_order_seq_cst), memory_order_seq_cst);
    atomic_store_explicit(&d->elapsed_ns, elapsed_ns, memory_order_seq_cst);
    atomic_store_explicit(&d->result, result, memory_order_seq_cst);
    atomic_store_explicit(&d->phase_ns, ns, memory_order_seq_cst);
    atomic_store_explicit(&d->phase, SNX_VK_DIAG_RETURNED, memory_order_seq_cst);
    atomic_fetch_add_explicit(&d->returned, 1, memory_order_seq_cst);
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
}
static inline int snx_vk_diag_call_read(const SnxVkDiagCall* d, SnxVkDiagCallView* v) {
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        uint64_t before = atomic_load_explicit(&d->revision, memory_order_seq_cst);
        if (before & 1) continue;
        SnxVkDiagCallView s = {
            .id = atomic_load_explicit(&d->id, memory_order_seq_cst),
            .begin_ns = atomic_load_explicit(&d->begin_ns, memory_order_seq_cst),
            .phase_ns = atomic_load_explicit(&d->phase_ns, memory_order_seq_cst),
            .return_ns = atomic_load_explicit(&d->return_ns, memory_order_seq_cst),
            .return_id = atomic_load_explicit(&d->return_id, memory_order_seq_cst),
            .elapsed_ns = atomic_load_explicit(&d->elapsed_ns, memory_order_seq_cst),
            .begun = atomic_load_explicit(&d->begun, memory_order_seq_cst),
            .returned = atomic_load_explicit(&d->returned, memory_order_seq_cst),
            .phase = atomic_load_explicit(&d->phase, memory_order_seq_cst),
            .tid = atomic_load_explicit(&d->tid, memory_order_seq_cst), .result = atomic_load_explicit(&d->result, memory_order_seq_cst)};
        if (before == atomic_load_explicit(&d->revision, memory_order_seq_cst)) {
            *v = s;
            return 1;
        }
    }
    return 0;
}

typedef struct {
    _Atomic unsigned writer;
    _Atomic uint64_t revision, value, observed_ns, first_failed;
    _Atomic int result, plausible;
} SnxVkDiagTimeline;
typedef struct {
    uint64_t value, observed_ns, first_failed;
    int result, plausible, valid, completion_trusted;
} SnxVkDiagTimelineView;
/* Existing graphics counter reads can come from several threads. A simultaneous observation may be dropped; its
   age remains explicit. Never spin or acquire a renderer/queue lock just to update diagnostics. */
static inline void snx_vk_diag_timeline_observe(SnxVkDiagTimeline* d, uint64_t value, int result, int plausible,
                                               uint64_t ns) {
    unsigned expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&d->writer, &expected, 1, memory_order_seq_cst, memory_order_seq_cst))
        return;
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
    atomic_store_explicit(&d->value, value, memory_order_seq_cst);
    atomic_store_explicit(&d->result, result, memory_order_seq_cst);
    atomic_store_explicit(&d->plausible, plausible, memory_order_seq_cst);
    atomic_store_explicit(&d->observed_ns, ns, memory_order_seq_cst);
    atomic_fetch_add_explicit(&d->revision, 1, memory_order_seq_cst);
    atomic_store_explicit(&d->writer, 0, memory_order_seq_cst);
}
/* Before a failed submission is host-signaled: a later counter value can no longer prove the GPU finished earlier
   commands either. Do not cap it at first_failed - 1 and call that GPU completion. */
static inline void snx_vk_diag_timeline_failed(SnxVkDiagTimeline* d, uint64_t submit) {
    uint64_t expected = 0;
    if (submit)
        atomic_compare_exchange_strong_explicit(&d->first_failed, &expected, submit,
                                                memory_order_seq_cst, memory_order_seq_cst);
}
static inline int snx_vk_diag_timeline_read(const SnxVkDiagTimeline* d, SnxVkDiagTimelineView* v) {
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        uint64_t before = atomic_load_explicit(&d->revision, memory_order_seq_cst);
        if (before & 1) continue;
        SnxVkDiagTimelineView s = {.value = atomic_load_explicit(&d->value, memory_order_seq_cst),
                                    .observed_ns = atomic_load_explicit(&d->observed_ns, memory_order_seq_cst),
                                    .result = atomic_load_explicit(&d->result, memory_order_seq_cst),
                                    .plausible = atomic_load_explicit(&d->plausible, memory_order_seq_cst)};
        if (before != atomic_load_explicit(&d->revision, memory_order_seq_cst)) continue;
        s.first_failed = atomic_load_explicit(&d->first_failed, memory_order_seq_cst);
        s.valid = s.observed_ns != 0;
        s.completion_trusted = s.valid && s.plausible && !s.result && !s.first_failed;
        *v = s;
        return 1;
    }
    return 0;
}
static inline uint64_t snx_vk_diag_age_ns(uint64_t now, uint64_t then) { return then && now >= then ? now - then : 0; }
static inline uint64_t snx_vk_diag_backlog(uint64_t head, uint64_t tail) { return head >= tail ? head - tail : 0; }
static inline const char* snx_vk_diag_phase_name(unsigned phase) {
    switch (phase) {
    case SNX_VK_DIAG_IDLE: return "idle";
    case SNX_VK_DIAG_DESCRIPTORS: return "flush-descriptors";
    case SNX_VK_DIAG_END_UPLOAD: return "vkEndCommandBuffer-upload";
    case SNX_VK_DIAG_END_COMMANDS: return "vkEndCommandBuffer-graphics";
    case SNX_VK_DIAG_FOREGROUND: return "wait-foreground";
    case SNX_VK_DIAG_SURFACE_LOCK: return "wait-swapchain-lock";
    case SNX_VK_DIAG_QUEUE_LOCK: return "wait-queue-lock";
    case SNX_VK_DIAG_LOG_BEGIN: return "logging-call-begin";
    case SNX_VK_DIAG_DRIVER: return "inside-driver";
    case SNX_VK_DIAG_RETURNED: return "returned";
    default: return "unknown";
    }
}
#endif
