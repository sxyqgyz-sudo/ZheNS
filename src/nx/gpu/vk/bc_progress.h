/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Bounded diagnostics for BC upload conversions. Recording a dispatch is not GPU completion: only the completed
   submission advances completed counts. Failed submissions may be host-signaled to unblock waiters; those and
   any diagnostics that overflow the bounded queue stay explicitly unknown. All calls are under vk_lock. */
#ifndef SNX_BC_PROGRESS_H
#define SNX_BC_PROGRESS_H
#include <stdint.h>
#include <string.h>

enum { SNX_BC_PROGRESS_KINDS = 30, SNX_BC_PROGRESS_PENDING = 64 };
typedef struct {
    uint64_t dispatches, blocks;
} SnxBcCount;
typedef struct {
    uint64_t submit;
    SnxBcCount kinds[SNX_BC_PROGRESS_KINDS];
} SnxBcPending;
typedef struct {
    SnxBcCount recorded[SNX_BC_PROGRESS_KINDS], completed[SNX_BC_PROGRESS_KINDS], unknown[SNX_BC_PROGRESS_KINDS];
    SnxBcPending pending[SNX_BC_PROGRESS_PENDING];
    unsigned head, count;
} SnxBcProgress;

/* 1 when tracked through completion; 0 when the bounded diagnostic queue cannot track this submission. */
static inline int snx_bc_progress_record(SnxBcProgress* s, uint64_t submit, unsigned kind, uint64_t blocks) {
    if (kind >= SNX_BC_PROGRESS_KINDS) return 0;
    s->recorded[kind].dispatches++;
    s->recorded[kind].blocks += blocks;
    SnxBcPending* p = s->count ? &s->pending[(s->head + s->count - 1) % SNX_BC_PROGRESS_PENDING] : NULL;
    if (!submit || (p && submit < p->submit) ||
        ((!p || submit != p->submit) && s->count == SNX_BC_PROGRESS_PENDING)) {
        s->unknown[kind].dispatches++;
        s->unknown[kind].blocks += blocks;
        return 0;
    }
    if (!p || p->submit != submit) {
        p = &s->pending[(s->head + s->count++) % SNX_BC_PROGRESS_PENDING];
        memset(p, 0, sizeof *p);
        p->submit = submit;
    }
    p->kinds[kind].dispatches++;
    p->kinds[kind].blocks += blocks;
    return 1;
}

/* A bit for each kind whose counts changed. failed_from is the first failed submission, 0 when none. A host signal
   can advance the timeline past earlier unfinished submissions too: after a failure, every still-pending bucket
   completed by a counter observation is unknown. Counts proved complete before that failure remain complete. */
static inline uint32_t snx_bc_progress_complete(SnxBcProgress* s, uint64_t submit, uint64_t failed_from) {
    uint32_t changed = 0;
    while (s->count && s->pending[s->head].submit <= submit) {
        SnxBcPending* p = &s->pending[s->head];
        SnxBcCount* to = failed_from ? s->unknown : s->completed;
        for (unsigned i = 0; i < SNX_BC_PROGRESS_KINDS; i++) {
            if (p->kinds[i].dispatches) changed |= UINT32_C(1) << i;
            to[i].dispatches += p->kinds[i].dispatches;
            to[i].blocks += p->kinds[i].blocks;
        }
        s->head = (s->head + 1) % SNX_BC_PROGRESS_PENDING;
        s->count--;
    }
    return changed;
}
#endif
