/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The write logs of compute programs, a dispatch's own: the bytes each store wrote (shader.h's SNX_VKB_WPAGES,
   SH_WLOG_*), which the renderer lands in guest memory, and no others. Kept in pools, of two kinds:
   - Host memory the GPU writes, where there is no GPU mirror (mirror.c) or a dispatch doesn't take it: the CPU reads
     it, and clears it when it goes back, where it was written (the windows its flags give), so that a dispatch costs
     what its stores wrote, not the 16 MiB an Ounce program's storage buffer is bound as.
   - The GPU's own memory, for a dispatch in the mirror (vk_wlog_get_gpu), whose log only the GPU reads (the mirror's
     fold): cleared on the GPU after the fold (vk_wlog_clear). On a discrete GPU every store of a program writes its
     log, a store and an atomic OR, and in host memory each crossed the bus: one game's upscaler program took 47 ms of
     an RTX 5080's time a dispatch for 0.14 ms with the log in its own memory, and the folds, which read the logs,
     14 ms each for 0.3 ms.
   All under vk_lock, or the GPU thread's before it shares any */
#include <stdlib.h>
#include <string.h>
#include "common/utilities/bits.h"
#include "nx/gpu/shader/shader.h"
#include "nx/runtime/platform/log.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/writelog.h"
#include "nx/gpu/vk/ledger.h"
#include "nx/gpu/vk/descriptors.h"

/* the u64 words of a part's mark: a bit for each of its windows */
#define WLOG_MARK_WORDS (SH_WPAGE_SLOT / 64)
struct VkWriteLog {
    VkBuffer buf;
    DevMem mem;
    u32* w;
    u32 parts, refs, capacity, slot; /* capacity in bytes, slot in the free list */
    u32 layout[32]; /* compact logs only: flag base in words and last window for each part */
    int compact;
    int gpu;                    /* in the GPU's memory, unmapped: only the GPU reads it, and clears it (vk_wlog_clear) */
    int seen;  /* invalidated since the GPU wrote it: its words are the GPU's to the host */
    u32 freed; /* the present it went back to the pool at, for vk_wlog_trim */
    struct VkWriteLog* next;
    /* In host memory, what the last unref clears: the windows of each part that vk_wlog_runs
       read (scanned), and of those the ones with a flag (mark, WLOG_MARK_WORDS a part). A store past the range its
       reader reads sets a flag past the windows read (write_log.c clamps the window, and does not bound it by the
       binding), and a part no reader read has flags too: the windows past scanned are read again at the unref */
    u16 scanned[16];
    u64 mark[];
};

/* Fixed-stride host and GPU logs by part count, compact host logs by byte capacity. */
static VkWriteLog* g_free[3][16];
/* The logs in the GPU's memory that are clear again: their work is recorded, and so is the clear after its fold
   (vk_wlog_ready). One for each count of parts, with a reference, given to the next dispatch in the mirror, which is
   recorded after that clear in the same stream of commands (the graphics queue's). One game's frame has some 230
   dispatches in the mirror, and each took a log of its own and held it until its submission was done: up to 830 MB of
   the device's memory for logs that were clear a few commands after they were written */
static struct {
    VkWriteLog* log;
    u32 used; /* the present it was last given out at */
} g_ready[16];
static struct {
    u64 made, in_use, bytes, windows, cleared, again;
    u64 unrefs, scanned; /* the host logs cleared at their last unref, and the window flags those clears read */
#if defined(__OHOS__)
    u64 bound, fixed_bytes, bound_bytes, initialized;
#endif
} g_wlog;

static u64 log_bytes(u32 parts) { return (u64)parts * SH_WLOG_PART * 4; }
static u32 log_cap_parts(u32 parts) {
#if defined(__OHOS__)
    const u32 q = (parts + 3u) & ~3u;
    return q > 16u ? 16u : q;
#else
    return parts;
#endif
}

