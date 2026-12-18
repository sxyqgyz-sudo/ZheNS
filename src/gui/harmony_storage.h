/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_STORAGE_H
#define SNX_GUI_HARMONY_STORAGE_H
#include <stddef.h>

/* Create the launcher's default private directories, temporary directory, and
   XDG data/config/state/cache directories before the first Games scan.
   Existing files are preserved, and logs are deliberately not opened or rotated.
   0 on success; -1 with a diagnostic on failure. No environment is changed here. */
int gui_harmony_prepare_storage(const char* files, char* root, size_t root_size, char* error, size_t error_size);

/* After storage preparation and before launching application threads, set this
   process's HOME to filesDir, TMPDIR to root/tmp, and the four XDG base paths to
   root/xdg/{data,config,state,cache}. Inherited values are always replaced.
   0 on success; -1 with an operation/errno diagnostic on failure. A setenv
   failure restores prior values where possible; a restoration failure is also
   reported. The caller must abort startup on any failure. No log is opened. */
int gui_harmony_configure_environment(const char* files, const char* root, char* error, size_t error_size);
#endif
