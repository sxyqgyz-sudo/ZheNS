/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Atmosphere-format cheats from the data folder's cheats/<build id>.txt (cheats.c) */
#ifndef SNX_CHEATS_H
#define SNX_CHEATS_H
#include <stdbool.h>
/* runs every cheat once; the first call loads them. Called for each frame the display shows */
void cheats_frame(void);
/* active built-in dynamic FPS target (30/45/60, or cutscene-clamped 30), or 0 when inactive */
int snx_game_dynamic_fps_target(void);
/* legacy alias kept for compatibility */
int snx_botw_dynamic_fps_target(void);
/* built-in patch registry queries by 16-hex Title ID or game/scope path */
bool snx_cheats_supports_dynamic_fps(const char* title_id_or_path, bool* out_needs_pchtxt,
                                     const char** out_supported_ver);
bool snx_cheats_supports_native_res(const char* title_id_or_path, const char** out_supported_ver);
#endif
