/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* The pin's decisions, on the host: the cluster masks the phones' capacities give (a 1+3+4 eight core, a 2+8+6 and a
   4+6+6 sixteen core, a phone whose cores are all alike), and the uclamp floor the two overrides ask for. Nothing here
   needs HarmonyOS: snx_ohos_compute_topology and its companions are pure. Built and run with

     gcc -Isrc -Wall -Wextra -Werror -fsanitize=address,undefined tests/ohos_perf_topo.c \
         src/nx/runtime/platform/ohos_perf.c -o /tmp/ohos_perf_topo && /tmp/ohos_perf_topo */
#include "nx/runtime/platform/ohos_perf.h"
#include <stdint.h>
#include <stdio.h>

static int g_failed;

static void expect_u64(const char* what, uint64_t want, uint64_t got) {
    if (want == got) return;
    fprintf(stderr, "FAIL %s: want %#llx, got %#llx\n", what, (unsigned long long)want, (unsigned long long)got);
    ++g_failed;
}

static void expect_int(const char* what, int want, int got) {
    if (want == got) return;
    fprintf(stderr, "FAIL %s: want %d, got %d\n", what, want, got);
    ++g_failed;
}

/* the range the two override cases are clamped to: a floor below the mid cores' capacity moves nothing, and the scale
   ends at 1024 */
static void expect_floor(const char* what, uint32_t got) {
    if (got >= 880 && got <= 1024) return;
    fprintf(stderr, "FAIL %s: want 880..1024, got %u\n", what, got);
    ++g_failed;
}

/* 1+3+4: one core at 1024, three at 768, four at 512. Too few fastest cores, so the next cluster joins them: the big
   cluster is 4 cores, and the front end has the 4 it needs to run inside that set */
static void case_eight_1_3_4(void) {
    const unsigned cap[8] = {1024, 768, 768, 768, 512, 512, 512, 512};
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(8, cap);
    const SnxOhosTopoMasks* t = &topo;

    expect_u64("1+3+4 all", 0xffu, t->all_online_mask);
    expect_u64("1+3+4 prime", 0x01u, t->prime_mask);
    expect_u64("1+3+4 upper_big", 0x0eu, t->upper_big_mask);
    expect_u64("1+3+4 big_cluster merges the three 768s", 0x0fu, t->big_cluster_mask);
    expect_int("1+3+4 big_cluster_count", 4, t->big_cluster_count);
    expect_u64("1+3+4 non_little", 0x0fu, t->non_little_mask);

    expect_u64("1+3+4 renderer", 0x0fu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, t));
    expect_u64("1+3+4 recorder", 0x0fu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_VK_RECORDER, t));
    expect_u64("1+3+4 frontend", 0x0fu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_FRONTEND, t));
    expect_u64("1+3+4 guest_main", 0x0fu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GUEST_MAIN, t));
    expect_u64("1+3+4 none", 0, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_NONE, t));

    /* the render and recorder threads ask for all of the scale; a 4+ big-core cluster also gives guest_main full
       uclamp, while the frontend keeps the dynamic floor above the mid cores' capacity */
    expect_int("1+3+4 renderer uclamp",
               1024, (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_RENDERER, 8, cap, t, 0x0fu));
    const uint32_t expanded = snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 8, cap, t, 0x0fu);
    expect_int("1+3+4 recorder uclamp expanded", 1024, (int)expanded);
    expect_floor("1+3+4 recorder uclamp expanded range", expanded);

    /* the kernel cut the 1024 core out and left the three 768s: recorder & guest_main stay 1024, frontend 928 */
    const uint32_t shrunk = snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 8, cap, t, 0x0eu);
    expect_int("1+3+4 recorder uclamp shrunk", 1024, (int)shrunk);
    expect_floor("1+3+4 recorder uclamp shrunk range", shrunk);
    expect_int("1+3+4 frontend uclamp expanded", 880,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 8, cap, t, 0x0fu));
    expect_int("1+3+4 frontend uclamp shrunk", 928,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 8, cap, t, 0x0eu));
    expect_int("1+3+4 guest_main uclamp expanded", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 8, cap, t, 0x0fu));
    expect_int("1+3+4 guest_main uclamp shrunk", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 8, cap, t, 0x0eu));
    expect_int("1+3+4 none uclamp", 0, (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_NONE, 8, cap, t, 0));
}

/* 4+6+6: four cores at 1024, six at 768, six at 512. Per platform safety policy, hot threads are never isolated onto
   prime cores alone when upper-big performance cores exist: prime + upper_big (10 cores) form big_cluster. */
