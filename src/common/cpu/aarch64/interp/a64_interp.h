/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Pure-C AArch64 software interpreter (zero PROT_EXEC memory).
   Combines a thread-local lock-free RW pre-decoded basic-block cache + computed-goto fast path for the hottest
   A64 instructions with sailgen's full 909-instruction ARMv9.4 Sail fallback core. */
#ifndef SNX_A64_INTERP_H
#define SNX_A64_INTERP_H

#include "common/cpu/aarch64/cpu.h"

/* Sentinel return address placed in X30 by hook_guest_call() to bound nested guest callbacks safely. */
#ifndef HOOK_CALL_RETURN
#define HOOK_CALL_RETURN 0x7ffffffffffcULL
#endif

/* Initialize global interpreter state (idempotent). */
void snx_a64_interp_init(void);

/* Invalidate all cached pre-decoded basic blocks (called on guest code modification / NRO unmap / dynamic hook). */
void snx_a64_interp_invalidate(u64 addr, u64 size);

/* Execute guest AArch64 code starting at `pc` using the software interpreter (GuestFn signature).
   Dispatches into g_disp hooks on hits, handles B/BL/SVC/BRK/MRS/MSR/SYS/DC ZVA/IC IVAU, honors cpu->poll,
   and returns when pc == 0, pc == HOOK_CALL_RETURN, or when returning to the entry link register. */
void snx_a64_interp_run(CPU* cpu, u64 pc);

/* Execute original guest AArch64 instructions at `pc` (GuestFn signature), skipping the g_disp hook lookup
   on the initial entry PC to avoid infinite recursion when an HLE/NVN/linker wrapper runs the underlying
   guest function, while restoring normal g_disp hook checks on all subsequent branches and calls. */
void snx_a64_interp_run_orig(CPU* cpu, u64 pc);

/* Single-step one A64 instruction at `pc` (exposed for unit tests & verification).
   Returns 1 on normal execution (*next_pc set), 0 on HLE exit (cpu->pc == 0), -1 on UNDEF. */
int snx_a64_interp_step_one(CPU* cpu, u32 word, u64 pc, u64 features, u64* next_pc);

/* Internal: Sailgen 909-instruction fallback executor (defined in a64_interp_sail.c). */
int snx_a64_interp_sail_exec(CPU* cpu, u32 word, u64 pc, u64 features, u64* next_pc);

/* Internal: Host-linked portable system register / cache maintenance helpers (from cpu_helpers.c). */
u64 snx_a64_interp_mrs(CPU* cpu, u32 sysreg);
void snx_a64_interp_msr(CPU* cpu, u32 sysreg, u64 val);
void snx_a64_interp_ic_ivau(CPU* cpu, u64 addr);

#endif /* SNX_A64_INTERP_H */