/* Releases idle free write logs across all buckets, oldest-freed first, up to want_bytes (~0ull for all). */
u64 vk_wlog_trim_urgent(u64 want_bytes) {
    u64 freed = 0;
    if (!want_bytes) return 0;
    for (u32 p = 0; p < 16 && freed < want_bytes; p++) {
        if (g_ready[p].log && g_ready[p].log->refs == 1 && g_ready[p].used != g_vk_present) {
            vk_wlog_unref(g_ready[p].log);
            g_ready[p].log = NULL;
        }
    }
    while (freed < want_bytes) {
        VkWriteLog** oldest_pp = NULL;
        u32 best_age = 0;
        for (int b = 0; b < 48; b++) {
            VkWriteLog** pp = &g_free[b / 16][b % 16];
            if (!*pp) continue;
            while ((*pp)->next) pp = &(*pp)->next; /* tail of LIFO free list is the oldest */
            const u32 age = (u32)(g_vk_present - (*pp)->freed) + 1u;
            if (!oldest_pp || age > best_age ||
                (age == best_age && (*pp)->capacity > (*oldest_pp)->capacity)) {
                oldest_pp = pp;
                best_age = age;
            }
        }
        if (!oldest_pp) break;
        VkWriteLog* victim = *oldest_pp;
        *oldest_pp = NULL;
        const u64 sz = victim->capacity;
        vk_mem_untrack(victim->mem);
        vk_devmem_buffer_destroy(victim->buf, victim->mem);
        g_wlog.bytes = g_wlog.bytes >= sz ? g_wlog.bytes - sz : 0;
        free(victim);
        freed += sz;
    }
    if (freed) (void)vk_devmem_release_empty_blocks();
    return freed;
}

