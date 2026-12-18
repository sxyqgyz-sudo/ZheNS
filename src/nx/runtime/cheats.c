/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Atmosphere-format cheats (dmnt's cheat VM), plus built-in dynamic FPS (16 Switch titles, Tier 1 & Tier 2)
   and native internal 3D resolution (7 Switch titles, DRS/RRS) runtime engines.
   Memory is always checked with guest_ok() before every access so an unmapped pointer never faults. */
#include "nx/runtime/cheats.h"
#include "common/utilities/builtin_game_patches.h"
#include "common/utilities/cheat_list.h"
#include "nx/runtime/main.h"
#include "nx/runtime/loader.h"
#include "nx/hle/filesystem/fs.h"
#include "nx/memory/mem.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdatomic.h>

#define CHEAT_MAX_WORDS 4096
#define CHEAT_MAX       64

/* Built-in dynamic gamespeed (FPS++) for Breath of the Wild 1.6.0 (main Build ID 8E9978D50BDD20B4...) */
#define BOTW_160_STEPMGR_PTR_OFF  0x2D1E170ull
#define BOTW_STEPMGR_OVR_EN_OFF   0x29ull  /* u8  mOverrideEnabled */
#define BOTW_STEPMGR_OVR_IV_OFF   0x2Cull  /* u32 mOverrideInterval (0 = use float mBaseStepRate) */
#define BOTW_STEPMGR_RATE_OFF     0x30ull  /* f32 mBaseStepRate (1.0f at 30 FPS) */
#define BOTW_STEPMGR_BASE_IV_OFF  0x150ull /* u32 mBaseInterval == 2 */
#define BOTW_STEPMGR_BASE_FPS_OFF 0x154ull /* u32 mBaseFps == 30 */
#define DFPS_RING_LEN             8

typedef enum {
    FPS_GAME_NONE = 0,
    /* Tier 1 (8 titles, pure memory / native delta-time, no recompile) */
    FPS_GAME_BOTW,
    FPS_GAME_MHR,
    FPS_GAME_KIRBY_FL,
    FPS_GAME_FE_ENGAGE,
    FPS_GAME_SMTV,
    FPS_GAME_OCTOPATH1,
    FPS_GAME_MHGU,
    FPS_GAME_MARIO_RABBIDS_SOH,
    /* Tier 2 (5 titles host-side memory / no recompile + 3 titles paired with built-in .pchtxt) */
    FPS_GAME_XC3,
    FPS_GAME_XC2,
    FPS_GAME_XCDE,
    FPS_GAME_P5R,
    FPS_GAME_FE3H,
    FPS_GAME_TOTK,
    FPS_GAME_LUIGI3,
    FPS_GAME_ASTRAL_CHAIN,
} BuiltinFpsGame;

typedef enum {
    RES_GAME_NONE = 0,
    RES_GAME_BOTW,
    RES_GAME_TOTK,
    RES_GAME_FE_ENGAGE,
    RES_GAME_XC3,
    RES_GAME_XC2,
    RES_GAME_POKEMON_SV,
} BuiltinResGame;

typedef struct {
    char name[64];
    u32 first, count; /* its words in g_words */
} Cheat;

static PMutex cheats_lock = PMUTEX_INIT;
static int cheats_loaded;
static u32 g_words[CHEAT_MAX_WORDS], g_nwords;
static Cheat g_cheats[CHEAT_MAX];
static int g_ncheats;
static u64 g_main_base;

static _Atomic int g_fps_game;
static _Atomic int g_res_game;
static _Atomic int g_cutscene_clamp_30;
static _Atomic int g_dfps_active;
static int g_dfps_last_mode;
static u64 g_dfps_last_ns;
static u64 g_dfps_ring[DFPS_RING_LEN];
static u32 g_dfps_ring_pos;
static u32 g_dfps_ring_count;
static u32 g_dfps_log_frames;
static int g_totk_bss_inited;

static int g_nres_active;
static int g_nres_last_mode;

static u32 f32_bits(float f) {
    u32 b = 0;
    memcpy(&b, &f, sizeof b);
    return b;
}

static u64 pair_u32(u32 lo, u32 hi) { return (u64)lo | ((u64)hi << 32); }

static int bid8_eq(const u8 bid[32], u64 prefix_be) {
    for (int i = 0; i < 8; ++i) {
        u8 expect = (u8)((prefix_be >> (56 - i * 8)) & 0xFFu);
        if (bid[i] != expect) return 0;
    }
    return 1;
}

static int mode_to_target_fps(int mode) {
    switch (mode) {
        case 1: return 30;
        case 2: return 45;
        case 3: return 60;
        default: return 0;
    }
}

static int active_fps_mode(int game) {
    int mode = atomic_load_explicit((_Atomic int*)&g_settings.game_dynamic_fps, memory_order_relaxed);
    if (mode <= 0 && game == FPS_GAME_BOTW)
        mode = atomic_load_explicit((_Atomic int*)&g_settings.botw_dynamic_fps, memory_order_relaxed);
    return mode;
}

int snx_game_dynamic_fps_target(void) {
    int game = atomic_load_explicit(&g_fps_game, memory_order_acquire);
    if (game == FPS_GAME_NONE) return 0;
    int target = mode_to_target_fps(active_fps_mode(game));
    if (target <= 0) return 0;
    if (atomic_load_explicit(&g_cutscene_clamp_30, memory_order_relaxed)) return 30;
    return target;
}

int snx_botw_dynamic_fps_target(void) { return snx_game_dynamic_fps_target(); }

static int guest_ok(u64 addr, u64 size, u32 perm) {
    u64 end = addr + size;
    MemBlock b;
    if (!addr || end < addr || end > AS_SIZE) return 0;
    while (addr < end) {
        mem_query(addr, &b);
        if ((b.perm & perm) != perm || b.addr + b.size <= addr) return 0;
        addr = b.addr + b.size;
    }
    return 1;
}

/* a value of w bytes in guest memory, which is little-endian */
static u64 rd(u64 a, u32 w) {
    if (w != 1 && w != 2 && w != 4 && w != 8) return 0;
    if (!guest_ok(a, w, PERM_R)) return 0;
    return w == 1 ? *GP(a) : w == 2 ? gr16(a) : w == 4 ? gr32(a) : gr64(a);
}

static void wr(u64 a, u32 w, u64 v) {
    if (w != 1 && w != 2 && w != 4 && w != 8) return;
    if (!guest_ok(a, w, PERM_W)) return;
    if (w == 1)
        *GP(a) = (u8)v;
    else if (w == 2)
        gw16(a, (u16)v);
    else if (w == 4)
        gw32(a, (u32)v);
    else
        gw64(a, v);
}

static void wr_f32(u64 a, float f) { wr(a, 4, f32_bits(f)); }
static void wr_f32x2(u64 a, float lo, float hi) { wr(a, 8, pair_u32(f32_bits(lo), f32_bits(hi))); }
static void wr_u32x2(u64 a, u32 lo, u32 hi) { wr(a, 8, pair_u32(lo, hi)); }

static u64 follow_ptr1(u64 base_off, u64 o1) {
    u64 p = rd(g_main_base + base_off, 8);
    return p ? p + o1 : 0;
}

static u64 follow_ptr2(u64 base_off, u64 o1, u64 o2) {
    u64 p = rd(g_main_base + base_off, 8);
    if (!p) return 0;
    p = rd(p + o1, 8);
    return p ? p + o2 : 0;
}

static u64 follow_ptr3(u64 base_off, u64 o1, u64 o2, u64 o3) {
    u64 p = rd(g_main_base + base_off, 8);
    if (!p) return 0;
    p = rd(p + o1, 8);
    if (!p) return 0;
    p = rd(p + o2, 8);
    return p ? p + o3 : 0;
}

static u64 follow_ptr4(u64 base_off, u64 o1, u64 o2, u64 o3, u64 o4) {
    u64 p = rd(g_main_base + base_off, 8);
    if (!p) return 0;
    p = rd(p + o1, 8);
    if (!p) return 0;
    p = rd(p + o2, 8);
    if (!p) return 0;
    p = rd(p + o3, 8);
    return p ? p + o4 : 0;
}

static const char* fps_game_name(int g) {
    switch (g) {
        case FPS_GAME_BOTW: return "Breath of the Wild 1.6.0";
        case FPS_GAME_MHR: return "Monster Hunter Rise 16.0.2";
        case FPS_GAME_KIRBY_FL: return "Kirby and the Forgotten Land 1.1.0";
        case FPS_GAME_FE_ENGAGE: return "Fire Emblem Engage 2.0.0";
        case FPS_GAME_SMTV: return "Shin Megami Tensei V 1.0.2";
        case FPS_GAME_OCTOPATH1: return "Octopath Traveler 1.0.5";
        case FPS_GAME_MHGU: return "Monster Hunter GU 1.4.0";
        case FPS_GAME_MARIO_RABBIDS_SOH: return "Mario + Rabbids Sparks of Hope";
        case FPS_GAME_XC3: return "Xenoblade Chronicles 3 2.2.x";
        case FPS_GAME_XC2: return "Xenoblade Chronicles 2 2.1.0";
        case FPS_GAME_XCDE: return "Xenoblade Chronicles DE 2.0.0";
        case FPS_GAME_P5R: return "Persona 5 Royal 1.0.2";
        case FPS_GAME_FE3H: return "Fire Emblem Three Houses 1.2.0";
        case FPS_GAME_TOTK: return "Tears of the Kingdom 1.2.1";
        case FPS_GAME_LUIGI3: return "Luigi's Mansion 3 1.4.0";
        case FPS_GAME_ASTRAL_CHAIN: return "Astral Chain 1.0.1";
        default: return "none";
    }
}

static void detect_builtin_games(const SnxModInfo* main_mod) {
    int fg = FPS_GAME_NONE;
    int rg = RES_GAME_NONE;
    const u8* b = main_mod->build_id;

    if (bid8_eq(b, 0x8E9978D50BDD20B4ull)) {
        fg = FPS_GAME_BOTW;
        rg = RES_GAME_BOTW;
    } else if (bid8_eq(b, 0x9B4E43650501A4D4ull)) {
        fg = FPS_GAME_TOTK;
        rg = RES_GAME_TOTK;
    } else if (bid8_eq(b, 0xC9A3DD7702075ECDull)) {
        fg = FPS_GAME_MHR;
    } else if (bid8_eq(b, 0xA6CE40DC3AEDB1BEull)) {
        fg = FPS_GAME_KIRBY_FL;
    } else if (bid8_eq(b, 0x8C08B9719E085F91ull)) {
        fg = FPS_GAME_FE_ENGAGE;
        rg = RES_GAME_FE_ENGAGE;
    } else if (bid8_eq(b, 0x019FBFE7738EA314ull)) {
        fg = FPS_GAME_SMTV;
    } else if (bid8_eq(b, 0x67DACC049CEEE858ull)) {
        fg = FPS_GAME_OCTOPATH1;
    } else if (bid8_eq(b, 0xFB08F1D20FD1204Full)) {
        fg = FPS_GAME_MHGU;
    } else if (bid8_eq(b, 0x82D187FE9EF9BE92ull)) {
        fg = FPS_GAME_XC3;
        rg = RES_GAME_XC3;
    } else if (bid8_eq(b, 0xF77F1559371C0EC6ull)) {
        fg = FPS_GAME_XC2;
        rg = RES_GAME_XC2;
    } else if (bid8_eq(b, 0x7E1DF8E08D60544Bull)) {
        fg = FPS_GAME_XCDE;
    } else if (bid8_eq(b, 0xD4B150B29A931CD3ull)) {
        fg = FPS_GAME_P5R;
    } else if (bid8_eq(b, 0x89048449BA238C8Cull)) {
        fg = FPS_GAME_FE3H;
    } else if (bid8_eq(b, 0x79E5950FFA85ACF6ull)) {
        fg = FPS_GAME_LUIGI3;
    } else if (bid8_eq(b, 0x4B159F0F7A360669ull)) {
        fg = FPS_GAME_ASTRAL_CHAIN;
    } else if (bid8_eq(b, 0x421C5411B487EB4Dull) || bid8_eq(b, 0x709BFD6611529864ull)) {
        rg = RES_GAME_POKEMON_SV;
    } else if (g_mod && g_mod->title_id == 0x0100317013770000ull) {
        fg = FPS_GAME_MARIO_RABBIDS_SOH;
    }

    atomic_store_explicit(&g_fps_game, fg, memory_order_release);
    atomic_store_explicit(&g_res_game, rg, memory_order_release);
    atomic_store_explicit(&g_cutscene_clamp_30, 0, memory_order_release);
    if (fg != FPS_GAME_NONE)
        LOG("game-dfps: detected %s (main=%#llx)\n", fps_game_name(fg), (unsigned long long)g_main_base);
    if (rg != RES_GAME_NONE)
        LOG("game-nres: native DRS/RRS control enabled (profile=%d, main=%#llx)\n", rg,
            (unsigned long long)g_main_base);
}

static void cheats_load(void) {
    const SnxModInfo* main_mod = NULL;
    char path[64], id[17];
    for (u32 i = 0; g_mod && i < g_mod->nmods; i++)
        if (!strcmp(g_mod->mods[i].name, "main")) main_mod = &g_mod->mods[i];
    if (!main_mod) {
        WARN("cheats: no main module, none loaded\n");
        return;
    }
    g_main_base = main_mod->base;
    detect_builtin_games(main_mod);
    for (int i = 0; i < 8; i++) snprintf(id + 2 * i, 3, "%02X", main_mod->build_id[i]);
    snprintf(path, sizeof path, "cheats/%s.txt", id);
    u64 size;
    u8* text = fs_read_file(path, &size);
    if (!text) {
        LOG("cheats: none (no %s in the data folder)\n", path);
        return;
    }
    Cheat* cur = NULL;
    for (u64 p = 0; p < size;) {
        u64 e = p;
        while (e < size && text[e] != '\n' && text[e] != '\r') e++;
        char line[256];
        size_t n = (size_t)(e - p) < sizeof line - 1 ? (size_t)(e - p) : sizeof line - 1;
        memcpy(line, text + p, n);
        line[n] = 0;
        p = e + 1;
        char* s = line;
        while (isspace((unsigned char)*s)) s++;
        if (*s == '[' || *s == '{') { /* a cheat's name starts it, read as the launcher lists it */
            if (g_ncheats == CHEAT_MAX) break;
            cur = &g_cheats[g_ncheats++];
            snx_cheat_name(s, cur->name, sizeof cur->name);
            cur->first = g_nwords;
            cur->count = 0;
            continue;
        }
        while (*s && cur) {
            char* end;
            unsigned long v = strtoul(s, &end, 16);
            if (end == s) break;
            if (g_nwords == CHEAT_MAX_WORDS) break;
            g_words[g_nwords++] = (u32)v;
            cur->count++;
            s = end;
            while (isspace((unsigned char)*s)) s++;
        }
    }
    free(text);
    for (int i = 0; i < g_ncheats; i++)
        LOG("cheats: \"%s\" from %s (%u words)%s\n", g_cheats[i].name, path, g_cheats[i].count,
            snx_cheat_off(g_settings.game_cheats_off, g_cheats[i].name) ? ", off: cheats_off= names it" : "");
}

static void run_cheat(const Cheat* c) {
    u64 reg[16] = {0};
    const u32* w = g_words + c->first;
    u32 n = c->count, i = 0;
    while (i < n) {
        u32 op = w[i] >> 28;
        u32 width = (w[i] >> 24) & 15;
        switch (op) {
            case 0: { /* 0TMR00AA AAAAAAAA V[V]: [base(M) + reg R + A] = V */
                if (i + (width == 8 ? 4 : 3) > n) return; /* a value of 8 bytes is two words */
                u32 m = (w[i] >> 20) & 15, r = (w[i] >> 16) & 15;
                u64 a = ((u64)(w[i] & 0xFF) << 32) | w[i + 1];
                u64 v = width == 8 ? ((u64)w[i + 2] << 32) | w[i + 3] : w[i + 2];
                if (m == 0) wr(g_main_base + reg[r] + a, width, v);
                i += width == 8 ? 4 : 3;
                break;
            }
            case 5: { /* 5TMR00AA AAAAAAAA: R = [base(M) + A]; 5T0R10AA AAAAAAAA: R = [R + A] */
                if (i + 2 > n) return;
                u32 m = (w[i] >> 20) & 15, r = (w[i] >> 16) & 15, from_reg = (w[i] >> 12) & 15;
                u64 a = ((u64)(w[i] & 0xFF) << 32) | w[i + 1];
                if (from_reg)
                    reg[r] = rd(reg[r] + a, width);
                else if (m == 0)
                    reg[r] = rd(g_main_base + a, width);
                i += 2;
                break;
            }
            case 6: { /* 6T0RIor0 VVVVVVVV VVVVVVVV: [R (+ reg o)] = V, R += T when I */
                if (i + 3 > n) return;
                u32 r = (w[i] >> 16) & 15, inc = (w[i] >> 12) & 15, off_on = (w[i] >> 8) & 15, off_r = (w[i] >> 4) & 15;
                u64 v = ((u64)w[i + 1] << 32) | w[i + 2];
                wr(reg[r] + (off_on ? reg[off_r] : 0), width, v);
                if (inc) reg[r] += width;
                i += 3;
                break;
            }
            case 7: { /* 7T0RC000 VVVVVVVV: R = R op V */
                if (i + 2 > n) return;
                u32 r = (w[i] >> 16) & 15, c7 = (w[i] >> 12) & 15;
                u64 v = w[i + 1];
                switch (c7) {
                    case 0: reg[r] += v; break;
                    case 1: reg[r] -= v; break;
                    case 2: reg[r] *= v; break;
                    case 3: reg[r] <<= v; break;
                    case 4: reg[r] >>= v; break;
                    default: return;
                }
                i += 2;
                break;
            }
            default:
                WARN_LIMIT(4, "cheats: \"%s\" uses opcode %x, not supported: it stops there\n", c->name, op);
                return;
        }
    }
}

/* ---- Smooth host frame-time ring used by BOTW and XC2 dynamic step calculation ---- */

static double dfps_sample_avg_fps(int was_active, int target_fps) {
    u64 now = plat_ns();
    if (!was_active) {
        u64 init_dt = 1000000000ull / 30ull;
        for (u32 i = 0; i < DFPS_RING_LEN; i++) g_dfps_ring[i] = init_dt;
        g_dfps_ring_pos = 0;
        g_dfps_ring_count = DFPS_RING_LEN;
        g_dfps_last_ns = now;
        g_dfps_log_frames = 0;
    } else if (g_dfps_last_ns && now > g_dfps_last_ns) {
        u64 dt_ns = now - g_dfps_last_ns;
        g_dfps_last_ns = now;
        /* Ignore <2ms duplicate presents and >250ms pause/load stalls */
        if (dt_ns >= 2000000ull && dt_ns <= 250000000ull) {
            g_dfps_ring[g_dfps_ring_pos] = dt_ns;
            g_dfps_ring_pos = (g_dfps_ring_pos + 1u) % DFPS_RING_LEN;
            if (g_dfps_ring_count < DFPS_RING_LEN) g_dfps_ring_count++;
        }
    } else {
        g_dfps_last_ns = now;
    }
    u64 sum_ns = 0;
    u32 cnt = g_dfps_ring_count ? g_dfps_ring_count : 1u;
    for (u32 i = 0; i < cnt; i++) sum_ns += g_dfps_ring[i];
    double avg_dt_ns = (double)sum_ns / (double)cnt;
    double avg_fps = avg_dt_ns > 0.0 ? 1e9 / avg_dt_ns : 30.0;
    if (avg_fps < 10.0) avg_fps = 10.0;
    if (avg_fps > (double)target_fps) avg_fps = (double)target_fps;
    return avg_fps;
}

static void dfps_reset_state(void) {
    atomic_store_explicit(&g_dfps_active, 0, memory_order_release);
    atomic_store_explicit(&g_cutscene_clamp_30, 0, memory_order_relaxed);
    g_dfps_last_mode = 0;
    g_dfps_last_ns = 0;
    g_dfps_ring_pos = 0;
    g_dfps_ring_count = 0;
    g_dfps_log_frames = 0;
}

/* ---- Unified 16-title built-in Dynamic FPS frame tick ---- */

static void game_dynamic_fps_frame(void) {
    int game = atomic_load_explicit(&g_fps_game, memory_order_relaxed);
    if (game == FPS_GAME_NONE || !g_main_base) return;
    int mode = active_fps_mode(game);
    int target_fps = mode_to_target_fps(mode);
    int was_active = atomic_load_explicit(&g_dfps_active, memory_order_relaxed);

    if (target_fps <= 0) {
        if (!was_active) return;
        /* Restore native 30 FPS defaults cleanly when user disables dynamic FPS mid-game */
        switch (game) {
            case FPS_GAME_BOTW: {
                u64 mgr = rd(g_main_base + BOTW_160_STEPMGR_PTR_OFF, 8);
                if (mgr && rd(mgr + BOTW_STEPMGR_BASE_IV_OFF, 4) == 2 && rd(mgr + BOTW_STEPMGR_BASE_FPS_OFF, 4) == 30) {
                    wr(mgr + BOTW_STEPMGR_OVR_EN_OFF, 1, 0);
                    wr(mgr + BOTW_STEPMGR_OVR_IV_OFF, 4, 1);
                    wr_f32(mgr + BOTW_STEPMGR_RATE_OFF, 1.0f);
                }
                break;
            }
            case FPS_GAME_MHR: {
                u64 p = follow_ptr1(0x1295B3F0ull, 0x434ull);
                if (p) wr_f32(p, 30.0f);
                break;
            }
            case FPS_GAME_KIRBY_FL: {
                u64 p = follow_ptr1(0xA76728ull, 0x50ull);
                if (p) wr(p, 4, 1);
                u64 dr = follow_ptr4(0xA767B0ull, 0x140ull, 0x1B0ull, 0x20ull, 0x34ull);
                if (dr) wr_f32x2(dr, 1.95f, 1.7f);
                break;
            }
            case FPS_GAME_FE_ENGAGE: {
                u64 p1 = follow_ptr2(0x65ABCA0ull, 0x30ull, 0x68ull);
                if (p1) wr(p1, 4, 2);
                wr(g_main_base + 0x62035A0ull, 4, 2);
                u64 p3 = follow_ptr3(0x6157F28ull, 0xB8ull, 0x0ull, 0x20ull);
                if (p3) wr_f32(p3, 0.14f);
                break;
            }
            case FPS_GAME_SMTV: {
                u64 dr = follow_ptr1(0x75F81D0ull, 0);
                if (dr) wr_f32x2(dr, 33.33f, 33.33f);
                u64 mf = follow_ptr1(0x7621D70ull, 0);
                if (mf) wr_f32x2(mf, 30.0f, 30.0f);
                break;
            }
            case FPS_GAME_OCTOPATH1: {
                u64 mf = follow_ptr1(0x50B5698ull, 0);
                if (mf) wr_f32x2(mf, 30.0f, 30.0f);
                break;
            }
            case FPS_GAME_MHGU: {
                u64 p = follow_ptr1(0x18A6210ull, 0x243Cull);
                if (p) wr_f32(p, 30.0f);
                break;
            }
            case FPS_GAME_XC3: {
                wr_u32x2(g_main_base + 0x1B42DB0ull, 2u, 2u);
                u64 ui = follow_ptr1(0x1BA1A90ull, 128ull);
                if (ui) wr_f32(ui, 1.0f / 30.0f);
                break;
            }
            case FPS_GAME_XC2: {
                wr_u32x2(g_main_base + 0xB74BF0ull, 2u, 2u);
                u64 sp = follow_ptr1(0xB8F0D0ull, 0x78ull);
                if (sp) wr_f32x2(sp, 1.0f / 30.0f, 1.0f / 30.0f);
                u64 sp2 = follow_ptr1(0xC222C8ull, 0x80ull);
                if (sp2) wr_f32(sp2, 1.0f / 30.0f);
                u64 tf = follow_ptr1(0x15E8750ull, 0x264ull);
                if (tf) wr(tf, 4, 30u);
                break;
            }
            case FPS_GAME_XCDE: {
                wr_u32x2(g_main_base + 0xB67FF8ull, 2u, 2u);
                u64 ui = follow_ptr1(0xBA1240ull, 0x70ull);
                if (ui) wr_f32(ui, 1.0f / 30.0f);
                break;
            }
            case FPS_GAME_P5R: {
                u64 p = follow_ptr4(0x2327B90ull, 0x10ull, 0x60ull, 0x08ull, 0xF14ull);
                if (p) wr(p, 4, 2u);
                break;
            }
            case FPS_GAME_TOTK: {
                wr(g_main_base + 0x472AAC0ull, 4, (u32)(-2));
                wr_f32(g_main_base + 0x472AAC4ull, 0.001f);
                break;
            }
            case FPS_GAME_LUIGI3: {
                wr_f32(g_main_base + 0x1D164DCull, 1000.0f / 30.0f);
                break;
            }
            case FPS_GAME_ASTRAL_CHAIN: {
                u64 p = follow_ptr1(0xCCB7AF0ull, 0x420ull);
                if (p) wr(p, 4, 1u);
                break;
            }
            default: break;
        }
        atomic_thread_fence(memory_order_release);
        dfps_reset_state();
        LOG("game-dfps: disabled, restored native pacing (%s)\n", fps_game_name(game));
        return;
    }

    int mode_changed = !was_active || mode != g_dfps_last_mode;
    u32 vsync_target = (target_fps >= 45) ? 1u : 2u;
    int cutscene_30 = 0;

    switch (game) {
        case FPS_GAME_BOTW: {
            u64 mgr = rd(g_main_base + BOTW_160_STEPMGR_PTR_OFF, 8);
            if (!mgr || rd(mgr + BOTW_STEPMGR_BASE_IV_OFF, 4) != 2 || rd(mgr + BOTW_STEPMGR_BASE_FPS_OFF, 4) != 30) {
                g_dfps_last_ns = 0;
                return;
            }
            double avg_fps = dfps_sample_avg_fps(was_active, target_fps);
            float step_rate = (float)(30.0 / avg_fps);
            if (step_rate < 0.5f) step_rate = 0.5f;
            if (step_rate > 3.0f) step_rate = 3.0f;
            wr_f32(mgr + BOTW_STEPMGR_RATE_OFF, step_rate);
            wr(mgr + BOTW_STEPMGR_OVR_IV_OFF, 4, 0);
            atomic_thread_fence(memory_order_release);
            wr(mgr + BOTW_STEPMGR_OVR_EN_OFF, 1, 1);
            if (mode_changed)
                LOG("game-dfps: BOTW enabled target=%d FPS (avg=%.1f step_rate=%.3f)\n", target_fps, avg_fps,
                    (double)step_rate);
            else if (++g_dfps_log_frames >= 300u) {
                g_dfps_log_frames = 0;
                LOG("game-dfps: BOTW target=%d avg=%.1f step_rate=%.3f\n", target_fps, avg_fps, (double)step_rate);
            }
            break;
        }
        case FPS_GAME_MHR: {
            u64 p = follow_ptr1(0x1295B3F0ull, 0x434ull);
            if (p) wr_f32(p, (float)target_fps);
            break;
        }
        case FPS_GAME_KIRBY_FL: {
            u64 p = follow_ptr1(0xA76728ull, 0x50ull);
            if (p) wr(p, 4, 0u);
            u64 dr = follow_ptr4(0xA767B0ull, 0x140ull, 0x1B0ull, 0x20ull, 0x34ull);
            if (dr) {
                float k = 30.0f / (float)target_fps;
                wr_f32x2(dr, k * 1.95f, k * 1.7f);
            }
            break;
        }
        case FPS_GAME_FE_ENGAGE: {
            u64 p1 = follow_ptr2(0x65ABCA0ull, 0x30ull, 0x68ull);
            if (p1) wr(p1, 4, vsync_target);
            wr(g_main_base + 0x62035A0ull, 4, vsync_target);
            u64 p3 = follow_ptr3(0x6157F28ull, 0xB8ull, 0x0ull, 0x20ull);
            if (p3) wr_f32(p3, (30.0f / (float)target_fps) * 0.14f);
            break;
        }
        case FPS_GAME_SMTV: {
            float ft = floorf((1000.0f / (float)target_fps) * 100.0f) / 100.0f;
            u64 dr = follow_ptr1(0x75F81D0ull, 0);
            if (dr) wr_f32x2(dr, ft, ft);
            u64 mf = follow_ptr1(0x7621D70ull, 0);
            if (mf) wr_f32x2(mf, (float)target_fps, (float)target_fps);
            break;
        }
        case FPS_GAME_OCTOPATH1: {
            u64 mf = follow_ptr1(0x50B5698ull, 0);
            if (mf) wr_f32x2(mf, (float)target_fps, (float)target_fps);
            break;
        }
        case FPS_GAME_MHGU: {
            u64 p = follow_ptr1(0x18A6210ull, 0x243Cull);
            if (p) wr_f32(p, (float)target_fps);
            break;
        }
        case FPS_GAME_MARIO_RABBIDS_SOH:
        case FPS_GAME_FE3H:
            /* Native delta-time engines: nvn_queue.c present_period() overrides the 30 FPS lock cleanly. */
            break;
        case FPS_GAME_XC3: {
            cutscene_30 = rd(g_main_base + 0x1BA1A98ull, 1) != 0;
            u32 iv = cutscene_30 ? 2u : vsync_target;
            float ui_dt = cutscene_30 ? (1.0f / 30.0f) : (1.0f / (float)target_fps);
            wr_u32x2(g_main_base + 0x1B42DB0ull, iv, iv);
            u64 ui = follow_ptr1(0x1BA1A90ull, 128ull);
            if (ui) wr_f32(ui, ui_dt);
            break;
        }
        case FPS_GAME_XC2: {
            cutscene_30 = rd(g_main_base + 0xBD7F40ull, 1) == 1;
            double avg_fps = dfps_sample_avg_fps(was_active, target_fps);
            u32 iv = cutscene_30 ? 2u : vsync_target;
            float dt = cutscene_30 ? (1.0f / 30.0f) : (float)(1.0 / avg_fps);
            float min_dt = 1.0f / (float)target_fps;
            if (!cutscene_30) {
                if (dt < min_dt) dt = min_dt;
                if (dt > (1.0f / 15.0f)) dt = 1.0f / 15.0f;
            }
            wr_u32x2(g_main_base + 0xB74BF0ull, iv, iv);
            u64 sp = follow_ptr1(0xB8F0D0ull, 0x78ull);
            if (sp) wr_f32x2(sp, dt, dt);
            u64 sp2 = follow_ptr1(0xC222C8ull, 0x80ull);
            if (sp2) wr_f32(sp2, dt);
            u64 tf = follow_ptr1(0x15E8750ull, 0x264ull);
            if (tf) wr(tf, 4, cutscene_30 ? 30u : (u32)target_fps);
            break;
        }
        case FPS_GAME_XCDE: {
            wr_u32x2(g_main_base + 0xB67FF8ull, vsync_target, vsync_target);
            u64 ui = follow_ptr1(0xBA1240ull, 0x70ull);
            if (ui) wr_f32(ui, 1.0f / (float)target_fps);
            break;
        }
        case FPS_GAME_P5R: {
            u64 p = follow_ptr4(0x2327B90ull, 0x10ull, 0x60ull, 0x08ull, 0xF14ull);
            if (p) wr(p, 4, vsync_target);
            break;
        }
        case FPS_GAME_TOTK: {
            /* Initialize .bss game speed slot (1.0f) once if zeroed before the code cave writes it */
            if (!g_totk_bss_inited && rd(g_main_base + 0x472AAB8ull, 4) == 0) {
                wr_f32(g_main_base + 0x472AAB8ull, 1.0f);
                g_totk_bss_inited = 1;
            }
            wr(g_main_base + 0x472AAC0ull, 4, (u32)(-(i32)vsync_target));
            wr_f32(g_main_base + 0x472AAC4ull, ((float)target_fps / 30.0f) * 0.001f);
            cutscene_30 = rd(g_main_base + 0x472AABCull, 4) == 1;
            break;
        }
        case FPS_GAME_LUIGI3: {
            wr_f32(g_main_base + 0x1D164DCull, 1000.0f / (float)target_fps);
            break;
        }
        case FPS_GAME_ASTRAL_CHAIN: {
            u64 p = follow_ptr1(0xCCB7AF0ull, 0x420ull);
            if (p) wr(p, 4, vsync_target > 0 ? vsync_target - 1u : 0u);
            break;
        }
        default: break;
    }

    atomic_store_explicit(&g_cutscene_clamp_30, cutscene_30, memory_order_relaxed);
    g_dfps_last_mode = mode;
    if (mode_changed) {
        atomic_store_explicit(&g_dfps_active, 1, memory_order_release);
        if (game != FPS_GAME_BOTW)
            LOG("game-dfps: enabled %s target=%d FPS (vsync=%u)\n", fps_game_name(game), target_fps, vsync_target);
    }
}

/* ---- Built-in Native Internal 3D Resolution (DRS/RRS, 7 flagship titles, pure memory / no recompile) ---- */

static float nres_mode_scale(int mode) {
    switch (mode) {
        case 1: return 0.50f;
        case 2: return 0.6666667f;
        case 3: return 0.75f;
        case 4: return 0.85f;
        case 5: return 1.00f;
        default: return 0.0f;
    }
}

static void game_native_res_frame(void) {
    int game = atomic_load_explicit(&g_res_game, memory_order_relaxed);
    if (game == RES_GAME_NONE || !g_main_base) return;
    int mode = atomic_load_explicit((_Atomic int*)&g_settings.game_native_resolution, memory_order_relaxed);
    float scale = nres_mode_scale(mode);
    int docked = atomic_load_explicit((_Atomic int*)&g_settings.tv_mode, memory_order_relaxed) != 0;

    if (scale <= 0.0f) {
        if (!g_nres_active) return;
        switch (game) {
            case RES_GAME_BOTW: {
                u64 p = follow_ptr1(0x2CCEAE8ull, 0x11B0ull);
                if (p) wr_f32x2(p, 0.90f, 0.80f);
                break;
            }
            case RES_GAME_TOTK: {
                if (rd(g_main_base + 0x46A82A8ull, 8) == 0) {
                    u64 p = follow_ptr1(0x4725488ull, 0x594ull);
                    if (p) {
                        if (docked) {
                            wr_f32x2(p, 1600.0f, 900.0f);
                            wr_f32(p + 8ull, 0.8333333f);
                        } else {
                            wr_f32x2(p, 1280.0f, 720.0f);
                            wr_f32(p + 8ull, 1.0f);
                        }
                    }
                }
                break;
            }
            case RES_GAME_FE_ENGAGE: {
                u64 p = follow_ptr3(0x61569C8ull, 0xB8ull, 0x180ull, 0x5Cull);
                if (p) wr_f32(p, 1.0f);
                break;
            }
            case RES_GAME_XC3: {
                u64 p = follow_ptr2(0x1BA3970ull, 0xAA0ull, 0x1Cull);
                if (p) {
                    wr_f32x2(p, 1.0f, 1.0f);
                    wr_f32x2(p + 8ull, 1.0f, 1.0f);
                }
                break;
            }
            case RES_GAME_XC2: {
                u64 p = follow_ptr2(0x15E8598ull, 0x5C8ull, 0x10ull);
                if (p) {
                    wr_f32x2(p, 1.0f, 1.0f);
                    wr_f32x2(p + 8ull, 1.0f, 1.0f);
                }
                break;
            }
            case RES_GAME_POKEMON_SV: {
                wr_f32(g_main_base + 0x3C5F130ull, 0.65f);
                wr_f32(g_main_base + 0x3C5F144ull, 0.65f);
                wr_f32(g_main_base + 0x3C5F148ull, 0.65f);
                wr_f32(g_main_base + 0x3C5F120ull, 1.0f);
                wr_f32(g_main_base + 0x3C5F124ull, 1.0f);
                wr_f32(g_main_base + 0x3C5F138ull, 1.0f);
                break;
            }
            default: break;
        }
        g_nres_active = 0;
        g_nres_last_mode = 0;
        LOG("game-nres: disabled, restored native DRS (profile=%d)\n", game);
        return;
    }

    switch (game) {
        case RES_GAME_BOTW: {
            u64 dim = follow_ptr1(0x2CC4100ull, 0x4C0ull);
            if (dim) wr_u32x2(dim, docked ? 1920u : 1280u, docked ? 1080u : 720u);
            u64 mgr = rd(g_main_base + 0x2CCEAE8ull, 8);
            if (mgr) {
                wr(mgr + 0x1098ull, 4, 0xFFFFFFFFu);
                wr_f32x2(mgr + 0x11B0ull, scale, scale);
            }
            break;
        }
        case RES_GAME_TOTK: {
            if (rd(g_main_base + 0x46A82A8ull, 8) == 0) {
                float bw = docked ? 1920.0f : 1280.0f;
                float bh = docked ? 1080.0f : 720.0f;
                u64 p = follow_ptr1(0x4725488ull, 0x594ull);
                if (p) {
                    wr_f32x2(p, bw * scale, bh * scale);
                    wr_f32(p + 8ull, scale);
                }
                u64 q = follow_ptr4(0x4725488ull, 0x408ull, 0x3C8ull, 0x178ull, 0xE78ull);
                if (q) wr_f32x2(q, scale, scale);
            }
            break;
        }
        case RES_GAME_FE_ENGAGE: {
            u64 p = follow_ptr3(0x61569C8ull, 0xB8ull, 0x180ull, 0x5Cull);
            if (p) wr_f32(p, scale);
            break;
        }
        case RES_GAME_XC3: {
            u64 p = follow_ptr2(0x1BA3970ull, 0xAA0ull, 0x1Cull);
            if (p) {
                wr_f32x2(p, scale, scale);
                wr_f32x2(p + 8ull, scale, scale);
                wr_u32x2(p + 0x24ull, 0xFFFFFFFDu, 0u);
            }
            break;
        }
        case RES_GAME_XC2: {
            u64 p = follow_ptr2(0x15E8598ull, 0x5C8ull, 0x10ull);
            if (p) {
                wr_f32x2(p, scale, scale);
                wr_f32x2(p + 8ull, scale, scale);
            }
            break;
        }
        case RES_GAME_POKEMON_SV: {
            wr_f32(g_main_base + 0x3C5F130ull, scale);
            wr_f32(g_main_base + 0x3C5F144ull, scale);
            wr_f32(g_main_base + 0x3C5F148ull, scale);
            wr_f32(g_main_base + 0x3C5F120ull, scale);
            wr_f32(g_main_base + 0x3C5F124ull, scale);
            wr_f32(g_main_base + 0x3C5F138ull, scale);
            u64 p = follow_ptr1(0x4763DD0ull, 0x4Cull);
            if (p) wr(p, 1, 5u);
            break;
        }
        default: break;
    }

    if (!g_nres_active || mode != g_nres_last_mode) {
        g_nres_active = 1;
        g_nres_last_mode = mode;
        LOG("game-nres: enabled profile=%d scale=%.0f%% (docked=%d)\n", game, (double)(scale * 100.0f), docked);
    }
}

void cheats_frame(void) {
    pm_lock(&cheats_lock);
    if (!cheats_loaded) {
        cheats_load();
        cheats_loaded = 1;
    }
    for (int i = 0; i < g_ncheats; i++)
        if (!snx_cheat_off(g_settings.game_cheats_off, g_cheats[i].name)) run_cheat(&g_cheats[i]);
    game_dynamic_fps_frame();
    game_native_res_frame();
    pm_unlock(&cheats_lock);
}

bool snx_cheats_supports_dynamic_fps(const char* title_id_or_path, bool* out_needs_pchtxt,
                                     const char** out_supported_ver) {
    if (out_needs_pchtxt) *out_needs_pchtxt = false;
    if (out_supported_ver) *out_supported_ver = "";
    if (!title_id_or_path || !*title_id_or_path) return false;
    const SnxBuiltinFpsProfile* prof = strlen(title_id_or_path) == 16
                                           ? snx_builtin_fps_profile_for_title(title_id_or_path)
                                           : NULL;
    if (!prof) prof = snx_builtin_fps_profile_for_scope(title_id_or_path);
    if (!prof) return false;
    if (out_needs_pchtxt) *out_needs_pchtxt = prof->needs_pchtxt;
    if (out_supported_ver && prof->supported_ver) *out_supported_ver = prof->supported_ver;
    return true;
}

bool snx_cheats_supports_native_res(const char* title_id_or_path, const char** out_supported_ver) {
    if (out_supported_ver) *out_supported_ver = "";
    if (!title_id_or_path || !*title_id_or_path) return false;
    const SnxBuiltinResProfile* prof = strlen(title_id_or_path) == 16
                                           ? snx_builtin_res_profile_for_title(title_id_or_path)
                                           : NULL;
    if (!prof) prof = snx_builtin_res_profile_for_scope(title_id_or_path);
    if (!prof) return false;
    if (out_supported_ver && prof->supported_ver) *out_supported_ver = prof->supported_ver;
    return true;
}
