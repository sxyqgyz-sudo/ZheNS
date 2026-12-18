/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_GUI_HARMONY_IMPORT_H
#define SNX_GUI_HARMONY_IMPORT_H
#include <stddef.h>
#include <stdint.h>

/* Copy a regular picker file into root/dumps or root/imported_keys. root must already exist. The caller owns fd;
   its position is not changed. The completed result is atomically renamed with RENAME_NOREPLACE, without hard links
   or replacement of an existing file; unsupported/denied renameat2 is reported without a plain-rename fallback.
   A nonzero stop callback cancels the copy. The output is empty on failure, and every temporary file made by this
   call is removed when filesystem cleanup succeeds. */
int gui_harmony_import_fd(const char* root, int fd, const char* name, int64_t expected_size, const char* kind,
                          int (*stop)(void*), void* stop_data, char* output, size_t output_size,
                          char* error, size_t error_size);
#endif
