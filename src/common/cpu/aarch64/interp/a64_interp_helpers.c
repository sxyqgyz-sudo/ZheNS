/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Portable AArch64 FP, vector, crypto, CRC32, CAS128, and system-register helpers compiled directly into the
   host binary for the pure-C software interpreter (zero PROT_EXEC). */
#include "common/cpu/aarch64/interp/a64_interp.h"
#include "common/cpu/aarch64/cpu_helpers.c"
#include "common/cpu/recompiler/x64/x64_helpers.c"

void snx_a64_interp_vec_fp32_slow(CPU* cpu, u32 desc, u8 rd, u8 rn, u8 rm);

u64 snx_a64_interp_mrs(CPU* cpu, u32 sysreg) { return snx_mrs(cpu, sysreg); }
void snx_a64_interp_msr(CPU* cpu, u32 sysreg, u64 val) { snx_msr(cpu, sysreg, val); }
void snx_a64_interp_ic_ivau(CPU* cpu, u64 addr) { snx_ic_ivau(cpu, addr); }

/* Exact out-of-line AdvSIMD 2S/4S single-precision helper for non-zero FPCR (e.g. FZ/DN/RMode)
   or lanes with Inf/NaN/tiny underflow, bypassing full 909-op sailgen re-decoding.
   desc: kind(0..7) | (q << 4) | (elem_idx << 8)
     0 = FADD_v, 1 = FSUB_v, 2 = FMUL_v, 3 = FMLA_v, 4 = FMLS_v,
     5 = FMUL_vi, 6 = FMLA_vi, 7 = FMLS_vi */
void snx_a64_interp_vec_fp32_slow(CPU* cpu, u32 desc, u8 rd, u8 rn, u8 rm) {
    u32 kind = desc & 0xFu;
    u32 lanes = ((desc >> 4) & 1u) ? 4u : 2u;
    u32 idx = (desc >> 8) & 3u;
    u64 fpcr = (u64)cpu->fpcr;
    V128 vn = cpu->v[rn];
    V128 vm = cpu->v[rm];
    V128 vd = cpu->v[rd];
    V128 out;
    u32 i;

    out.d[0] = 0;
    out.d[1] = 0;
    for (i = 0; i < lanes; ++i) {
        u64 a = SNX_VS(vn, i);
        u64 b = (kind >= 5u) ? SNX_VS(vm, idx) : SNX_VS(vm, i);
        u64 r;
        switch (kind) {
        case 0:
            r = snx_x64_fp_binary(cpu, a, b, fpcr, 32u | ((u32)SNX_FP_ADD << 8));
            break;
        case 1:
            r = snx_x64_fp_binary(cpu, a, b, fpcr, 32u | ((u32)SNX_FP_SUB << 8));
            break;
        case 2:
        case 5:
            r = snx_x64_fp_binary(cpu, a, b, fpcr, 32u | ((u32)SNX_FP_MUL << 8));
            break;
        case 3:
        case 6:
            r = snx_x64_fp_fma(cpu, SNX_VS(vd, i), a, b, fpcr, 32u);
            break;
        default:
            r = snx_x64_fp_fma(cpu, SNX_VS(vd, i), a ^ 0x80000000ull, b, fpcr, 32u);
            break;
        }
        SNX_VSET_S(out, i, (u32)r);
    }
    cpu->v[rd] = out;
}
