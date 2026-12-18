/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_H
#define SNX_GUI_HARMONY_H
#include <stddef.h>
#include <SDL3/SDL_dialog.h>
#include "harmony_launch.h"

/* configure(), exported by this library's NAPI module, must run before SDL_main. */
const char* gui_harmony_libraries(void);
const char* gui_harmony_own_folder(void);
const char* gui_harmony_log_folder(void);
/* Persist early loader/driver diagnostics before the runtime's own log exists. 0 on success, -1 on failure. */
int gui_harmony_log_start(void);
int gui_harmony_pick(const char* kind, SDL_DialogFileCallback done, void* data, char* error, size_t size);
void gui_harmony_picker_stop(void);

/* Save-state completion receipt carrying optional exact failure reason from state.c. */
void snx_ohos_on_state_result(int op, int slot, int ok);
void snx_ohos_on_state_result_why(int op, int slot, int ok, const char* why);
#endif
