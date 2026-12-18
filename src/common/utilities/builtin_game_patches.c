/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include "common/utilities/builtin_game_patches.h"
#include "common/utilities/common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- Built-in ExeFS .pchtxt payloads (all offsets & little-endian ARM64 machine words verified via LLVM/FPSLocker) ---- */

/* The Legend of Zelda: Tears of the Kingdom 1.2.1 (BID 9B4E43650501A4D4)
   Derived from FPSLocker-Warehouse v4 MASTER_WRITE (.text code cave + hooks; .bss defaults written safely by cheats.c). */
static const char k_pchtxt_totk_121[] =
    "@nsobid-9B4E43650501A4D461E769F4E87990B4\n"
    "@flag offset_shift 0x100\n"
    "@enabled\n"
    "021BE6D0 210080526800805261960239\n"
    "02B19A50 00013FD62FF7FF9781E000B0285845F9205805F9480000B55ABFE517000008CB\n"
    "02B19A70 20F8FF97A2028552E20FA07241158852217FA0721F0001EB20C0809A1F0002EB\n"
    "02B19A90 40B0809A0000631E420080522108C21A2100631E0018611E81E000B00040621E\n"
    "02B19AB0 20B80ABD0800001481E000B022BC0AB9AD318E174200805281E000B022BC0AB9\n"
    "02B19AD0 0CFFFF1722BC4AB90201003460025FF85F040071CC00005421008012A8DA00F0\n"
    "02B19AF0 081545F900013FD636BFE51782E000B041C04AB95FC00AB9A8DA00F0081545F9\n"
    "02B19B10 00013FD62FBFE51722008052E7FFFF174820201E4100005400102E1E0828221E\n"
    "02B19B30 2820201E60F3701781E000B021B84ABD00544CBD0008211EC0035FD6\n"
    "024897CC A1401A14\n"
    "02484F30 FA521A94\n"
    "00EA42E8 F7D57114\n"
    "00972C14 C8ED019001C54ABD\n"
    "007EDE7C E1F901B001D0271E20B84ABD1F2003D528F201F0F30300AA0118211E1F2003D5\n"
    "007568B0 9C0C8F14\n"
    "01D48D40 7E433794\n"
    "@stop\n";

/* Astral Chain 1.0.1 (BID 4B159F0F7A360669)
   fmov s1, #0.5 -> 1e2c1001; mov w8, #0x3f000000 -> 52a7e008; nop -> d503201f (verified with ohos-clang). */
static const char k_pchtxt_astral_chain_101[] =
    "@nsobid-4B159F0F7A360669\n"
    "@flag offset_shift 0x100\n"
    "@enabled\n"
    "0091DC10 1F2003D5\n"
    "0091DC94 01102C1E\n"
    "0091DCA0 01102C1E\n"
    "0091DCAC 08E0A752\n"
    "@stop\n";

/* Luigi's Mansion 3 1.4.0 (BID 79E5950FFA85ACF6)
   Redirects FPS lock read to MAIN+0x1D164DC (runtime float 1000/target_fps):
   0x7A3E9C: adrp x12, 0x1D16000 -> f000ab8c; 0x7A3EA8: ldr s0, [x12, #0x4dc] -> bd44dd80 (verified with ohos-clang). */
static const char k_pchtxt_luigi3_140[] =
    "@nsobid-79E5950FFA85ACF6\n"
    "@flag offset_shift 0x100\n"
    "@enabled\n"
    "007A3E9C 8CAB00F0\n"
    "007A3EA8 80DD44BD\n"
    "@stop\n";

/* ---- Unified built-in Dynamic FPS registry (Tier 1: 8 titles + Tier 2: 8 titles = 16 titles) ---- */

