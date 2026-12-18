/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS CPU NEON BC1/BC2/BC3/BC7 -> ETC2 RGBA8 transcoder (bcdec + BSD-3 etcpak).
   Used only when g_settings.ohos_bc_etc2 > 0 for A/B testing on GPUs without native BCn (Maleoon). */
#include "nx/gpu/vk/ohos_bc_etc2.h"

#include <stddef.h>
#include <stdint.h>

#define BCDEC_IMPLEMENTATION
#include "bcdec.h"
#include "ProcessRGB.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <time.h>

namespace {

inline uint64_t monotonic_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

inline int bc_block_bytes(int kind) {
    return kind == VK_OHOS_BC_KIND_BC1 ? 8 : 16;
}

void decode_bc_band_to_bgra(int kind, const uint8_t* src_blocks, uint32_t src_pitch, uint32_t w, uint32_t hh,
                            uint32_t pw, uint32_t bh, uint32_t* bgra) {
    const uint32_t bx_count = pw / 4;
    const uint32_t by_count = (hh + 3) / 4;
    const int bpp = bc_block_bytes(kind);
    const int dst_pitch = (int)(pw * 4);

    for (uint32_t by = 0; by < by_count; by++) {
        const uint8_t* row_src = src_blocks + (size_t)by * src_pitch;
        uint8_t* row_dst = reinterpret_cast<uint8_t*>(bgra + (size_t)(by * 4) * pw);
        for (uint32_t bx = 0; bx < bx_count; bx++) {
            const void* blk = row_src + (size_t)bx * (size_t)bpp;
            void* out = row_dst + (size_t)(bx * 4) * 4;
            switch (kind) {
                case VK_OHOS_BC_KIND_BC1: bcdec_bc1(blk, out, dst_pitch); break;
                case VK_OHOS_BC_KIND_BC2: bcdec_bc2(blk, out, dst_pitch); break;
                case VK_OHOS_BC_KIND_BC3: bcdec_bc3(blk, out, dst_pitch); break;
                case VK_OHOS_BC_KIND_BC7: bcdec_bc7(blk, out, dst_pitch); break;
                default: break;
            }
        }
    }

    // bcdec outputs RGBA8; etcpak expects BGRA8 (swap R and B channels).
    const size_t valid_pixels = (size_t)pw * (size_t)hh;
    for (size_t k = 0; k < valid_pixels; k++) {
        uint32_t p = bgra[k];
        bgra[k] = (p & 0xff00ff00u) | ((p & 0x000000ffu) << 16) | ((p & 0x00ff0000u) >> 16);
    }

    // Pad right edge (when w is not a multiple of 4) by repeating last valid texel.
    if (w < pw) {
        for (uint32_t y = 0; y < hh; y++) {
            uint32_t* row = bgra + (size_t)y * pw;
            uint32_t edge = row[w - 1];
            for (uint32_t x = w; x < pw; x++) row[x] = edge;
        }
    }
    // Pad bottom edge (when h is not a multiple of 4) by repeating last valid row.
    for (uint32_t y = hh; y < bh; y++) {
        std::memcpy(bgra + (size_t)y * pw, bgra + (size_t)(hh - 1) * pw, (size_t)pw * 4);
    }
}

struct EtcJob {
    int kind;
    const uint8_t* src_blocks;
    uint32_t src_pitch;
    uint32_t w;
    uint32_t h;
    uint32_t pw;
    uint32_t ph;
    uint32_t band_rows;
    uint8_t* dst_etc2;
    bool heuristics;
    uint32_t total_bands;
    std::atomic<uint32_t> next_band{0};
    std::atomic<int> failed{0};
};

void run_band(EtcJob* j, uint32_t band_idx) {
    const uint32_t y0 = band_idx * j->band_rows;
    if (y0 >= j->ph) return;
    const uint32_t bh = (j->ph - y0) < j->band_rows ? (j->ph - y0) : j->band_rows;
    const uint32_t hh = (j->h > y0) ? ((j->h - y0) < bh ? (j->h - y0) : bh) : 0;
    if (!hh) return;

    const size_t px_count = (size_t)j->pw * (size_t)bh;
    alignas(16) uint32_t stack_buf[16384];
    uint32_t* bgra = px_count <= 16384 ? stack_buf : static_cast<uint32_t*>(std::malloc(px_count * 4));
    if (!bgra) {
        j->failed.store(1, std::memory_order_relaxed);
        return;
    }

    const uint8_t* band_src = j->src_blocks + (size_t)(y0 / 4) * j->src_pitch;
    decode_bc_band_to_bgra(j->kind, band_src, j->src_pitch, j->w, hh, j->pw, bh, bgra);

    const uint32_t blocks_x = j->pw / 4;
    const uint32_t band_blocks = blocks_x * (bh / 4);
    uint64_t* band_dst = reinterpret_cast<uint64_t*>(j->dst_etc2 + (size_t)(y0 / 4) * blocks_x * 16);
    CompressEtc2Rgba(bgra, band_dst, band_blocks, j->pw, j->heuristics);

    if (bgra != stack_buf) std::free(bgra);
}

class EtcPool {
public:
    static constexpr int kWorkers = 3;

