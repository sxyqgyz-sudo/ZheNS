/* Host regression compiles the production reporting block verbatim from texconv.c. */
#include <stdint.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "nx/gpu/vk/bc_progress.h"
typedef uint64_t u64;
typedef uint32_t u32;
static u64 now_ns;
static unsigned logs, warnings;
static char last_log[1024];
static u64 plat_ns(void) { return now_ns; }
static void log_capture(const char* fmt, ...) {
 va_list args; va_start(args,fmt); vsnprintf(last_log,sizeof last_log,fmt,args); va_end(args); logs++;
}
#define LOG(...) log_capture(__VA_ARGS__)
#define WARN(...) ((void)(warnings++))
static SnxBcProgress g_tc_bc_progress;
static _Atomic u64 g_tc_bc_failed_from;
static u64 g_tc_bc_reported[SNX_BC_PROGRESS_KINDS], g_tc_bc_unknown[SNX_BC_PROGRESS_KINDS], g_tc_bc_report_ns;
static u32 g_tc_bc_report_pending; /* keep throttled changes until a later landed submission reports them */
static const char* tc_bc_name(unsigned k) {
    static const char* const names[10] = {"BC1", "BC2", "BC3", "BC4 UNORM", "BC4 SNORM", "BC5 UNORM",
                                         "BC5 SNORM", "BC6H UFLOAT", "BC6H SFLOAT", "BC7"};
    return names[k % 10];
}
static const char* tc_bc_target(unsigned k) {
    return k / 10 == 2 ? "ASTC" : k / 10 == 1 ? "ETC2/EAC" : "decoded pixels";
}
void vk_tc_progress_reset(void) {
    memset(&g_tc_bc_progress, 0, sizeof g_tc_bc_progress);
    memset(g_tc_bc_reported, 0, sizeof g_tc_bc_reported);
    memset(g_tc_bc_unknown, 0, sizeof g_tc_bc_unknown);
    atomic_store_explicit(&g_tc_bc_failed_from, 0, memory_order_release);
    g_tc_bc_report_ns = 0;
    g_tc_bc_report_pending = 0;
}
/* Called by the recording thread before a failed submission is host-signaled. It must not take vk_lock, whose
   owner may be waiting for this very submission. The first failure bounds what completion can prove. */
void vk_tc_submit_failed(u64 submit) {
    u64 old = atomic_load_explicit(&g_tc_bc_failed_from, memory_order_relaxed);
    while ((!old || submit < old) &&
           !atomic_compare_exchange_weak_explicit(&g_tc_bc_failed_from, &old, submit,
                                                  memory_order_release, memory_order_relaxed)) {}
    WARN("vulkan: BC conversion completion unknown from failed submit %llu; a host signal is not GPU completion\n",
         (unsigned long long)submit);
}
void vk_tc_frame_done(u64 submit) {
    const u64 failed = atomic_load_explicit(&g_tc_bc_failed_from, memory_order_acquire);
    g_tc_bc_report_pending |= snx_bc_progress_complete(&g_tc_bc_progress, submit, failed);
    if (!g_tc_bc_report_pending) return;
    const u64 now = plat_ns();
    const int periodic = now - g_tc_bc_report_ns >= 1000000000ull;
    for (unsigned i = 0; i < SNX_BC_PROGRESS_KINDS; i++) {
        const SnxBcCount r = g_tc_bc_progress.recorded[i], c = g_tc_bc_progress.completed[i],
                         u = g_tc_bc_progress.unknown[i];
        if (!(g_tc_bc_report_pending & (1u << i)) ||
            (!periodic && (g_tc_bc_reported[i] || !c.dispatches) && g_tc_bc_unknown[i] == u.dispatches))
            continue;
        LOG("vulkan: BC conversion progress %s -> %s: recorded_dispatches=%llu recorded_blocks=%llu "
            "gpu_completed_dispatches=%llu gpu_completed_blocks=%llu completion_unknown_dispatches=%llu "
            "completion_unknown_blocks=%llu through_submit=%llu\n",
            tc_bc_name(i), tc_bc_target(i), (unsigned long long)r.dispatches, (unsigned long long)r.blocks,
            (unsigned long long)c.dispatches, (unsigned long long)c.blocks, (unsigned long long)u.dispatches,
            (unsigned long long)u.blocks, (unsigned long long)submit);
        g_tc_bc_reported[i] = c.dispatches;
        g_tc_bc_unknown[i] = u.dispatches;
        g_tc_bc_report_pending &= ~(1u << i);
    }
    if (periodic) g_tc_bc_report_ns = now;
}


static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n",__LINE__,#x); failures++; } } while (0)
int main(void) {
 vk_tc_progress_reset(); now_ns=1000000000ull;
 CHECK(snx_bc_progress_record(&g_tc_bc_progress,1,0,2));
 vk_tc_frame_done(1);
 CHECK(logs==1 && !g_tc_bc_report_pending);
 CHECK(strstr(last_log,"gpu_completed_blocks=2") != NULL);
 now_ns=1200000000ull;
 CHECK(snx_bc_progress_record(&g_tc_bc_progress,2,0,3));
 vk_tc_frame_done(2);
 CHECK(logs==1 && g_tc_bc_report_pending==1);
 CHECK(g_tc_bc_progress.completed[0].blocks==5);
 now_ns=1900000000ull; vk_tc_frame_done(3);
 CHECK(logs==1 && g_tc_bc_report_pending==1);
 now_ns=2100000000ull; vk_tc_frame_done(4); /* no new BC work */
 CHECK(logs==2 && !g_tc_bc_report_pending);
 CHECK(strstr(last_log,"gpu_completed_blocks=5") != NULL);
 now_ns=2200000000ull; vk_tc_frame_done(5);
 CHECK(logs==2 && !g_tc_bc_report_pending);
 CHECK(snx_bc_progress_record(&g_tc_bc_progress,6,0,4));
 vk_tc_submit_failed(6); vk_tc_frame_done(6);
 CHECK(warnings==1 && logs==3 && !g_tc_bc_report_pending);
 CHECK(strstr(last_log,"completion_unknown_blocks=4") != NULL);
 CHECK(g_tc_bc_progress.completed[0].blocks==5);
 vk_tc_progress_reset();
 CHECK(!g_tc_bc_report_pending && !g_tc_bc_progress.completed[0].blocks);
 printf("BC report throttle: %u checks, %u failures (late flush without new BC work, no duplicate logs, failed-submit unknown, reset)\n",checks,failures);
 return failures != 0;
}
