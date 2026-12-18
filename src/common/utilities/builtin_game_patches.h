/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Built-in game dynamic FPS (Tier 1 & Tier 2, 16 titles) and native internal resolution (7 titles) registry,
   shared between the runtime (nx/runtime/cheats.c) and the HarmonyOS frontend (gui/harmony_frontend_settings.c). */
#ifndef SNX_BUILTIN_GAME_PATCHES_H
#define SNX_BUILTIN_GAME_PATCHES_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char* title_id;        /* 16-char uppercase Title ID */
    const char* name_zh;         /* Chinese game title for UI hints */
    const char* supported_ver;   /* Supported version(s) text, e.g. "v1.6.0" */
    const char* build_id_hex;    /* 16-char uppercase main Build ID prefix (NULL = any version) */
    bool needs_pchtxt;           /* true if first-time enable installs a built-in ExeFS .pchtxt and needs 1 recompile */
    const char* pchtxt_filename; /* e.g. "9B4E43650501A4D4.pchtxt" when needs_pchtxt == true */
    const char* pchtxt_content;  /* Exact IPSwitch text when needs_pchtxt == true */
} SnxBuiltinFpsProfile;

typedef struct {
    const char* title_id;      /* 16-char uppercase Title ID */
    const char* name_zh;       /* Chinese game title for UI hints */
    const char* supported_ver; /* Supported version(s) text */
    const char* build_id_hex;  /* 16-char uppercase main Build ID prefix */
} SnxBuiltinResProfile;

/* Lookup by 16-char Title ID (case-insensitive). Returns NULL if not in the built-in registry. */
const SnxBuiltinFpsProfile* snx_builtin_fps_profile_for_title(const char* title16);
const SnxBuiltinResProfile* snx_builtin_res_profile_for_title(const char* title16);

/* Find a 16-char Title ID inside a recompiled game path or picks path, matching any built-in profile. */
const SnxBuiltinFpsProfile* snx_builtin_fps_profile_for_scope(const char* scope_path);
const SnxBuiltinResProfile* snx_builtin_res_profile_for_scope(const char* scope_path);

/* For needs_pchtxt titles, ensure the built-in .pchtxt is installed under
   <game_folder>/<name>_data/mods/ZheNS Dynamic FPS/exefs/<pchtxt_filename>.
   Sets *out_needs_recompile = true if the patch was newly installed/updated or newer than the compiled binary.
   Returns true on success (or if no .pchtxt is required), false on IO error. */
bool snx_builtin_fps_ensure_mod(const char* game_path, const SnxBuiltinFpsProfile* profile,
                                bool* out_needs_recompile, char* out_hint, size_t hint_size);

#endif