static const SnxBuiltinFpsProfile k_fps_profiles[] = {
    /* Tier 1: Pure memory / native delta-time (no recompile required) */
    {"01007EF00011E000", "塞尔达传说：旷野之息", "v1.6.0", "8E9978D50BDD20B4", false, NULL, NULL},
    {"0100B04011742000", "怪物猎人：崛起", "v16.0.2", "C9A3DD7702075ECD", false, NULL, NULL},
    {"01004D300C5AE000", "星之卡比：探索发现", "v1.1.0", "A6CE40DC3AEDB1BE", false, NULL, NULL},
    {"0100A6301214E000", "火焰纹章 Engage", "v2.0.0", "8C08B9719E085F91", false, NULL, NULL},
    {"0100B870126CE000", "真·女神转生 V", "v1.0.2", "019FBFE7738EA314", false, NULL, NULL},
    {"010057D006492000", "八方旅人", "v1.0.5", "67DACC049CEEE858", false, NULL, NULL},
    {"0100770008DD8000", "怪物猎人 XX / GU", "v1.4.0", "FB08F1D20FD1204F", false, NULL, NULL},
    {"0100317013770000", "马力欧+疯狂兔子 星耀之愿", "全版本", NULL, false, NULL, NULL},

    /* Tier 2 (5 titles upgraded to host-side pure memory / no recompile + 3 titles with built-in .pchtxt) */
    {"010074F013262000", "异度神剑 3", "v2.2.0 / v2.2.1", "82D187FE9EF9BE92", false, NULL, NULL},
    {"0100E95004038000", "异度神剑 2", "v2.1.0", "F77F1559371C0EC6", false, NULL, NULL},
    {"0100FF500E34A000", "异度神剑 终极版", "v2.0.0", "7E1DF8E08D60544B", false, NULL, NULL},
    {"01005CA01580E000", "女神异闻录 5 皇家版", "v1.0.2", "D4B150B29A931CD3", false, NULL, NULL},
    {"010055D009F78000", "火焰纹章：风花雪月", "v1.2.0", "89048449BA238C8C", false, NULL, NULL},
    {"0100F2C0115B6000", "塞尔达传说：王国之泪", "v1.2.1", "9B4E43650501A4D4", true, "9B4E43650501A4D4.pchtxt",
     k_pchtxt_totk_121},
    {"0100DCA0064A6000", "路易吉洋馆 3", "v1.4.0", "79E5950FFA85ACF6", true, "79E5950FFA85ACF6.pchtxt",
     k_pchtxt_luigi3_140},
    {"01007300020FA000", "异界锁链", "v1.0.1", "4B159F0F7A360669", true, "4B159F0F7A360669.pchtxt",
     k_pchtxt_astral_chain_101},
};

/* ---- Built-in Native Internal Resolution (DRS/RRS) registry (7 flagship titles, pure memory, no recompile) ---- */

static const SnxBuiltinResProfile k_res_profiles[] = {
    {"01007EF00011E000", "塞尔达传说：旷野之息", "v1.6.0", "8E9978D50BDD20B4"},
    {"0100F2C0115B6000", "塞尔达传说：王国之泪", "v1.2.1", "9B4E43650501A4D4"},
    {"0100A6301214E000", "火焰纹章 Engage", "v2.0.0", "8C08B9719E085F91"},
    {"010074F013262000", "异度神剑 3", "v2.2.0 / v2.2.1", "82D187FE9EF9BE92"},
    {"0100E95004038000", "异度神剑 2", "v2.1.0", "F77F1559371C0EC6"},
    {"0100A3D008C5C000", "宝可梦 朱", "v4.0.0", "421C5411B487EB4D"},
    {"01008F6008C5E000", "宝可梦 紫", "v4.0.0", "709BFD6611529864"},
};

static bool equals_title16_nocase(const char* a, const char* b) {
    if (!a || !b) return false;
    for (size_t i = 0; i < 16; ++i) {
        char ca = a[i], cb = b[i];
        if (!ca || !cb) return false;
        if (ca >= 'a' && ca <= 'f') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'f') cb = (char)(cb - 'a' + 'A');
        if (ca != cb) return false;
    }
    return a[16] == '\0' && b[16] == '\0';
}

static bool scope_contains_title16(const char* scope_path, const char* title16) {
    if (!scope_path || !title16) return false;
    for (const char* p = scope_path; *p; ++p) {
        size_t i = 0;
        while (i < 16 && p[i]) {
            char ca = p[i], cb = title16[i];
            if (ca >= 'a' && ca <= 'f') ca = (char)(ca - 'a' + 'A');
            if (cb >= 'a' && cb <= 'f') cb = (char)(cb - 'a' + 'A');
            if (ca != cb) break;
            ++i;
        }
        if (i == 16) return true;
    }
    return false;
}

