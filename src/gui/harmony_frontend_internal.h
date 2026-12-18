/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Internal shared declarations across HarmonyOS ArkTS frontend modules (harmony_frontend*.c). */
#ifndef SNX_GUI_HARMONY_FRONTEND_INTERNAL_H
#define SNX_GUI_HARMONY_FRONTEND_INTERNAL_H
#include "harmony_diagnostics.h"
#include "gui/settings.h"
#include <napi/native_api.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FRONTEND_LANGUAGE     "zh-Hans-CN"
#define FRONTEND_FOLDER_DEPTH 4
#define FRONTEND_LAUNCH_STACK (8u * 1024u * 1024u)

typedef struct {
    char* data_dir;
    char* home_dir;
    char* recompiled_dir;
    char* dumps_dir;
    char* keys_path;
    char* title_keys_path;
    char* firmware_dir;
    char* users_dir;
    char* config_dir;
    char* state_dir;
    char* cache_dir;
    char* work_dir;
    char* settings_file;
    char* app_file;
    char* recent_file;
    char* removed_file;
    char* folders_file;
} FrontendPaths;

typedef struct {
    char* program;
    char* dump;
} MadeGame;

typedef struct {
    MadeGame* game;
    size_t count;
} MadeGames;

typedef struct {
    char** items;
    size_t count;
} RemovedList;

typedef struct {
    char* id;
    char* path;
    char* title;
    char title_id[17];
    char version[32];
    bool is_dump;
    bool hidden;
    const char* state;
    char* icon;
    char* source_path;
    uint64_t size_bytes;
    int recent_rank;
    size_t addons;
    uint32_t active_job_id;
} GameRow;

typedef struct {
    GameRow* rows;
    size_t count;
} GameRowList;

typedef struct {
    char title_id[17];
    char* name;
    char* program;
    char* dump;
    char update_version[32];
    bool has_update;
    size_t count;
    char** files;
} AddonSetRow;

typedef struct {
    AddonSetRow* sets;
    size_t count;
} AddonSetList;

/* Shared frontend state accessors (implemented in harmony_frontend.c). */
pthread_mutex_t* hf_lock(void);
bool hf_is_initialized(void);
bool hf_clone_paths(FrontendPaths* dst);
void hf_paths_free(FrontendPaths* p);
GuiSettings* hf_settings_locked(void);
const char* hf_settings_list_locked(void);
void hf_refresh_settings_locked(void);
void hf_gpu_options_locked(char* driver, size_t driver_size, char* freedreno, size_t freedreno_size);
void hf_load_app_gpu_options(const char* app_file, char* driver, size_t driver_size, char* freedreno,
                             size_t freedreno_size);
bool hf_save_layout_global(void);

/* JSON and NAPI value helpers (implemented in harmony_frontend.c). */
char* hf_json_error(const char* reason, const char* message);
char* hf_json_ok(void);
napi_value hf_napi_json_string(napi_env env, const char* text);
napi_value hf_napi_resolved_json(napi_env env, const char* text);
bool hf_napi_get_string(napi_env env, napi_value value, char* out, size_t out_size);
bool hf_napi_get_string_alloc(napi_env env, napi_value value, char** out, size_t max_len);
bool hf_napi_get_int(napi_env env, napi_value value, int* out);
bool hf_napi_get_int64(napi_env env, napi_value value, int64_t* out);
bool hf_napi_get_bool(napi_env env, napi_value value, bool* out);

/* Path, removed list, and game scan helpers (implemented in harmony_frontend.c). */
char* hf_absolute_or_dup(const char* path);
bool hf_path_inside_dir(const char* path, const char* parent_dir, bool allow_same);
bool hf_safe_leaf_name(const char* name);

void hf_made_free(MadeGames* made);
void hf_made_read_dir(MadeGames* made, const char* dir, bool addons);
const char* hf_made_program(const MadeGames* made, const char* dump);

void hf_removed_free(RemovedList* removed);
void hf_removed_load(RemovedList* removed, const char* file);
bool hf_removed_has(const RemovedList* removed, const char* path);
bool hf_removed_save(const RemovedList* removed, const char* file, char* error, size_t error_size);

void hf_rows_free(GameRowList* list);
void hf_addon_sets_free(AddonSetList* list);
void hf_addon_summary(const AddonSetRow* set, char* out, size_t out_size);
bool hf_scan_game_rows(const FrontendPaths* paths, GameRowList* out, AddonSetList* out_addons,
                       MadeGames* out_made, char* error, size_t error_size);

/* Background service thread & event bridge (implemented in harmony_frontend_jobs.c). */
void hf_jobs_init(void);
void hf_jobs_shutdown(void);
bool hf_jobs_has_running(uint32_t* out_id, char* out_name, size_t out_name_size);
uint32_t hf_jobs_active_id_for_path(const char* path);
void hf_jobs_abort_icons_and_wait(void);
void hf_jobs_emit_library_changed(const char* reason);
void hf_jobs_emit_game_exited(int exit_code);
void hf_jobs_emit_game_exited_ex(int exit_code, const char* next_program, int next_program_index);
void snx_ohos_emit_runtime_event(const char* json);
/* Returns 0 on success, -1 if queue full, -2 if service thread cannot start. */
int hf_jobs_enqueue_driver(const char* const* argv, const char* file, const char* listed, const char* name,
                           int kind, bool native, uint32_t* out_job_id, bool* out_added);

/* Virtual pad layout persistence & global-to-game seeding helpers (harmony_frontend_settings.c). */
void hf_seed_global_vpad_layout_to_game(const char* global_settings_file, const char* played_program);

/* Streaming import progress, firmware/orphan helpers & interpreter preflight. */
typedef void (*SnxHarmonyImportProgressFn)(uint64_t copied_bytes, uint64_t total_bytes, void* user_data);
int gui_harmony_import_fd_progress(const char* root, int fd, const char* name, int64_t expected_size,
                                   const char* kind, int (*stop)(void*), void* stop_data,
                                   SnxHarmonyImportProgressFn progress_cb, void* progress_data,
                                   char* output, size_t output_size, char* error, size_t error_size);
void hf_jobs_emit_import_progress(const char* kind, const char* file_name, const char* stage,
                                  uint64_t copied_bytes, uint64_t total_bytes, int percent, bool done);
void hf_jobs_pause_icons_for_inspect(bool paused);
void hf_cleanup_orphan_temp_files(const FrontendPaths* paths, bool startup_sweep,
                                  uint64_t* out_freed_bytes, size_t* out_removed_files);
size_t hf_count_firmware_ncas(const char* firmware_dir);
bool hf_will_use_software_interpreter(const char* match_path, int* out_configured_backend, bool* out_rx_blocked);
bool hf_inspect_game_arch_and_title(const FrontendPaths* paths, const GameRow* match, int* out_arch_bits,
                                    char out_title_id[17], bool* out_sparse_base, char* out_err, size_t err_size);
bool hf_is_heavy_3d_game(const char* title_id, uint64_t size_bytes);

/* Read-only hardware & platform capability diagnostics (implemented in harmony_diagnostics.c). */
napi_value gui_harmony_run_device_diagnostics(napi_env env, napi_callback_info info);
napi_value gui_harmony_check_render_admission(napi_env env, napi_callback_info info);
#endif
