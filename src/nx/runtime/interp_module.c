/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Constructs a pure-data SnxModule directly from the game's mounted ExeFS (or NRO) so the software interpreter can
   run games without _code.snxobj and without calling mprotect(..., PROT_EXEC). */
#include "nx/runtime/interp_module.h"
#include "common/cpu/aarch64/interp/a64_interp.h"
#include "common/utilities/common.h"
#include "nx/hle/filesystem/fs.h"
#include "nx/loader/loader.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_interp_active;
static SnxModule g_interp_mod;
static SnxModInfo* g_interp_mods;
static char** g_interp_mod_names;
static char g_interp_title[256];
static const SnxRoutes g_interp_routes = {
    .version = SNX_ROUTES_VERSION,
    .count = 0,
    .list = 0,
    .names = NULL,
    .all = 1, /* Every branch checks g_disp; hook.c never calls snx_hook_jump_patch (mprotect RWX) */
    .reserved = 0,
};

int snx_interp_active(void) { return g_interp_active; }
void snx_interp_set_active(int active) { g_interp_active = active != 0; }

/* Read an ExeFS member from the runtime's mounted virtual filesystem (disk exefs/ or in-place NSP/XCI + update/mods).
   SnxExefsReader contract: return 0 with malloc'd data and size, 1 when absent, -1 on read error. */
static int fs_exefs_read(void* source, const char* name, unsigned char** data, size_t* size) {
    char path[320];
    u64 sz = 0;
    u8* buf;
    (void)source;
    snprintf(path, sizeof path, "exefs/%s", name);
    buf = fs_read_file(path, &sz);
    if (!buf) buf = fs_read_file(name, &sz);
    if (!buf) {
        *data = NULL;
        *size = 0;
        return 1;
    }
    *data = (unsigned char*)buf;
    *size = (size_t)sz;
    return 0;
}

static void extract_title(const SnxProgram* prog, const char* fallback) {
    g_interp_title[0] = 0;
    if (prog->nacp && prog->nacp_size >= 0x3000) {
        static const unsigned lang_order[] = {12, 13, 1, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 15};
        for (size_t i = 0; i < sizeof(lang_order) / sizeof(lang_order[0]); ++i) {
            size_t off = (size_t)lang_order[i] * 0x300u;
            if (off + 0x200u <= prog->nacp_size && prog->nacp[off] != 0) {
                snprintf(g_interp_title, sizeof g_interp_title, "%.255s", (const char*)(prog->nacp + off));
                return;
            }
        }
    }
    if (prog->npdm.name[0]) {
        snprintf(g_interp_title, sizeof g_interp_title, "%s", prog->npdm.name);
        return;
    }
    snprintf(g_interp_title, sizeof g_interp_title, "%s", fallback ? fallback : "Switch");
}