static VkWriteLog* log_get(u32 parts, int gpu, u32 packed_bytes) {
    if (!parts || parts > 16) return NULL;
    const u32 cap_parts = log_cap_parts(parts);
    u32 slot = cap_parts - 1, alloc_bytes = (u32)log_bytes(cap_parts);
    const int pool = packed_bytes ? 2 : gpu;
    if (packed_bytes) {
        /* 64 KiB through 2 MiB, then multiples of 4 MiB up to the full 16 bindings. */
        if (packed_bytes <= (2u << 20)) {
            slot = 32 - snx_clz32((packed_bytes - 1) >> 16);
            alloc_bytes = (64u << 10) << slot;
        } else {
            u32 blocks = (packed_bytes + (4u << 20) - 1) >> 22;
            slot = 5 + blocks;
            alloc_bytes = blocks << 22;
        }
    }
    VkWriteLog* l = NULL;
#if defined(__OHOS__)
    for (u32 p = slot; p < 16u; p++) {
        if (g_free[pool][p]) {
            l = g_free[pool][p];
            g_free[pool][p] = l->next;
            break;
        }
    }
#else
    l = g_free[pool][slot];
    if (l) {
        g_free[pool][slot] = l->next;
    } else if (!gpu) {
        const u32 max_p = cap_parts + 4u <= 16u ? cap_parts + 4u : 16u;
        for (u32 p = cap_parts; p < max_p; p++) {
            if (g_free[0][p]) {
                l = g_free[0][p];
                g_free[0][p] = l->next;
                break;
            }
        }
    }
#endif
    if (!l) {
        l = calloc(1, sizeof *l + (gpu ? 0 : sizeof *l->mark * WLOG_MARK_WORDS * (packed_bytes ? 16 : cap_parts)));
        if (!l) return NULL;
        u32 fam[2] = {g_vk.gfx_family, g_vk.compute_family};
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                  .size = alloc_bytes,
                                  /* a copy source for the tests that read one back */
                                  .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                           VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  /* both queues write logs, one at a time, without ownership transfers */
                                  .sharingMode =
                                      fam[0] != fam[1] ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
                                  .queueFamilyIndexCount = fam[0] != fam[1] ? 2 : 0,
                                  .pQueueFamilyIndices = fam};
        /* host memory: on Maleoon UMA, HOST_CACHED (type 1) is non-coherent and forces ~2 GB/f of kernel
           __pi___inval_cache_range / flush calls across 40x 24.8 MiB logs per frame; prefer HOST_COHERENT DM_WINDOW
           just like XRING_BACK (cmd.c) and fall back to DM_CACHED if unavailable. */
        DevMemWant aci = {.at = DM_CACHED, .mapped = 1, .brief = 1};
        if (gpu) {
            aci = (DevMemWant){.at = DM_DEVICE, .brief = 1};
        }
#if defined(__OHOS__)
        else if (g_vk.mem_model == VK_MEM_UMA) {
            aci = (DevMemWant){.at = DM_WINDOW, .need = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, .mapped = 1, .brief = 1};
        }
        /* Large logs leave tail holes inside 32 MiB shared blocks;
           giving them reusable own memory eliminates sub-block tail holes while own_keep recycles them in O(1). */
        if (alloc_bytes > log_bytes(4)) aci.own = 1;
#endif
        DevMemInfo info;
        VkResult r = vk_buffer_create(&bci, &aci, &l->buf, &l->mem, &info);
#if defined(__OHOS__)
        if (r != VK_SUCCESS && !gpu && aci.at != DM_CACHED) {
            aci = (DevMemWant){.at = DM_CACHED, .mapped = 1, .brief = 1, .own = alloc_bytes > log_bytes(4)};
            r = vk_buffer_create(&bci, &aci, &l->buf, &l->mem, &info);
        }
#endif
        if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) {
            /* Emergency lossless reclamation: retire finished submissions, drop idle write logs, and evict cold
               lossless textures/buffers (force=0 preserves persistent GPU render targets with no guest copy). */
            vk_poll_land_done();
            (void)vk_wlog_trim_urgent(~0ull);
            (void)vk_own_make_room();
            vk_mem_trim(alloc_bytes, 0);
            (void)vk_devmem_release_empty_blocks();
            r = vk_buffer_create(&bci, &aci, &l->buf, &l->mem, &info);
            if ((r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) && !gpu) {
                aci.at = DM_HOST;
                r = vk_buffer_create(&bci, &aci, &l->buf, &l->mem, &info);
            }
        }
        if (r != VK_SUCCESS) {
            if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) {
                WARN_LIMIT(16, "vulkan: write log (%u parts, %llu KiB) allocation failed after emergency trim: %s (%d)\n",
                           parts, (unsigned long long)(alloc_bytes >> 10), snx_vk_result_str(r), (int)r);
            } else {
                (void)VK_OK(r);
            }
            free(l);
            return NULL;
        }
        vk_mem_track(l->mem, VK_OWN_WRITELOG);
        l->capacity = alloc_bytes;
        l->slot = slot;
        l->compact = packed_bytes != 0;
        l->gpu = gpu;
        if (gpu) {
            /* cleared on the GPU, before the work it is given to */
            VkCommandBuffer cb;
            vk_render_end();
            cb = vk_cmd();
            rec_CmdFillBuffer(cb, l->buf, 0, VK_WHOLE_SIZE, 0);
            VkMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                  .srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT,
                                  .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                  .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                  .dstAccessMask =
                                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
            VkDependencyInfo d = {
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &b};
            rec_CmdPipelineBarrier2(cb, &d);
        } else {
            l->w = info.ptr;
            memset(l->w, 0, alloc_bytes); /* the only time it is cleared whole */
#if defined(__OHOS__)
            if (packed_bytes) g_wlog.initialized += alloc_bytes;
#endif
            if (!VK_OK(vk_devmem_flush(l->mem, 0, VK_WHOLE_SIZE)))
                fatal("vulkan: a write log stayed unflushed");
        }
        g_wlog.made++;
        g_wlog.bytes += alloc_bytes;
    }
    l->parts = parts;
    l->refs = 1;
    l->seen = 0;
    l->next = NULL;
    g_wlog.in_use++;
    return l;
}
VkWriteLog* vk_wlog_get(u32 parts) { return log_get(parts, 0, 0); }
#if defined(__OHOS__)
VkWriteLog* vk_wlog_get_bound(u32 parts, const u32* windows) {
    /* Header followed by [coarse, flags, masks] per binding. Keep the full flag prefix for wlog_merge.comp.
       Each flag base is 256-byte aligned, including after a single window's 512-byte mask. */
    u32 layout[32], words = 64;
    for (u32 i = 0; i < parts; i++) {
        layout[2 * i] = words + SH_WLOG_COARSE;
        layout[2 * i + 1] = windows[i] - 1;
        words += SH_WLOG_COARSE + SH_WPAGE_SLOT + windows[i] * SH_WLOG_MASK;
    }
    VkWriteLog* l = log_get(parts, 0, words * 4);
    if (!l) return NULL;
    g_wlog.bound++;
    g_wlog.fixed_bytes += log_bytes(log_cap_parts(parts));
    g_wlog.bound_bytes += l->capacity;
    const u32 bytes = parts * 2 * sizeof(u32);
    memcpy(l->layout, layout, bytes);
    memcpy(l->w, layout, bytes);
    if (!VK_OK(vk_devmem_flush(l->mem, 0, bytes))) fatal("vulkan: write log header stayed unflushed");
    return l;
}
#endif
VkWriteLog* vk_wlog_get_gpu(u32 parts) {
    if (parts && parts <= 16 && g_ready[parts - 1].log) {
        VkWriteLog* l = g_ready[parts - 1].log;
        l->refs++;
        g_ready[parts - 1].used = g_vk_present;
        g_wlog.again++;
        return l;
    }
    return log_get(parts, 1, 0);
}
void vk_wlog_ready(VkWriteLog* l) {
    if (!l->gpu) return;
    if (g_ready[l->parts - 1].log != l) {
        if (g_ready[l->parts - 1].log) vk_wlog_unref(g_ready[l->parts - 1].log);
        g_ready[l->parts - 1].log = l;
        l->refs++;
    }
    g_ready[l->parts - 1].used = g_vk_present;
}
int vk_wlog_on_gpu(const VkWriteLog* l) { return l->gpu; }
void vk_wlog_clear(VkCommandBuffer cb, VkWriteLog* l, u32 cleared) {
    /* after its readers (the fold's dispatches), and before any later work that writes it again: the barrier after the
       fills is the one every later dispatch that takes the log from the pool comes after. A part the folds left clear
       needs no fill: filling every part wrote 2 MiB each after each dispatch in the mirror, where the folds clear the
       windows written */
    VkMemoryBarrier2 b[2] = {
        {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
         .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT,
         .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT},
        {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         .srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
         .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
         .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT}};
    VkDependencyInfo d = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &b[0]};
    u32 left = ((1u << l->parts) - 1u) & ~cleared; /* 16 parts at most (log_get) */
    if (left) rec_CmdPipelineBarrier2(cb, &d);
    for (u32 p = 0; p < l->parts; p++)
        if (left >> p & 1) rec_CmdFillBuffer(cb, l->buf, (u64)p * SH_WLOG_PART * 4, (u64)SH_WLOG_PART * 4, 0);
    d.pMemoryBarriers = &b[1];
    rec_CmdPipelineBarrier2(cb, &d);
}
VkBuffer vk_wlog_buffer(const VkWriteLog* l) { return l->buf; }
u64 vk_wlog_size(const VkWriteLog* l) { return l->compact ? l->capacity : log_bytes(l->parts); }
static u32 log_base(const VkWriteLog* l, u32 part) {
    return l->compact ? l->layout[2 * part] : part * SH_WLOG_PART;
}
void vk_wlog_ref(VkWriteLog* l) { l->refs++; }

