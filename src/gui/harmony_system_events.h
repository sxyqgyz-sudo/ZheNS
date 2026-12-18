/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_SYSTEM_EVENTS_H
#define SNX_GUI_HARMONY_SYSTEM_EVENTS_H
#include <stddef.h>

#define GUI_HARMONY_SYSTEM_EVENTS_CURRENT "system-events-current.ndjson"
#define GUI_HARMONY_SYSTEM_EVENTS_PREVIOUS "system-events-previous.ndjson"
#define GUI_HARMONY_SYSTEM_EVENTS_LIMIT (512 * 1024)
#define GUI_HARMONY_SYSTEM_CRASH_CURRENT "system-crash-current.txt"
#define GUI_HARMONY_SYSTEM_CRASH_PREVIOUS "system-crash-previous.txt"
#define GUI_HARMONY_SYSTEM_CRASH_LIMIT (512 * 1024)

/* Schedule a detached worker subscribing to this application's public OS fault/termination events. The
   system can deliver a previous process's event after the next app startup.
   Keep these bounded files across session-log rotation; no privileges are
   requested, no system log directories or other apps' data are read. */
void gui_harmony_system_events_start(const char* root);
/* Current registration and delivery state. No event is not evidence of a
   successful run: delivery is asynchronous and varies with OS API level. */
void gui_harmony_system_events_snapshot(char* output, size_t size);
#endif