static void case_sixteen_4_6_6(void) {
    unsigned cap[16];
    for (int c = 0; c < 4; ++c) cap[c] = 1024;
    for (int c = 4; c < 10; ++c) cap[c] = 768;
    for (int c = 10; c < 16; ++c) cap[c] = 512;
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(16, cap);
    const SnxOhosTopoMasks* t = &topo;

    expect_u64("4+6+6 prime", 0x000fu, t->prime_mask);
    expect_u64("4+6+6 upper_big", 0x03f0u, t->upper_big_mask);
    expect_u64("4+6+6 big_cluster merges prime and upper_big", 0x03ffu, t->big_cluster_mask);
    expect_int("4+6+6 big_cluster_count", 10, t->big_cluster_count);
    expect_u64("4+6+6 non_little", 0x03ffu, t->non_little_mask);

    expect_u64("4+6+6 renderer", 0x03ffu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, t));
    expect_u64("4+6+6 frontend", 0x03ffu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_FRONTEND, t));
    expect_u64("4+6+6 guest_main", 0x03ffu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GUEST_MAIN, t));

    /* 10-core big+prime cluster: recorder and guest_main ask for full 1024; frontend climbs off little cores (880, 928 shrunk) */
    const uint32_t expanded = snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 16, cap, t, 0x03ffu);
    expect_int("4+6+6 recorder uclamp expanded", 1024, (int)expanded);
    expect_floor("4+6+6 recorder uclamp expanded range", expanded);
    expect_int("4+6+6 recorder uclamp shrunk", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 16, cap, t, 0x03f0u));
    expect_int("4+6+6 frontend uclamp expanded", 880,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 16, cap, t, 0x03ffu));
    expect_int("4+6+6 frontend uclamp shrunk", 928,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 16, cap, t, 0x03f0u));
    expect_int("4+6+6 guest_main uclamp expanded", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 16, cap, t, 0x03ffu));
    expect_int("4+6+6 guest_main uclamp shrunk", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 16, cap, t, 0x03f0u));
}

/* 2+8+6: two at 1024 and eight at 900. Two fastest cores are not 4, so the 900s join them; the front end has 4 or more
   to run on and stays inside that set too */
static void case_sixteen_2_8_6(void) {
    unsigned cap[16];
    for (int c = 0; c < 2; ++c) cap[c] = 1024;
    for (int c = 2; c < 10; ++c) cap[c] = 900;
    for (int c = 10; c < 16; ++c) cap[c] = 512;
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(16, cap);
    const SnxOhosTopoMasks* t = &topo;

    expect_u64("2+8+6 prime", 0x0003u, t->prime_mask);
    expect_u64("2+8+6 upper_big", 0x03fcu, t->upper_big_mask);
    expect_u64("2+8+6 big_cluster", 0x03ffu, t->big_cluster_mask);
    expect_int("2+8+6 big_cluster_count", 10, t->big_cluster_count);
    expect_u64("2+8+6 non_little", 0x03ffu, t->non_little_mask);

    /* 10-core big cluster: recorder and guest_main stay at 1024; frontend climbs off the 512s (880 expanded, 1024 shrunk) */
    const uint32_t expanded = snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 16, cap, t, 0x03ffu);
    expect_int("2+8+6 recorder uclamp expanded", 1024, (int)expanded);
    expect_floor("2+8+6 recorder uclamp expanded range", expanded);
    const uint32_t shrunk = snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 16, cap, t, 0x03fcu);
    expect_int("2+8+6 recorder uclamp shrunk", 1024, (int)shrunk);
    expect_floor("2+8+6 recorder uclamp shrunk range", shrunk);
    expect_int("2+8+6 frontend uclamp expanded", 880,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 16, cap, t, 0x03ffu));
    expect_int("2+8+6 frontend uclamp shrunk", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 16, cap, t, 0x03fcu));
    expect_u64("2+8+6 guest_main", 0x03ffu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GUEST_MAIN, t));
    expect_int("2+8+6 guest_main uclamp expanded", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 16, cap, t, 0x03ffu));
    expect_int("2+8+6 guest_main uclamp shrunk", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 16, cap, t, 0x03fcu));
}

/* every core the same: one capacity, which is both the prime and the upper cluster, and nothing is a small core */
static void case_homogeneous(void) {
    const unsigned cap[8] = {1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024};
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(8, cap);
    const SnxOhosTopoMasks* t = &topo;

    expect_u64("alike prime", 0xffu, t->prime_mask);
    expect_u64("alike upper_big", 0xffu, t->upper_big_mask);
    expect_u64("alike big_cluster", 0xffu, t->big_cluster_mask);
    expect_int("alike big_cluster_count", 8, t->big_cluster_count);
    expect_u64("alike non_little falls back to every core", 0xffu, t->non_little_mask);
    expect_u64("alike renderer", 0xffu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, t));
    expect_u64("alike frontend", 0xffu, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_FRONTEND, t));

    const uint32_t expanded = snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 8, cap, t, 0xffu);
    expect_int("alike recorder uclamp", 1024, (int)expanded);
    expect_floor("alike recorder uclamp range", expanded);
    expect_int("alike frontend uclamp", 880,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_FRONTEND, 8, cap, t, 0xffu));
    expect_int("alike renderer uclamp", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_RENDERER, 8, cap, t, 0));
}