/* the GPU's writes visible to the host, once: every reader runs after the work that wrote it is done */
static void log_see(VkWriteLog* l) {
    if (l->seen) return;
    if (!VK_OK(vk_devmem_invalidate(l->mem, 0, VK_WHOLE_SIZE)))
        fatal("vulkan: a write log could not be read after its work completed");
    l->seen = 1;
}
static void log_free(VkWriteLog* l) {
    VkWriteLog** head = &g_free[l->compact ? 2 : l->gpu][l->slot];
    l->next = *head;
    l->freed = g_vk_present;
    *head = l;
    g_wlog.in_use--;
}
/* The logs free for WLOG_IDLE presents go: the pool keeps what the dispatches in flight lately took, which one game
   peaked at 290 MB of host memory for while loading. The free lists are newest first, so the ones that go are at
   their ends. With the device's memory short (four fifths of the budget in use, where owned.c starts to land kept
   results), they go after WLOG_SHORT presents: a log made again costs an allocation, and the memory it held idle
   cost a texture its place */
#if defined(__OHOS__)
/* Only idle logs can be reclaimed. Keep recently reused compact logs up to the shared byte budget. */
#define WLOG_IDLE  300
#define WLOG_SHORT 30
#define WLOG_CAP_MIN (128ull << 20)
#define WLOG_CAP_MAX (256ull << 20)
#else
#define WLOG_IDLE  600
#define WLOG_SHORT 60
#endif
void vk_wlog_trim(void) {
    u64 usage, budget;
    vk_mem_use(&usage, &budget);
    const int tight = usage >= budget / 5 * 4; /* the sharpest pressure: owned.c lands kept results here */
    u32 idle = tight ? WLOG_SHORT : WLOG_IDLE;
#if defined(__OHOS__)
    u64 wlog_cap = budget / 11;
    if (wlog_cap < WLOG_CAP_MIN) wlog_cap = WLOG_CAP_MIN;
    if (wlog_cap > WLOG_CAP_MAX) wlog_cap = WLOG_CAP_MAX;
    if (tight || g_wlog.bytes > wlog_cap) idle = WLOG_SHORT;
#endif
    for (u32 p = 0; p < 16; p++) /* a clear log no dispatch took for that long goes back to the pool first */
        if (g_ready[p].log && (u32)(g_vk_present - g_ready[p].used) >= idle) {
            vk_wlog_unref(g_ready[p].log);
            g_ready[p].log = NULL;
        }
    for (int p = 0; p < 48; p++) {
        VkWriteLog** pp = &g_free[p / 16][p % 16];
#if defined(__OHOS__)
        int young_kept = 0;
#endif
        while (*pp && (u32)(g_vk_present - (*pp)->freed) < idle) {
            pp = &(*pp)->next;
#if defined(__OHOS__)
            /* Limit fixed-stride pools under pressure. Compact logs are bounded by age and bytes below. */
            if (tight && p < 32 && young_kept++ >= 1) break;
#endif
        }
        while (*pp) {
            VkWriteLog* l = *pp;
            *pp = l->next;
            const u64 sz = l->capacity;
            vk_mem_untrack(l->mem);
            vk_devmem_buffer_destroy(l->buf, l->mem); /* free: no work uses it */
            g_wlog.bytes = g_wlog.bytes >= sz ? g_wlog.bytes - sz : 0;
            free(l);
        }
    }
#if defined(__OHOS__)
    /* If total write-log memory still exceeds wlog_cap after age-based expiry, evict oldest idle free logs down to
       wlog_cap (never touching in-flight logs with refs > 0) so write logs cannot starve textures or RTs. */
    if (g_wlog.bytes > wlog_cap) (void)vk_wlog_trim_urgent(g_wlog.bytes - wlog_cap);
    if (g_vk_present % 600 == 0 && g_wlog.bound) {
        LOG("vulkan: compact write logs: %llu bindings, mean capacity %llu KiB (fixed %llu KiB), "
            "%llu MiB initialized, %llu MiB pooled including in-flight\n",
            (unsigned long long)g_wlog.bound, (unsigned long long)(g_wlog.bound_bytes / g_wlog.bound >> 10),
            (unsigned long long)(g_wlog.fixed_bytes / g_wlog.bound >> 10),
            (unsigned long long)(g_wlog.initialized >> 20), (unsigned long long)(g_wlog.bytes >> 20));
        g_wlog.bound = g_wlog.fixed_bytes = g_wlog.bound_bytes = g_wlog.initialized = 0;
    }
#endif
}
void vk_wlog_put(VkWriteLog* l) {
    if (l && !--l->refs) log_free(l); /* no work recorded with it: clear still */
}
/* the last reference gone, the work that wrote it done: its windows written cleared, and back to the pool. The GPU
   cleared one of its own already (vk_wlog_clear) */