const SnxModule* snx_interp_load_module_from_fs(const char* exename, const SnxRoutes** routes_out) {
    SnxProgram prog;
    SnxExefsReader reader = {fs_exefs_read, NULL};
    char error[512] = {0};
    u64 nacp_sz = 0;
    unsigned char* nacp = NULL;
    int rc;

    memset(&prog, 0, sizeof prog);
    nacp = (unsigned char*)fs_read_file("control.nacp", &nacp_sz);

    rc = snx_load_program_from(&reader, exename ? exename : "game", nacp, (size_t)nacp_sz, &prog, error, sizeof error);
    if (rc != 0) {
        /* Fallback: check standalone <exename>.nro or main.nro inside the mounted data folder */
        char nro_path[320];
        u64 nro_sz = 0;
        u8* nro_buf = NULL;
        if (exename && exename[0]) {
            snprintf(nro_path, sizeof nro_path, "%s.nro", exename);
            nro_buf = fs_read_file(nro_path, &nro_sz);
        }
        if (!nro_buf) nro_buf = fs_read_file("main.nro", &nro_sz);
        if (!nro_buf) nro_buf = fs_read_file("exefs/main.nro", &nro_sz);
        if (nro_buf) {
            SnxNpdm def_npdm;
            memset(&def_npdm, 0, sizeof def_npdm);
            snx_parse_npdm(NULL, 0, &def_npdm, error, sizeof error);
            rc = snx_load_nro_at(nro_buf, (size_t)nro_sz, exename && exename[0] ? exename : "main", SNX_CODE_BASE,
                                 &def_npdm, &prog, error, sizeof error);
            free(nro_buf);
        }
    }
    if (rc != 0 || prog.module_count == 0) {
        snx_free_program(&prog);
        fatal("软件解释器无法从游戏文件加载程序模块：%s", error[0] ? error : "未找到有效的 ExeFS/NSO 或 NRO 模块");
    }
    if (!prog.npdm.is64) {
        snx_free_program(&prog);
        fatal("纯软件解释器当前仅支持 64 位（AArch64）Switch 游戏，暂不支持 32 位游戏");
    }

    free(g_interp_mods);
    if (g_interp_mod_names) {
        for (u32 i = 0; i < g_interp_mod.nmods; ++i) free(g_interp_mod_names[i]);
        free(g_interp_mod_names);
    }

    g_interp_mods = (SnxModInfo*)calloc(prog.module_count, sizeof *g_interp_mods);
    g_interp_mod_names = (char**)calloc(prog.module_count, sizeof *g_interp_mod_names);
    if (!g_interp_mods || !g_interp_mod_names) {
        snx_free_program(&prog);
        fatal("Out of memory preparing software interpreter module descriptor");
    }

    u64 code_lo = ~0ull, code_hi = 0;
    for (size_t i = 0; i < prog.module_count; ++i) {
        const SnxModuleImage* src = &prog.modules[i];
        SnxModInfo* dst = &g_interp_mods[i];
        g_interp_mod_names[i] = snx_strdup(src->name ? src->name : "main");
        dst->name = g_interp_mod_names[i];
        dst->base = src->base;
        dst->size = src->size;
        memcpy(dst->build_id, src->build_id, 32);
        dst->text_off = src->text_off;
        dst->text_size = src->text_size;
        dst->ro_off = src->ro_off;
        dst->ro_size = src->ro_size;
        dst->data_off = src->data_off;
        dst->data_size = src->data_size;
        dst->bss_size = src->bss;
        dst->is_nro = (u32)(src->is_nro != 0);

        if (src->text_size) {
            u64 lo = src->base + src->text_off;
            u64 hi = lo + src->text_size;
            if (lo < code_lo) code_lo = lo;
            if (hi > code_hi) code_hi = hi;
        }
    }
    if (code_lo >= code_hi) {
        code_lo = SNX_CODE_BASE;
        code_hi = SNX_CODE_BASE + 0x1000ull;
    }

    extract_title(&prog, exename);

    memset(&g_interp_mod, 0, sizeof g_interp_mod);
    g_interp_mod.abi = SNX_ABI;
    g_interp_mod.nmods = (u32)prog.module_count;
    g_interp_mod.mods = g_interp_mods;
    g_interp_mod.nentries = 0;
    g_interp_mod.entry_addr = NULL;
    g_interp_mod.entry_fn = NULL;
    g_interp_mod.interp = snx_a64_interp_run;
    g_interp_mod.code_lo = code_lo;
    g_interp_mod.code_hi = code_hi;
    g_interp_mod.title = g_interp_title;
    g_interp_mod.title_id = prog.npdm.title_id;
    g_interp_mod.main_stack = prog.npdm.stack ? prog.npdm.stack : 0x100000u;
    g_interp_mod.main_prio = prog.npdm.prio ? prog.npdm.prio : 44u;
    g_interp_mod.main_core = prog.npdm.core;

    snx_free_program(&prog);

    if (routes_out) *routes_out = &g_interp_routes;
    LOG("interp: built in-memory AArch64 module (%u sub-modules, code %#llx-%#llx, title_id %016llx, zero PROT_EXEC)\n",
        (unsigned)g_interp_mod.nmods, (unsigned long long)code_lo, (unsigned long long)code_hi,
        (unsigned long long)g_interp_mod.title_id);
    return &g_interp_mod;
}
