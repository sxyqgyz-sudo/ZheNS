/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS ArkTS frontend NAPI bridge: initialization, storage status, game library scan,
   dedicated-thread launch preflight hand-off, and legacy SDL UI guard. */
#ifndef SNX_GUI_HARMONY_FRONTEND_H
#define SNX_GUI_HARMONY_FRONTEND_H
#include <napi/native_api.h>

napi_value gui_harmony_frontend_init(napi_env env, napi_callback_info info);
napi_value gui_harmony_storage_status(napi_env env, napi_callback_info info);
napi_value gui_harmony_list_games(napi_env env, napi_callback_info info);
napi_value gui_harmony_prepare_launch(napi_env env, napi_callback_info info);
napi_value gui_harmony_prepare_legacy_ui(napi_env env, napi_callback_info info);

/* M2 Wave 1: background jobs, event bridge, launch preflight. */
void hf_jobs_emit_game_exited(int exit_code);
void hf_jobs_emit_game_exited_ex(int exit_code, const char* next_program, int next_program_index);
void snx_ohos_emit_runtime_event(const char* json);
napi_value gui_harmony_on_frontend_event(napi_env env, napi_callback_info info);
napi_value gui_harmony_jobs_snapshot(napi_env env, napi_callback_info info);
napi_value gui_harmony_enqueue_recompile(napi_env env, napi_callback_info info);
napi_value gui_harmony_enqueue_aot_pack(napi_env env, napi_callback_info info);
napi_value gui_harmony_cancel_job(napi_env env, napi_callback_info info);
napi_value gui_harmony_remove_job(napi_env env, napi_callback_info info);
napi_value gui_harmony_job_log(napi_env env, napi_callback_info info);
napi_value gui_harmony_request_dump_icons(napi_env env, napi_callback_info info);
napi_value gui_harmony_launch_check(napi_env env, napi_callback_info info);

/* M2 Wave 1: single-game management and library editing. */
napi_value gui_harmony_game_details(napi_env env, napi_callback_info info);
napi_value gui_harmony_set_addon_enabled(napi_env env, napi_callback_info info);
napi_value gui_harmony_set_mod_enabled(napi_env env, napi_callback_info info);
napi_value gui_harmony_set_cheat_enabled(napi_env env, napi_callback_info info);
napi_value gui_harmony_delete_save_state(napi_env env, napi_callback_info info);
napi_value gui_harmony_clean_cache(napi_env env, napi_callback_info info);
napi_value gui_harmony_hide_game(napi_env env, napi_callback_info info);
napi_value gui_harmony_restore_game(napi_env env, napi_callback_info info);
napi_value gui_harmony_list_hidden_games(napi_env env, napi_callback_info info);
napi_value gui_harmony_remove_game(napi_env env, napi_callback_info info);

/* M2 Wave 1: generic file import and export. */
napi_value gui_harmony_import_file(napi_env env, napi_callback_info info);
napi_value gui_harmony_export_file(napi_env env, napi_callback_info info);

/* M2 Wave 2: schema-driven settings, maintenance, storage, and LLVM cleanup. */
napi_value gui_harmony_settings_schema(napi_env env, napi_callback_info info);
napi_value gui_harmony_read_settings(napi_env env, napi_callback_info info);
napi_value gui_harmony_write_setting(napi_env env, napi_callback_info info);
napi_value gui_harmony_reset_settings(napi_env env, napi_callback_info info);
napi_value gui_harmony_clean_old_settings(napi_env env, napi_callback_info info);
napi_value gui_harmony_move_old_files(napi_env env, napi_callback_info info);
napi_value gui_harmony_storage_details(napi_env env, napi_callback_info info);
napi_value gui_harmony_clean_llvm_caches(napi_env env, napi_callback_info info);

/* Modern controller button mapper & virtual pad layout config bridge. */
napi_value gui_harmony_list_connected_gamepads(napi_env env, napi_callback_info info);
napi_value gui_harmony_poll_gamepad_mapping_press(napi_env env, napi_callback_info info);
napi_value gui_harmony_vpad_layout_config(napi_env env, napi_callback_info info);

/* M2 Wave 2: user profiles, save list, and multi-NCA packing. */
napi_value gui_harmony_list_users(napi_env env, napi_callback_info info);
napi_value gui_harmony_create_user(napi_env env, napi_callback_info info);
napi_value gui_harmony_rename_user(napi_env env, napi_callback_info info);
napi_value gui_harmony_delete_user(napi_env env, napi_callback_info info);
napi_value gui_harmony_select_user(napi_env env, napi_callback_info info);
napi_value gui_harmony_set_user_mii(napi_env env, napi_callback_info info);
napi_value gui_harmony_list_saves(napi_env env, napi_callback_info info);
napi_value gui_harmony_pack_nca_files(napi_env env, napi_callback_info info);
#endif