void vk_wlog_unref(VkWriteLog* l) {
    if (!l || --l->refs) return;
    if (l->gpu) {
        log_free(l);
        return;
    }
    log_see(l);
    int cleared = 0;
    g_wlog.unrefs++;
    for (u32 p = 0; p < l->parts; p++) {
        u32* flags = l->w + log_base(l, p);
        u32* masks = flags + SH_WPAGE_SLOT;
        u64* mark = l->mark + (size_t)p * WLOG_MARK_WORDS;
        const u32 scanned = l->scanned[p];
        l->scanned[p] = 0;
        /* the windows read that had a flag: the windows read with none stay clear */
        for (u32 k = 0; k < (scanned + 63) / 64; k++) {
            for (u64 bits = mark[k]; bits; bits &= bits - 1) {
                const u32 j = k * 64 + snx_ctz64(bits);
                flags[j] = 0;
                memset(masks + (size_t)j * SH_WLOG_MASK, 0, SH_WLOG_MASK * 4);
                cleared = 1;
                g_wlog.cleared++;
            }
            mark[k] = 0;
        }
        /* the windows past them, by the coarse words: a store set the word of each 64 windows it set a flag in. A
           group the reads covered whole had its flags marked above, and only its word is cleared. An OR of all 4096
           flags, 64 at a time, was most of the unref's 0.7% of one game's GPU thread, and few groups have a store */
        u32* coarse = l->compact ? flags - SH_WLOG_COARSE : masks + (size_t)SH_WPAGE_SLOT * SH_WLOG_MASK;
        const u32 groups = l->compact ? 1 + l->layout[2 * p + 1] / 64 : SH_WLOG_COARSE;
        for (u32 g = 0; g < groups; g++) {
            if (!coarse[g]) continue;
            coarse[g] = 0;
            cleared = 1;
            const u32 c = g * 64;
            if (c + 64 <= scanned) continue;
            g_wlog.scanned += 64;
            for (u32 j = c; j < c + 64; j++)
                if (flags[j]) {
                    flags[j] = 0;
                    memset(masks + (size_t)j * SH_WLOG_MASK, 0, SH_WLOG_MASK * 4);
                    cleared = 1;
                    g_wlog.cleared++;
                }
        }
    }
    if (cleared && !VK_OK(vk_devmem_flush(l->mem, 0, VK_WHOLE_SIZE)))
        fatal("vulkan: a write log stayed unflushed");
    log_free(l);
}

