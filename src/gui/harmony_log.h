/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_LOG_H
#define SNX_GUI_HARMONY_LOG_H
#include <stddef.h>
#include <stdint.h>

/* Session files in a private logs directory, with one previous session retained. Called before driver threads. */
/* Bind on ArkTS configure without rotating or creating logs. This permits export before SDL starts. */
void gui_harmony_logs_bind(const char* root, const char* logs);
int gui_harmony_logs_prepare(const char* root, const char* logs, char* error, size_t error_size);
void gui_harmony_log_driver(const char* data, size_t size);
/* Bounded in-memory diagnostics survive a failure of the log files themselves. No file contents are recorded.
   Call from normal threads, never a signal/crash handler; error is the errno captured at the failed operation. */
void gui_harmony_log_io_error(const char* operation, const char* path, int error);
/* Register the runtime's exact log; no scan of dumps, keys or saves is used for export. */
void gui_harmony_game_log(const char* state, const char* name);
/* The caller owns fd. Export bounded startup+tail snapshots of the eight known logs and fixed-name GPU
   diagnostics for the current/previous games. Report missing data, clipping and concurrent changes explicitly. */
int gui_harmony_logs_export(int fd, const char* diagnostic, uint64_t* written, char* error, size_t error_size);
#endif
