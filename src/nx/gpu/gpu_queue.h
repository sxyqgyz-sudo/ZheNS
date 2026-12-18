/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The queue from the GPU front end to the renderer's side (gpu_queue.c): the front end's writes to guest memory go
   into it in their order with the draws, so a draw that the renderer sets up later reads memory as the front end left
   it at that draw. Each record has a sequence number, its fence: the front end waits only for the fence of the record
   that it needs, never for the whole queue */
#ifndef SNX_GPU_QUEUE_H
#define SNX_GPU_QUEUE_H

#include "nx/gpu/gpu.h"

/* 1 when this thread's guest writes go into the queue: the front end's thread, outside the queue's own records */
int gq_queues(void);
/* on: this thread now holds the renderer's lock (vk/device.c's vk_lock), and so runs renderer code, as the renderer's
   side does. Its guest memory writes and reads then go to memory at once, not through the queue. The front end calls
   the renderer only once the queue is empty (gpu_renderer_now), and a wait on the renderer's side under the lock is a
   deadlock: the renderer's side needs the lock to run what is queued (gmem_before_write) */
void gq_direct(int on);
/* a write of size bytes at src to guest memory at gva, a release (gpu_release_write) and a block linear
   inline-to-memory upload over [at, at + size), each in its place in the queue */
void gq_write(u64 gva, const void* src, u64 size);
/* the same for a constant buffer upload, which gmem_write_cb_now stamps with gpu_mem_written_cb */
void gq_write_cb(u64 gva, const void* src, u64 size);
void gq_release(u64 gva, const void* data, u32 len);
/* a release of the GPU's timestamp, 8 bytes at gva, read as the record runs (gpu_release_ticks_now): the front end's
   reads of those bytes wait for it, as its value is not known until then */
void gq_release_ticks(u64 gva);
/* a timestamp report (gpu_release_stamp): the renderer takes its timestamp where the record runs, after the draws
   queued before it, and the ticks at offset 8 are read then too (gpu_release_stamp_ticked) */
void gq_release_stamp(u64 gva, const void* data, int top);
void gq_i2m_block(const GpuI2m* t, u64 at, u64 size);
/* the front end's read of [gva, gva + size): it waits for the fences of the writes queued over those pages */
void gq_read_wait(u64 gva, u64 size);
/* the front end's read served from the newest queued write that holds all of [gva, gva + size): 1 when it did, and
   the read needs no wait. 0 when no such write is queued */
int gq_forward(u64 gva, void* dst, u64 size);
/* every queued record done, for the front end's points that need the whole renderer side */
int gq_on_renderer(void);
void gq_drain_at(const char* file, int line);
#define gq_drain() gq_drain_at(__FILE__, __LINE__) /* counted by where it is asked (the stats line) */
void gq_stats_log(u64 presents); /* the stats line's: the front end's waits and the renderer thread's runs */
void gq_present(void);           /* the renderer presented (any thread): gpu_split=2 measures by presents */
#if defined(__OHOS__)
u64 gq_renderer_idle_ns(void); /* between runs of the split renderer on this thread, zero on other threads */
/* Host observations from the present submit to the first work check. Only the NVN marks can race the renderer. */
enum { GQ_FEED_SYNC, GQ_FEED_SHOWN, GQ_FEED_PACE, GQ_FEED_WAIT_RETURN, GQ_FEED_ACQUIRE, GQ_FEED_FINISH,
       GQ_FEED_SUBMIT, GQ_FEED_RETURN, GQ_FEED_RESUME, GQ_FEED_PRIOR_WAIT, GQ_FEED_PRIOR_INCR,
       GQ_FEED_WAIT, GQ_FEED_INCR, GQ_FEED_SCAN, GQ_FEED_SNAPSHOT, GQ_FEED_N };
enum { GQ_WAIT_ENTER, GQ_WAIT_REACHED, GQ_WAIT_DIRECT, GQ_WAIT_PRIOR, GQ_WAIT_PRESENT, GQ_WAIT_N };
void gq_feed_wait_count(int block, u32 kind, u64 gate);
void gq_feed_mark(u32 step);
void gq_feed_begin(u64 gate);
void gq_feed_sync(u32 id, u32 value);
enum { GL_BUF, GL_CMP, GL_LOG, GL_WRITE, GL_RUNS, GL_IMG_TESTS, GL_RT, GL_BYTES, GL_DATA, GL_NOTE, GL_N };
typedef struct {
    u64 waited_for, observed, locked, computed, landed, published;
    u64 part[GL_N];
} GqLand;
extern _Thread_local u64* gq_land_part;
void gq_feed_increment(u64 gate, const GqLand* t, u32 id, u32 value);
void gq_feed_sample(u64 present, u64 check, u32* us, u64 passes);
void gq_feed_log(u32 end);
#endif
/* A call of the renderer's side: fn runs with a copy of the bytes the front end puts at the pointer that
   gq_call_begin returns, in the call's place in the queue. The front end fills them, then calls gq_call_end */
typedef void (*GqFn)(const void* arg, u64 bytes);
void* gq_call_begin(GqFn fn, u64 bytes);
void gq_call_end(void);
/* a call with arg's bytes as they are */
void gq_call(GqFn fn, const void* arg, u64 bytes);

/* the work of each record, and the front end's thread, in gpu.c */
int gpu_on_thread(void);
int gmem_write_now(u64 gva, const void* src, u64 size);
int gmem_write_cb_now(u64 gva, const void* src, u64 size);
/* guest memory read as it is, with no wait and nothing landed */
void gmem_read_quiet(u64 gva, void* dst, u64 size);
void gpu_release_write_now(u64 gva, const void* data, u32 len);
void gpu_release_ticks_now(u64 gva);
void gpu_release_stamp_ticked(u64 gva, const void* data, int top);
void gpu_i2m_block_now(const GpuI2m* t);

#endif
