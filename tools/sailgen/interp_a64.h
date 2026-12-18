/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* sailgen's pure-C AArch64 evaluating back end (copied after bits.h and interp.h).
   Reads and writes ScarletNX's CPU struct directly in C, delegates exact FP/crypto/CRC32/CAS128 helpers to
   cpu_helpers.c and x64_helpers.c, and uses C11/GNU atomics + 256-slot sharded spinlocks for 16-byte and unaligned
   exclusives/LSE/barriers. Zero PROT_EXEC memory. */

#ifndef SNX_SAILGEN_INTERP_A64_H
#define SNX_SAILGEN_INTERP_A64_H

#include "common/cpu/aarch64/a64_decoder.h"
#include "common/cpu/aarch64/cpu.h"
#include <stdatomic.h>

/* Override interp.h's 64-bit-capped sg_d_of_int / sg_d_add_int / sg_s_of_int so 128-bit SIMD/FP Sail paths
   (e.g. V_set's `sg_d_of_int(0ll, 127ll, 0ll)`) support full up-to-512-bit SgD vectors without aborting. */
static inline SgD sgi_a64_d_of_int(long long v, long long hi, long long lo) {
    long long w = hi - lo + 1;
    SnxU64 sign_fill = (v < 0) ? ~0ull : 0ull;
    SgD r;
    unsigned k, ndw;
    if (w < 0 || w > 64 * SGI_MAXDW) sg_fail("sg_d_of_int width out of range", w, lo);
    r = sg_d_empty((unsigned)w);
    ndw = sgi_ndw((unsigned)w);
    for (k = 0; k < ndw; ++k) {
        long long bit_lo = lo + (long long)k * 64ll;
        if (bit_lo >= 64) {
            r.d[k] = sign_fill;
        } else if (bit_lo >= 0) {
            SnxU64 part = (SnxU64)(v >> bit_lo);
            r.d[k] = part;
        } else if (bit_lo > -64) {
            unsigned sh = (unsigned)(-bit_lo);
            r.d[k] = (SnxU64)v << sh;
        } else {
            r.d[k] = 0ull;
        }
    }
    sgi_norm(&r);
    return r;
}

static inline SgD sgi_a64_d_add_int(SgCtx* g, SgD a, long long n) {
    SgD k = sgi_a64_d_of_int(n, (long long)a.w - 1, 0);
    return sg_d_add(g, a, k);
}

static inline SgS sgi_a64_s_of_int(long long v, long long hi, long long lo) {
    SgD d = sgi_a64_d_of_int(v, hi, lo);
    if (d.w > 128) sg_fail("a static bits value of this width", d.w, 128);
    return sg_s2(d.d[0], d.d[1], d.w);
}

#define sg_d_of_int  sgi_a64_d_of_int
#define sg_d_add_int sgi_a64_d_add_int
#define sg_s_of_int  sgi_a64_s_of_int

