/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Runtime loader for the pure-C AArch64 software interpreter: builds a heap-resident SnxModule directly from the
   mounted Switch ExeFS (via fs_read_file) or NRO without opening _code.snxobj or requesting any PROT_EXEC pages. */
#ifndef SNX_INTERP_MODULE_H
#define SNX_INTERP_MODULE_H

#include "nx/loader/module_abi.h"

/* Whether this run executes guest AArch64 code via the pure-C software interpreter. */
int snx_interp_active(void);
void snx_interp_set_active(int active);

/* Build an SnxModule + SnxRoutes (all=1) directly from the virtual filesystem initialized by fs_init().
   Supports both extracted exefs/ folders and in-place NSP/XCI dumps (including updates and ExeFS mods), as well
   as standalone 64-bit .nro homebrew. Fatal-exits with a clear message on invalid or 32-bit programs. */
const SnxModule* snx_interp_load_module_from_fs(const char* exename, const SnxRoutes** routes_out);

#endif /* SNX_INTERP_MODULE_H */
