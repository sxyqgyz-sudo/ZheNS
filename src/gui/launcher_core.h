/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Shared launcher core helpers (no SDL headers or calls): program ABI/mod stamp checks, dump icon cache paths,
   checked-update program resolution, OHOS/driver argv construction, per-game addons/mods/cheats INI updates,
   cache cleanup, save state listing with PNG thumbnail export, and safe zip extraction via miniz. */
#ifndef SNX_GUI_LAUNCHER_CORE_H
#define SNX_GUI_LAUNCHER_CORE_H
#include "gui/settings.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A program's path without its platform suffix (.exe on Windows; _code.snxobj or _code.so on OHOS): what its
   <base>.abi is named by. Owned. */
char* snx_launcher_program_base(const char* program);

/* Whether program was built by this build's SNX_ABI with the mods the game plays now (and on OHOS, that it is a
   complete _code.snxobj pack on disk). */
bool snx_launcher_made_here(const char* program);

/* Cache folder for a dump's icon and title.ini: <cache_dir>/icons/<16-hex-FNV1a>, hashing dump path, dump size,
   dump mtime (ns, matching SDL_GetPathInfo), and keys_path size and mtime (zeros if absent).
   Owned; NULL when dump does not exist as a regular file or cache_dir is NULL. */
char* snx_launcher_dump_icon_dir(const char* cache_dir, const char* keys_path, const char* dump);

/* The program Play runs for a recompiled game: its checked update's program when one is checked in addons=,
   else game itself. Owned. */
char* snx_launcher_played_program(const char* game);

/* Remove a stale <folder>/<name>.next hand-over file left by a previous collection run. */
void snx_launcher_discard_handover(const char* game);

/* Build the OHOS launch argv matching main.c play() + play_program(..., true):
   ["scarletnx", "--game=<program>", gui_settings_options(...)..., gpu_driver, freedreno_env,
    optional "--state-load=0:<path>", NULL].
   Every entry and the returned array are heap-owned; release with snx_launcher_play_argv_free().
   When out_argc is non-NULL it receives the argument count; when out_game is non-NULL it receives an owned copy of
   the resolved program path. Returns NULL on invalid input or allocation failure. */
char** snx_launcher_play_argv(GuiSettings* settings, const char* program, int play_program_index,
                              const char* gpu_driver, const char* freedreno_env, int* out_argc, char** out_game);
char** snx_launcher_play_argv_ex(GuiSettings* settings, const char* program, int play_program_index,
                                 const char* gpu_driver, const char* freedreno_env, const char* load_save_state,
                                 int* out_argc, char** out_game);
void snx_launcher_play_argv_free(char** argv);

/* Build driver argv for compiling a dump (is_recompiled=false) or recompiling a game (is_recompiled=true),
   matching main.c launch() / addons_put(). Includes gui_settings_tmpfs, gui_settings_recompile, gui_settings_extract,
   "--data", data_dir, and "--update" pairs for updates[]. Release with snx_launcher_play_argv_free(). */
char** snx_launcher_recompile_argv(GuiSettings* settings, const char* data_dir, const char* target,
                                   bool is_recompiled, const char* const* updates, size_t update_count,
                                   int* out_argc);

/* Build driver argv for building an AOT pack from a compatible .jitcache, matching main.c aot_focus() + launch().
   Release with snx_launcher_play_argv_free(). */
char** snx_launcher_aot_argv(GuiSettings* settings, const char* data_dir, const char* program,
                             const char* jit_cache, char opt_level, int hook_direct_calls, int* out_argc);

/* Build driver argv for extracting a dump's icon and title.ini:
   ["scarletnx", "--data", data_dir, "-x", "--icon", "--out", out_dir, "--", dump_path, NULL].
   Release with snx_launcher_play_argv_free(). */
char** snx_launcher_icon_argv(const char* data_dir, const char* dump_path, const char* out_dir, int* out_argc);

/* Toggle a single add-on (update/DLC), mod, or cheat in the game's .ini (addons=, mods_off=, cheats_off=),
   matching main.c addons_save() formatting. Returns true on success; false with error filled otherwise. */
bool snx_launcher_set_addon_enabled(const char* game_path, const char* entry, bool enabled,
                                    char* error, size_t error_size);
bool snx_launcher_set_mod_enabled(const char* game_path, const char* mod_name, bool enabled,
                                  char* error, size_t error_size);
bool snx_launcher_set_cheat_enabled(const char* game_path, const char* cheat_name, bool enabled,
                                    char* error, size_t error_size);

/* Estimate total bytes of a game's shader cache (shader_cache/) and code cache (<name>.jitcache), never following
   symlinks. */
uint64_t snx_launcher_game_cache_bytes(const char* game_path);

/* Delete a single game's shader cache and code cache, never touching saves or game code/data.
   Returns true on success (even when no cache exists, reporting 0 bytes / 0 files). */
bool snx_launcher_clean_game_cache(const char* game_path, uint64_t* out_freed_bytes, size_t* out_removed_files,
                                   char* error, size_t error_size);

typedef struct {
    char* id;         /* filename, e.g. 0100...1.snxstate */
    char* path;       /* full absolute path */
    char* name;       /* display label */
    char* thumb_path; /* cached PNG file path, or "" */
    uint64_t mtime_ms;
    uint64_t size_bytes;
    bool compatible;
    char why[256];
} SnxLauncherSaveState;

typedef struct {
    SnxLauncherSaveState* items;
    size_t count;
} SnxLauncherSaveStateList;

/* List save states for a recompiled game (<folder>/states/ .snxstate files), newest first.
   When thumb_cache_dir is non-NULL, RGBA8 thumbnails from state headers are cached as PNG files in that directory. */
bool snx_launcher_save_states_list(const char* game_path, const char* thumb_cache_dir,
                                   SnxLauncherSaveStateList* out, char* error, size_t error_size);
void snx_launcher_save_states_free(SnxLauncherSaveStateList* list);

typedef struct {
    uint64_t max_total_bytes;   /* 0 uses default 256 MiB */
    size_t max_files;           /* 0 uses default 4096 */
    bool strip_single_root_dir; /* strip one redundant top-level wrapper folder when present */
} SnxZipExtractOptions;

/* Safely extract a .zip file into dest_dir (which must not already exist) using miniz:
   rejects "..", drive letters, leading '/' or '\', backslashes, control characters, symlinks/special files,
   encrypted entries, more than max_files entries, or decompressed bytes exceeding max_total_bytes.
   Extracts into a hidden staging folder beside dest_dir and atomically renames on full success. */
bool snx_launcher_safe_extract_zip(const char* zip_path, const char* dest_dir,
                                   const SnxZipExtractOptions* opts, size_t* out_files, uint64_t* out_bytes,
                                   char* error, size_t error_size);
#endif