/* Portable helpers from x64_helpers.c linked into the interpreter compilation unit */
extern SnxU64 snx_x64_fp_binary(CPU* c, SnxU64 a, SnxU64 b, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_fma(CPU* c, SnxU64 add, SnxU64 a, SnxU64 b, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_unary(CPU* c, SnxU64 a, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_minmax(CPU* c, SnxU64 a, SnxU64 b, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_compare(CPU* c, SnxU64 a, SnxU64 b, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_convert(CPU* c, SnxU64 a, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_round(CPU* c, SnxU64 a, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_round_int(CPU* c, SnxU64 a, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_to_int(CPU* c, SnxU64 a, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_from_int(CPU* c, SnxU64 a, SnxU64 fpcr, SnxU32 desc);
extern SnxU64 snx_x64_fp_jcvt(CPU* c, SnxU64 a, SnxU64 fpcr);
extern SnxU64 snx_x64_fp_bfcvt(CPU* c, SnxU64 a, SnxU64 fpcr);
extern SnxU64 snx_x64_aes(SnxU64 x, SnxU32 op);
extern SnxU64 snx_x64_estimate(SnxU64 a, SnxU32 sqrt);
extern SnxU64 snx_x64_half(SnxU64 a, SnxU64 fpcr);
extern SnxU64 snx_x64_bfdot(SnxU64 sum, SnxU64 a, SnxU64 b);
extern SnxU64 snx_x64_sm4_box(SnxU64 a);
extern SnxU64 snx_x64_crc32(SnxU64 acc, SnxU64 value, SnxU32 desc);
extern SnxU64 snx_x64_stxp(CPU* c, SnxU64 a, SnxU64 v1, SnxU64 v2);
typedef struct {
    SnxU64 lo, hi;
} SnxInterpPair;
extern SnxInterpPair snx_x64_casp(CPU* c, SnxU64 a, SnxU64 e0, SnxU64 e1, SnxU64 d0, SnxU64 d1);

struct SgCtx {
    CPU* cpu;
    SnxU32 word;
    SnxU64 pc;
    SnxU64 features;
    int branched;
    int undefined;
    SnxU64 target;
    SgB taken;
    SnxU64 exclusive[2];
    int exclusive_count;
    int exclusive_next;
    int status;
    int has_status;
};

#define SG_FEAT(x) SNX_A64_##x
static inline int sg_feature(SgCtx* g, SnxU64 feature) { return (g->features & feature) != 0; }
static inline void sg_undefined(SgCtx* g) { g->undefined = 1; }
static inline int sg_see(SgCtx* g) {
    (void)g;
    return 0;
}

/* BTI: Horizon EL0 maps no guarded pages */
static inline void sg_BTypeNext_write(SgCtx* g, SgD v) {
    (void)g;
    (void)v;
}
static inline void sg_BTypeCompatible_write(SgCtx* g, SgB v) {
    (void)g;
    (void)v;
}

/* ---- GPR & PSTATE ---- */
static inline SgD sg_GPR_read(SgCtx* g, long long n) {
    if (n < 0 || n > 31) sg_fail("GPR index out of range", n, 31);
    return sgi_d_u64(64, g->cpu->x[n]);
}

static inline void sg_GPR_write(SgCtx* g, long long n, SgD v) {
    if (n < 0 || n > 31) sg_fail("GPR index out of range", n, 31);
    g->cpu->x[n] = v.d[0];
}

enum { SG_PSTATE_N, SG_PSTATE_Z, SG_PSTATE_C, SG_PSTATE_V };

static inline SgD sg_PSTATE_read(SgCtx* g, long long field) {
    SnxU32 bit = 0;
    switch (field) {
    case SG_PSTATE_N: bit = g->cpu->n; break;
    case SG_PSTATE_Z: bit = g->cpu->z; break;
    case SG_PSTATE_C: bit = g->cpu->cf; break;
    case SG_PSTATE_V: bit = g->cpu->vf; break;
    default: sg_fail("PSTATE field out of range", field, 3);
    }
    return sgi_d_u64(1, bit & 1u);
}

static inline void sg_PSTATE_write(SgCtx* g, long long first, long long count, SgD v) {
    long long f;
    if (first < 0 || count < 1 || first + count > 4) sg_fail("PSTATE write out of range", first, count);
    for (f = 0; f < count; ++f) {
        SnxU32 bit = (SnxU32)sgi_d_bit(&v, (unsigned)(count - 1 - f));
        switch (first + f) {
        case SG_PSTATE_N: g->cpu->n = bit; break;
        case SG_PSTATE_Z: g->cpu->z = bit; break;
        case SG_PSTATE_C: g->cpu->cf = bit; break;
        case SG_PSTATE_V: g->cpu->vf = bit; break;
        default: break;
        }
    }
}

/* Return 0 so Sail's generated `if (!t)` runs standard ConditionHolds() against PSTATE */
static inline SgB sg_condition_origin(SgCtx* g, SgS cond) {
    (void)g;
    (void)cond;
    return 0;
}

/* ---- SIMD&FP registers, FPCR, FPSR ---- */
static inline SgD sg__V_read_bits(SgCtx* g, long long n, long long hi, long long lo) {
    SgD full;
    if (n < 0 || n > 31) sg_fail("SIMD&FP register out of range", n, 31);
    full = sgi_d_u128(128, g->cpu->v[n].d[0], g->cpu->v[n].d[1]);
    return sg_d_slice(g, full, hi, lo);
}

static inline void sg__V_write(SgCtx* g, long long n, SgD v) {
    if (n < 0 || n > 31) sg_fail("SIMD&FP register out of range", n, 31);
    g->cpu->v[n].d[0] = v.d[0];
    g->cpu->v[n].d[1] = v.d[1];
}

static inline SgD sg_FPCR_read(SgCtx* g) { return sgi_d_u64(64, (SnxU64)g->cpu->fpcr); }

enum { SG_FPSR_QC = 27 };
static inline void sg_FPSR_field_write(SgCtx* g, SgB path, int field, SgD v) {
    if (field != SG_FPSR_QC) sg_fail("FPSR field written other than QC", field, SG_FPSR_QC);
    if (sgi_bval(path) && (v.d[0] & 1ull)) g->cpu->fpsr |= (1u << SG_FPSR_QC);
}

/* ---- floating point & crypto helpers ---- */
#define SG_FP_ROUNDING_FPCR 6

static inline int sg_FPRoundingMode(SgCtx* g, SgB path, SgD fpcr) {
    (void)g;
    (void)path;
    (void)fpcr;
    return SG_FP_ROUNDING_FPCR;
}

static inline SnxU32 sgi_fp_rm(int rounding) {
    if (rounding == SG_FP_ROUNDING_FPCR) return 0;
    if (rounding < 0 || rounding > 4) sg_fail("FP rounding mode out of range", rounding, 4);
    return (SnxU32)rounding + 1u;
}

static inline SnxU64 sgi_fp_fpcr(SgB path, SgD fpcr) {
    if (!sgi_bval(path)) return 1ull << 32;
    return fpcr.d[0] & 0xffffffffull;
}

static inline SgD sg_FPAdd(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_ADD << 8)));
}
static inline SgD sg_FPSub(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_SUB << 8)));
}
static inline SgD sg_FPMul(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_MUL << 8)));
}
static inline SgD sg_FPDiv(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_DIV << 8)));
}
static inline SgD sg_FPMulX(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_MULX << 8)));
}
static inline SgD sg_FPRecipStepFused(SgCtx* g, SgB path, SgD a, SgD b) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, sg_FPCR_read(g)),
                                            a.w | (SNX_FP_RECPS << 8)));
}
static inline SgD sg_FPRSqrtStepFused(SgCtx* g, SgB path, SgD a, SgD b) {
    return sgi_d_u64(a.w, snx_x64_fp_binary(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, sg_FPCR_read(g)),
                                            a.w | (SNX_FP_RSQRTS << 8)));
}
static inline SgD sg_FPMax(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_minmax(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w));
}
static inline SgD sg_FPMin(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_minmax(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (1u << 8)));
}
static inline SgD sg_FPMaxNum(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_minmax(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w | (1u << 9)));
}
static inline SgD sg_FPMinNum(SgCtx* g, SgB path, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_minmax(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr),
                                            a.w | (1u << 8) | (1u << 9)));
}
static inline SgD sg_FPMulAdd(SgCtx* g, SgB path, SgD addend, SgD a, SgD b, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_fma(g->cpu, addend.d[0], a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), a.w));
}
static inline SgD sg_FPMulAddH(SgCtx* g, SgB path, SgD addend, SgD a, SgD b, SgD fpcr) {
    SnxU64 f = fpcr.d[0] & 0xffffffffull;
    SgD x = sgi_d_u64(32, snx_x64_half(a.d[0], f));
    SgD y = sgi_d_u64(32, snx_x64_half(b.d[0], f));
    return sg_FPMulAdd(g, path, addend, x, y, fpcr);
}
static inline SgD sg_FPSqrt(SgCtx* g, SgB path, SgD a, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_unary(g->cpu, a.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_SQRT << 8)));
}
static inline SgD sg_FPRecipEstimate(SgCtx* g, SgB path, SgD a, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_unary(g->cpu, a.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_RECPE << 8)));
}
static inline SgD sg_FPRSqrtEstimate(SgCtx* g, SgB path, SgD a, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_unary(g->cpu, a.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_RSQRTE << 8)));
}
static inline SgD sg_FPRecpX(SgCtx* g, SgB path, SgD a, SgD fpcr) {
    return sgi_d_u64(a.w, snx_x64_fp_unary(g->cpu, a.d[0], sgi_fp_fpcr(path, fpcr), a.w | (SNX_FP_RECPX << 8)));
}
static inline SgD sg_FPRoundInt(SgCtx* g, SgB path, SgD a, SgD fpcr, int rounding, int exact) {
    SnxU32 desc = a.w | (sgi_fp_rm(rounding) << 8) | ((SnxU32)(exact != 0) << 12);
    return sgi_d_u64(a.w, snx_x64_fp_round(g->cpu, a.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline SgD sg_FPRoundIntN(SgCtx* g, SgB path, SgD a, SgD fpcr, int rounding, long long intsize) {
    SnxU32 desc = a.w | (sgi_fp_rm(rounding) << 8) | ((SnxU32)intsize << 16);
    return sgi_d_u64(a.w, snx_x64_fp_round_int(g->cpu, a.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline SgD sg_FPConvert(SgCtx* g, SgB path, SgD op, SgD fpcr, int rounding, long long to_bits) {
    SnxU32 desc = op.w | ((SnxU32)to_bits << 8) | ((SnxU32)(rounding + 1) << 16);
    return sgi_d_u64((unsigned)to_bits, snx_x64_fp_convert(g->cpu, op.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline SgD sg_FPConvert__1(SgCtx* g, SgB path, SgD op, SgD fpcr, long long to_bits) {
    SnxU32 desc = op.w | ((SnxU32)to_bits << 8);
    return sgi_d_u64((unsigned)to_bits, snx_x64_fp_convert(g->cpu, op.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline SgD sg_FPConvertBF__1(SgCtx* g, SgB path, SgD op, SgD fpcr) {
    return sgi_d_u64(16, snx_x64_fp_bfcvt(g->cpu, op.d[0], sgi_fp_fpcr(path, fpcr)));
}
static inline SgD sg_FPCompare(SgCtx* g, SgB path, SgD a, SgD b, int signal, SgD fpcr) {
    SnxU32 desc = a.w | ((SnxU32)(signal != 0) << 8);
    return sgi_d_u64(4, snx_x64_fp_compare(g->cpu, a.d[0], b.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline SgD sg_FixedToFP(SgCtx* g, SgB path, SgD op, long long fbits, int uns, SgD fpcr, int rounding,
                               long long width) {
    SnxU32 desc = op.w | ((SnxU32)width << 8) | ((SnxU32)(uns != 0) << 16) | ((SnxU32)fbits << 17);
    (void)rounding;
    return sgi_d_u64((unsigned)width, snx_x64_fp_from_int(g->cpu, op.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline SgD sg_FPToFixed(SgCtx* g, SgB path, SgD op, long long fbits, int uns, SgD fpcr, int rounding,
                               long long integer) {
    SnxU32 desc = op.w | ((SnxU32)integer << 8) | ((SnxU32)(uns != 0) << 16) | ((SnxU32)fbits << 17) |
                  (sgi_fp_rm(rounding) << 24);
    return sgi_d_u64((unsigned)integer, snx_x64_fp_to_int(g->cpu, op.d[0], sgi_fp_fpcr(path, fpcr), desc));
}
static inline void sg_FPToFixedJS(SgCtx* g, SgB path, SgD op, SgD fpcr, int is64, long long n, SgD* result, SgD* z) {
    SnxU64 reply;
    (void)is64;
    (void)n;
    reply = snx_x64_fp_jcvt(g->cpu, op.d[0], sgi_fp_fpcr(path, fpcr));
    *result = sgi_d_u64(32, reply & 0xffffffffull);
    *z = sgi_d_u64(1, (reply >> 32) & 1ull);
}
static inline SgD sg_BFDotAdd(SgCtx* g, SgB path, SgD sum, SgD a0, SgD a1, SgD b0, SgD b1, SgD fpcr) {
    SnxU64 pa = (a0.d[0] & 0xffffull) | ((a1.d[0] & 0xffffull) << 16);
    SnxU64 pb = (b0.d[0] & 0xffffull) | ((b1.d[0] & 0xffffull) << 16);
    (void)g;
    (void)path;
    (void)fpcr;
    return sgi_d_u64(32, snx_x64_bfdot(sum.d[0], pa, pb));
}
static inline SgD sg_UnsignedRecipEstimate(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u64(32, snx_x64_estimate(a.d[0], 0));
}
static inline SgD sg_UnsignedRSqrtEstimate(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u64(32, snx_x64_estimate(a.d[0], 1));
}
static inline SgD sg_Sbox(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u64(8, snx_x64_sm4_box(a.d[0]));
}
static inline SgD sg_AESSubBytes(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u128(128, snx_x64_aes(a.d[0], 0), snx_x64_aes(a.d[1], 0));
}
static inline SgD sg_AESInvSubBytes(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u128(128, snx_x64_aes(a.d[0], 1), snx_x64_aes(a.d[1], 1));
}
static inline SgD sg_AESMixColumns(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u128(128, snx_x64_aes(a.d[0], 2), snx_x64_aes(a.d[1], 2));
}
static inline SgD sg_AESInvMixColumns(SgCtx* g, SgD a) {
    (void)g;
    return sgi_d_u128(128, snx_x64_aes(a.d[0], 3), snx_x64_aes(a.d[1], 3));
}
static inline SgD sg_crc32(SgCtx* g, SgD acc_bits, SgD value_bits, long long size, SgS poly) {
    SnxU32 desc = (SnxU32)(size / 8) | ((SnxU32)(poly.v == 0x1EDC6F41u) << 4);
    (void)g;
    return sgi_d_u64(32, snx_x64_crc32(acc_bits.d[0], value_bits.d[0], desc));
}

/* ---- 256-slot sharded spinlock for 16-byte & non-naturally-aligned atomic/exclusive accesses ---- */
#define SGI_SPIN_SLOTS 256u
static uint8_t sgi_spin_locks[SGI_SPIN_SLOTS];

static inline void sgi_spin_lock_one(unsigned slot) {
    while (__atomic_exchange_n(&sgi_spin_locks[slot], 1u, __ATOMIC_ACQUIRE) != 0u) {
        while (__atomic_load_n(&sgi_spin_locks[slot], __ATOMIC_RELAXED) != 0u) {
#if defined(__aarch64__)
            __asm__ volatile("yield" ::: "memory");
#elif defined(__x86_64__)
            __builtin_ia32_pause();
#endif
        }
    }
}

static inline void sgi_spin_unlock_one(unsigned slot) {
    __atomic_store_n(&sgi_spin_locks[slot], 0u, __ATOMIC_RELEASE);
}

static inline void sgi_spin_lock_range(SnxU64 addr, long long size) {
    unsigned s0 = (unsigned)((addr >> 6) & (SGI_SPIN_SLOTS - 1u));
    unsigned s1 = (unsigned)(((addr + (SnxU64)(size > 0 ? size - 1 : 0)) >> 6) & (SGI_SPIN_SLOTS - 1u));
    if (s0 == s1) {
        sgi_spin_lock_one(s0);
    } else if (s0 < s1) {
        sgi_spin_lock_one(s0);
        sgi_spin_lock_one(s1);
    } else {
        sgi_spin_lock_one(s1);
        sgi_spin_lock_one(s0);
    }
}

static inline void sgi_spin_unlock_range(SnxU64 addr, long long size) {
    unsigned s0 = (unsigned)((addr >> 6) & (SGI_SPIN_SLOTS - 1u));
    unsigned s1 = (unsigned)(((addr + (SnxU64)(size > 0 ? size - 1 : 0)) >> 6) & (SGI_SPIN_SLOTS - 1u));
    if (s0 == s1) {
        sgi_spin_unlock_one(s0);
    } else if (s0 < s1) {
        sgi_spin_unlock_one(s1);
        sgi_spin_unlock_one(s0);
    } else {
        sgi_spin_unlock_one(s0);
        sgi_spin_unlock_one(s1);
    }
}

static inline SnxU64 sgi_read_le_bytes(const unsigned char* p, long long size) {
    if (size == 1) return p[0];
    if (size == 2) {
        uint16_t v = 0;
        memcpy(&v, p, 2);
        return SNX_GUEST16(v);
    }
    if (size == 4) {
        uint32_t v = 0;
        memcpy(&v, p, 4);
        return SNX_GUEST32(v);
    }
    {
        uint64_t v = 0;
        memcpy(&v, p, 8);
        return SNX_GUEST64(v);
    }
}

static inline void sgi_write_le_bytes(unsigned char* p, long long size, SnxU64 val) {
    if (size == 1) {
        p[0] = (uint8_t)val;
    } else if (size == 2) {
        uint16_t v = SNX_GUEST16((uint16_t)val);
        memcpy(p, &v, 2);
    } else if (size == 4) {
        uint32_t v = SNX_GUEST32((uint32_t)val);
        memcpy(p, &v, 4);
    } else {
        uint64_t v = SNX_GUEST64((uint64_t)val);
        memcpy(p, &v, 8);
    }
}

/* ---- guest memory ---- */
static inline SgD sg_GuestMemRead(SgCtx* g, SgD address, long long size, int acquire) {
    SnxU64 addr = address.d[0];
    const unsigned char* p = g->cpu->mem + addr;
    int order = acquire ? __ATOMIC_ACQUIRE : __ATOMIC_RELAXED;

    if (size == 1) {
        return sgi_d_u64(8, __atomic_load_n((const uint8_t*)p, order));
    }
    if (size == 2 && (((uintptr_t)p & 1u) == 0u)) {
        return sgi_d_u64(16, SNX_GUEST16(__atomic_load_n((const uint16_t*)p, order)));
    }
    if (size == 4 && (((uintptr_t)p & 3u) == 0u)) {
        return sgi_d_u64(32, SNX_GUEST32(__atomic_load_n((const uint32_t*)p, order)));
    }
    if (size == 8 && (((uintptr_t)p & 7u) == 0u)) {
        return sgi_d_u64(64, SNX_GUEST64(__atomic_load_n((const uint64_t*)p, order)));
    }
    if (size == 16) {
        SnxU64 lo, hi;
        sgi_spin_lock_range(addr, 16);
        if (((uintptr_t)p & 7u) == 0u) {
            lo = SNX_GUEST64(__atomic_load_n((const uint64_t*)p, __ATOMIC_RELAXED));
            hi = SNX_GUEST64(__atomic_load_n((const uint64_t*)(p + 8), __ATOMIC_RELAXED));
        } else {
            lo = sgi_read_le_bytes(p, 8);
            hi = sgi_read_le_bytes(p + 8, 8);
        }
        sgi_spin_unlock_range(addr, 16);
        if (acquire) __atomic_thread_fence(__ATOMIC_ACQUIRE);
        return sgi_d_u128(128, lo, hi);
    }
    if (size == 2 || size == 4 || size == 8) {
        SnxU64 v;
        sgi_spin_lock_range(addr, size);
        v = sgi_read_le_bytes(p, size);
        sgi_spin_unlock_range(addr, size);
        if (acquire) __atomic_thread_fence(__ATOMIC_ACQUIRE);
        return sgi_d_u64((unsigned)(size * 8), v);
    }
    sg_fail("a guest read of unsupported size", size, 0);
    return sgi_d_u64(0, 0);
}

static inline void sg_GuestMemWrite(SgCtx* g, SgD address, long long size, int release, SgD value) {
    SnxU64 addr = address.d[0];
    unsigned char* p = g->cpu->mem + addr;
    int order = release ? __ATOMIC_RELEASE : __ATOMIC_RELAXED;

    if (size == 1) {
        __atomic_store_n((uint8_t*)p, (uint8_t)value.d[0], order);
        return;
    }
    if (size == 2 && (((uintptr_t)p & 1u) == 0u)) {
        __atomic_store_n((uint16_t*)p, SNX_GUEST16((uint16_t)value.d[0]), order);
        return;
    }
    if (size == 4 && (((uintptr_t)p & 3u) == 0u)) {
        __atomic_store_n((uint32_t*)p, SNX_GUEST32((uint32_t)value.d[0]), order);
        return;
    }
    if (size == 8 && (((uintptr_t)p & 7u) == 0u)) {
        __atomic_store_n((uint64_t*)p, SNX_GUEST64((uint64_t)value.d[0]), order);
        return;
    }
    if (size == 16) {
        if (release) __atomic_thread_fence(__ATOMIC_RELEASE);
        sgi_spin_lock_range(addr, 16);
        if (((uintptr_t)p & 7u) == 0u) {
            __atomic_store_n((uint64_t*)p, SNX_GUEST64((uint64_t)value.d[0]), __ATOMIC_RELAXED);
            __atomic_store_n((uint64_t*)(p + 8), SNX_GUEST64((uint64_t)value.d[1]), __ATOMIC_RELAXED);
        } else {
            sgi_write_le_bytes(p, 8, value.d[0]);
            sgi_write_le_bytes(p + 8, 8, value.d[1]);
        }
        sgi_spin_unlock_range(addr, 16);
        return;
    }
    if (size == 2 || size == 4 || size == 8) {
        if (release) __atomic_thread_fence(__ATOMIC_RELEASE);
        sgi_spin_lock_range(addr, size);
        sgi_write_le_bytes(p, size, value.d[0]);
        sgi_spin_unlock_range(addr, size);
        return;
    }
    sg_fail("a guest write of unsupported size", size, 0);
}

/* ---- exclusive monitor & LSE atomics ---- */
static inline unsigned sgi_log2_size(long long size) {
    return size == 1 ? 0u : size == 2 ? 1u : size == 4 ? 2u : 3u;
}

static inline void sg_GuestLoadExclusive(SgCtx* g, SgD address, long long size) {
    SnxU64 addr = address.d[0];
    const unsigned char* p = g->cpu->mem + addr;

    if (size == 16) {
        SnxU64 v1, v2;
        sgi_spin_lock_range(addr, 16);
        if (((uintptr_t)p & 7u) == 0u) {
            v1 = SNX_GUEST64(__atomic_load_n((const uint64_t*)p, __ATOMIC_RELAXED));
            v2 = SNX_GUEST64(__atomic_load_n((const uint64_t*)(p + 8), __ATOMIC_RELAXED));
        } else {
            v1 = sgi_read_le_bytes(p, 8);
            v2 = sgi_read_le_bytes(p + 8, 8);
        }
        sgi_spin_unlock_range(addr, 16);
        g->cpu->excl_val = v1;
        g->cpu->excl_val2 = v2;
        g->cpu->excl_size = 3u | 0x10u;
        g->exclusive[0] = v1;
        g->exclusive[1] = v2;
        g->exclusive_count = 2;
    } else if (size == 1 || size == 2 || size == 4 || size == 8) {
        SnxU64 v;
        if (size == 1) {
            v = __atomic_load_n((const uint8_t*)p, __ATOMIC_ACQUIRE);
        } else if (size == 2 && (((uintptr_t)p & 1u) == 0u)) {
            v = SNX_GUEST16(__atomic_load_n((const uint16_t*)p, __ATOMIC_ACQUIRE));
        } else if (size == 4 && (((uintptr_t)p & 3u) == 0u)) {
            v = SNX_GUEST32(__atomic_load_n((const uint32_t*)p, __ATOMIC_ACQUIRE));
        } else if (size == 8 && (((uintptr_t)p & 7u) == 0u)) {
            v = SNX_GUEST64(__atomic_load_n((const uint64_t*)p, __ATOMIC_ACQUIRE));
        } else {
            sgi_spin_lock_range(addr, size);
            v = sgi_read_le_bytes(p, size);
            sgi_spin_unlock_range(addr, size);
        }
        g->cpu->excl_val = v;
        g->cpu->excl_size = sgi_log2_size(size);
        g->exclusive[0] = v;
        g->exclusive_count = 1;
    } else {
        sg_fail("load-exclusive of unsupported size", size, 0);
    }
    g->cpu->excl_addr = addr;
    g->cpu->excl_on = 1;
    g->exclusive_next = 0;
}

static inline SgD sg_GuestExclusiveValue(SgCtx* g, SgD address, long long size) {
    (void)address;
    if (g->exclusive_next >= g->exclusive_count) sg_fail("exclusive read without load-exclusive", size, 0);
    return sgi_d_u64((unsigned)(size * 8), g->exclusive[g->exclusive_next++]);
}

static inline void sg_GuestStoreExclusive(SgCtx* g, SgD address, long long size, SgD value) {
    SnxU64 addr = address.d[0];
    unsigned char* p = g->cpu->mem + addr;
    int status = 1;

    if (size == 16) {
        if (g->cpu->excl_on && g->cpu->excl_addr == addr && g->cpu->excl_size == (3u | 0x10u)) {
            SnxU64 c0, c1;
            sgi_spin_lock_range(addr, 16);
            if (((uintptr_t)p & 7u) == 0u) {
                c0 = SNX_GUEST64(__atomic_load_n((const uint64_t*)p, __ATOMIC_RELAXED));
                c1 = SNX_GUEST64(__atomic_load_n((const uint64_t*)(p + 8), __ATOMIC_RELAXED));
                if (c0 == g->cpu->excl_val && c1 == g->cpu->excl_val2) {
                    __atomic_store_n((uint64_t*)p, SNX_GUEST64((uint64_t)value.d[0]), __ATOMIC_RELEASE);
                    __atomic_store_n((uint64_t*)(p + 8), SNX_GUEST64((uint64_t)value.d[1]), __ATOMIC_RELEASE);
                    status = 0;
                }
            } else {
                c0 = sgi_read_le_bytes(p, 8);
                c1 = sgi_read_le_bytes(p + 8, 8);
                if (c0 == g->cpu->excl_val && c1 == g->cpu->excl_val2) {
                    sgi_write_le_bytes(p, 8, value.d[0]);
                    sgi_write_le_bytes(p + 8, 8, value.d[1]);
                    status = 0;
                }
            }
            sgi_spin_unlock_range(addr, 16);
        }
        g->cpu->excl_on = 0;
    } else if (size == 1 || size == 2 || size == 4 || size == 8) {
        unsigned sz = sgi_log2_size(size);
        if (g->cpu->excl_on && g->cpu->excl_addr == addr && (g->cpu->excl_size & 3u) >= sz) {
            if (size == 1) {
                uint8_t exp = (uint8_t)g->cpu->excl_val, des = (uint8_t)value.d[0];
                status = __atomic_compare_exchange_n((uint8_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)
                             ? 0
                             : 1;
            } else if (size == 2 && (((uintptr_t)p & 1u) == 0u)) {
                uint16_t exp = SNX_GUEST16((uint16_t)g->cpu->excl_val), des = SNX_GUEST16((uint16_t)value.d[0]);
                status = __atomic_compare_exchange_n((uint16_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)
                             ? 0
                             : 1;
            } else if (size == 4 && (((uintptr_t)p & 3u) == 0u)) {
                uint32_t exp = SNX_GUEST32((uint32_t)g->cpu->excl_val), des = SNX_GUEST32((uint32_t)value.d[0]);
                status = __atomic_compare_exchange_n((uint32_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)
                             ? 0
                             : 1;
            } else if (size == 8 && (((uintptr_t)p & 7u) == 0u)) {
                uint64_t exp = SNX_GUEST64((uint64_t)g->cpu->excl_val), des = SNX_GUEST64((uint64_t)value.d[0]);
                status = __atomic_compare_exchange_n((uint64_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)
                             ? 0
                             : 1;
            } else {
                SnxU64 mask = (size == 8) ? ~0ull : ((1ull << (size * 8)) - 1ull);
                sgi_spin_lock_range(addr, size);
                if ((sgi_read_le_bytes(p, size) & mask) == (g->cpu->excl_val & mask)) {
                    sgi_write_le_bytes(p, size, value.d[0]);
                    status = 0;
                }
                sgi_spin_unlock_range(addr, size);
            }
        }
        g->cpu->excl_on = 0;
    } else {
        sg_fail("store-exclusive of unsupported size", size, 0);
    }
    g->status = status;
    g->has_status = 1;
}

static inline SgD sg_GuestExclusiveStatus(SgCtx* g) {
    if (!g->has_status) sg_fail("exclusive status without store-exclusive", 0, 0);
    return sgi_d_u64(1, (SnxU64)(g->status & 1));
}

static inline void sg_ClearExclusiveLocal(SgCtx* g) { g->cpu->excl_on = 0; }

static inline SnxU64 sgi_rmw_apply(int op, unsigned w, SnxU64 oldv, SnxU64 v) {
    switch (op) {
    case 0: return oldv + v;
    case 1: return oldv & v;
    case 2: return oldv ^ v;
    case 3: return oldv | v;
    case 8: return v;
    default: {
        int is_signed = (op == 4 || op == 5);
        int is_min = (op == 5 || op == 7);
        int lt;
        if (is_signed) {
            int64_t sa = (w == 8) ? (int8_t)oldv : (w == 16) ? (int16_t)oldv : (w == 32) ? (int32_t)oldv : (int64_t)oldv;
            int64_t sb = (w == 8) ? (int8_t)v : (w == 16) ? (int16_t)v : (w == 32) ? (int32_t)v : (int64_t)v;
            lt = sa < sb;
        } else {
            SnxU64 m = sg_ones(w);
            lt = (oldv & m) < (v & m);
        }
        return is_min ? (lt ? oldv : v) : (lt ? v : oldv);
    }
    }
}

static inline SgD sgi_guest_rmw(SgCtx* g, int op, SgD addr_d, SgD v) {
    SnxU64 addr = addr_d.d[0];
    unsigned char* p = g->cpu->mem + addr;
    unsigned w = v.w;
    if (w == 8) {
        uint8_t cur = __atomic_load_n((uint8_t*)p, __ATOMIC_RELAXED);
        for (;;) {
            uint8_t next = (uint8_t)sgi_rmw_apply(op, 8, cur, v.d[0]);
            if (__atomic_compare_exchange_n((uint8_t*)p, &cur, next, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                return sgi_d_u64(8, cur);
        }
    } else if (w == 16 && (((uintptr_t)p & 1u) == 0u)) {
        uint16_t cur = __atomic_load_n((uint16_t*)p, __ATOMIC_RELAXED);
        for (;;) {
            uint16_t host_old = SNX_GUEST16(cur);
            uint16_t next = SNX_GUEST16((uint16_t)sgi_rmw_apply(op, 16, host_old, v.d[0]));
            if (__atomic_compare_exchange_n((uint16_t*)p, &cur, next, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                return sgi_d_u64(16, host_old);
        }
    } else if (w == 32 && (((uintptr_t)p & 3u) == 0u)) {
        uint32_t cur = __atomic_load_n((uint32_t*)p, __ATOMIC_RELAXED);
        for (;;) {
            uint32_t host_old = SNX_GUEST32(cur);
            uint32_t next = SNX_GUEST32((uint32_t)sgi_rmw_apply(op, 32, host_old, v.d[0]));
            if (__atomic_compare_exchange_n((uint32_t*)p, &cur, next, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                return sgi_d_u64(32, host_old);
        }
    } else if (w == 64 && (((uintptr_t)p & 7u) == 0u)) {
        uint64_t cur = __atomic_load_n((uint64_t*)p, __ATOMIC_RELAXED);
        for (;;) {
            uint64_t host_old = SNX_GUEST64(cur);
            uint64_t next = SNX_GUEST64((uint64_t)sgi_rmw_apply(op, 64, host_old, v.d[0]));
            if (__atomic_compare_exchange_n((uint64_t*)p, &cur, next, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                return sgi_d_u64(64, host_old);
        }
    } else if (w == 16 || w == 32 || w == 64) {
        long long bytes = (long long)(w / 8u);
        SnxU64 oldv, next;
        sgi_spin_lock_range(addr, bytes);
        oldv = sgi_read_le_bytes(p, bytes);
        next = sgi_rmw_apply(op, w, oldv, v.d[0]);
        sgi_write_le_bytes(p, bytes, next);
        sgi_spin_unlock_range(addr, bytes);
        return sgi_d_u64(w, oldv);
    }
    sg_fail("atomic RMW of unsupported width", w, op);
    return sgi_d_u64(0, 0);
}

static inline SgD sg_GuestAtomicAdd(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 0, a, v); }
static inline SgD sg_GuestAtomicAnd(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 1, a, v); }
static inline SgD sg_GuestAtomicXor(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 2, a, v); }
static inline SgD sg_GuestAtomicOr(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 3, a, v); }
static inline SgD sg_GuestAtomicSMax(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 4, a, v); }
static inline SgD sg_GuestAtomicSMin(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 5, a, v); }
static inline SgD sg_GuestAtomicUMax(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 6, a, v); }
static inline SgD sg_GuestAtomicUMin(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 7, a, v); }
static inline SgD sg_GuestAtomicSwap(SgCtx* g, SgD a, SgD v) { return sgi_guest_rmw(g, 8, a, v); }

static inline SgD sg_GuestCompareSwap(SgCtx* g, SgD address, SgD expected, SgD desired) {
    SnxU64 addr = address.d[0];
    unsigned w = expected.w;
    unsigned char* p = g->cpu->mem + addr;
    if (w == 128) {
        SnxU64 o0, o1;
        sgi_spin_lock_range(addr, 16);
        if (((uintptr_t)p & 7u) == 0u) {
            o0 = SNX_GUEST64(__atomic_load_n((const uint64_t*)p, __ATOMIC_RELAXED));
            o1 = SNX_GUEST64(__atomic_load_n((const uint64_t*)(p + 8), __ATOMIC_RELAXED));
            if (o0 == expected.d[0] && o1 == expected.d[1]) {
                __atomic_store_n((uint64_t*)p, SNX_GUEST64((uint64_t)desired.d[0]), __ATOMIC_RELEASE);
                __atomic_store_n((uint64_t*)(p + 8), SNX_GUEST64((uint64_t)desired.d[1]), __ATOMIC_RELEASE);
            }
        } else {
            o0 = sgi_read_le_bytes(p, 8);
            o1 = sgi_read_le_bytes(p + 8, 8);
            if (o0 == expected.d[0] && o1 == expected.d[1]) {
                sgi_write_le_bytes(p, 8, desired.d[0]);
                sgi_write_le_bytes(p + 8, 8, desired.d[1]);
            }
        }
        sgi_spin_unlock_range(addr, 16);
        return sgi_d_u128(128, o0, o1);
    } else if (w == 8) {
        uint8_t exp = (uint8_t)expected.d[0], des = (uint8_t)desired.d[0];
        __atomic_compare_exchange_n((uint8_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return sgi_d_u64(8, exp);
    } else if (w == 16 && (((uintptr_t)p & 1u) == 0u)) {
        uint16_t exp = SNX_GUEST16((uint16_t)expected.d[0]), des = SNX_GUEST16((uint16_t)desired.d[0]);
        __atomic_compare_exchange_n((uint16_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return sgi_d_u64(16, SNX_GUEST16(exp));
    } else if (w == 32 && (((uintptr_t)p & 3u) == 0u)) {
        uint32_t exp = SNX_GUEST32((uint32_t)expected.d[0]), des = SNX_GUEST32((uint32_t)desired.d[0]);
        __atomic_compare_exchange_n((uint32_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return sgi_d_u64(32, SNX_GUEST32(exp));
    } else if (w == 64 && (((uintptr_t)p & 7u) == 0u)) {
        uint64_t exp = SNX_GUEST64((uint64_t)expected.d[0]), des = SNX_GUEST64((uint64_t)desired.d[0]);
        __atomic_compare_exchange_n((uint64_t*)p, &exp, des, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return sgi_d_u64(64, SNX_GUEST64(exp));
    } else if (w == 16 || w == 32 || w == 64) {
        long long bytes = (long long)(w / 8u);
        SnxU64 mask = (w == 64) ? ~0ull : ((1ull << w) - 1ull);
        SnxU64 oldv;
        sgi_spin_lock_range(addr, bytes);
        oldv = sgi_read_le_bytes(p, bytes);
        if ((oldv & mask) == (expected.d[0] & mask)) sgi_write_le_bytes(p, bytes, desired.d[0]);
        sgi_spin_unlock_range(addr, bytes);
        return sgi_d_u64(w, oldv);
    }
    sg_fail("CAS of unsupported width", w, 0);
    return sgi_d_u64(0, 0);
}

/* ---- barriers & hints ---- */
enum { SG_MBReqTypes_Reads, SG_MBReqTypes_Writes, SG_MBReqTypes_All };

static inline void sg_DataMemoryBarrier(SgCtx* g, long long domain, long long types) {
    (void)g;
    (void)domain;
    (void)types;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static inline void sg_DataSynchronizationBarrier(SgCtx* g, long long domain, long long types, long long nxs) {
    (void)nxs;
    sg_DataMemoryBarrier(g, domain, types);
}
static inline void sg_SpeculativeStoreBypassBarrierToVA(SgCtx* g) {
    (void)g;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static inline void sg_SpeculativeStoreBypassBarrierToPA(SgCtx* g) {
    (void)g;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static inline void sg_InstructionSynchronizationBarrier(SgCtx* g) {
    (void)g;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static inline void sg_ConsumptionOfSpeculativeDataBarrier(SgCtx* g) { (void)g; }
static inline void sg_SynchronizeErrors(SgCtx* g) { (void)g; }
static inline void sg_TakeUnmaskedSErrorInterrupts(SgCtx* g) { (void)g; }
static inline void sg_Hint_DGH(SgCtx* g) { (void)g; }
static inline void sg_Hint_CLRBHB(SgCtx* g) { (void)g; }
static inline void sg_ProfilingSynchronizationBarrier(SgCtx* g) { (void)g; }
static inline void sg_TraceSynchronizationBarrier(SgCtx* g) { (void)g; }
static inline void sg_Hint_Yield(SgCtx* g) { (void)g; }
static inline void sg_Hint_WFE(SgCtx* g) {
    if (g->cpu->rt && g->cpu->rt->wfe) g->cpu->rt->wfe(g->cpu);
}
static inline void sg_Hint_WFI(SgCtx* g) { (void)g; }
static inline void sg_SendEvent(SgCtx* g) {
    if (g->cpu->rt && g->cpu->rt->sev) g->cpu->rt->sev();
}
static inline void sg_SendEventLocal(SgCtx* g) { sg_SendEvent(g); }

/* ---- branch ---- */
static inline void sg_branch_to(SgCtx* g, SgD target, SgB when) {
    g->branched = 1;
    g->target = target.d[0];
    g->taken = when;
}

/* Generated by sailgen after this header */
static int sg_decode(SgCtx* g);

/* Execute one instruction covered by a64_risc.roots.
   Returns 1 on success (*next_pc updated), 0 if not in sailgen's table (e.g. B/BL/SVC/BRK/SYS), -1 on UNDEF. */
static inline int snx_a64_interp_sail_step(CPU* cpu, SnxU32 word, SnxU64 pc, SnxU64 features, SnxU64* next_pc) {
    SgCtx g;
    memset(&g, 0, sizeof g);
    g.cpu = cpu;
    g.word = word;
    g.pc = pc;
    g.features = features;
    if (!sg_decode(&g)) return 0;
    if (g.undefined) return -1;
    *next_pc = (g.branched && sgi_bval(g.taken)) ? g.target : (pc + 4);
    return 1;
}

#endif /* SNX_SAILGEN_INTERP_A64_H */