u32 vk_wlog_runs(VkWriteLog* l, u32 part, u32 size, VkRunFn fn, void* user) {
    if (l->gpu) fatal("vulkan: a write log in the GPU's memory read on the CPU");
    log_see(l);
    const u32* flags = l->w + log_base(l, part);
    const u32* masks = flags + SH_WPAGE_SLOT;
    u32 windows = (u32)(((u64)size + 4095) / 4096), seen = 0;
    const u32 bound = l->compact ? l->layout[2 * part + 1] + 1 : SH_WPAGE_SLOT;
    if (windows > bound) windows = bound;
    u64* mark = l->mark + (size_t)part * WLOG_MARK_WORDS;
    if (windows > l->scanned[part]) l->scanned[part] = (u16)windows; /* the unref's: the flags of these are marked */
    u64 from = 0, to = 0; /* the run being gathered, empty when equal */
    for (u32 j = 0; j < windows; j++) {
        if (!flags[j]) continue;
        mark[j / 64] |= 1ull << (j % 64);
        seen++;
        const u32* m = masks + (size_t)j * SH_WLOG_MASK;
        for (u32 k = 0; k < SH_WLOG_MASK; k++) {
            u32 bits = m[k];
            u64 base = (u64)j * 4096 + (u64)k * 32;
            while (bits) {
                u32 s = snx_ctz32(bits), rest = bits >> s;
                u32 n = snx_ctz32(~rest); /* 32 when rest is all ones, s being 0 then */
                if (n > 32 - s) n = 32 - s;
                u64 a = base + s, b = a + n;
                if (a == to && to != from)
                    to = b; /* goes on from the last */
                else {
                    if (to != from && from < size) fn(user, (u32)from, (u32)(to < size ? to : size));
                    from = a;
                    to = b;
                }
                bits = n + s >= 32 ? 0 : bits & ~(((1u << n) - 1) << s);
            }
        }
    }
    if (to != from && from < size) fn(user, (u32)from, (u32)(to < size ? to : size));
    g_wlog.windows += seen;
    return seen;
}

