/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_EXECUTION_H
#define SNX_GUI_HARMONY_EXECUTION_H
#include <stddef.h>

enum { GUI_HARMONY_EXECUTION_SIZE = 1024 };
typedef enum {
    GUI_HARMONY_EXECUTION_STARTUP,
    GUI_HARMONY_EXECUTION_PREFLIGHT,
    GUI_HARMONY_EXECUTION_EXPORT
} GuiHarmonyExecutionStage;

/* Read-only public SDK observations. No permission request, execution grant or launch decision is made here.
   The startup snapshot is sampled once per process; later snapshots are fresh and explicitly named. */
void gui_harmony_execution_startup(void);
const char* gui_harmony_execution_startup_snapshot(void);
void gui_harmony_execution_snapshot(GuiHarmonyExecutionStage stage, char* output, size_t size);
void gui_harmony_execution_log(GuiHarmonyExecutionStage stage);
#endif
