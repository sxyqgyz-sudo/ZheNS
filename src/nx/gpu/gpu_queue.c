/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The queue from the GPU front end to the renderer's side (gpu_queue.h). A ring of records, each with its fence.
   The front end puts a record in and goes on. The records run in their order: with gpu_split on a thread of their
   own, the renderer thread, else on the front end's thread right after they are queued. gpu_split=2 (auto) changes
   between the two as the game runs, at a present, by which one measures faster (gq_auto).

   A guest write of the front end (LOAD_CB's constant buffer data, inline-to-memory, a release) is a record, so a draw
   queued before it reads the memory from before it. The front end's own reads of memory wait for the fence of the
   last write queued over their pages (written[]), and no longer.

   One thread puts records in (the front end's) and one takes them out (the renderer thread), with no lock: each side
   publishes its position with a release store and reads the other's with an acquire load. A side with nothing to do
   sleeps on a word (plat_wait_word), and the other side wakes it only when it said so: the sleeper sets its flag, then
   looks again before it sleeps, and the waker publishes its position before it reads the flag */
#include "nx/gpu/gpu_queue.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "common/platform/thread.h"
#include "common/utilities/common.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/ohos_perf.h"
#include "nx/runtime/platform/tracy.h"
#include "common/platform/time.h"

enum {
    GQ_WRITE,
    GQ_WRITE_CB,
    GQ_RELEASE,
    GQ_RELEASE_TICKS,
    GQ_RELEASE_STAMP,
    GQ_RELEASE_STAMP_TOP,
    GQ_I2M_BLOCK,
    GQ_CALL,
    GQ_SKIP
};
typedef struct {
    u32 kind;  /* GQ_ */
    u32 bytes; /* the record's bytes, this header and its payload */
    u64 fence; /* its sequence number */
    u64 gva;   /* the write's address (GQ_CALL: its function) */
    u64 size;  /* its bytes after the header (GQ_I2M_BLOCK: the upload's GpuUploadRegs, then its bytes) */
} GqRecord;
#define GQ_RING      (8u << 20)
#define GQ_ALIGN     32u     /* the header's size: the room left at the ring's end always takes a filler record */
#define GQ_SLEEP_NS  1000000 /* a sleeper looks again after this, whatever woke it */
/* written[]: for each slot of pages, the highest fence that wrote one of them. Two pages in one slot share it, so a
   read can wait longer than it needs, never less */
#define GQ_SLOT_BITS 16
static struct {
    u8* ring;
    GqRecord* open; /* the call between gq_call_begin and gq_call_end, in the ring */
    void* big;      /* or its bytes outside it, too many for the ring: the call runs from there */
    GqFn big_fn;
    u64 big_bytes;
    int started;    /* the renderer thread runs (gpu_split) */
    int on;         /* it takes the records, where the front end doesn't run them itself: the front end's alone */
    u64 queued;     /* the fence of the last record put in: the front end's alone */
    u64 written[1u << GQ_SLOT_BITS];
    /* the front end's side */
    _Alignas(64) _Atomic u64 head; /* bytes put in, from the start: modulo GQ_RING in the ring */
    _Atomic u32 work;              /* moves with each publish: the renderer thread sleeps on it */
    _Atomic int taker_sleeps;
    /* the renderer thread's side */
    _Alignas(64) _Atomic u64 tail; /* bytes taken out */
    _Atomic u64 done;              /* the fence of the last record that ran */
    _Atomic u32 progress;          /* moves with each record done: the front end sleeps on it */
    _Atomic int putter_sleeps;
    /* the change between the two (gq_mode): the front end clears split, and the renderer thread, once out of the
       record it runs, sets parked and takes no record until split is set again. One side takes the records at a
       time, so they run in their order */
    _Atomic int split, parked;
    _Atomic u64 presents; /* the renderer's presents (gq_present), for gq_auto */
    _Atomic u64 run_ns;   /* the renderer thread's time in records, for gq_auto */
} g_gq;
/* the front end's last guest writes, in their order, for its reads of guest memory (gq_read): a read waits only for
   the newest write over its bytes, or takes the bytes from that write's record. written[] is the fallback once the
   list lost a write that the renderer's side hasn't run */
#define GQ_RECENT 16384
typedef struct {
    u64 gva, size, fence;
    u64 at;  /* where the record starts, as head counts: its bytes stay until head passes it by GQ_RING */
    u32 fwd; /* the record's payload holds the bytes from gva on */
    u32 pad;
} GqRecent;
static GqRecent g_gq_recent[GQ_RECENT];
static u32 g_gq_recent_n;
static u64 g_gq_lost; /* the fence of the last write that fell out of the list */
static void gq_recent_add(u64 gva, u64 size, u64 fence, u64 at, u32 fwd) {
    GqRecent* e = &g_gq_recent[g_gq_recent_n % GQ_RECENT];
    if (g_gq_recent_n >= GQ_RECENT) g_gq_lost = e->fence;
    g_gq_recent_n++;
    *e = (GqRecent){gva, size, fence, at, fwd, 0};
}
static _Thread_local int t_gq_run;    /* this thread runs a record: its writes are the record's own */
static _Thread_local int t_gq_direct; /* this thread holds the renderer's lock (gq_direct): it runs renderer code */
int gq_on_renderer(void) { return t_gq_run || t_gq_direct; }

static u32 gq_slot(u64 page) { return (u32)((page * 0x9E3779B97F4A7C15ull) >> (64 - GQ_SLOT_BITS)); }
static void gq_mark(u64 gva, u64 size, u64 fence) {
    if (!size) return;
    u64 first = gva >> 12, last = (gva + size - 1) >> 12;
    if (last - first >= (1u << GQ_SLOT_BITS)) last = first + (1u << GQ_SLOT_BITS) - 1; /* every slot already */
    for (u64 p = first; p <= last; p++) g_gq.written[gq_slot(p)] = fence;
}
/* The renderer thread's records by kind, for the stats line: every record is counted, one in four is timed (a clock
   read per record was half of this thread's clock reads). The time is 4x sampled, so the line multiplies by 4. The
   GQ_CALL functions get a small table of their own: which callback the renderer thread's time goes to */
enum { GQK_WRITE, GQK_CB, GQK_RELEASE, GQK_I2M, GQK_CALL, GQK_N };
static _Atomic u64 g_gq_kind_n[GQK_N];
static _Atomic u64 g_gq_kind_ns[GQK_N]; /* x4 sampled */
#define GQ_CALL_FNS 8
static struct {
    _Atomic(GqFn) fn;
    _Atomic u64 calls, ns; /* both x4 sampled */
} g_gq_call_fn[GQ_CALL_FNS];
static int gq_kind_bucket(u32 kind) {
    switch (kind) {
        case GQ_WRITE: return GQK_WRITE;
        case GQ_WRITE_CB: return GQK_CB;
        case GQ_RELEASE:
        case GQ_RELEASE_TICKS:
        case GQ_RELEASE_STAMP:
        case GQ_RELEASE_STAMP_TOP: return GQK_RELEASE;
        case GQ_I2M_BLOCK: return GQK_I2M;
        case GQ_CALL: return GQK_CALL;
        default: return -1; /* GQ_SKIP: nothing ran */
    }
}
static void gq_call_fn_add(GqFn fn, u64 ns) {
    for (u32 i = 0; i < GQ_CALL_FNS; i++) {
        if (atomic_load_explicit(&g_gq_call_fn[i].fn, memory_order_relaxed) != fn) continue;
        atomic_fetch_add_explicit(&g_gq_call_fn[i].calls, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_gq_call_fn[i].ns, ns, memory_order_relaxed);
        return;
    }
    for (u32 i = 0; i < GQ_CALL_FNS; i++) { /* a slot of its own, once: the table holds the hot calls of a whole run */
        GqFn empty = NULL;
        if (!atomic_compare_exchange_strong_explicit(&g_gq_call_fn[i].fn, &empty, fn, memory_order_relaxed,
                                                     memory_order_relaxed))
            continue;
        atomic_store_explicit(&g_gq_call_fn[i].calls, 1, memory_order_relaxed);
        atomic_store_explicit(&g_gq_call_fn[i].ns, ns, memory_order_relaxed);
        return;
    }
}
static void gq_run(const GqRecord* r) {
    const u8* payload = (const u8*)(r + 1);
    t_gq_run = 1;
    const int bucket = gq_kind_bucket(r->kind);
    if (bucket >= 0) atomic_fetch_add_explicit(&g_gq_kind_n[bucket], 1, memory_order_relaxed);
    /* One thread runs records at a time (gq_take_one: the renderer thread, or the front end while it holds them) */
    static u32 s_gq_seq;
    const int timed = g_settings.log_level >= 2 && bucket >= 0 && ((++s_gq_seq) & 3u) == 0u;
    const u64 t0 = timed ? plat_ns() : 0;
    GqFn call_fn = NULL;
    switch (r->kind) {
        case GQ_WRITE: gmem_write_now(r->gva, payload, r->size); break;
        case GQ_WRITE_CB: gmem_write_cb_now(r->gva, payload, r->size); break;
        case GQ_RELEASE: gpu_release_write_now(r->gva, payload, (u32)r->size); break;
        case GQ_RELEASE_TICKS: gpu_release_ticks_now(r->gva); break;
        case GQ_RELEASE_STAMP:
        case GQ_RELEASE_STAMP_TOP: gpu_release_stamp_ticked(r->gva, payload, r->kind == GQ_RELEASE_STAMP_TOP); break;
        case GQ_I2M_BLOCK: {
            GpuI2m t = {0};
            memcpy(&t.regs, payload, sizeof t.regs);
            t.inner_buffer = (u8*)payload + sizeof t.regs;
            t.copy_size = (u32)(r->size - sizeof t.regs);
            gpu_i2m_block_now(&t);
            break;
        }
        case GQ_CALL: {
            GqFn fn;
            memcpy(&fn, &r->gva, sizeof fn);
            call_fn = fn;
            fn(payload, r->size);
            break;
        }
        case GQ_SKIP: break;
        default: fatal("gpu: queue record of kind %u\n", r->kind);
    }
    if (timed) {
        const u64 ns = plat_ns() - t0;
        atomic_fetch_add_explicit(&g_gq_kind_ns[bucket], ns, memory_order_relaxed);
        if (call_fn) gq_call_fn_add(call_fn, ns);
    }
    t_gq_run = 0;
}
/* For the stats line: the front end's waits on the renderer thread, by what it waited for (a full ring, a drain, a
   queued write before a read), the
   drains asked and those that found every record run, and the renderer thread's records and its time in them. The
   front end adds the waits, the renderer thread its runs, and the present's thread takes them (gq_stats_log) */
enum { GQW_ROOM, GQW_DRAIN, GQW_READ }; /* gq_wait's: what the front end waits for */
enum {
    GQS_ROOM_N,
    GQS_ROOM_NS,
    GQS_DRAIN_N,
    GQS_DRAIN_NS,
    GQS_READ_N,
    GQS_READ_NS,
    GQS_DRAINS,
    GQS_DRAINS_IDLE,
    GQS_RUNS,
    GQS_RUN_BYTES,
    GQS_RUN_NS,
    GQS_N
};
static _Atomic u64 g_gqs[GQS_N];
static void gqs_add(int at, u64 v) { atomic_fetch_add_explicit(&g_gqs[at], v, memory_order_relaxed); }
/* The drains by the place that asked (gpu_renderer_now's file and line, NULL for gq_drain's own callers), and of each
   the drains that found records not run, for the stats line: which calls to make records next. The front end adds,
   the present's thread reads and resets the counts */
#define GQ_SITES 32
static struct {
    _Atomic(const char*) file;
    _Atomic int line;
    _Atomic u64 n, busy;
} g_gq_site[GQ_SITES];
void gq_stats_log(u64 presents) {
    if (!g_gq.started || !presents) return;
    u64 v[GQS_N];
    for (int i = 0; i < GQS_N; i++) v[i] = atomic_exchange_explicit(&g_gqs[i], 0, memory_order_relaxed);
    double n = (double)presents;
    LOG("gpu: split: the front end waited on a full ring %.2f times a present (%.3f ms), on drains %.2f (%.3f ms; "
        "%.2f drains asked a present, %.2f of them with every record run), for queued writes before reads %.2f (%.3f "
        "ms); the renderer thread ran %.0f records a "
        "present (%.1f KB) in %.3f ms\n",
        (double)v[GQS_ROOM_N] / n, (double)v[GQS_ROOM_NS] / 1e6 / n, (double)v[GQS_DRAIN_N] / n,
        (double)v[GQS_DRAIN_NS] / 1e6 / n, (double)v[GQS_DRAINS] / n, (double)v[GQS_DRAINS_IDLE] / n,
        (double)v[GQS_READ_N] / n, (double)v[GQS_READ_NS] / 1e6 / n, (double)v[GQS_RUNS] / n,
        (double)v[GQS_RUN_BYTES] / 1024.0 / n, (double)v[GQS_RUN_NS] / 1e6 / n);
    {
        u64 kn[GQK_N], kns[GQK_N];
        for (int i = 0; i < GQK_N; i++) {
            kn[i] = atomic_exchange_explicit(&g_gq_kind_n[i], 0, memory_order_relaxed);
            kns[i] = atomic_exchange_explicit(&g_gq_kind_ns[i], 0, memory_order_relaxed) * 4u; /* the 1/4 sample */
        }
        LOG("gpu: split: ct by kind (ms/f, 4x sampled): write=%.2f (%llu) cb=%.2f (%llu) release=%.2f (%llu) i2m=%.2f "
            "(%llu) call=%.2f (%llu)\n",
            (double)kns[GQK_WRITE] / 1e6 / n, (unsigned long long)kn[GQK_WRITE], (double)kns[GQK_CB] / 1e6 / n,
            (unsigned long long)kn[GQK_CB], (double)kns[GQK_RELEASE] / 1e6 / n, (unsigned long long)kn[GQK_RELEASE],
            (double)kns[GQK_I2M] / 1e6 / n, (unsigned long long)kn[GQK_I2M], (double)kns[GQK_CALL] / 1e6 / n,
            (unsigned long long)kn[GQK_CALL]);
    }
    { /* the GQ_CALL functions, by their offset to gq_run: whether one callback is nearly all of the call time */
        GqFn ff[GQ_CALL_FNS];
        u64 cf[GQ_CALL_FNS], cn[GQ_CALL_FNS];
        for (u32 i = 0; i < GQ_CALL_FNS; i++) {
            ff[i] = atomic_load_explicit(&g_gq_call_fn[i].fn, memory_order_relaxed);
            cf[i] = atomic_exchange_explicit(&g_gq_call_fn[i].ns, 0, memory_order_relaxed) * 4u;
            cn[i] = atomic_exchange_explicit(&g_gq_call_fn[i].calls, 0, memory_order_relaxed) * 4u;
        }
        char call_line[512];
        int cat = 0;
        for (int rank = 0; rank < 4; rank++) {
            int best = -1;
            for (u32 i = 0; i < GQ_CALL_FNS; i++)
                if (cf[i] && (best < 0 || cf[i] > cf[best])) best = (int)i;
            if (best < 0) break;
            const long long off = (long long)((uintptr_t)ff[best] - (uintptr_t)gq_run);
            cat += snprintf(call_line + cat, sizeof call_line - (size_t)cat, "%s #%d gq_run%+lld %.2f ms/f (%llu)",
                            rank ? "," : "", rank + 1, off, (double)cf[best] / 1e6 / n, (unsigned long long)cn[best]);
            cf[best] = 0; /* the next largest */
        }
        if (cat) LOG("gpu: split: call fns (4x sampled):%s\n", call_line);
    }
    char line[640];
    int at = 0;
    for (u32 i = 0; i < GQ_SITES && at < (int)sizeof line - 64; i++) {
        const char* f = atomic_load_explicit(&g_gq_site[i].file, memory_order_acquire);
        if (!f) break;
        u64 d = atomic_exchange_explicit(&g_gq_site[i].n, 0, memory_order_relaxed),
            b = atomic_exchange_explicit(&g_gq_site[i].busy, 0, memory_order_relaxed);
        if (!d) continue;
        const char* base = f;
        for (const char* c = f; *c; c++)
            if (*c == '/' || *c == '\\') base = c + 1;
        at += snprintf(line + at, sizeof line - (size_t)at, "%s %s:%d %.2f (%.2f busy)", at ? "," : "", base,
                       atomic_load_explicit(&g_gq_site[i].line, memory_order_relaxed), (double)d / n, (double)b / n);
    }
    if (at) LOG("gpu: split: drains a present by where they were asked:%s\n", line);
}
/* the next record run, and the taker's position and the fence published: its bytes, 0 when there was none */
static u32 gq_take_one(void) {
    u64 tail = atomic_load_explicit(&g_gq.tail, memory_order_relaxed);
    if (tail == atomic_load_explicit(&g_gq.head, memory_order_acquire)) return 0;
    const GqRecord* r = (const GqRecord*)(g_gq.ring + tail % GQ_RING);
    u64 fence = r->fence;
    u32 bytes = r->bytes;
    gq_run(r);
    atomic_store_explicit(&g_gq.tail, tail + bytes, memory_order_release);
    atomic_store_explicit(&g_gq.done, fence, memory_order_release);
    atomic_fetch_add_explicit(&g_gq.progress, 1, memory_order_seq_cst);
    if (atomic_load_explicit(&g_gq.putter_sleeps, memory_order_seq_cst)) plat_wake_word(&g_gq.progress);
    return bytes;
}
#if defined(__OHOS__)
static _Thread_local u64 t_idle_ns;
u64 gq_renderer_idle_ns(void) { return t_idle_ns; }

/* Timestamps are independent observations, never scheduling inputs. Sample the last mark of each kind in the
   interval, across all guest queues. A concurrent mark outside the interval is a missing sample. */
static _Atomic u64 g_feed_gate, g_feed_at[GQ_FEED_N];
static u64 g_feed_ns[GQ_FEED_N];
static u32 g_feed_n[GQ_FEED_N];
/* All release_wait calls, including ones before a present. DIRECT is outside the observed gate pair. */
static _Atomic u32 g_wait_count[2][GQ_WAIT_N];
void gq_feed_wait_count(int block, u32 kind, u64 gate) {
    if (kind == GQ_WAIT_DIRECT) {
        u64 present = atomic_load_explicit(&g_feed_gate, memory_order_relaxed);
        if (gate && gate <= present) kind = gate == present ? GQ_WAIT_PRESENT : GQ_WAIT_PRIOR;
    }
    atomic_fetch_add_explicit(&g_wait_count[!!block][kind], 1, memory_order_relaxed);
}
void gq_feed_begin(u64 gate) { atomic_store_explicit(&g_feed_gate, gate, memory_order_relaxed); }
void gq_feed_mark(u32 step) {
    if (atomic_load_explicit(&g_feed_gate, memory_order_relaxed))
        atomic_store_explicit(&g_feed_at[step], plat_ns(), memory_order_relaxed);
}
/* Compare only the last observed increment of each kind. Earlier ones may be unmatched. */
static _Atomic u64 g_sync_key, g_incr_key[2];
static u32 g_sync_match[3];
static _Atomic u64 g_prior_at[4];
static _Atomic int g_prior_later;
_Thread_local u64* gq_land_part;
static _Atomic u64 g_prior_part[GL_N];
typedef struct {
    u64 wait, lock, compute, gfx, mirror, prefix, part[GL_N];
    u32 n, later;
} PriorCost;
static PriorCost g_prior_cost[2];
void gq_feed_sync(u32 id, u32 value) {
    if (!atomic_load_explicit(&g_feed_gate, memory_order_relaxed)) return;
    atomic_store_explicit(&g_sync_key, ((u64)id << 32) | value, memory_order_relaxed);
    gq_feed_mark(GQ_FEED_SYNC);
}
/* Under vk_lock. observed is when the releasing thread had finished waiting for both timelines, before taking
   vk_lock and landing results. It is an upper bound on GPU completion, not a GPU timestamp. */
void gq_feed_increment(u64 gate, const GqLand* t, u32 id, u32 value) {
    const u64 present = atomic_load_explicit(&g_feed_gate, memory_order_relaxed);
    if (!present || !gate || gate > present) return;
    const u32 step = gate == present ? GQ_FEED_WAIT : GQ_FEED_PRIOR_WAIT;
    if (gate < present) {
        for (int i = 0; i < GL_N; i++) atomic_store_explicit(&g_prior_part[i], t->part[i], memory_order_relaxed);
        atomic_store_explicit(&g_prior_at[0], t->locked, memory_order_relaxed);
        atomic_store_explicit(&g_prior_at[1], t->computed, memory_order_relaxed);
        atomic_store_explicit(&g_prior_at[2], t->landed, memory_order_relaxed);
        atomic_store_explicit(&g_prior_at[3], t->published, memory_order_relaxed);
        atomic_store_explicit(&g_prior_later, gate < t->waited_for, memory_order_relaxed);
    }
    atomic_store_explicit(&g_feed_at[step], t->observed, memory_order_relaxed);
    atomic_store_explicit(&g_incr_key[gate == present], ((u64)id << 32) | value, memory_order_relaxed);
    gq_feed_mark(step + 1);
}
void gq_feed_sample(u64 present, u64 check, u32* us, u64 passes) {
    gq_feed_begin(0);
    for (u32 i = 0; i < GQ_FEED_N; i++) {
        const u64 at = atomic_load_explicit(&g_feed_at[i], memory_order_relaxed);
        if (at < present || at > check) continue;
        us[i] = (u32)((at - present) / 1000);
        g_feed_n[i]++;
        g_feed_ns[i] += at - present;
    }
    if (us[GQ_FEED_SYNC]) {
        u64 key = atomic_load_explicit(&g_sync_key, memory_order_relaxed);
        if (us[GQ_FEED_INCR] && key == atomic_load_explicit(&g_incr_key[1], memory_order_relaxed))
            g_sync_match[1]++;
        else if (us[GQ_FEED_PRIOR_INCR] && key == atomic_load_explicit(&g_incr_key[0], memory_order_relaxed)) {
            g_sync_match[0]++;
            /* Group by the frame just submitted, not the first work following it. */
            const u64 a = atomic_load_explicit(&g_feed_at[GQ_FEED_PRIOR_WAIT], memory_order_relaxed);
            const u64 b = atomic_load_explicit(&g_prior_at[0], memory_order_relaxed);
            const u64 c = atomic_load_explicit(&g_prior_at[1], memory_order_relaxed);
            const u64 d = atomic_load_explicit(&g_prior_at[2], memory_order_relaxed);
            const u64 e = atomic_load_explicit(&g_prior_at[3], memory_order_relaxed);
            const u64 f = atomic_load_explicit(&g_feed_at[GQ_FEED_PRIOR_INCR], memory_order_relaxed);
            if (present <= a && a <= b && b <= c && c <= d && d <= e && e <= f && f <= check) {
                PriorCost* r = &g_prior_cost[passes >= 255];
                r->n++;
                r->later += atomic_load_explicit(&g_prior_later, memory_order_relaxed);
                r->wait += a - present;
                r->lock += b - a;
                r->compute += c - b;
                r->gfx += d - c;
                for (int i = 0; i < GL_N; i++) r->part[i] += atomic_load_explicit(&g_prior_part[i], memory_order_relaxed);
                r->mirror += e - d;
                r->prefix += f - e;
            }
        } else g_sync_match[2]++;
    }
}
void gq_feed_log(u32 end) {
    static const char* const name[] = {"sync", "shown", "pace", "wait_return", "acquire", "finish", "nvn_in",
                                      "nvn_out", "resume_ge1", "prior_wait", "prior_incr", "present_wait", "present_incr",
                                      "scan", "snapshot"};
    char line[512];
    int at = 0;
    for (u32 i = 0; i < GQ_FEED_N; i++) {
        const u32 n = g_feed_n[i];
        at += snprintf(line + at, sizeof line - (size_t)at, " %s=%u/%.3f", name[i], n,
                       n ? (double)g_feed_ns[i] / 1e6 / n : -1.0);
        g_feed_n[i] = 0;
        g_feed_ns[i] = 0;
    }
    LOG("gpu: first-path end=%u last_host_mark_after_present(n/ms)%s\n", end, line);
    LOG("gpu: sync-target end=%u prior=%u present=%u unmatched=%u\n", end, g_sync_match[0], g_sync_match[1],
        g_sync_match[2]);
    g_sync_match[0] = g_sync_match[1] = g_sync_match[2] = 0;
    for (int i = 0; i < 2; ++i) {
        PriorCost* r = &g_prior_cost[i];
        if (!r->n) continue;
        double ms = 1e-6 / r->n;
        LOG("gpu: prior-cost end=%u passes_ge255=%d n=%u later=%u wall_ms/f wait=%.4f lock=%.4f "
            "compute=%.4f gfx=%.4f mirror=%.4f prefix=%.4f\n",
            end, i, r->n, r->later, r->wait * ms, r->lock * ms, r->compute * ms,
            r->gfx * ms, r->mirror * ms, r->prefix * ms);
        const u64* p = r->part;
        LOG("gpu: prior-land end=%u passes_ge255=%d n=%u ms/f buf=%.4f cmp=%.4f log=%.4f write=%.4f "
            "runs/f=%.1f image_tests/f=%.1f rt/f=%.2f MiB/f=%.3f data=%.4f note=%.4f\n",
            end, i, r->n, p[GL_BUF] * ms, p[GL_CMP] * ms, p[GL_LOG] * ms, p[GL_WRITE] * ms,
            (double)p[GL_RUNS] / r->n, (double)p[GL_IMG_TESTS] / r->n, (double)p[GL_RT] / r->n,
            (double)p[GL_BYTES] / 1048576 / r->n, p[GL_DATA] * ms, p[GL_NOTE] * ms);
        *r = (PriorCost){0};
    }
    for (int b = 0; b <= 1; b++) {
        u32 n[GQ_WAIT_N];
        for (int k = 0; k < GQ_WAIT_N; k++)
            n[k] = atomic_exchange_explicit(&g_wait_count[b][k], 0, memory_order_relaxed);
        LOG("gpu: release-wait end=%u block=%d calls=%u reached_locked=%u direct_prior=%u direct_present=%u "
            "direct_other=%u\n", end, b, n[GQ_WAIT_ENTER], n[GQ_WAIT_REACHED], n[GQ_WAIT_PRIOR],
            n[GQ_WAIT_PRESENT], n[GQ_WAIT_DIRECT]);
    }
}
#endif
static void gq_thread(void* arg) {
    (void)arg;
    SNX_THREAD_NAME("GPU renderer");
    const int perf_slot = snx_ohos_perf_register_thread(SNX_OHOS_THREAD_GPU_RENDERER);
#if defined(__OHOS__)
    u64 empty_since = 0;
    t_idle_ns = 1; /* distinguish a run with no gap from direct execution */
#endif
    for (;;) {
        if (!atomic_load_explicit(&g_gq.split, memory_order_seq_cst)) {
#if defined(__OHOS__)
            empty_since = 0; /* parked for single-thread replay, not waiting for the producer */
#endif
            /* the front end runs the records on its thread: it waits for parked, after this thread's last record */
            u32 w = atomic_load_explicit(&g_gq.work, memory_order_seq_cst);
            if (!atomic_load_explicit(&g_gq.parked, memory_order_relaxed)) {
                atomic_store_explicit(&g_gq.parked, 1, memory_order_seq_cst);
                atomic_fetch_add_explicit(&g_gq.progress, 1, memory_order_seq_cst);
                plat_wake_word(&g_gq.progress);
            }
            if (!atomic_load_explicit(&g_gq.split, memory_order_seq_cst)) plat_wait_word(&g_gq.work, w, GQ_SLEEP_NS);
            continue;
        }
        /* the records there are, timed and counted as one run: timed one by one, they were half of this thread's
           reads of the clock, about 3,000 a present in one game */
        if (atomic_load_explicit(&g_gq.tail, memory_order_relaxed) !=
            atomic_load_explicit(&g_gq.head, memory_order_acquire)) {
            u64 t0 = plat_ns(), n = 0, all = 0;
#if defined(__OHOS__)
            /* Reuse the run clocks. Includes wakeup and scheduling delay after the ring ran empty. */
            if (empty_since) {
                t_idle_ns += t0 - empty_since;
                if (t0 - empty_since >= 1000000)
                    atomic_store_explicit(&g_feed_at[GQ_FEED_RESUME], t0, memory_order_relaxed);
            }
#endif
            for (u32 b; atomic_load_explicit(&g_gq.split, memory_order_relaxed) && (b = gq_take_one()) != 0; n++)
                all += b;
            u64 ns = plat_ns() - t0;
#if defined(__OHOS__)
            empty_since = t0 + ns;
#endif
            gqs_add(GQS_RUN_NS, ns);
            gqs_add(GQS_RUNS, n);
            gqs_add(GQS_RUN_BYTES, all);
            atomic_fetch_add_explicit(&g_gq.run_ns, ns, memory_order_relaxed);
            continue;
        }
        u32 w = atomic_load_explicit(&g_gq.work, memory_order_seq_cst);
        atomic_store_explicit(&g_gq.taker_sleeps, 1, memory_order_seq_cst);
        if (atomic_load_explicit(&g_gq.tail, memory_order_relaxed) ==
            atomic_load_explicit(&g_gq.head, memory_order_seq_cst))
            plat_wait_word(&g_gq.work, w, GQ_SLEEP_NS);
        atomic_store_explicit(&g_gq.taker_sleeps, 0, memory_order_relaxed);
    }
    snx_ohos_perf_unregister_thread(perf_slot); /* the loop above runs for the process's life: this is its way out */
}
/* the front end waits until ok(arg) holds, which the renderer thread's progress makes true. Without the thread the
   records run here instead */
static void gq_wait(int (*ok)(u64), u64 arg, int why) {
    u64 t0 = 0;
    if (g_gq.on && !ok(arg)) t0 = plat_ns();
    while (!ok(arg)) {
        if (!g_gq.on) {
            if (!gq_take_one()) fatal("gpu: the queue waits for a record it doesn't have\n");
            continue;
        }
        u32 w = atomic_load_explicit(&g_gq.progress, memory_order_seq_cst);
        atomic_store_explicit(&g_gq.putter_sleeps, 1, memory_order_seq_cst);
        if (!ok(arg)) plat_wait_word(&g_gq.progress, w, GQ_SLEEP_NS);
        atomic_store_explicit(&g_gq.putter_sleeps, 0, memory_order_relaxed);
    }
    if (t0) {
        int at = why == GQW_DRAIN ? GQS_DRAIN_N : why == GQW_READ ? GQS_READ_N : GQS_ROOM_N;
        gqs_add(at, 1);
        gqs_add(at + 1, plat_ns() - t0); /* each count's nanoseconds come after it */
    }
}
static int gq_done_by(u64 fence) { return atomic_load_explicit(&g_gq.done, memory_order_acquire) >= fence; }
/* head: only the front end stores it, so its own loads of it are relaxed */
static u64 gq_head(void) { return atomic_load_explicit(&g_gq.head, memory_order_relaxed); }
static int gq_room(u64 bytes) {
    return GQ_RING - (gq_head() - atomic_load_explicit(&g_gq.tail, memory_order_acquire)) >= bytes;
}
static void gq_site_count(const char* file, int line, int busy) {
    for (u32 i = 0; i < GQ_SITES; i++) {
        const char* f = atomic_load_explicit(&g_gq_site[i].file, memory_order_relaxed);
        if (!f) { /* the front end alone adds sites */
            atomic_store_explicit(&g_gq_site[i].line, line, memory_order_relaxed);
            atomic_store_explicit(&g_gq_site[i].file, file ? file : "gq_drain", memory_order_release);
        } else if (atomic_load_explicit(&g_gq_site[i].line, memory_order_relaxed) != line || strcmp(f, file ? file : "gq_drain"))
            continue;
        atomic_fetch_add_explicit(&g_gq_site[i].n, 1, memory_order_relaxed);
        if (busy) atomic_fetch_add_explicit(&g_gq_site[i].busy, 1, memory_order_relaxed);
        return;
    }
}
void gq_drain_at(const char* file, int line) {
    if (t_gq_run) return; /* already running in FIFO order on the renderer queue thread */
    if (g_gq.on) {
        const int busy = !gq_done_by(g_gq.queued);
        gqs_add(GQS_DRAINS, 1);
        if (!busy) gqs_add(GQS_DRAINS_IDLE, 1);
        gq_site_count(file, line, busy);
    }
    if (g_gq.queued) gq_wait(gq_done_by, g_gq.queued, GQW_DRAIN);
}
/* head moved past the records written before it: the renderer thread may take them from this store on */
static void gq_publish(u64 head) {
    atomic_store_explicit(&g_gq.head, head, memory_order_seq_cst);
    if (!g_gq.on) return;
    atomic_fetch_add_explicit(&g_gq.work, 1, memory_order_seq_cst);
    if (atomic_load_explicit(&g_gq.taker_sleeps, memory_order_seq_cst)) plat_wake_word(&g_gq.work);
}
/* the front end's: the renderer thread takes the records (on), or this thread runs them as they are queued. A change
   off waits for the renderer thread's record to end, then runs the rest here */
static void gq_mode(int on) {
    if (!g_gq.started || on == g_gq.on) return;
#if defined(__OHOS__)
    LOG("gpu: split transition after present=%llu to %s\n",
        (unsigned long long)atomic_load_explicit(&g_gq.presents, memory_order_relaxed), on ? "two threads" : "one thread");
#endif
    if (!on) {
        atomic_store_explicit(&g_gq.split, 0, memory_order_seq_cst);
        atomic_fetch_add_explicit(&g_gq.work, 1, memory_order_seq_cst);
        plat_wake_word(&g_gq.work);
        while (!atomic_load_explicit(&g_gq.parked, memory_order_seq_cst)) {
            u32 w = atomic_load_explicit(&g_gq.progress, memory_order_seq_cst);
            atomic_store_explicit(&g_gq.putter_sleeps, 1, memory_order_seq_cst);
            if (!atomic_load_explicit(&g_gq.parked, memory_order_seq_cst))
                plat_wait_word(&g_gq.progress, w, GQ_SLEEP_NS);
            atomic_store_explicit(&g_gq.putter_sleeps, 0, memory_order_relaxed);
        }
        g_gq.on = 0;
        gq_drain(); /* what the renderer thread left, here */
        return;
    }
    gq_drain(); /* nothing: on this thread each record ran as it was queued */
    atomic_store_explicit(&g_gq.parked, 0, memory_order_seq_cst);
    atomic_store_explicit(&g_gq.split, 1, memory_order_seq_cst);
    g_gq.on = 1;
    atomic_fetch_add_explicit(&g_gq.work, 1, memory_order_seq_cst);
    plat_wake_word(&g_gq.work);
}
void gq_present(void) { atomic_fetch_add_explicit(&g_gq.presents, 1, memory_order_relaxed); }
/* gpu_split=2: which of the two runs the game's work a present faster, measured as it runs. A mode's cost is the GPU
   thread's busy time a present (gpu_thread_busy_ns: outside its waits for the game's work, and with its waits for the
   renderer thread in it), or with the split the renderer thread's time in records where that is longer: the frame
   waits for the slower of the two. The split ran a race 13% slower on one machine and other games faster: a guess from
   the numbers of one mode for the other missed that, so the other mode is run and measured.

   After hold presents in the chosen mode: its cost over GQA_MEASURE presents (before), GQA_WARM presents in the other
   mode (left out: caches and the thread's wake) and its cost over GQA_MEASURE (the probe), then GQA_WARM back in the
   chosen mode and its cost again (after). The probe wins when it costs under 95% of both before and after: a scene that
   grows lighter or heavier across the probe can't make a win. A probe whose before and after differ by more than a
   quarter counts for neither (a shader built, a scene changed), and none starts while the chosen mode costs under
   GQA_FLOOR_MS a present: a loading screen's near-empty presents switched one run to one thread at its start, with
   1.2 ms against 6.1 ms, and it ran the race there for most of a minute. Two wins in a row change the choice. A probe
   that loses doubles hold, up to GQA_HOLD_MAX. The changes happen between records at the first queue after a present,
   never inside a frame's record */
#define GQA_HOLD     600u
#define GQA_HOLD_MAX 4800u
#define GQA_MEASURE  60u
#define GQA_WARM     10u
#define GQA_FLOOR_MS 2.0
#if defined(__OHOS__)
/* A one-thread trial can serialize two busy stages for 70 frames. Stop a sustained loss in two
   disjoint samples. Never elect a new mode from a short sample or treat a scene change as a loss. */
#define GQA_CHECK 12u
#endif
static struct {
    u64 seen;  /* g_gq.presents at the last look */
    u64 until; /* the phase ends at this present */
    u64 p0, busy0, run0;
    double before_ms, probe_ms;
#if defined(__OHOS__)
    u64 check_at, check_busy;
    double last_ms;
#endif
    u32 hold, wins;
    /* 0 the chosen mode, 1 its measure before, 2 the other mode's warm-up, 3 its measure, 4 the chosen mode's warm-up,
       5 its measure after */
    int phase;
} g_gqa;
static void gqa_mark(u64 p) {
    g_gqa.p0 = p;
    g_gqa.busy0 = gpu_thread_busy_ns();
    g_gqa.run0 = atomic_load_explicit(&g_gq.run_ns, memory_order_relaxed);
}
static double gqa_cost(u64 p) {
    u64 busy = gpu_thread_busy_ns() - g_gqa.busy0, run = atomic_load_explicit(&g_gq.run_ns, memory_order_relaxed) - g_gqa.run0;
    u64 c = g_gq.on && run > busy ? run : busy;
    return p > g_gqa.p0 ? (double)c / 1e6 / (double)(p - g_gqa.p0) : 0;
}
static const char* gqa_name(int on) { return on ? "two threads" : "one thread"; }
static void gq_auto(void) {
    u64 p = atomic_load_explicit(&g_gq.presents, memory_order_relaxed);
    if (p == g_gqa.seen) return;
    g_gqa.seen = p;
    if (!g_gqa.hold) g_gqa.hold = GQA_HOLD, g_gqa.until = GQA_HOLD;
#if defined(__OHOS__)
    /* Eight full batches per frame already keep the renderer busy. Don't serialize it with
       the front end for a trial here. Reuse the half-second work sample, so a single hitch
       cannot force a switch. A light scene may have elected one thread before the load rose. */
    if (!g_gq.on || g_gqa.phase || g_gqa.wins || p >= g_gqa.until) {
        const int64_t work = snx_ohos_perf_recent_work();
        if (work >= 8 * 256) {
            if (!g_gq.on) gq_mode(1);
            g_gqa.phase = 0, g_gqa.wins = 0, g_gqa.hold = GQA_HOLD;
            g_gqa.until = p + g_gqa.hold;
            LOG("gpu: gpu_split=auto: heavy at %llu (%lld draws+dispatches/present), keep two threads\n",
                (unsigned long long)p, (long long)work);
            return;
        }
    }
    /* Presents may advance by more than one between queues. Use actual spans and keep checking
       after an inconclusive first pair. A single pipeline hitch cannot trip both samples. */
    if (g_gqa.phase == 3 && !g_gq.on && p < g_gqa.until && p - g_gqa.check_at >= GQA_CHECK) {
        const u64 busy = gpu_thread_busy_ns();
        const double cost = (double)(busy - g_gqa.check_busy) / 1e6 / (double)(p - g_gqa.check_at);
        const double mean = (double)(busy - g_gqa.busy0) / 1e6 / (double)(p - g_gqa.p0);
        const double loss = 1.10 * g_gqa.before_ms;
        if (g_gqa.last_ms > loss && cost > loss && mean > loss) {
            g_gqa.probe_ms = mean;
            gq_mode(1);
            g_gqa.phase = 4, g_gqa.until = p + GQA_WARM;
            LOG("gpu: split short probe at %llu: %.3f and %.3f ms vs %.3f ms, back to two threads (n=%llu)\n",
                (unsigned long long)p, g_gqa.last_ms, cost, g_gqa.before_ms, (unsigned long long)(p - g_gqa.p0));
            return;
        }
        g_gqa.last_ms = cost;
        g_gqa.check_busy = busy;
        g_gqa.check_at = p;
    }
#endif
    if (p < g_gqa.until) return;
    switch (g_gqa.phase) {
        case 0:
            gqa_mark(p);
            g_gqa.phase = 1, g_gqa.until = p + GQA_MEASURE;
            break;
        case 1:
            g_gqa.before_ms = gqa_cost(p);
            if (g_gqa.before_ms < GQA_FLOOR_MS) { /* too light to tell: the same hold again */
                g_gqa.phase = 0, g_gqa.until = p + g_gqa.hold;
                break;
            }
            gq_mode(!g_gq.on);
            g_gqa.phase = 2, g_gqa.until = p + GQA_WARM;
            break;
        case 2:
        case 4:
            gqa_mark(p);
#if defined(__OHOS__)
            g_gqa.last_ms = 0;
            g_gqa.check_at = p;
            g_gqa.check_busy = g_gqa.busy0;
#endif
            g_gqa.phase++, g_gqa.until = p + GQA_MEASURE;
            break;
        case 3:
            g_gqa.probe_ms = gqa_cost(p);
            gq_mode(!g_gq.on);
            g_gqa.phase = 4, g_gqa.until = p + GQA_WARM;
            break;
        default: {
            const double before = g_gqa.before_ms, after = gqa_cost(p), probe = g_gqa.probe_ms;
            const double lo = before < after ? before : after, hi = before < after ? after : before;
            const char *chosen = gqa_name(g_gq.on), *other = gqa_name(!g_gq.on);
            g_gqa.phase = 0;
            if (hi > lo * 1.25) { /* the scene moved across the probe: neither a win nor a loss */
                LOG("gpu: gpu_split=auto: %.3f ms a present on %s between %.3f and %.3f ms on %s: unsettled, again "
                    "later\n",
                    probe, other, before, after, chosen);
                g_gqa.until = p + g_gqa.hold;
                break;
            }
            const int win = probe < before * 0.95 && probe < after * 0.95;
            g_gqa.wins = win ? g_gqa.wins + 1 : 0;
            if (g_gqa.wins >= 2) {
                gq_mode(!g_gq.on);
                g_gqa.wins = 0;
                g_gqa.hold = GQA_HOLD;
                LOG("gpu: gpu_split=auto: %.3f ms a present on %s against %.3f and %.3f ms on %s: it runs on %s from "
                    "now\n",
                    probe, other, before, after, chosen, other);
            } else {
                if (!win) g_gqa.hold = g_gqa.hold * 2 < GQA_HOLD_MAX ? g_gqa.hold * 2 : GQA_HOLD_MAX;
                LOG("gpu: gpu_split=auto: %.3f ms a present on %s against %.3f and %.3f ms on %s: %s\n", probe, other,
                    before, after, chosen, win ? "a win, one more to change" : "it stays");
            }
            g_gqa.until = p + g_gqa.hold;
        }
    }
}
/* room for a record of payload bytes, its header filled: it doesn't wrap, a filler record takes the ring's end */
static GqRecord* gq_put(u32 kind, u64 gva, u64 size) {
    u64 bytes = (sizeof(GqRecord) + size + GQ_ALIGN - 1) & ~(u64)(GQ_ALIGN - 1);
    if (bytes > GQ_RING / 4) return NULL; /* too big for the ring: the caller runs it after the queue */
    if (!g_gq.ring) {
        if (!(g_gq.ring = (u8*)malloc(GQ_RING))) return NULL;
        if (g_settings.gpu_split) {
            atomic_store_explicit(&g_gq.split, 1, memory_order_relaxed);
            if (plat_thread(gq_thread, NULL, 1u << 20)) {
                char why[256];
                fatal("gpu: could not start the renderer thread: %s\n", snx_os_error(why, sizeof why));
            }
            g_gq.started = g_gq.on = 1;
            LOG("gpu: gpu_split=%s: the renderer sets up draws on a thread of its own%s\n",
                g_settings.gpu_split == 2 ? "auto" : "1",
                g_settings.gpu_split == 2 ? ", or on this one where that measures faster" : "");
        }
    }
    if (g_settings.gpu_split == 2 && g_gq.started) gq_auto();
    u64 at = gq_head() % GQ_RING;
    if (at + bytes > GQ_RING) { /* the ring's end: a filler record to it, and this one from the ring's start */
        u64 fill = GQ_RING - at;
        gq_wait(gq_room, fill, GQW_ROOM);
        GqRecord* f = (GqRecord*)(g_gq.ring + at);
        *f = (GqRecord){GQ_SKIP, (u32)fill, ++g_gq.queued, 0, 0};
        gq_publish(gq_head() + fill);
        if (!g_gq.on) gq_drain();
        at = 0;
    }
    gq_wait(gq_room, bytes, GQW_ROOM);
    GqRecord* r = (GqRecord*)(g_gq.ring + at);
    *r = (GqRecord){kind, (u32)bytes, ++g_gq.queued, gva, size};
    return r;
}
static void gq_commit(const GqRecord* r) {
    gq_publish(gq_head() + r->bytes);
    if (!g_gq.on) gq_drain(); /* without the renderer thread the records run here */
}
int gq_queues(void) { return gpu_on_thread() && !t_gq_run && !t_gq_direct; }
void gq_direct(int on) { t_gq_direct = on; }
/* a write record of kind (GQ_WRITE or GQ_WRITE_CB), or the write now after the queue when it is too big */
static void gq_write_kind(u32 kind, u64 gva, const void* src, u64 size) {
    GqRecord* r = gq_put(kind, gva, size);
    if (!r) {
        gq_drain();
        if (kind == GQ_WRITE_CB)
            gmem_write_cb_now(gva, src, size);
        else
            gmem_write_now(gva, src, size);
        return;
    }
    memcpy(r + 1, src, (size_t)size);
    gq_mark(gva, size, r->fence);
    gq_recent_add(gva, size, r->fence, gq_head(), 1);
    gq_commit(r);
}
void gq_write(u64 gva, const void* src, u64 size) { gq_write_kind(GQ_WRITE, gva, src, size); }
void gq_write_cb(u64 gva, const void* src, u64 size) { gq_write_kind(GQ_WRITE_CB, gva, src, size); }
void gq_release(u64 gva, const void* data, u32 len) {
    GqRecord* r = gq_put(GQ_RELEASE, gva, len);
    if (!r) {
        gq_drain();
        gpu_release_write_now(gva, data, len);
        return;
    }
    memcpy(r + 1, data, len);
    gq_mark(gva, len, r->fence);
    gq_recent_add(gva, len, r->fence, gq_head(), 1); /* its payload, as release_read gives it */
    gq_commit(r);
}
void gq_release_ticks(u64 gva) {
    GqRecord* r = gq_put(GQ_RELEASE_TICKS, gva, 0);
    if (!r) {
        gq_drain();
        gpu_release_ticks_now(gva);
        return;
    }
    gq_mark(gva, 8, r->fence);
    gq_recent_add(gva, 8, r->fence, gq_head(), 0); /* nothing to forward: the record makes its bytes as it runs */
    gq_commit(r);
}
void gq_release_stamp(u64 gva, const void* data, int top) {
    GqRecord* r = gq_put(top ? GQ_RELEASE_STAMP_TOP : GQ_RELEASE_STAMP, gva, 16);
    if (!r) {
        gq_drain();
        gpu_release_stamp_ticked(gva, data, top);
        return;
    }
    memcpy(r + 1, data, 16);
    gq_mark(gva, 16, r->fence);
    /* its first 8 bytes go as they are; the ticks after them are the record's to make as it runs */
    gq_recent_add(gva, 8, r->fence, gq_head(), 1);
    gq_recent_add(gva + 8, 8, r->fence, gq_head(), 0);
    gq_commit(r);
}
void gq_i2m_block(const GpuI2m* t, u64 at, u64 size) {
    GqRecord* r = gq_put(GQ_I2M_BLOCK, t->regs.dest.address, sizeof t->regs + t->copy_size);
    if (!r) {
        gq_drain();
        gpu_i2m_block_now(t);
        return;
    }
    memcpy(r + 1, &t->regs, sizeof t->regs);
    memcpy((u8*)(r + 1) + sizeof t->regs, t->inner_buffer, t->copy_size);
    gq_mark(at, size, r->fence);
    gq_recent_add(at, size, r->fence, gq_head(), 0);
    gq_commit(r);
}
/* the highest fence of a queued write over a page of [gva, gva + size), or higher where pages share a slot */
static u64 gq_written(u64 gva, u64 size) {
    u64 first = gva >> 12, last = (gva + size - 1) >> 12, need = 0;
    if (last - first >= (1u << GQ_SLOT_BITS)) last = first + (1u << GQ_SLOT_BITS) - 1;
    for (u64 p = first; p <= last; p++)
        if (g_gq.written[gq_slot(p)] > need) need = g_gq.written[gq_slot(p)];
    return need;
}
/* the front end's read of [gva, gva + size): 1 when dst took its bytes from a queued write, else after the waits it
   needs memory holds them. dst NULL: only the waits */
static int gq_read(u64 gva, void* dst, u64 size) {
    if (!size || !gq_queues()) return 0;
    u64 done = atomic_load_explicit(&g_gq.done, memory_order_acquire);
    if (done == g_gq.queued) return 0;
    /* no write over these pages that hasn't run: nothing to wait for or forward. Else no write newer than need is
       over these bytes, so the scans below start at the newest write of fence need or lower. Each read scanned
       every write not run before (thousands while the renderer thread is behind), and that was about half of the
       front end's time in one game */
    u64 need = gq_written(gva, size);
    if (need <= done) return 0;
    if (g_gq_lost <= done) { /* the list holds every write not run yet: the newest over these bytes decides */
        u32 n = g_gq_recent_n < GQ_RECENT ? g_gq_recent_n : GQ_RECENT, skip = 0, hi = n;
        /* the fences in the list grow with its order: skip, the count of the newest entries above need */
        while (skip < hi) {
            u32 mid = skip + (hi - skip) / 2;
            if (g_gq_recent[(g_gq_recent_n - 1 - mid) % GQ_RECENT].fence > need) skip = mid + 1;
            else hi = mid;
        }
        /* every write over the bytes still in the ring: memory's bytes, then each write's over them, oldest first.
           One game builds each compute launch's description from several small writes just before the launch */
        if (dst && size <= 4096) {
            u32 over[64], nover = 0, all = 1;
            for (u32 i = skip; i < n; i++) {
                u32 k = (g_gq_recent_n - 1 - i) % GQ_RECENT;
                const GqRecent* e = &g_gq_recent[k];
                if (e->fence <= done) break;
                if (gva >= e->gva + e->size || e->gva >= gva + size) continue;
                if (!e->fwd || gq_head() - e->at > GQ_RING - GQ_RING / 4 || nover == 64) {
                    all = 0;
                    break;
                }
                over[nover++] = k;
            }
            if (all && !nover) return 0;
            if (all) {
                gmem_read_quiet(gva, dst, size);
                while (nover--) {
                    const GqRecent* e = &g_gq_recent[over[nover]];
                    u64 lo = gva > e->gva ? gva : e->gva, hi = gva + size < e->gva + e->size ? gva + size : e->gva + e->size;
                    const GqRecord* r = (const GqRecord*)(g_gq.ring + e->at % GQ_RING);
                    memcpy((u8*)dst + (lo - gva), (const u8*)(r + 1) + (lo - e->gva), (size_t)(hi - lo));
                }
                return 1;
            }
        }
        for (u32 i = skip; i < n; i++) {
            const GqRecent* e = &g_gq_recent[(g_gq_recent_n - 1 - i) % GQ_RECENT];
            if (e->fence <= done) break;
            if (gva >= e->gva + e->size || e->gva >= gva + size) continue;
            if (dst && e->fwd && gva >= e->gva && gva + size <= e->gva + e->size &&
                gq_head() - e->at <= GQ_RING - GQ_RING / 4) {
                const GqRecord* r = (const GqRecord*)(g_gq.ring + e->at % GQ_RING);
                memcpy(dst, (const u8*)(r + 1) + (gva - e->gva), (size_t)size);
                return 1;
            }
            gq_wait(gq_done_by, e->fence, GQW_READ); /* every older write is done by then too */
            return 0;
        }
        return 0;
    }
    gq_wait(gq_done_by, need, GQW_READ);
    return 0;
}
void gq_read_wait(u64 gva, u64 size) { gq_read(gva, NULL, size); }
int gq_forward(u64 gva, void* dst, u64 size) { return gq_read(gva, dst, size); }
void* gq_call_begin(GqFn fn, u64 bytes) {
    u64 at = 0;
    memcpy(&at, &fn, sizeof fn);
    g_gq.open = gq_put(GQ_CALL, at, bytes);
    if (g_gq.open) return g_gq.open + 1;
    /* too big for the ring: its bytes on the heap, and the call runs after every record before it */
    g_gq.big = malloc(bytes ? (size_t)bytes : 1);
    if (!g_gq.big) fatal("gpu: out of memory for a queued call of %llu bytes\n", (unsigned long long)bytes);
    g_gq.big_fn = fn;
    g_gq.big_bytes = bytes;
    return g_gq.big;
}
void gq_call_end(void) {
    if (g_gq.open) {
        GqRecord* r = g_gq.open;
        g_gq.open = NULL;
        gq_commit(r);
        return;
    }
    gq_drain();
    t_gq_run = 1;
    g_gq.big_fn(g_gq.big, g_gq.big_bytes);
    t_gq_run = 0;
    free(g_gq.big);
    g_gq.big = NULL;
}
void gq_call(GqFn fn, const void* arg, u64 bytes) {
    void* p = gq_call_begin(fn, bytes);
    if (bytes) memcpy(p, arg, (size_t)bytes);
    gq_call_end();
}