    void run(EtcJob* job) {
        if (job->total_bands <= 1 || (uint64_t)job->pw * job->ph < 65536ull) {
            for (uint32_t b = 0; b < job->total_bands; b++) run_band(job, b);
            return;
        }
        ensure_started();
        {
            std::lock_guard<std::mutex> lk(mu_);
            cur_job_ = job;
            active_workers_ = kWorkers;
            ++gen_;
        }
        cv_work_.notify_all();

        for (;;) {
            uint32_t b = job->next_band.fetch_add(1, std::memory_order_relaxed);
            if (b >= job->total_bands) break;
            run_band(job, b);
        }

        std::unique_lock<std::mutex> lk(mu_);
        cv_done_.wait(lk, [&] { return active_workers_ == 0; });
        cur_job_ = nullptr;
    }

private:
    void ensure_started() {
        std::call_once(init_flag_, [this] {
            for (int i = 0; i < kWorkers; i++) {
                std::thread([this] { worker_loop(); }).detach();
            }
        });
    }

    void worker_loop() {
        uint64_t my_gen = 0;
        for (;;) {
            EtcJob* job = nullptr;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_work_.wait(lk, [&] { return gen_ != my_gen; });
                my_gen = gen_;
                job = cur_job_;
            }
            if (job) {
                for (;;) {
                    uint32_t b = job->next_band.fetch_add(1, std::memory_order_relaxed);
                    if (b >= job->total_bands) break;
                    run_band(job, b);
                }
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (--active_workers_ == 0) cv_done_.notify_one();
            }
        }
    }

    std::once_flag init_flag_;
    std::mutex mu_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    EtcJob* cur_job_ = nullptr;
    uint64_t gen_ = 0;
    int active_workers_ = 0;
};

EtcPool& pool() {
    static EtcPool p;
    return p;
}

std::atomic<uint64_t> g_uploads{0};
std::atomic<uint64_t> g_blocks{0};
std::atomic<uint64_t> g_ns{0};

} // namespace

extern "C" int vk_ohos_bc_to_etc2_rgba8(int kind, const uint8_t* src_blocks, uint32_t src_pitch, uint32_t w,
                                        uint32_t h, uint8_t* dst_etc2, int quality) {
    if (!src_blocks || !dst_etc2 || !w || !h) return 0;
    if (kind != VK_OHOS_BC_KIND_BC1 && kind != VK_OHOS_BC_KIND_BC2 && kind != VK_OHOS_BC_KIND_BC3 &&
        kind != VK_OHOS_BC_KIND_BC7)
        return 0;

    const uint32_t pw = (w + 3u) & ~3u;
    const uint32_t ph = (h + 3u) & ~3u;
    const uint32_t band_rows = 32u;
    const uint32_t total_bands = (ph + band_rows - 1u) / band_rows;

    EtcJob job;
    job.kind = kind;
    job.src_blocks = src_blocks;
    job.src_pitch = src_pitch;
    job.w = w;
    job.h = h;
    job.pw = pw;
    job.ph = ph;
    job.band_rows = band_rows;
    job.dst_etc2 = dst_etc2;
    job.heuristics = quality >= 2;
    job.total_bands = total_bands;

    const uint64_t t0 = monotonic_ns();
    pool().run(&job);
    const uint64_t dt = monotonic_ns() - t0;

    if (job.failed.load(std::memory_order_relaxed)) return 0;
    g_uploads.fetch_add(1, std::memory_order_relaxed);
    g_blocks.fetch_add((uint64_t)(pw / 4) * (ph / 4), std::memory_order_relaxed);
    g_ns.fetch_add(dt, std::memory_order_relaxed);
    return 1;
}

extern "C" void vk_ohos_bc_etc2_stats(uint64_t* uploads_out, uint64_t* blocks_out, uint64_t* ns_out) {
    if (uploads_out) *uploads_out = g_uploads.load(std::memory_order_relaxed);
    if (blocks_out) *blocks_out = g_blocks.load(std::memory_order_relaxed);
    if (ns_out) *ns_out = g_ns.load(std::memory_order_relaxed);
}
