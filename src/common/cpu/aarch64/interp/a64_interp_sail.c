/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Sailgen-generated 909-instruction AArch64 pure-C semantic evaluator. */
#include "common/cpu/aarch64/interp/a64_interp.h"
#include "a64_interp.inc"

int snx_a64_interp_sail_exec(CPU* cpu, u32 word, u64 pc, u64 features, u64* next_pc) {
    return snx_a64_interp_sail_step(cpu, word, pc, features, next_pc);
}