const SnxBuiltinFpsProfile* snx_builtin_fps_profile_for_title(const char* title16) {
    if (!title16) return NULL;
    for (size_t i = 0; i < sizeof k_fps_profiles / sizeof *k_fps_profiles; ++i) {
        if (equals_title16_nocase(title16, k_fps_profiles[i].title_id)) return &k_fps_profiles[i];
    }
    return NULL;
}

const SnxBuiltinResProfile* snx_builtin_res_profile_for_title(const char* title16) {
    if (!title16) return NULL;
    for (size_t i = 0; i < sizeof k_res_profiles / sizeof *k_res_profiles; ++i) {
        if (equals_title16_nocase(title16, k_res_profiles[i].title_id)) return &k_res_profiles[i];
    }
    return NULL;
}

const SnxBuiltinFpsProfile* snx_builtin_fps_profile_for_scope(const char* scope_path) {
    if (!scope_path) return NULL;
    for (size_t i = 0; i < sizeof k_fps_profiles / sizeof *k_fps_profiles; ++i) {
        if (scope_contains_title16(scope_path, k_fps_profiles[i].title_id)) return &k_fps_profiles[i];
    }
    return NULL;
}

const SnxBuiltinResProfile* snx_builtin_res_profile_for_scope(const char* scope_path) {
    if (!scope_path) return NULL;
    for (size_t i = 0; i < sizeof k_res_profiles / sizeof *k_res_profiles; ++i) {
        if (scope_contains_title16(scope_path, k_res_profiles[i].title_id)) return &k_res_profiles[i];
    }
    return NULL;
}

bool snx_builtin_fps_ensure_mod(const char* game_path, const SnxBuiltinFpsProfile* profile,
                                bool* out_needs_recompile, char* out_hint, size_t hint_size) {
    if (out_needs_recompile) *out_needs_recompile = false;
    if (out_hint && hint_size) out_hint[0] = '\0';
    if (!profile || !profile->needs_pchtxt || !profile->pchtxt_filename || !profile->pchtxt_content) return true;
    if (!game_path || !*game_path) return false;

    char* folder = snx_dirname(game_path);
    const char* gname = folder ? snx_path_leaf(folder) : "";
    if (!folder || !*gname) {
        free(folder);
        return false;
    }

    char* exefs_dir = snx_format("%s/%s_data/mods/ZheNS Dynamic FPS/exefs", folder, gname);
    free(folder);
    if (!exefs_dir) return false;
    if (snx_mkdirs(exefs_dir) != 0) {
        free(exefs_dir);
        return false;
    }

    char* dest_path = snx_format("%s/%s", exefs_dir, profile->pchtxt_filename);
    free(exefs_dir);
    if (!dest_path) return false;

    const size_t want_len = strlen(profile->pchtxt_content);
    bool wrote_new = false;
    bool already_same = false;
    if (snx_is_file(dest_path)) {
        size_t cur_len = 0;
        unsigned char* cur = snx_read_file(dest_path, &cur_len);
        if (cur) {
            if (cur_len == want_len && memcmp(cur, profile->pchtxt_content, want_len) == 0) already_same = true;
            free(cur);
        }
    }

    if (!already_same) {
        FILE* fp = fopen(dest_path, "wb");
        if (!fp) {
            free(dest_path);
            return false;
        }
        bool ok = fwrite(profile->pchtxt_content, 1, want_len, fp) == want_len;
        if (fclose(fp) != 0) ok = false;
        if (!ok) {
            free(dest_path);
            return false;
        }
        wrote_new = true;
    }

    /* Recompile is required if we just installed/updated the patch, or if the patch file is newer than the game binary. */
    bool needs_rec = wrote_new;
    if (!needs_rec) {
        struct stat st_patch, st_prog;
        if (stat(dest_path, &st_patch) == 0 && stat(game_path, &st_prog) == 0) {
            if (st_patch.st_mtime >= st_prog.st_mtime) needs_rec = true;
        } else {
            needs_rec = true;
        }
    }
    free(dest_path);

    if (out_needs_recompile) *out_needs_recompile = needs_rec;
    if (needs_rec && out_hint && hint_size) {
        snprintf(out_hint, hint_size,
                 "已为《%s》（适配 %s）自动安装内置动态帧率补丁（ZheNS Dynamic FPS）。请返回游戏操作菜单执行一次「重新编译」以合入代码补丁；之后切换 30 / 45 / 60 帧均无需再次重编译。",
                 profile->name_zh, profile->supported_ver);
    }
    return true;
}