#include "nx/gpu/vk/wlog_merge_spv.h" /* compiled from wlog_merge.comp by the build (cmake/glsl.cmake) */
typedef struct {
    u32 first, from, to, sadj, dadj;
} MergeParams;
static VkDescriptorSetLayout g_mg_ds;
static VkPipelineLayout g_mg_layout;
static VkPipeline g_mg_pipe;
static void merge_init(void) {
    if (g_mg_pipe) return;
    if (!VK_OK(snx_vk_compute_layouts(g_vk.dev, 3, 0, sizeof(MergeParams), &g_mg_ds, &g_mg_layout)))
        fatal("vulkan: cannot create the write-back merge's descriptor and pipeline layouts");
    if (!VK_OK(snx_vk_compute_pipeline(g_vk.dev, vk_pipeline_cache(), g_mg_layout, wlog_merge_spv, wlog_merge_spv_size,
                                       &g_mg_pipe)))
        fatal("vulkan: cannot create the write-back merge's pipeline");
}
int vk_wlog_merge(VkWriteLog* l, u32 part, u32 from, u32 to, VkBuffer src, u64 src_off, VkBuffer dst, u64 dst_off) {
    if (from >= to) return 1;
    if (part >= l->parts || to > (u64)SH_WPAGE_SLOT * 4096 || ((from | to | src_off | dst_off) & 3)) return 0;
    merge_init();
    u64 a = g_vk.props.limits.minStorageBufferOffsetAlignment;
    if (a < 4) a = 4;
    /* the descriptors start at offsets the device takes: sadj and dadj skip the words before the part's first */
    u64 sb = (src_off + from) & ~(a - 1), db = dst_off & ~(a - 1);
    VkDescriptorSet set = vk_desc_alloc(g_mg_ds);
    if (!set) return 0;
    const u32 windows = l->compact ? l->layout[2 * part + 1] + 1 : SH_WPAGE_SLOT;
    VkDescriptorBufferInfo info[3] = {{src, sb, src_off + to - sb},
                                      {dst, db, dst_off + (to - from) - db},
                                      {l->buf, (u64)log_base(l, part) * 4, (SH_WPAGE_SLOT + windows * SH_WLOG_MASK) * 4}};
    snx_vk_storage_buffers(g_vk.dev, set, info, 3);
    MergeParams p = {from / 4096, from, to, (u32)((src_off + from - sb) / 4), (u32)((dst_off - db) / 4)};
    VkCommandBuffer cb = vk_cmd();
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mg_pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mg_layout, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_mg_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vk_gpuprof_tag(VK_PROF_WLOG_MERGE);
    rec_CmdDispatch(cb, (to - 1) / 4096 - from / 4096 + 1, 1, 1);
    return 1;
}

u64 vk_wlog_again(void) { return g_wlog.again; }
void vk_wlog_clear_stats(u64* unrefs, u64* scanned, u64* cleared) {
    *unrefs = g_wlog.unrefs;
    *scanned = g_wlog.scanned;
    *cleared = g_wlog.cleared;
}
void vk_wlog_stats(u64* logs, u64* bytes, u64* in_use, u64* windows) {
    *logs = g_wlog.made;
    *bytes = g_wlog.bytes;
    *in_use = g_wlog.in_use;
    *windows = g_wlog.windows;
}