/* 1+2+1 at 2048, 1024 and 512: one fastest core joins the two 1024s, and the front end, short of the 4 a standalone
   big cluster needs, is pinned to the same three (the small core is no core to run on) */
static void case_four_1_2_1(void) {
    const unsigned cap[4] = {2048, 1024, 1024, 512};
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(4, cap);
    const SnxOhosTopoMasks* t = &topo;

    expect_u64("1+2+1 prime", 0x01u, t->prime_mask);
    expect_u64("1+2+1 upper_big", 0x06u, t->upper_big_mask);
    expect_u64("1+2+1 big_cluster", 0x07u, t->big_cluster_mask);
    expect_int("1+2+1 big_cluster_count", 3, t->big_cluster_count);
    expect_u64("1+2+1 non_little", 0x07u, t->non_little_mask);
    expect_u64("1+2+1 renderer", 0x07u, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, t));
    expect_u64("1+2+1 frontend stays off the small core", 0x07u,
               snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_FRONTEND, t));
    /* 3-core big cluster (<4): recorder still gets 1024, while guest_main keeps the dynamic floor (880) */
    expect_int("1+2+1 recorder uclamp expanded", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 4, cap, t, 0x07u));
    expect_int("1+2+1 recorder uclamp shrunk", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 4, cap, t, 0x06u));
    expect_int("1+2+1 guest_main uclamp expanded", 880,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 4, cap, t, 0x07u));
    expect_int("1+2+1 guest_main uclamp shrunk", 880,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GUEST_MAIN, 4, cap, t, 0x06u));
}

/* four capacities, one core each: 1024, 900, 768 and 512. The render threads take the 1024 and the 900 (the fastest and
   the one below), while the front end, with only 2 big cores, is allowed every core that is not of the 512 tier, the
   768 included */
static void case_four_tiers(void) {
    const unsigned cap[4] = {1024, 900, 768, 512};
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(4, cap);
    const SnxOhosTopoMasks* t = &topo;

    expect_u64("four tiers prime", 0x01u, t->prime_mask);
    expect_u64("four tiers upper_big", 0x02u, t->upper_big_mask);
    expect_u64("four tiers big_cluster", 0x03u, t->big_cluster_mask);
    expect_int("four tiers big_cluster_count", 2, t->big_cluster_count);
    expect_u64("four tiers non_little", 0x07u, t->non_little_mask);
    expect_u64("four tiers renderer widens to non_little (<4 big cores)", 0x07u, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, t));
    expect_u64("four tiers frontend widens to non_little", 0x07u,
               snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_FRONTEND, t));
}

/* one fast core beside a small one, and a phone whose capacities cannot be read: nothing is pinned (the nice alone is
   left), which is the monitor only mode */
static void case_no_big_cluster(void) {
    const unsigned one[2] = {1024, 512};
    const SnxOhosTopoMasks topo = snx_ohos_compute_topology(2, one);
    expect_int("one big core count", 1, topo.big_cluster_count);
    expect_u64("one big core pins nothing", 0, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, &topo));

    const unsigned none[6] = {0, 0, 0, 0, 0, 0};
    const SnxOhosTopoMasks unknown = snx_ohos_compute_topology(6, none);
    expect_u64("no capacity all_online", 0x3fu, unknown.all_online_mask);
    expect_u64("no capacity prime", 0, unknown.prime_mask);
    expect_int("no capacity big_cluster_count", 0, unknown.big_cluster_count);
    expect_u64("no capacity non_little falls back", 0x3fu, unknown.non_little_mask);
    expect_u64("no capacity pins nothing", 0, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_FRONTEND, &unknown));

    const SnxOhosTopoMasks empty = snx_ohos_compute_topology(0, NULL);
    expect_u64("no cores", 0, empty.all_online_mask);
    expect_u64("no cores pins nothing", 0, snx_ohos_resolve_target_mask(SNX_OHOS_THREAD_GPU_RENDERER, &empty));
    expect_int("no cores renderer uclamp still all", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_GPU_RENDERER, 0, NULL, &empty, 0));
    expect_int("no cores recorder uclamp still all", 1024,
               (int)snx_ohos_compute_uclamp_min(SNX_OHOS_THREAD_VK_RECORDER, 0, NULL, &empty, 0));
}

int main(void) {
    case_eight_1_3_4();
    case_sixteen_4_6_6();
    case_sixteen_2_8_6();
    case_homogeneous();
    case_four_1_2_1();
    case_four_tiers();
    case_no_big_cluster();
    if (g_failed) {
        fprintf(stderr, "ohos_perf_topo: %d check(s) failed\n", g_failed);
        return 1;
    }
    printf("ohos_perf_topo: all checks passed\n");
    return 0;
}
