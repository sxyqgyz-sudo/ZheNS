/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "nx/gpu/vk/progress_diagnostics.h"
#include <pthread.h>
#include <stdio.h>

static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static SnxVkDiagCall threaded_call;
static _Atomic unsigned writer_done;
static void* call_writer(void* unused) {
    (void)unused;
    for (uint64_t i = 1; i <= 20000; i++) {
        snx_vk_diag_call_begin(&threaded_call, i, i * 10, 17, SNX_VK_DIAG_QUEUE_LOCK);
        snx_vk_diag_call_phase(&threaded_call, SNX_VK_DIAG_DRIVER, i * 10 + 1);
        snx_vk_diag_call_return(&threaded_call, -(int)i, i * 10 + 2, 1);
    }
    atomic_store_explicit(&writer_done, 1, memory_order_seq_cst);
    return NULL;
}

int main(void) {
    SnxVkDiagTimeline timeline = {0};
    SnxVkDiagTimelineView t = {0};
    CHECK(snx_vk_diag_timeline_read(&timeline, &t));
    CHECK(!t.valid && !t.completion_trusted); /* an unobserved zero is not a completed submission */
    snx_vk_diag_timeline_observe(&timeline, 0, 0, 1, 10);
    CHECK(snx_vk_diag_timeline_read(&timeline, &t) && t.valid && t.completion_trusted && !t.value);
    snx_vk_diag_timeline_observe(&timeline, 5, 0, 1, 20);
    CHECK(snx_vk_diag_timeline_read(&timeline, &t) && t.value == 5 && t.observed_ns == 20);
    snx_vk_diag_timeline_failed(&timeline, 7);
    snx_vk_diag_timeline_observe(&timeline, 99, 0, 1, 30); /* host signal can jump past unfinished GPU work */
    CHECK(snx_vk_diag_timeline_read(&timeline, &t) && t.value == 99 && t.valid && !t.completion_trusted);
    CHECK(t.first_failed == 7);
    snx_vk_diag_timeline_failed(&timeline, 100);
    snx_vk_diag_timeline_observe(&timeline, 101, 0, 1, 40);
    CHECK(snx_vk_diag_timeline_read(&timeline, &t) && !t.completion_trusted && t.first_failed == 7);
    atomic_store_explicit(&timeline.writer, 1, memory_order_seq_cst); /* a writer preempted in the diagnostic helper cannot block another caller */
    snx_vk_diag_timeline_observe(&timeline, 102, 0, 1, 50);
    CHECK(snx_vk_diag_timeline_read(&timeline, &t) && t.value == 101 && t.observed_ns == 40);
    atomic_store_explicit(&timeline.writer, 0, memory_order_seq_cst);
    atomic_fetch_add_explicit(&timeline.revision, 1, memory_order_seq_cst); /* sampler returns unknown, without spinning until the writer resumes */
    CHECK(!snx_vk_diag_timeline_read(&timeline, &t));
    atomic_fetch_add_explicit(&timeline.revision, 1, memory_order_seq_cst);
    SnxVkDiagTimeline failed_read = {0};
    snx_vk_diag_timeline_observe(&failed_read, UINT64_MAX, -4, 0, 60);
    CHECK(snx_vk_diag_timeline_read(&failed_read, &t) && !t.completion_trusted && t.result == -4);
    snx_vk_diag_timeline_observe(&failed_read, UINT64_MAX, 0, 0, 70);
    CHECK(snx_vk_diag_timeline_read(&failed_read, &t) && !t.completion_trusted && !t.plausible && !t.result);

    SnxVkDiagCall call = {0};
    SnxVkDiagCallView c = {0};
    CHECK(snx_vk_diag_call_read(&call, &c) && !c.begun && !c.returned && c.phase == SNX_VK_DIAG_IDLE);
    snx_vk_diag_call_begin(&call, 70, 100, 12, SNX_VK_DIAG_QUEUE_LOCK);
    CHECK(snx_vk_diag_call_read(&call, &c) && c.id == 70 && c.begun == 1 && !c.returned);
    snx_vk_diag_call_phase(&call, SNX_VK_DIAG_DRIVER, 120);
    CHECK(snx_vk_diag_call_read(&call, &c) && c.phase_ns == 120 && c.begin_ns == 100);
    snx_vk_diag_call_return(&call, 0, 180, 60);
    CHECK(snx_vk_diag_call_read(&call, &c) && c.returned == 1 && c.elapsed_ns == 60 && c.return_ns == 180);
    snx_vk_diag_call_begin(&call, 71, 200, 12, SNX_VK_DIAG_DESCRIPTORS);
    CHECK(snx_vk_diag_call_read(&call, &c) && c.id == 71 && c.begun == 2 && c.returned == 1 &&
          c.return_ns == 180 && c.return_id == 70);
    atomic_fetch_add_explicit(&call.revision, 1, memory_order_seq_cst);
    CHECK(!snx_vk_diag_call_read(&call, &c));
    atomic_fetch_add_explicit(&call.revision, 1, memory_order_seq_cst);
    CHECK(snx_vk_diag_backlog(20, 10) == 10 && snx_vk_diag_backlog(9, 10) == 0);
    CHECK(snx_vk_diag_age_ns(30, 0) == 0 && snx_vk_diag_age_ns(30, 40) == 0 && snx_vk_diag_age_ns(30, 20) == 10);

    pthread_t thread;
    int created = pthread_create(&thread, NULL, call_writer, NULL);
    CHECK(!created);
    if (!created) {
        unsigned samples = 0, inconsistent = 0;
        do {
            if (!snx_vk_diag_call_read(&threaded_call, &c) || !c.begun) continue;
            samples++;
            if (c.id != c.begun || c.begin_ns != c.id * 10 || c.tid != 17) inconsistent++;
            if (c.phase == SNX_VK_DIAG_RETURNED &&
                (c.returned != c.begun || c.result != -(int)c.id || c.return_ns != c.id * 10 + 2)) inconsistent++;
            if (c.phase != SNX_VK_DIAG_RETURNED && c.returned + 1 != c.begun) inconsistent++;
        } while (!atomic_load_explicit(&writer_done, memory_order_seq_cst));
        CHECK(!pthread_join(thread, NULL));
        CHECK(samples && !inconsistent);
        CHECK(snx_vk_diag_call_read(&threaded_call, &c) && c.begun == 20000 && c.returned == 20000);
    }
    printf("Vulkan progress diagnostics: %u checks, %u failures (unknown/stale observations, host signals, "
           "failed reads, nonblocking snapshots, concurrent call records, saturating backlog)\n", checks, failures);
    return failures != 0;
}
