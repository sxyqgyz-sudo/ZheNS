/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Exercise pipeline.c's actual key generator and pipeline_file.c's disk rebuild path together, without a GPU.
   The translation feature changes within one build/device; guest source records must survive, while old SPIR-V
   must never be loaded. Reuse the existing record fixtures and callbacks rather than another cache model. */
#include "nx/gpu/vk/vk.h"
#include "common/utilities/build_info.h"
int pipeline_file_regressions_main(void);
#define main pipeline_file_regressions_main
#include "pipeline_file.c"
#undef main

VkState g_vk;
ShCaps g_spirv_translate;
int g_vk_flush_denorm, g_vk_preserve_infnan, g_vk_preserve_infnan64;
VkShaderStageFlags g_vk_subgroup_stages;

/* Hold the build constant. A named build avoids reading the executable as part of its key. */
const char* snx_build_commit(void) { return "c047290"; }
const char* snx_build_info(void) { return "ScarletNX cache-regression c047290 (host test)"; }

static void feature_rebuild(const char* before, const char* after, size_t guest) {
    PFile pf;
    u32 loaded[2];
    cleanup();
    guest_bytes = guest;
    memset(&source_got, 0, sizeof source_got);
    open_file(&pf, before, 0x10, 0, loaded);
    CHECK(loaded[0] == 0 && loaded[1] == 0 && pf.f);
    add_sourced(&pf, 0, 0x8001, 0);
    add_shader(&pf, 1, 0x8002); /* no source: the old shader must be dropped on a feature change */
    add_sourced(&pf, 2, 0x8003, 1);
    add_pipe(&pf, 0, 0x8001, 0, 0, 0, 0x8003);
    add_pipe(&pf, 1, 0x8001, 0, 0, 0, 0x8002);
    close_file(&pf);

    open_file(&pf, before, 0x20, 0, loaded);
    CHECK(source_got.n == 0 && got.nsh == 3 && loaded[0] == 3 && loaded[1] == 2);
    close_file(&pf);

    rebuilding = &pf;
    source_module = 0x30;
    logged[0] = 0;
    open_file(&pf, after, 0x90, 0, loaded);
    CHECK(strstr(logged, "reconvergence") && strstr(logged, "translated again"));
    CHECK(source_got.n == 2 && source_got.shader[0] == 0 && source_got.shader[1] == 2);
    CHECK(!source_got.xfb[0] && source_got.xfb[1]);
    CHECK(got.nsh == 0); /* the old SPIR-V loader was never called */
    CHECK(loaded[0] == 2 && loaded[1] == 1 && got.npipe == 1);
    check_pipe(0, 0, 0x30, 0, 0, 0, 0x31);
    add_pipe(&pf, 0, 0x30, 0, 0, 0, 0x31);
    close_file(&pf);
    rebuilding = NULL;

    memset(&source_got, 0, sizeof source_got);
    open_file(&pf, after, 0x40, 0, loaded);
    CHECK(source_got.n == 0 && got.nsh == 2 && loaded[0] == 2 && loaded[1] == 1);
    check_shader(0, 0);
    check_shader(1, 2);
    check_pipe(0, 0, 0x40, 0, 0, 0, 0x41);
    close_file(&pf);
    guest_bytes = 0;
    cleanup();
}

int main(void) {
    char key[2][1024], again[1024], difference[256];
    size_t guest[2] = {0}, repeated = 0;
    g_vk.props.vendorID = 0x19e5;
    g_vk.props.deviceID = 0x20031000;
    g_vk.props.driverVersion = 0xe0291276;
    g_vk.props.apiVersion = VK_API_VERSION_1_3;
    for (int enabled = 0; enabled < 2; enabled++) {
        g_spirv_translate.maximal_reconvergence = enabled;
        vk_pipeline_file_key(key[enabled], sizeof key[enabled], &guest[enabled]);
        CHECK(guest[enabled] && guest[enabled] < strlen(key[enabled]));
        vk_pipeline_file_key(again, sizeof again, &repeated);
        CHECK(repeated == guest[enabled] && !strcmp(again, key[enabled]));
    }
    CHECK(guest[0] == guest[1] && !memcmp(key[0], key[1], guest[0]));
    CHECK(strcmp(key[0] + guest[0], key[1] + guest[1]) != 0);
    CHECK(pf_key_diff(difference, sizeof difference, key[1], strlen(key[1]), key[0]) == 1);
    CHECK(!strcmp(difference, "reconvergence 1 in the file, 0 now"));
    feature_rebuild(key[1], key[0], guest[0]);
    feature_rebuild(key[0], key[1], guest[0]);
    printf("vk_pipeline_file_key: %u checks passed (actual key and disk cache, both feature directions)\n", checks);
    return 0;
}
