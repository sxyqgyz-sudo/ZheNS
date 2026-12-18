/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Compile the real GUI decision under __OHOS__; the link discards unrelated UI sections. */
#define SNX_GUI_NO_MAIN
#include "gui/main.c"

bool harmony_test_made_here(const char* program) { return made_here(program); }
char* harmony_test_program_base(const char* program) { return program_base(program); }
