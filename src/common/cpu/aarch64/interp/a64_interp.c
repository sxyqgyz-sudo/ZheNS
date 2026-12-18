/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Pure-C AArch64 software interpreter with thread-local lock-free RW pre-decoded basic-block cache,
   computed-goto fast path for the hottest A64 instructions, direct block chaining, and full 909-instruction
   sailgen fallback. Zero PROT_EXEC memory is allocated or touched. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "common/cpu/aarch64/interp/a64_interp.h"
#include "common/cpu/aarch64/a64_decoder.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

void snx_a64_interp_vec_fp32_slow(CPU* cpu, u32 desc, u8 rd, u8 rn, u8 rm);
#if defined(__OHOS__)
[[gnu::weak]] void snx_ohos_perf_sync_guest_self(void);
#endif

/* ---- micro-op IR for RW pre-decoded basic blocks ---- */

enum {
    IROP_SAIL = 0, /* Cold-path: delegate exact 909-op semantics to sailgen */
    IROP_NOP,

    /* Immediate arithmetic (Rn=31 is SP; ADD/SUB Rd=31 is SP; ADDS/SUBS Rd=31 is XZR) */
    IROP_ADD_I32,
    IROP_ADD_I64,
    IROP_ADDS_I32,
    IROP_ADDS_I64,
    IROP_SUB_I32,
    IROP_SUB_I64,
    IROP_SUBS_I32,
    IROP_SUBS_I64,

    /* Shifted-register arithmetic (Rd/Rn/Rm=31 is XZR) */
    IROP_ADD_S32,
    IROP_ADD_S64,
    IROP_ADDS_S32,
    IROP_ADDS_S64,
    IROP_SUB_S32,
    IROP_SUB_S64,
    IROP_SUBS_S32,
    IROP_SUBS_S64,

    /* Shifted-register logic (Rd/Rn/Rm=31 is XZR) */
    IROP_LOG_32,
    IROP_LOG_64,

    /* Move wide & PC-relative address */
    IROP_MOVZ_32,
    IROP_MOVZ_64,
    IROP_MOVN_32,
    IROP_MOVN_64,
    IROP_MOVK_32,
    IROP_MOVK_64,
    IROP_ADR,

    /* Conditional select */
    IROP_CSEL_32,
    IROP_CSEL_64,

    /* Integer multiply-add/sub & bitfield extract/insert */
    IROP_MADD_32,
    IROP_MADD_64,
    IROP_MSUB_32,
    IROP_MSUB_64,
    IROP_SMADDL,
    IROP_SMSUBL,
    IROP_UMADDL,
    IROP_UMSUBL,
    IROP_UBFM,
    IROP_SBFM,
    IROP_BFM,

    /* High-frequency general & SIMD/FP loads & stores (Rn=31 is SP; GPR Rt/Rt2=31 is XZR) */
    IROP_LDR_UOFF,   /* aux: size_code(0..3) | (signed<<4) | (sext64<<5) */
    IROP_STR_UOFF,   /* aux: size_code(0..3) */
    IROP_LDR_WB,     /* pre/post-indexed LDR/LDRB/LDRH/LDRSB/LDRSH/LDRSW; aux: sz(0..3)|(pre<<2)|(signed<<4)|(sext64<<5) */
    IROP_STR_WB,     /* pre/post-indexed STR/STRB/STRH; aux: sz(0..3)|(pre<<2) */
    IROP_LDP,        /* 32/64/SW offset/pre/post LDP; aux: is64|(wb_mode<<1)|(sext32<<4): wb 0=off,1=post,2=pre */
    IROP_STP,        /* 32/64 offset/pre/post STP; aux: is64|(wb_mode<<1) */
    IROP_LDR_V_UOFF, /* 8/16/32/64/128-bit SIMD&FP unsigned/unscaled load; aux: bytes */
    IROP_STR_V_UOFF, /* 8/16/32/64/128-bit SIMD&FP unsigned/unscaled store; aux: bytes */
    IROP_LDR_V_WB,   /* 8/16/32/64/128-bit SIMD&FP pre/post-indexed load; aux: bytes | (pre<<8) */
    IROP_STR_V_WB,   /* 8/16/32/64/128-bit SIMD&FP pre/post-indexed store; aux: bytes | (pre<<8) */
    IROP_LDP_V,      /* 32/64-bit SIMD&FP pair load (S/D); aux: is64 | (wb_mode<<1) */
    IROP_STP_V,      /* 32/64-bit SIMD&FP pair store (S/D); aux: is64 | (wb_mode<<1) */
    IROP_LDP_Q,      /* 128-bit NEON LDP Q; aux: wb_mode (0=off, 1=post, 2=pre) */
    IROP_STP_Q,      /* 128-bit NEON STP Q; aux: wb_mode (0=off, 1=post, 2=pre) */
    IROP_LDR_REG,    /* GPR register-offset load; aux: sz|ext_flags|(opt<<8)|(shift<<12) */
    IROP_STR_REG,    /* GPR register-offset store; aux: sz|(opt<<8)|(shift<<12) */
    IROP_LDR_V_REG,  /* SIMD&FP register-offset load; aux: bytes|(opt<<8)|(shift<<12) */
    IROP_STR_V_REG,  /* SIMD&FP register-offset store; aux: bytes|(opt<<8)|(shift<<12) */

    /* Scalar single/double-precision floating-point fast paths (hardware C FP when fpcr==0, else L_SAIL) */
    IROP_FMOV_S,
    IROP_FMOV_D,
    IROP_FMOV_IMM_S,
    IROP_FMOV_IMM_D,
    IROP_FMOV_GPR,   /* rm: 0=W<-S, 1=S<-W, 2=X<-D, 3=D<-X */
    IROP_FABS_S,
    IROP_FABS_D,
    IROP_FNEG_S,
    IROP_FNEG_D,
    IROP_FADD_S,
    IROP_FADD_D,
    IROP_FSUB_S,
    IROP_FSUB_D,
    IROP_FMUL_S,
    IROP_FMUL_D,
    IROP_FDIV_S,
    IROP_FDIV_D,
    IROP_FMADD_S,
    IROP_FMADD_D,
    IROP_FMSUB_S,
    IROP_FMSUB_D,
    IROP_FCMP_S,
    IROP_FCMP_D,
    IROP_SCVTF_S,
    IROP_SCVTF_D,
    IROP_FCVTZS_S,
    IROP_FCVTZS_D,

    /* 128-bit / 64-bit NEON zero / copy / bitwise / broadcast / 2S&4S float fast paths */
    IROP_VEC_ZERO,
    IROP_VEC_MOV128,
    IROP_VEC_ORR128,
    IROP_VEC_BITWISE,
    IROP_VEC_DUP_ELEM,
    IROP_VEC_DUP_GPR,
    IROP_VEC_FADD_S,
    IROP_VEC_FSUB_S,
    IROP_VEC_FMUL_S,
    IROP_VEC_FMLA_S,
    IROP_VEC_FMLS_S,
    IROP_VEC_FMUL_SI,
    IROP_VEC_FMLA_SI,
    IROP_VEC_FMLS_SI,

    /* Non-terminating SYS / MRS / MSR */
    IROP_SYS,

    /* Block terminators (all opcodes >= IROP_FALLTHROUGH terminate a basic block) */
    IROP_FALLTHROUGH,
    IROP_SAIL_TERM,
    IROP_B,
    IROP_BL,
    IROP_B_COND,
    IROP_CBZ_32,
    IROP_CBZ_64,
    IROP_CBNZ_32,
    IROP_CBNZ_64,
    IROP_TBZ,
    IROP_TBNZ,
    IROP_BR,
    IROP_BLR,
    IROP_RET,
    IROP_SVC,
    IROP_BRK,
    IROP_UNDEF,
    IROP_COUNT
};

typedef struct InterpOp {
    u8 op;
    u8 rd;
    u8 rn;
    u8 rm;
    u32 aux;
    u64 imm;
} InterpOp;

typedef struct InterpBlock {
    u64 pc;
    u64 end_pc;
    struct InterpBlock* next_taken;
    struct InterpBlock* next_fall;
    u32 count;
    u32 dead;
    InterpOp ops[];
} InterpBlock;

#define INTERP_HASH_BITS 14u
#define INTERP_HASH_SIZE (1u << INTERP_HASH_BITS)
#define INTERP_HASH_MASK (INTERP_HASH_SIZE - 1u)
#define INTERP_POOL_BYTES (4u * 1024u * 1024u)
#define INTERP_BLOCK_MAX_OPS 64u
#define INTERP_POLL_BUDGET 64u
#define INTERP_PAGE_WORDS 1024u
#define INTERP_INVAL_RING_SIZE 64u
#define INTERP_INVAL_RING_MASK (INTERP_INVAL_RING_SIZE - 1u)
#define INTERP_INVAL_MAX_SPAN_BYTES (256ull * 4096ull)

typedef struct InterpInvalRange {
    _Atomic u64 seq;
    u64 first_page;
    u64 last_page;
} InterpInvalRange;

typedef struct InterpCache {
    u64 gen;
    u64 full_gen;
    u32 resets;
    size_t used;
    u8* pool;
    u64 page_bits[INTERP_PAGE_WORDS];
    InterpBlock* table[INTERP_HASH_SIZE];
} InterpCache;

static _Atomic u64 g_inval_gen = 1;
static _Atomic u64 g_full_inval_gen = 1;
static atomic_flag g_inval_lock = ATOMIC_FLAG_INIT;
static InterpInvalRange g_inval_ring[INTERP_INVAL_RING_SIZE];
static pthread_once_t g_tls_once = PTHREAD_ONCE_INIT;
static pthread_key_t g_tls_key;

static inline u32 page_bit_index(u64 page) {
    return (u32)((page ^ (page >> 16) ^ (page >> 32)) & (INTERP_PAGE_WORDS * 64u - 1u));
}

static inline void cache_page_mark(InterpCache* c, u64 page) {
    u32 bit = page_bit_index(page);
    c->page_bits[bit >> 6] |= (1ull << (bit & 63u));
}

static inline int cache_page_may_contain(const InterpCache* c, u64 page) {
    u32 bit = page_bit_index(page);
    return ((c->page_bits[bit >> 6] >> (bit & 63u)) & 1ull) != 0ull;
}

static inline size_t block_alloc_bytes(u32 op_count) {
    return (sizeof(InterpBlock) + (size_t)op_count * sizeof(InterpOp) + 15u) & ~(size_t)15u;
}

static inline u32 pc_hash(u64 pc) {
    u64 x = pc >> 2;
    x ^= x >> 14;
    x *= 0x9e3779b97f4a7c15ull;
    return (u32)(x >> (64 - INTERP_HASH_BITS)) & INTERP_HASH_MASK;
}

static void cache_destroy(void* ptr) {
    InterpCache* c = (InterpCache*)ptr;
    if (!c) return;
    free(c->pool);
    free(c);
}

static void tls_init_once(void) { pthread_key_create(&g_tls_key, cache_destroy); }

void snx_a64_interp_init(void) { pthread_once(&g_tls_once, tls_init_once); }

void snx_a64_interp_invalidate(u64 addr, u64 size) {
    u64 first_page, last_page, seq;
    InterpInvalRange* slot;

    while (atomic_flag_test_and_set_explicit(&g_inval_lock, memory_order_acquire)) {
    }
    if (size == 0ull || size > INTERP_INVAL_MAX_SPAN_BYTES || (addr + size < addr)) {
        atomic_fetch_add_explicit(&g_full_inval_gen, 1, memory_order_release);
        seq = atomic_load_explicit(&g_inval_gen, memory_order_relaxed) + 1ull;
        atomic_store_explicit(&g_inval_gen, seq, memory_order_release);
        atomic_flag_clear_explicit(&g_inval_lock, memory_order_release);
        return;
    }

    first_page = addr >> 12;
    last_page = (addr + size - 1ull) >> 12;
    seq = atomic_load_explicit(&g_inval_gen, memory_order_relaxed) + 1ull;
    slot = &g_inval_ring[seq & INTERP_INVAL_RING_MASK];
    atomic_store_explicit(&slot->seq, 0ull, memory_order_release);
    slot->first_page = first_page;
    slot->last_page = last_page;
    atomic_store_explicit(&slot->seq, seq, memory_order_release);
    atomic_store_explicit(&g_inval_gen, seq, memory_order_release);
    atomic_flag_clear_explicit(&g_inval_lock, memory_order_release);
}

static InterpCache* cache_get(void) {
    InterpCache* c;
    pthread_once(&g_tls_once, tls_init_once);
    c = (InterpCache*)pthread_getspecific(g_tls_key);
    if (c) return c;
    c = (InterpCache*)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->pool = (u8*)malloc(INTERP_POOL_BYTES);
    if (!c->pool) {
        free(c);
        return NULL;
    }
    c->full_gen = atomic_load_explicit(&g_full_inval_gen, memory_order_acquire);
    c->gen = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
    pthread_setspecific(g_tls_key, c);
    return c;
}

static void cache_reset(InterpCache* c, u64 gen) {
    memset(c->table, 0, sizeof c->table);
    memset(c->page_bits, 0, sizeof c->page_bits);
    c->used = 0;
    c->gen = gen;
    c->full_gen = atomic_load_explicit(&g_full_inval_gen, memory_order_acquire);
    ++c->resets;
}

static inline int page_in_ranges(u64 pg, const u64* lo, const u64* hi, u32 nr) {
    u32 i;
    for (i = 0; i < nr; ++i) {
        if (pg >= lo[i] && pg <= hi[i]) return 1;
    }
    return 0;
}

/* Synchronize TLS block cache with global range invalidations.
   Returns 1 if any block in this thread's cache was evicted or reset, 0 if unaffected. */
static int cache_sync(InterpCache* c, u64 target_gen) {
    u64 full_g = atomic_load_explicit(&g_full_inval_gen, memory_order_acquire);
    u64 delta;
    u64 hit_lo[INTERP_INVAL_RING_SIZE];
    u64 hit_hi[INTERP_INVAL_RING_SIZE];
    u32 hit_cnt = 0;
    u64 s;
    size_t off;

    if (c->full_gen != full_g || target_gen < c->gen) {
        cache_reset(c, target_gen);
        return 1;
    }
    delta = target_gen - c->gen;
    if (delta == 0ull) return 0;
    if (delta >= (INTERP_INVAL_RING_SIZE - 4u)) {
        cache_reset(c, target_gen);
        return 1;
    }

    for (s = c->gen + 1ull; s <= target_gen; ++s) {
        const InterpInvalRange* slot = &g_inval_ring[s & INTERP_INVAL_RING_MASK];
        u64 slot_seq = atomic_load_explicit(&slot->seq, memory_order_acquire);
        u64 p0, p1, p;
        int may_hit = 0;
        if (slot_seq != s) {
            cache_reset(c, target_gen);
            return 1;
        }
        p0 = slot->first_page;
        p1 = slot->last_page;
        if (atomic_load_explicit(&slot->seq, memory_order_acquire) != s ||
            atomic_load_explicit(&g_full_inval_gen, memory_order_acquire) != full_g) {
            cache_reset(c, target_gen);
            return 1;
        }
        for (p = p0; p <= p1; ++p) {
            if (cache_page_may_contain(c, p)) {
                may_hit = 1;
                break;
            }
        }
        if (may_hit) {
            hit_lo[hit_cnt] = p0;
            hit_hi[hit_cnt] = p1;
            ++hit_cnt;
        }
    }

    if (hit_cnt == 0u) {
        c->gen = target_gen;
        return 0;
    }

    /* Selective page eviction: unlink only affected blocks and rebuild exact page bitmap */
    memset(c->page_bits, 0, sizeof c->page_bits);
    off = 0;
    while (off < c->used) {
        InterpBlock* b = (InterpBlock*)(c->pool + off);
        u64 pg = b->pc >> 12;
        off += block_alloc_bytes(b->count);
        if (!b->dead && page_in_ranges(pg, hit_lo, hit_hi, hit_cnt)) {
            u32 h = pc_hash(b->pc);
            b->dead = 1u;
            b->next_taken = NULL;
            b->next_fall = NULL;
            if (c->table[h] == b) c->table[h] = NULL;
        }
        if (!b->dead) {
            cache_page_mark(c, pg);
            if (b->next_taken &&
                (b->next_taken->dead || page_in_ranges(b->next_taken->pc >> 12, hit_lo, hit_hi, hit_cnt))) {
                b->next_taken = NULL;
            }
            if (b->next_fall &&
                (b->next_fall->dead || page_in_ranges(b->next_fall->pc >> 12, hit_lo, hit_hi, hit_cnt))) {
                b->next_fall = NULL;
            }
        }
    }
    c->gen = target_gen;
    ++c->resets;
    return 1;
}

/* ---- helpers ---- */

static inline i64 sext_bits(u64 v, unsigned bits) {
    u64 sign = 1ull << (bits - 1u);
    u64 mask = (bits == 64u) ? ~0ull : ((1ull << bits) - 1ull);
    v &= mask;
    return (i64)((v ^ sign) - sign);
}

static inline u64 read_xzr(const CPU* cpu, u8 r) { return r == 31 ? 0ull : cpu->x[r]; }
static inline void write_xzr(CPU* cpu, u8 r, u64 v) {
    if (r != 31) cpu->x[r] = v;
}
static inline u64 read_sp(const CPU* cpu, u8 r) { return cpu->x[r]; }
static inline void write_sp(CPU* cpu, u8 r, u64 v) { cpu->x[r] = v; }

static inline u32 read_s_bits(const CPU* cpu, u8 r) { return SNX_VS(cpu->v[r], 0); }
static inline u64 read_d_bits(const CPU* cpu, u8 r) { return SNX_VD(cpu->v[r], 0); }
static inline void write_s_bits(CPU* cpu, u8 r, u32 bits) {
    cpu->v[r].d[0] = 0;
    cpu->v[r].d[1] = 0;
    SNX_VSET_S(cpu->v[r], 0, bits);
}
static inline void write_d_bits(CPU* cpu, u8 r, u64 bits) {
    SNX_VSET_D(cpu->v[r], 0, bits);
    cpu->v[r].d[1] = 0;
}

static inline f32 bits_to_f32(u32 bits) {
    f32 v;
    memcpy(&v, &bits, 4);
    return v;
}
static inline u32 f32_to_bits(f32 v) {
    u32 bits;
    memcpy(&bits, &v, 4);
    return bits;
}
static inline f64 bits_to_f64(u64 bits) {
    f64 v;
    memcpy(&v, &bits, 8);
    return v;
}
static inline u64 f64_to_bits(f64 v) {
    u64 bits;
    memcpy(&bits, &v, 8);
    return bits;
}

/* Single-rounding IEEE-754 FMA for f32 without requiring libm on non-FMA x86_64 hosts */
static inline u32 fma_f32_exact(u32 nbits, u32 mbits, u32 abits) {
#if defined(__aarch64__) || defined(__FMA__)
    f32 r = __builtin_fmaf(bits_to_f32(nbits), bits_to_f32(mbits), bits_to_f32(abits));
    return f32_to_bits(r);
#else
    if (((nbits & 0x7F800000u) == 0x7F800000u) || ((mbits & 0x7F800000u) == 0x7F800000u) ||
        ((abits & 0x7F800000u) == 0x7F800000u))
        return 0x7F800000u; /* triggers L_SAIL exact fallback */
    f64 p = (f64)bits_to_f32(nbits) * (f64)bits_to_f32(mbits);
    f64 z = (f64)bits_to_f32(abits);
    f64 s = p + z;
    f64 t = s - p;
    f64 err = (p - (s - t)) + (z - t);
    if (err != 0.0) {
        u64 sb = f64_to_bits(s);
        if ((err < 0.0) != (s < 0.0)) sb -= 1ull;
        sb |= 1ull;
        s = bits_to_f64(sb);
    }
    return f32_to_bits((f32)s);
#endif
}

static inline int cond_holds(const CPU* cpu, u8 cond) {
    int r;
    switch (cond >> 1) {
    case 0: r = cpu->z != 0; break;                                         /* EQ / NE */
    case 1: r = cpu->cf != 0; break;                                        /* CS / CC */
    case 2: r = cpu->n != 0; break;                                         /* MI / PL */
    case 3: r = cpu->vf != 0; break;                                        /* VS / VC */
    case 4: r = (cpu->cf != 0) && (cpu->z == 0); break;                     /* HI / LS */
    case 5: r = (cpu->n != 0) == (cpu->vf != 0); break;                     /* GE / LT */
    case 6: r = (cpu->z == 0) && ((cpu->n != 0) == (cpu->vf != 0)); break;  /* GT / LE */
    default: return 1;                                                      /* AL / NV */
    }
    return (cond & 1u) ? !r : r;
}

static inline u64 shift_reg32(u32 v, u32 type, u32 amt) {
    if (!amt) return v;
    switch (type) {
    case 0: return (u32)(v << amt);
    case 1: return (u32)(v >> amt);
    case 2: return (u32)((i32)v >> amt);
    default: return (u32)((v >> amt) | (v << (32u - amt)));
    }
}

static inline u64 shift_reg64(u64 v, u32 type, u32 amt) {
    if (!amt) return v;
    switch (type) {
    case 0: return v << amt;
    case 1: return v >> amt;
    case 2: return (u64)((i64)v >> amt);
    default: return (v >> amt) | (v << (64u - amt));
    }
}

static inline u64 extend_reg_off(u64 m, u32 opt, u32 shift) {
    u64 v;
    switch (opt) {
    case 2: v = (u64)(u32)m; break;           /* UXTW */
    case 6: v = (u64)(i64)(i32)(u32)m; break; /* SXTW */
    default: v = m; break;                    /* LSL / UXTX (3) or SXTX (7) */
    }
    return v << shift;
}

static inline int f32_in_fz_safe(u32 bits) {
    u32 mag = bits & 0x7FFFFFFFu;
    u32 exp = bits & 0x7F800000u;
    return mag == 0u || (exp != 0u && exp != 0x7F800000u);
}

static inline int f32_out_fz_safe(u32 bits) {
    u32 exp = bits & 0x7F800000u;
    return exp >= 0x01000000u && exp < 0x7F800000u;
}

static inline int vec_fz_inputs_ok(const V128* vn, const V128* vm, const V128* vd, u32 lanes, int indexed, u32 idx,
                                   int has_acc) {
    u32 i;
    if (indexed && !f32_in_fz_safe(SNX_VS(*vm, idx))) return 0;
    for (i = 0; i < lanes; ++i) {
        if (!f32_in_fz_safe(SNX_VS(*vn, i))) return 0;
        if (!indexed && !f32_in_fz_safe(SNX_VS(*vm, i))) return 0;
        if (has_acc && !f32_in_fz_safe(SNX_VS(*vd, i))) return 0;
    }
    return 1;
}

static inline void set_flags_add32(CPU* cpu, u32 a, u32 b, u32 res) {
    u64 sum = (u64)a + (u64)b;
    cpu->n = (res >> 31) & 1u;
    cpu->z = (res == 0) ? 1u : 0u;
    cpu->cf = (sum >> 32) & 1u;
    cpu->vf = (((~(a ^ b)) & (a ^ res)) >> 31) & 1u;
}

static inline void set_flags_sub32(CPU* cpu, u32 a, u32 b, u32 res) {
    cpu->n = (res >> 31) & 1u;
    cpu->z = (res == 0) ? 1u : 0u;
    cpu->cf = (a >= b) ? 1u : 0u;
    cpu->vf = (((a ^ b) & (a ^ res)) >> 31) & 1u;
}

static inline void set_flags_add64(CPU* cpu, u64 a, u64 b, u64 res) {
    cpu->n = (u32)((res >> 63) & 1u);
    cpu->z = (res == 0) ? 1u : 0u;
    cpu->cf = (res < a) ? 1u : 0u;
    cpu->vf = (u32)((((~(a ^ b)) & (a ^ res)) >> 63) & 1u);
}

static inline void set_flags_sub64(CPU* cpu, u64 a, u64 b, u64 res) {
    cpu->n = (u32)((res >> 63) & 1u);
    cpu->z = (res == 0) ? 1u : 0u;
    cpu->cf = (a >= b) ? 1u : 0u;
    cpu->vf = (u32)((((a ^ b) & (a ^ res)) >> 63) & 1u);
}

static inline GuestFn lookup_disp_hook(const CPU* cpu, u64 pc) {
    GuestFn fn;
    if (!cpu->disp || pc < cpu->code_lo || pc >= cpu->code_hi || (pc & 3ull)) return NULL;
    fn = atomic_load_explicit(&cpu->disp[(pc - cpu->code_lo) >> 2], memory_order_acquire);
    if (fn == snx_a64_interp_run || fn == snx_a64_interp_run_orig) return NULL;
    return fn;
}

/* ---- SYS / MRS / MSR / DC ZVA / IC IVAU (matches mach_codegen.inc:1000-1096) ---- */
static int exec_sys_word(CPU* cpu, u32 word) {
    u32 l = (word >> 21) & 1u;
    u32 op0 = (word >> 19) & 3u;
    u32 op1 = (word >> 16) & 7u;
    u32 crn = (word >> 12) & 15u;
    u32 crm = (word >> 8) & 15u;
    u32 op2 = (word >> 5) & 7u;
    u8 rt = (u8)(word & 31u);
#define SYSREG(o1, cn, cm, o2) (((o1) << 11) | ((cn) << 7) | ((cm) << 3) | (o2))
    if (op0 >= 2u) {
        u32 el0_key = SYSREG(op1, crn, crm, op2);
        u32 helper_key = (1u << 14) | el0_key; /* o0=1 (op0=3) bit expected by snx_mrs / snx_msr */
        if (l) { /* MRS */
            u64 v;
            if (op0 != 3u) return -1;
            switch (el0_key) {
            case SYSREG(3, 13, 0, 2): v = cpu->tpidr; break;
            case SYSREG(3, 13, 0, 3): v = cpu->tpidrro; break;
            case SYSREG(3, 4, 4, 0): v = cpu->fpcr; break;
            case SYSREG(3, 4, 4, 1): v = cpu->fpsr; break;
            case SYSREG(3, 4, 2, 0):
                v = ((u64)(cpu->n & 1u) << 31) | ((u64)(cpu->z & 1u) << 30) | ((u64)(cpu->cf & 1u) << 29) |
                    ((u64)(cpu->vf & 1u) << 28);
                break;
            case SYSREG(3, 0, 0, 1): v = 0x8444C004ull; break; /* CTR_EL0 */
            case SYSREG(3, 0, 0, 7): v = 4ull; break;          /* DCZID_EL0 */
            case SYSREG(3, 14, 0, 0): v = 19200000ull; break;  /* CNTFRQ_EL0 */
            case SYSREG(3, 14, 0, 1):
            case SYSREG(3, 14, 0, 2): v = snx_a64_interp_mrs(cpu, helper_key); break;
            default: return -1;
            }
            write_xzr(cpu, rt, v);
            return 1;
        } else { /* MSR (register) */
            u64 v = read_xzr(cpu, rt);
            if (op0 != 3u) return -1;
            switch (el0_key) {
            case SYSREG(3, 13, 0, 2): cpu->tpidr = v; return 1;
            case SYSREG(3, 4, 4, 1): cpu->fpsr = (u32)v & 0xF800009Fu; return 1;
            case SYSREG(3, 4, 4, 0):
                /* Cortex-A57 has no FEAT_FP16: mask FPCR.FZ16 (bit 19) */
                v &= ~(u64)(1u << 19);
                snx_a64_interp_msr(cpu, helper_key, v);
                return 1;
            case SYSREG(3, 4, 2, 0):
                cpu->n = (u32)((v >> 31) & 1u);
                cpu->z = (u32)((v >> 30) & 1u);
                cpu->cf = (u32)((v >> 29) & 1u);
                cpu->vf = (u32)((v >> 28) & 1u);
                return 1;
            default: return -1;
            }
        }
    }
    /* SYS: DC ZVA / IC IVAU / DC CVAU / DC CIVAC / DC CVAC */
    if (op0 == 1u && !l && op1 == 3u && crn == 7u && op2 == 1u) {
        u64 a = read_xzr(cpu, rt);
        switch (crm) {
        case 4: memset(cpu->mem + (a & ~(u64)63ull), 0, 64); return 1; /* DC ZVA */
        case 5: snx_a64_interp_ic_ivau(cpu, a); return 1;              /* IC IVAU */
        case 10:
        case 11:
        case 14: return 1; /* DC CVAC / CVAU / CIVAC: no-op on coherent host */
        default: return -1;
        }
    }
#undef SYSREG
    return -1;
}

static inline u64 load_gpr_mem(const u8* p, u32 aux) {
    u32 sz = aux & 3u;
    if (sz == 3u) {
        u64 v = 0;
        memcpy(&v, p, 8);
        return SNX_GUEST64(v);
    }
    if (sz == 2u) {
        u32 t = 0;
        memcpy(&t, p, 4);
        t = SNX_GUEST32(t);
        return (aux & 0x10u) ? (u64)(i64)(i32)t : (u64)t;
    }
    if (sz == 1u) {
        u16 t = 0;
        memcpy(&t, p, 2);
        t = SNX_GUEST16(t);
        if (!(aux & 0x10u)) return (u64)t;
        return (aux & 0x20u) ? (u64)(i64)(i16)t : (u64)(u32)(i32)(i16)t;
    }
    {
        u8 t = *p;
        if (!(aux & 0x10u)) return (u64)t;
        return (aux & 0x20u) ? (u64)(i64)(i8)t : (u64)(u32)(i32)(i8)t;
    }
}

static inline void store_gpr_mem(u8* p, u64 v, u32 sz) {
    if (sz == 3u) {
        u64 t = SNX_GUEST64(v);
        memcpy(p, &t, 8);
    } else if (sz == 2u) {
        u32 t = SNX_GUEST32((u32)v);
        memcpy(p, &t, 4);
    } else if (sz == 1u) {
        u16 t = SNX_GUEST16((u16)v);
        memcpy(p, &t, 2);
    } else {
        *p = (u8)v;
    }
}

/* ---- Fast pre-decoder for one 32-bit AArch64 instruction ----
   Returns 1 if this instruction terminates the basic block, 0 if execution falls through. */
static int decode_fast_op(u32 w, u64 pc, InterpOp* o) {
    o->op = IROP_SAIL;
    o->rd = 0;
    o->rn = 0;
    o->rm = 0;
    o->aux = w;
    o->imm = pc;

    /* NOP */
    if (w == 0xD503201Fu) {
        o->op = IROP_NOP;
        return 0;
    }

    /* B / BL: 000101 imm26 / 100101 imm26 */
    if ((w & 0x7C000000u) == 0x14000000u) {
        i64 off = sext_bits(w & 0x03FFFFFFu, 26) << 2;
        o->op = (w >> 31) ? IROP_BL : IROP_B;
        o->imm = pc + (u64)off;
        return 1;
    }

    /* B.cond: 01010100 imm19 0 cond */
    if ((w & 0xFF000010u) == 0x54000000u) {
        i64 off = sext_bits((w >> 5) & 0x7FFFFu, 19) << 2;
        o->op = IROP_B_COND;
        o->rm = (u8)(w & 0xFu);
        o->imm = pc + (u64)off;
        return 1;
    }

    /* CBZ / CBNZ: sf 011010 op imm19 rt */
    if ((w & 0x7E000000u) == 0x34000000u) {
        u32 sf = w >> 31;
        u32 nz = (w >> 24) & 1u;
        i64 off = sext_bits((w >> 5) & 0x7FFFFu, 19) << 2;
        o->op = sf ? (nz ? IROP_CBNZ_64 : IROP_CBZ_64) : (nz ? IROP_CBNZ_32 : IROP_CBZ_32);
        o->rd = (u8)(w & 31u);
        o->imm = pc + (u64)off;
        return 1;
    }

    /* TBZ / TBNZ: b5 011011 op b40 imm14 rt */
    if ((w & 0x7E000000u) == 0x36000000u) {
        u32 bit = ((w >> 31) << 5) | ((w >> 19) & 31u);
        u32 nz = (w >> 24) & 1u;
        i64 off = sext_bits((w >> 5) & 0x3FFFu, 14) << 2;
        o->op = nz ? IROP_TBNZ : IROP_TBZ;
        o->rd = (u8)(w & 31u);
        o->aux = bit;
        o->imm = pc + (u64)off;
        return 1;
    }

    /* BR / BLR / RET (unauthenticated) */
    if ((w & 0xFF9FFC1Fu) == 0xD61F0000u) {
        u32 opc = (w >> 21) & 3u;
        o->rn = (u8)((w >> 5) & 31u);
        if (opc == 0) {
            o->op = IROP_BR;
            return 1;
        }
        if (opc == 1) {
            o->op = IROP_BLR;
            return 1;
        }
        if (opc == 2) {
            o->op = IROP_RET;
            return 1;
        }
    }

    /* SVC #imm16: 11010100 000 imm16 00001 */
    if ((w & 0xFFE0001Fu) == 0xD4000001u) {
        o->op = IROP_SVC;
        o->aux = (w >> 5) & 0xFFFFu;
        o->imm = pc;
        return 1;
    }

    /* BRK #imm16: 11010100 001 imm16 00000 */
    if ((w & 0xFFE0001Fu) == 0xD4200000u) {
        o->op = IROP_BRK;
        o->aux = (w >> 5) & 0xFFFFu;
        o->imm = pc;
        return 1;
    }

    /* ISB: terminate block so self-modifying code / barrier changes take effect before subsequent ops */
    if ((w & 0xFFFFF0FFu) == 0xD50330DFu) {
        o->op = IROP_SAIL_TERM;
        o->aux = w;
        o->imm = pc;
        return 1;
    }

    /* SYS / MRS / MSR (register): 11010101 00 L op0[1:0] op1[2:0] CRn CRm op2 Rt (excluding HINT/barrier/CLREX) */
    if ((w & 0xFFC00000u) == 0xD5000000u) {
        u32 l = (w >> 21) & 1u;
        u32 op0 = (w >> 19) & 3u;
        if (op0 >= 2u || (op0 == 1u && !l && ((w >> 16) & 7u) == 3u && ((w >> 12) & 15u) == 7u)) {
            o->op = IROP_SYS;
            o->aux = w;
            o->imm = pc;
            return 0;
        }
    }

    /* ADD / ADDS / SUB / SUBS (immediate): sf op S 10001 sh(2) imm12 rn rd (only sh=0,1 valid) */
    if ((w & 0x1F800000u) == 0x11000000u) {
        u32 sh = (w >> 22) & 3u;
        if (sh <= 1u) {
            u32 sf = w >> 31;
            u32 sub = (w >> 30) & 1u;
            u32 s = (w >> 29) & 1u;
            u64 imm = (u64)((w >> 10) & 0xFFFu) << (sh ? 12u : 0u);
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->imm = imm;
            if (!sub && !s) o->op = sf ? IROP_ADD_I64 : IROP_ADD_I32;
            else if (!sub && s) o->op = sf ? IROP_ADDS_I64 : IROP_ADDS_I32;
            else if (sub && !s) o->op = sf ? IROP_SUB_I64 : IROP_SUB_I32;
            else o->op = sf ? IROP_SUBS_I64 : IROP_SUBS_I32;
            return 0;
        }
    }

    /* MOVZ / MOVK / MOVN: sf opc 100101 hw imm16 rd */
    if ((w & 0x1F800000u) == 0x12800000u) {
        u32 sf = w >> 31;
        u32 opc = (w >> 29) & 3u;
        u32 hw = (w >> 21) & 3u;
        if (opc != 1u && (sf || hw < 2u)) {
            o->rd = (u8)(w & 31u);
            o->aux = hw * 16u;
            o->imm = (u64)((w >> 5) & 0xFFFFu) << (hw * 16u);
            if (opc == 0u) o->op = sf ? IROP_MOVN_64 : IROP_MOVN_32;
            else if (opc == 2u) o->op = sf ? IROP_MOVZ_64 : IROP_MOVZ_32;
            else o->op = sf ? IROP_MOVK_64 : IROP_MOVK_32;
            return 0;
        }
    }

    /* ADR / ADRP: op immlo 10000 immhi rd */
    if ((w & 0x1F000000u) == 0x10000000u) {
        u32 is_page = w >> 31;
        u64 imm21 = (((u64)((w >> 5) & 0x7FFFFu)) << 2) | ((w >> 29) & 3u);
        i64 off = sext_bits(imm21, 21);
        o->op = IROP_ADR;
        o->rd = (u8)(w & 31u);
        o->imm = is_page ? ((pc & ~0xFFFull) + (u64)(off << 12)) : (pc + (u64)off);
        return 0;
    }

    /* ADD / ADDS / SUB / SUBS (shifted register): sf op S 01011 shift(2) 0 rm imm6 rn rd */
    if ((w & 0x1F200000u) == 0x0B000000u) {
        u32 sf = w >> 31;
        u32 shift = (w >> 22) & 3u;
        u32 imm6 = (w >> 10) & 63u;
        if (shift != 3u && (sf || imm6 < 32u)) {
            u32 sub = (w >> 30) & 1u;
            u32 s = (w >> 29) & 1u;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = (shift << 8) | imm6;
            if (!sub && !s) o->op = sf ? IROP_ADD_S64 : IROP_ADD_S32;
            else if (!sub && s) o->op = sf ? IROP_ADDS_S64 : IROP_ADDS_S32;
            else if (sub && !s) o->op = sf ? IROP_SUB_S64 : IROP_SUB_S32;
            else o->op = sf ? IROP_SUBS_S64 : IROP_SUBS_S32;
            return 0;
        }
    }

    /* Logical (shifted register): sf opc 01010 shift N rm imm6 rn rd */
    if ((w & 0x1F000000u) == 0x0A000000u) {
        u32 sf = w >> 31;
        u32 imm6 = (w >> 10) & 63u;
        if (sf || imm6 < 32u) {
            u32 opc = (w >> 29) & 3u;
            u32 shift = (w >> 22) & 3u;
            u32 neg = (w >> 21) & 1u;
            o->op = sf ? IROP_LOG_64 : IROP_LOG_32;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = (opc << 12) | (neg << 10) | (shift << 8) | imm6;
            return 0;
        }
    }

    /* CSEL / CSINC / CSINV / CSNEG: sf op 0 11010100 rm cond 0 op2 rn rd */
    if ((w & 0x3FE00C00u) == 0x1A800000u) {
        u32 sf = w >> 31;
        u32 op = (w >> 30) & 1u;
        u32 o2 = (w >> 10) & 1u;
        u32 cond = (w >> 12) & 15u;
        o->op = sf ? IROP_CSEL_64 : IROP_CSEL_32;
        o->rd = (u8)(w & 31u);
        o->rn = (u8)((w >> 5) & 31u);
        o->rm = (u8)((w >> 16) & 31u);
        o->aux = (op << 8) | (o2 << 4) | cond;
        return 0;
    }

    /* MADD / MSUB (32/64-bit, including MUL / MNEG) & SMADDL / SMSUBL / UMADDL / UMSUBL */
    if ((w & 0x7FE00000u) == 0x1B000000u) {
        u32 sf = w >> 31;
        u32 sub = (w >> 15) & 1u;
        o->op = sf ? (sub ? IROP_MSUB_64 : IROP_MADD_64) : (sub ? IROP_MSUB_32 : IROP_MADD_32);
        o->rd = (u8)(w & 31u);
        o->rn = (u8)((w >> 5) & 31u);
        o->rm = (u8)((w >> 16) & 31u);
        o->aux = (w >> 10) & 31u; /* ra */
        return 0;
    }
    if ((w & 0xFFE00000u) == 0x9B200000u || (w & 0xFFE00000u) == 0x9BA00000u) {
        u32 is_unsigned = (w >> 23) & 1u;
        u32 sub = (w >> 15) & 1u;
        o->op = is_unsigned ? (sub ? IROP_UMSUBL : IROP_UMADDL) : (sub ? IROP_SMSUBL : IROP_SMADDL);
        o->rd = (u8)(w & 31u);
        o->rn = (u8)((w >> 5) & 31u);
        o->rm = (u8)((w >> 16) & 31u);
        o->aux = (w >> 10) & 31u; /* ra */
        return 0;
    }

    /* SBFM / BFM / UBFM (LSL/LSR/ASR imm, UXTB/UXTH/SXTB/SXTH/SXTW, UBFX/SBFX/BFI/BFXIL) */
    if ((w & 0x1F800000u) == 0x13000000u) {
        u32 sf = w >> 31;
        u32 opc = (w >> 29) & 3u;
        u32 n_bit = (w >> 22) & 1u;
        u32 immr = (w >> 16) & 63u;
        u32 imms = (w >> 10) & 63u;
        if (opc <= 2u && n_bit == sf && (sf || (immr < 32u && imms < 32u))) {
            u32 width = sf ? 64u : 32u;
            u32 rshift = (imms >= immr) ? immr : 0u;
            u32 lshift = (imms >= immr) ? 0u : (width - immr);
            u32 len = (imms >= immr) ? (imms - immr + 1u) : (imms + 1u);
            u64 smask = (len == 64u) ? ~0ull : ((1ull << len) - 1ull);
            u32 top_pos = lshift + len;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            if (opc == 2u) {
                o->op = IROP_UBFM;
                o->aux = rshift | (lshift << 8);
                o->imm = smask;
            } else if (opc == 1u) {
                o->op = IROP_BFM;
                o->aux = rshift | (lshift << 8) | (sf << 31);
                o->imm = smask << lshift;
            } else {
                o->op = IROP_SBFM;
                o->aux = rshift | (lshift << 8) | (imms << 16) | (top_pos << 24) | (sf << 31);
                o->imm = smask;
            }
            return 0;
        }
    }

    /* Unsigned-offset general LDR/STR/LDRB/STRB/LDRH/STRH/LDRSB/LDRSH/LDRSW: size 111 0 01 opc imm12 rn rt */
    if ((w & 0x3F000000u) == 0x39000000u) {
        u32 size = w >> 30;
        u32 opc = (w >> 22) & 3u;
        u64 off = (u64)((w >> 10) & 0xFFFu) << size;
        o->rd = (u8)(w & 31u);
        o->rn = (u8)((w >> 5) & 31u);
        o->imm = off;
        if (opc == 0u) {
            o->op = IROP_STR_UOFF;
            o->aux = size;
            return 0;
        }
        if (opc == 1u) {
            o->op = IROP_LDR_UOFF;
            o->aux = size; /* zero-extend */
            return 0;
        }
        if (opc == 2u && size <= 2u) { /* LDRSB X / LDRSH X / LDRSW X */
            o->op = IROP_LDR_UOFF;
            o->aux = size | 0x10u | 0x20u;
            return 0;
        }
        if (opc == 3u && size <= 1u) { /* LDRSB W / LDRSH W */
            o->op = IROP_LDR_UOFF;
            o->aux = size | 0x10u;
            return 0;
        }
    }

    /* Unscaled / pre / post general LDR/STR (8/16/32/64-bit, zero & sign-extended): size 111 0 00 opc 0 imm9 idx rn rt */
    if ((w & 0x3F200000u) == 0x38000000u) {
        u32 size = w >> 30;
        u32 opc = (w >> 22) & 3u;
        u32 idx = (w >> 10) & 3u;
        u8 rt = (u8)(w & 31u);
        u8 rn = (u8)((w >> 5) & 31u);
        i64 off = sext_bits((w >> 12) & 0x1FFu, 9);
        int valid_load = (opc == 1u) || (opc == 2u && size <= 2u) || (opc == 3u && size <= 1u);
        u32 ext_flags = (opc == 2u) ? (0x10u | 0x20u) : (opc == 3u ? 0x10u : 0u);
        if (opc == 0u || valid_load) {
            if (idx == 0u) { /* LDUR / STUR */
                o->op = (opc == 0u) ? IROP_STR_UOFF : IROP_LDR_UOFF;
                o->rd = rt;
                o->rn = rn;
                o->aux = size | ext_flags;
                o->imm = (u64)off;
                return 0;
            }
            if ((idx == 1u || idx == 3u) && (rn == 31u || rt != rn)) { /* post(1) / pre(3), avoid Rt==Rn overlap */
                u32 pre = (idx == 3u) ? 4u : 0u;
                o->op = (opc == 0u) ? IROP_STR_WB : IROP_LDR_WB;
                o->rd = rt;
                o->rn = rn;
                o->aux = size | pre | ext_flags;
                o->imm = (u64)off;
                return 0;
            }
        }
    }

    /* LDP / STP / LDPSW / LDNP / STNP (general, offset / pre / post): opc 101 0 mode L imm7 rt2 rn rt */
    if ((w & 0x3E000000u) == 0x28000000u) {
        u32 opc = w >> 30;
        u32 mode = (w >> 23) & 3u; /* 0=np, 1=post, 2=offset, 3=pre */
        u32 l = (w >> 22) & 1u;
        int is_ldpsw = (opc == 1u && l == 1u && mode >= 1u);
        if (opc == 0u || opc == 2u || is_ldpsw) {
            u32 is64 = (opc == 2u) ? 1u : 0u;
            u8 rt = (u8)(w & 31u);
            u8 rn = (u8)((w >> 5) & 31u);
            u8 rt2 = (u8)((w >> 10) & 31u);
            /* Avoid CONSTRAINED UNPREDICTABLE write-back overlap or Rt==Rt2 on LDP/LDNP -> fall back to Sail */
            int wb = (mode == 1u || mode == 3u);
            int overlap = (l && rt == rt2 && rt != 31u) || (wb && rn != 31u && (rt == rn || rt2 == rn));
            if (!overlap) {
                i64 off = sext_bits((w >> 15) & 0x7Fu, 7) << (is64 ? 3u : 2u);
                u32 wb_mode = (mode == 1u) ? 1u : (mode == 3u ? 2u : 0u);
                o->op = l ? IROP_LDP : IROP_STP;
                o->rd = rt;
                o->rn = rn;
                o->rm = rt2;
                o->aux = is64 | (wb_mode << 1) | (is_ldpsw ? 0x10u : 0u);
                o->imm = (u64)off;
                return 0;
            }
        }
    }

    /* SIMD&FP unsigned-offset LDR / STR (8/16/32/64/128-bit): size 111 1 01 opc imm12 rn rt */
    if ((w & 0x3F000000u) == 0x3D000000u) {
        u32 size = w >> 30;
        u32 opc = (w >> 22) & 3u;
        u32 bytes = 0;
        if (opc == 0u || opc == 1u)
            bytes = 1u << size;
        else if ((opc == 2u || opc == 3u) && size == 0u)
            bytes = 16u;
        if (bytes) {
            u32 shift = (bytes == 16u) ? 4u : size;
            o->op = (opc & 1u) ? IROP_LDR_V_UOFF : IROP_STR_V_UOFF;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->aux = bytes;
            o->imm = (u64)((w >> 10) & 0xFFFu) << shift;
            return 0;
        }
    }

    /* SIMD&FP unscaled / pre / post LDR / STR (8/16/32/64/128-bit): size 111 1 00 opc 0 imm9 idx rn rt */
    if ((w & 0x3F200000u) == 0x3C000000u) {
        u32 size = w >> 30;
        u32 opc = (w >> 22) & 3u;
        u32 idx = (w >> 10) & 3u;
        u32 bytes = 0;
        if (opc == 0u || opc == 1u)
            bytes = 1u << size;
        else if ((opc == 2u || opc == 3u) && size == 0u)
            bytes = 16u;
        if (bytes && (idx == 0u || idx == 1u || idx == 3u)) {
            i64 off = sext_bits((w >> 12) & 0x1FFu, 9);
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->imm = (u64)off;
            if (idx == 0u) {
                o->op = (opc & 1u) ? IROP_LDR_V_UOFF : IROP_STR_V_UOFF;
                o->aux = bytes;
            } else {
                o->op = (opc & 1u) ? IROP_LDR_V_WB : IROP_STR_V_WB;
                o->aux = bytes | ((idx == 3u ? 1u : 0u) << 8);
            }
            return 0;
        }
    }

    /* SIMD&FP LDP / STP / LDNP / STNP (32-bit S, 64-bit D, 128-bit Q): opc 101 1 mode L imm7 rt2 rn rt */
    if ((w & 0x3E000000u) == 0x2C000000u) {
        u32 opc = w >> 30;
        u32 mode = (w >> 23) & 3u; /* 0=np, 1=post, 2=offset, 3=pre */
        u32 l = (w >> 22) & 1u;
        if (opc <= 2u) {
            u8 rt = (u8)(w & 31u);
            u8 rn = (u8)((w >> 5) & 31u);
            u8 rt2 = (u8)((w >> 10) & 31u);
            if (!(l && rt == rt2)) {
                u32 shift = opc + 2u; /* 2=4B(S), 3=8B(D), 4=16B(Q) */
                i64 off = sext_bits((w >> 15) & 0x7Fu, 7) << shift;
                u32 wb_mode = (mode == 1u) ? 1u : (mode == 3u ? 2u : 0u);
                o->rd = rt;
                o->rn = rn;
                o->rm = rt2;
                o->imm = (u64)off;
                if (opc == 2u) {
                    o->op = l ? IROP_LDP_Q : IROP_STP_Q;
                    o->aux = wb_mode;
                } else {
                    o->op = l ? IROP_LDP_V : IROP_STP_V;
                    o->aux = opc | (wb_mode << 1);
                }
                return 0;
            }
        }
    }

    /* Register-offset general LDR/STR (8/16/32/64-bit, zero & sign-extended): size 111 0 00 opc 1 rm opt S 10 rn rt */
    if ((w & 0x3F200C00u) == 0x38200800u) {
        u32 size = w >> 30;
        u32 opc = (w >> 22) & 3u;
        u32 opt = (w >> 13) & 7u;
        u32 s = (w >> 12) & 1u;
        if ((opt & 2u) != 0u) {
            if (opc == 2u && size == 3u) { /* PRFM (register) */
                o->op = IROP_NOP;
                return 0;
            }
            if (opc == 0u || opc == 1u || (opc == 2u && size <= 2u) || (opc == 3u && size <= 1u)) {
                u32 ext_flags = (opc == 2u) ? (0x10u | 0x20u) : (opc == 3u ? 0x10u : 0u);
                u32 shift = s ? size : 0u;
                o->op = (opc == 0u) ? IROP_STR_REG : IROP_LDR_REG;
                o->rd = (u8)(w & 31u);
                o->rn = (u8)((w >> 5) & 31u);
                o->rm = (u8)((w >> 16) & 31u);
                o->aux = size | ext_flags | (opt << 8) | (shift << 12);
                return 0;
            }
        }
    }

    /* Register-offset SIMD&FP LDR/STR (8/16/32/64/128-bit): size 111 1 00 opc 1 rm opt S 10 rn rt */
    if ((w & 0x3F200C00u) == 0x3C200800u) {
        u32 size = w >> 30;
        u32 opc = (w >> 22) & 3u;
        u32 opt = (w >> 13) & 7u;
        u32 s = (w >> 12) & 1u;
        u32 bytes = (opc <= 1u) ? (1u << size) : (size == 0u ? 16u : 0u);
        if (bytes != 0u && (opt & 2u) != 0u) {
            u32 scale = (bytes == 16u) ? 4u : size;
            u32 shift = s ? scale : 0u;
            o->op = (opc & 1u) ? IROP_LDR_V_REG : IROP_STR_V_REG;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = bytes | (opt << 8) | (shift << 12);
            return 0;
        }
    }

    /* 128-bit NEON zero: MOVI v.16b/#0, MOVI v.2d/#0, MOVI v.4s/#0, MOVI v.8h/#0 (and 64-bit MOVI v.8b/d, #0) */
    if ((w & 0x9FF80C00u) == 0x0F000400u) {
        u32 imm8 = (((w >> 16) & 7u) << 5) | ((w >> 5) & 31u);
        u32 op = (w >> 29) & 1u;
        u32 cmode = (w >> 12) & 15u;
        if (imm8 == 0u && (cmode == 14u || (op == 0u && (cmode & 1u) == 0u && cmode <= 10u))) {
            o->op = IROP_VEC_ZERO;
            o->rd = (u8)(w & 31u);
            return 0;
        }
    }

    /* 128-bit NEON ORR v.16b, vn.16b, vm.16b (including MOV v.16b, vn.16b when rn == rm) */
    if ((w & 0xFFE0FC00u) == 0x4EA01C00u) {
        u8 rd = (u8)(w & 31u);
        u8 rn = (u8)((w >> 5) & 31u);
        u8 rm = (u8)((w >> 16) & 31u);
        o->op = (rn == rm) ? IROP_VEC_MOV128 : IROP_VEC_ORR128;
        o->rd = rd;
        o->rn = rn;
        o->rm = rm;
        return 0;
    }

    /* AdvSIMD 8B/16B bitwise AND / BIC / ORR(8B) / ORN / EOR */
    {
        u32 vtop = w & 0xBFE0FC00u;
        if (vtop == 0x0E201C00u || vtop == 0x0E601C00u || vtop == 0x0EA01C00u || vtop == 0x0EE01C00u ||
            vtop == 0x2E201C00u) {
            u32 q = (w >> 30) & 1u;
            u32 lop = (vtop == 0x2E201C00u) ? 4u : ((w >> 22) & 3u); /* 0=AND, 1=BIC, 2=ORR, 3=ORN, 4=EOR */
            o->op = IROP_VEC_BITWISE;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = lop | (q << 4);
            return 0;
        }
    }

    /* AdvSIMD DUP (element & general, 8B/16B/4H/8H/2S/4S/2D) */
    if ((w & 0xBFF0FC00u) == 0x0E000400u || (w & 0xBFF0FC00u) == 0x0E000C00u) {
        u32 q = (w >> 30) & 1u;
        u32 imm5 = (w >> 16) & 31u;
        u32 is_gpr = (w >> 11) & 1u;
        u32 esz = 4u, idx = 0u;
        if ((imm5 & 1u) != 0u) {
            esz = 0u;
            idx = imm5 >> 1;
        } else if ((imm5 & 3u) == 2u) {
            esz = 1u;
            idx = imm5 >> 2;
        } else if ((imm5 & 7u) == 4u) {
            esz = 2u;
            idx = imm5 >> 3;
        } else if ((imm5 & 15u) == 8u && q == 1u) {
            esz = 3u;
            idx = imm5 >> 4;
        }
        if (esz <= 3u) {
            o->op = is_gpr ? IROP_VEC_DUP_GPR : IROP_VEC_DUP_ELEM;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->aux = esz | (q << 4) | (idx << 8);
            return 0;
        }
    }

    /* AdvSIMD 2S/4S single-precision vector FADD / FSUB / FMUL / FMLA / FMLS */
    {
        u32 vfp = w & 0xBFE0FC00u;
        if (vfp == 0x0E20D400u || vfp == 0x0EA0D400u || vfp == 0x2E20DC00u || vfp == 0x0E20CC00u ||
            vfp == 0x0EA0CC00u) {
            u32 q = (w >> 30) & 1u;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = q;
            if (vfp == 0x0E20D400u) o->op = IROP_VEC_FADD_S;
            else if (vfp == 0x0EA0D400u) o->op = IROP_VEC_FSUB_S;
            else if (vfp == 0x2E20DC00u) o->op = IROP_VEC_FMUL_S;
            else if (vfp == 0x0E20CC00u) o->op = IROP_VEC_FMLA_S;
            else o->op = IROP_VEC_FMLS_S;
            return 0;
        }
    }

    /* AdvSIMD 2S/4S single-precision vector x indexed element FMUL / FMLA / FMLS (Vm.S[0..3]) */
    {
        u32 vfpi = w & 0xBFD0F400u;
        if (vfpi == 0x0F809000u || vfpi == 0x0F801000u || vfpi == 0x0F805000u) {
            u32 q = (w >> 30) & 1u;
            u32 idx = (((w >> 11) & 1u) << 1) | ((w >> 21) & 1u);
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = q | (idx << 4);
            if (vfpi == 0x0F809000u) o->op = IROP_VEC_FMUL_SI;
            else if (vfpi == 0x0F801000u) o->op = IROP_VEC_FMLA_SI;
            else o->op = IROP_VEC_FMLS_SI;
            return 0;
        }
    }

    /* Scalar FP FMOV / FABS / FNEG (register, single & double): 00011110 type 1 0000 opc 10000 rn rd */
    if ((w & 0xFF3E7C00u) == 0x1E204000u) {
        u32 type = (w >> 22) & 3u;
        u32 opc = (w >> 15) & 3u;
        if (type <= 1u && opc <= 2u) {
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            if (opc == 0u) o->op = type ? IROP_FMOV_D : IROP_FMOV_S;
            else if (opc == 1u) o->op = type ? IROP_FABS_D : IROP_FABS_S;
            else o->op = type ? IROP_FNEG_D : IROP_FNEG_S;
            return 0;
        }
    }

    /* Scalar FP FMOV (immediate, single & double): 00011110 type 1 imm8 100 00000 rd */
    if ((w & 0xFF201FE0u) == 0x1E201000u) {
        u32 type = (w >> 22) & 3u;
        if (type <= 1u) {
            u32 imm8 = (w >> 13) & 0xFFu;
            o->rd = (u8)(w & 31u);
            if (type == 0u) {
                o->op = IROP_FMOV_IMM_S;
                o->aux = vfp_imm32(imm8);
            } else {
                o->op = IROP_FMOV_IMM_D;
                o->imm = vfp_imm64(imm8);
            }
            return 0;
        }
    }

    /* Scalar FP FMOV general <-> SIMD&FP (32-bit W<->S and 64-bit X<->D) */
    {
        u32 top = w & 0xFFFFFC00u;
        if (top == 0x1E260000u || top == 0x1E270000u || top == 0x9E660000u || top == 0x9E670000u) {
            o->op = IROP_FMOV_GPR;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)(((w >> 31) << 1) | ((w >> 16) & 1u));
            return 0;
        }
    }

    /* Scalar FP FMUL / FDIV / FADD / FSUB (single & double): 00011110 type 1 rm 00 op 10 rn rd */
    if ((w & 0xFF20CC00u) == 0x1E200800u) {
        u32 type = (w >> 22) & 3u;
        if (type <= 1u) {
            u32 fop = (w >> 12) & 3u;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = w;
            o->imm = pc;
            if (fop == 0u) o->op = type ? IROP_FMUL_D : IROP_FMUL_S;
            else if (fop == 1u) o->op = type ? IROP_FDIV_D : IROP_FDIV_S;
            else if (fop == 2u) o->op = type ? IROP_FADD_D : IROP_FADD_S;
            else o->op = type ? IROP_FSUB_D : IROP_FSUB_S;
            return 0;
        }
    }

    /* Scalar FP FMADD / FMSUB (single & double): 00011111 type 0 rm o0 ra rn rd */
    if ((w & 0xFF200000u) == 0x1F000000u) {
        u32 type = (w >> 22) & 3u;
        if (type <= 1u) {
            u32 is_sub = (w >> 15) & 1u;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)((w >> 16) & 31u);
            o->aux = w;
            o->imm = pc;
            if (!is_sub) o->op = type ? IROP_FMADD_D : IROP_FMADD_S;
            else o->op = type ? IROP_FMSUB_D : IROP_FMSUB_S;
            return 0;
        }
    }

    /* Scalar FP FCMP / FCMPE (single & double, register or #0.0): 00011110 type 1 rm 001000 rn e z 000 */
    if ((w & 0xFF20FC07u) == 0x1E202000u) {
        u32 type = (w >> 22) & 3u;
        u32 z = (w >> 3) & 1u;
        u8 rm = (u8)((w >> 16) & 31u);
        if (type <= 1u && (!z || rm == 0u)) {
            o->op = type ? IROP_FCMP_D : IROP_FCMP_S;
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = rm;
            o->aux = w;
            o->imm = pc;
            return 0;
        }
    }

    /* Scalar FP SCVTF (32/64-bit signed GPR -> S/D): sf 0011110 type 100010 000000 rn rd */
    if ((w & 0x7F3FFC00u) == 0x1E220000u) {
        u32 type = (w >> 22) & 3u;
        if (type <= 1u) {
            o->op = type ? IROP_SCVTF_D : IROP_SCVTF_S;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)(w >> 31);
            o->aux = w;
            o->imm = pc;
            return 0;
        }
    }

    /* Scalar FP FCVTZS (S/D -> 32/64-bit signed GPR): sf 0011110 type 111000 000000 rn rd */
    if ((w & 0x7F3FFC00u) == 0x1E380000u) {
        u32 type = (w >> 22) & 3u;
        if (type <= 1u) {
            o->op = type ? IROP_FCVTZS_D : IROP_FCVTZS_S;
            o->rd = (u8)(w & 31u);
            o->rn = (u8)((w >> 5) & 31u);
            o->rm = (u8)(w >> 31);
            o->aux = w;
            o->imm = pc;
            return 0;
        }
    }

    /* Truncate basic block on any branch, exception-generating, or UNDEF Sail fallback instruction */
    if ((w & 0xFF000000u) == 0xD4000000u || (w & 0xFE000000u) == 0xD6000000u ||
        snx_a64_flow(w, SNX_A64_TARGET_SWITCH) != SNX_A64_FLOW_PLAIN) {
        o->op = IROP_SAIL_TERM;
        o->aux = w;
        o->imm = pc;
        return 1;
    }
    return 0;
}

static InterpBlock* decode_block(InterpCache* cache, const CPU* cpu, u64 start_pc) {
    InterpOp tmp[INTERP_BLOCK_MAX_OPS + 1];
    u32 n = 0;
    u64 cur_pc = start_pc;
    int terminated = 0;
    size_t bytes;
    InterpBlock* blk;

    while (n < INTERP_BLOCK_MAX_OPS) {
        u32 w = 0;
        /* Never cross a 4 KiB page boundary or overwrite a dynamically hooked entry during pre-decoding */
        if (n > 0 && ((cur_pc & 0xfffULL) == 0ull || lookup_disp_hook(cpu, cur_pc) != NULL)) {
            tmp[n].op = IROP_FALLTHROUGH;
            tmp[n].imm = cur_pc;
            ++n;
            terminated = 1;
            break;
        }
        memcpy(&w, cpu->mem + cur_pc, 4);
        w = SNX_GUEST32(w);
        if (decode_fast_op(w, cur_pc, &tmp[n])) {
            ++n;
            cur_pc += 4;
            terminated = 1;
            break;
        }
        ++n;
        cur_pc += 4;
    }
    if (!terminated) {
        tmp[n].op = IROP_FALLTHROUGH;
        tmp[n].imm = cur_pc;
        ++n;
    }

    bytes = block_alloc_bytes(n);
    if (cache->used + bytes > INTERP_POOL_BYTES) {
        cache_reset(cache, cache->gen);
    }
    blk = (InterpBlock*)(cache->pool + cache->used);
    cache->used += bytes;
    blk->pc = start_pc;
    blk->end_pc = cur_pc;
    blk->next_taken = NULL;
    blk->next_fall = NULL;
    blk->count = n;
    blk->dead = 0u;
    memcpy(blk->ops, tmp, (size_t)n * sizeof(InterpOp));
    cache_page_mark(cache, start_pc >> 12);
    cache->table[pc_hash(start_pc)] = blk;
    return blk;
}

static inline InterpBlock* lookup_or_decode(InterpCache* cache, const CPU* cpu, u64 pc) {
    InterpBlock* b = cache->table[pc_hash(pc)];
    if (b && b->pc == pc && !b->dead) return b;
    return decode_block(cache, cpu, pc);
}

/* ---- Single-step API (for unit tests & cold-path diagnostics) ---- */
int snx_a64_interp_step_one(CPU* cpu, u32 word, u64 pc, u64 features, u64* next_pc) {
    InterpOp o;
    int rc;
    decode_fast_op(word, pc, &o);
    if (o.op == IROP_B) {
        *next_pc = o.imm;
        return 1;
    }
    if (o.op == IROP_BL) {
        cpu->x[30] = pc + 4;
        *next_pc = o.imm;
        return 1;
    }
    if (o.op == IROP_SVC) {
        cpu->pc = pc + 4;
        if (cpu->rt && cpu->rt->svc) cpu->rt->svc(cpu, o.aux);
        *next_pc = cpu->pc;
        return cpu->pc ? 1 : 0;
    }
    if (o.op == IROP_BRK) {
        cpu->pc = pc;
        if (cpu->rt && cpu->rt->brk) cpu->rt->brk(cpu, pc, o.aux);
        *next_pc = cpu->pc;
        return cpu->pc ? 1 : 0;
    }
    if (o.op == IROP_SYS) {
        if (exec_sys_word(cpu, word) < 0) {
            cpu->pc = pc;
            if (cpu->rt && cpu->rt->undef) cpu->rt->undef(cpu, pc, word);
            return -1;
        }
        *next_pc = pc + 4;
        return 1;
    }
    rc = snx_a64_interp_sail_exec(cpu, word, pc, features ? features : SNX_A64_TARGET_SWITCH, next_pc);
    if (rc <= 0) {
        cpu->pc = pc;
        if (cpu->rt && cpu->rt->undef) cpu->rt->undef(cpu, pc, word);
        return -1;
    }
    return 1;
}

/* ---- Main Computed-Goto Block Execution Loop ---- */
static void interp_run_loop(CPU* cpu, u64 pc, int skip_first_hook) {
    static const void* const dispatch[IROP_COUNT] = {
        [IROP_SAIL] = &&L_SAIL,
        [IROP_NOP] = &&L_NOP,
        [IROP_ADD_I32] = &&L_ADD_I32,
        [IROP_ADD_I64] = &&L_ADD_I64,
        [IROP_ADDS_I32] = &&L_ADDS_I32,
        [IROP_ADDS_I64] = &&L_ADDS_I64,
        [IROP_SUB_I32] = &&L_SUB_I32,
        [IROP_SUB_I64] = &&L_SUB_I64,
        [IROP_SUBS_I32] = &&L_SUBS_I32,
        [IROP_SUBS_I64] = &&L_SUBS_I64,
        [IROP_ADD_S32] = &&L_ADD_S32,
        [IROP_ADD_S64] = &&L_ADD_S64,
        [IROP_ADDS_S32] = &&L_ADDS_S32,
        [IROP_ADDS_S64] = &&L_ADDS_S64,
        [IROP_SUB_S32] = &&L_SUB_S32,
        [IROP_SUB_S64] = &&L_SUB_S64,
        [IROP_SUBS_S32] = &&L_SUBS_S32,
        [IROP_SUBS_S64] = &&L_SUBS_S64,
        [IROP_LOG_32] = &&L_LOG_32,
        [IROP_LOG_64] = &&L_LOG_64,
        [IROP_MOVZ_32] = &&L_MOVZ_32,
        [IROP_MOVZ_64] = &&L_MOVZ_64,
        [IROP_MOVN_32] = &&L_MOVN_32,
        [IROP_MOVN_64] = &&L_MOVN_64,
        [IROP_MOVK_32] = &&L_MOVK_32,
        [IROP_MOVK_64] = &&L_MOVK_64,
        [IROP_ADR] = &&L_ADR,
        [IROP_CSEL_32] = &&L_CSEL_32,
        [IROP_CSEL_64] = &&L_CSEL_64,
        [IROP_MADD_32] = &&L_MADD_32,
        [IROP_MADD_64] = &&L_MADD_64,
        [IROP_MSUB_32] = &&L_MSUB_32,
        [IROP_MSUB_64] = &&L_MSUB_64,
        [IROP_SMADDL] = &&L_SMADDL,
        [IROP_SMSUBL] = &&L_SMSUBL,
        [IROP_UMADDL] = &&L_UMADDL,
        [IROP_UMSUBL] = &&L_UMSUBL,
        [IROP_UBFM] = &&L_UBFM,
        [IROP_SBFM] = &&L_SBFM,
        [IROP_BFM] = &&L_BFM,
        [IROP_LDR_UOFF] = &&L_LDR_UOFF,
        [IROP_STR_UOFF] = &&L_STR_UOFF,
        [IROP_LDR_WB] = &&L_LDR_WB,
        [IROP_STR_WB] = &&L_STR_WB,
        [IROP_LDP] = &&L_LDP,
        [IROP_STP] = &&L_STP,
        [IROP_LDR_V_UOFF] = &&L_LDR_V_UOFF,
        [IROP_STR_V_UOFF] = &&L_STR_V_UOFF,
        [IROP_LDR_V_WB] = &&L_LDR_V_WB,
        [IROP_STR_V_WB] = &&L_STR_V_WB,
        [IROP_LDP_V] = &&L_LDP_V,
        [IROP_STP_V] = &&L_STP_V,
        [IROP_LDP_Q] = &&L_LDP_Q,
        [IROP_STP_Q] = &&L_STP_Q,
        [IROP_LDR_REG] = &&L_LDR_REG,
        [IROP_STR_REG] = &&L_STR_REG,
        [IROP_LDR_V_REG] = &&L_LDR_V_REG,
        [IROP_STR_V_REG] = &&L_STR_V_REG,
        [IROP_FMOV_S] = &&L_FMOV_S,
        [IROP_FMOV_D] = &&L_FMOV_D,
        [IROP_FMOV_IMM_S] = &&L_FMOV_IMM_S,
        [IROP_FMOV_IMM_D] = &&L_FMOV_IMM_D,
        [IROP_FMOV_GPR] = &&L_FMOV_GPR,
        [IROP_FABS_S] = &&L_FABS_S,
        [IROP_FABS_D] = &&L_FABS_D,
        [IROP_FNEG_S] = &&L_FNEG_S,
        [IROP_FNEG_D] = &&L_FNEG_D,
        [IROP_FADD_S] = &&L_FADD_S,
        [IROP_FADD_D] = &&L_FADD_D,
        [IROP_FSUB_S] = &&L_FSUB_S,
        [IROP_FSUB_D] = &&L_FSUB_D,
        [IROP_FMUL_S] = &&L_FMUL_S,
        [IROP_FMUL_D] = &&L_FMUL_D,
        [IROP_FDIV_S] = &&L_FDIV_S,
        [IROP_FDIV_D] = &&L_FDIV_D,
        [IROP_FMADD_S] = &&L_FMADD_S,
        [IROP_FMADD_D] = &&L_FMADD_D,
        [IROP_FMSUB_S] = &&L_FMSUB_S,
        [IROP_FMSUB_D] = &&L_FMSUB_D,
        [IROP_FCMP_S] = &&L_FCMP_S,
        [IROP_FCMP_D] = &&L_FCMP_D,
        [IROP_SCVTF_S] = &&L_SCVTF_S,
        [IROP_SCVTF_D] = &&L_SCVTF_D,
        [IROP_FCVTZS_S] = &&L_FCVTZS_S,
        [IROP_FCVTZS_D] = &&L_FCVTZS_D,
        [IROP_VEC_ZERO] = &&L_VEC_ZERO,
        [IROP_VEC_MOV128] = &&L_VEC_MOV128,
        [IROP_VEC_ORR128] = &&L_VEC_ORR128,
        [IROP_VEC_BITWISE] = &&L_VEC_BITWISE,
        [IROP_VEC_DUP_ELEM] = &&L_VEC_DUP_ELEM,
        [IROP_VEC_DUP_GPR] = &&L_VEC_DUP_GPR,
        [IROP_VEC_FADD_S] = &&L_VEC_FADD_S,
        [IROP_VEC_FSUB_S] = &&L_VEC_FSUB_S,
        [IROP_VEC_FMUL_S] = &&L_VEC_FMUL_S,
        [IROP_VEC_FMLA_S] = &&L_VEC_FMLA_S,
        [IROP_VEC_FMLS_S] = &&L_VEC_FMLS_S,
        [IROP_VEC_FMUL_SI] = &&L_VEC_FMUL_SI,
        [IROP_VEC_FMLA_SI] = &&L_VEC_FMLA_SI,
        [IROP_VEC_FMLS_SI] = &&L_VEC_FMLS_SI,
        [IROP_SYS] = &&L_SYS,
        [IROP_FALLTHROUGH] = &&L_FALLTHROUGH,
        [IROP_SAIL_TERM] = &&L_SAIL_TERM,
        [IROP_B] = &&L_B,
        [IROP_BL] = &&L_BL,
        [IROP_B_COND] = &&L_B_COND,
        [IROP_CBZ_32] = &&L_CBZ_32,
        [IROP_CBZ_64] = &&L_CBZ_64,
        [IROP_CBNZ_32] = &&L_CBNZ_32,
        [IROP_CBNZ_64] = &&L_CBNZ_64,
        [IROP_TBZ] = &&L_TBZ,
        [IROP_TBNZ] = &&L_TBNZ,
        [IROP_BR] = &&L_BR,
        [IROP_BLR] = &&L_BLR,
        [IROP_RET] = &&L_RET,
        [IROP_SVC] = &&L_SVC,
        [IROP_BRK] = &&L_BRK,
        [IROP_UNDEF] = &&L_UNDEF,
    };

    u8* const mem_base = cpu->mem;
    const u64 stop_lr = cpu->x[30];
    const u64 entry_sp = cpu->x[31];
    u64 orig_entry_pc = skip_first_hook ? pc : 0ull;
    InterpCache* cache = cache_get();
    InterpBlock* blk = NULL;
    const InterpOp* op = NULL;
    u32 poll_budget = INTERP_POLL_BUDGET;

    if (!cache) return;
    snx_fp_env();
#if defined(__OHOS__)
    if (snx_ohos_perf_sync_guest_self) snx_ohos_perf_sync_guest_self();
#endif
    {
        u64 g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
        if (cache->gen != g) (void)cache_sync(cache, g);
    }

#define SHOULD_STOP_PC(target_pc)                                                                                      \
    ((target_pc) == 0ull || (target_pc) == HOOK_CALL_RETURN ||                                                         \
     (stop_lr != 0ull && (target_pc) == stop_lr && cpu->x[31] >= entry_sp))

#define IS_EXEMPT_ORIG_PC(target_pc)                                                                                   \
    (orig_entry_pc != 0ull && (target_pc) == orig_entry_pc && cpu->x[31] == entry_sp && cpu->x[30] == stop_lr)

#define DISPATCH_NEXT()                                                                                                \
    do {                                                                                                               \
        ++op;                                                                                                          \
        goto *dispatch[op->op];                                                                                        \
    } while (0)

    if (__builtin_expect(skip_first_hook, 0)) {
        if (SHOULD_STOP_PC(pc)) {
            cpu->pc = pc;
            return;
        }
        blk = lookup_or_decode(cache, cpu, pc);
        op = blk->ops;
        goto *dispatch[op->op];
    }

L_ENTER_PC:
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    /* Check HLE / NVN dispatch hook before interpreting guest code at `pc` (exempting same-frame orig_entry_pc loop) */
    if (!IS_EXEMPT_ORIG_PC(pc)) {
        GuestFn hook = lookup_disp_hook(cpu, pc);
        if (hook) {
            hook(cpu, pc);
            snx_fp_env();
            pc = cpu->pc;
            if (SHOULD_STOP_PC(pc)) {
                cpu->pc = pc;
                return;
            }
            goto L_ENTER_PC;
        }
    }
    {
        u64 g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
        if (__builtin_expect(cache->gen != g, 0)) (void)cache_sync(cache, g);
    }
    if (--poll_budget == 0) {
        poll_budget = INTERP_POLL_BUDGET;
#if defined(__OHOS__)
        if (snx_ohos_perf_sync_guest_self) snx_ohos_perf_sync_guest_self();
#endif
        if (atomic_load_explicit(&cpu->poll, memory_order_relaxed)) {
            u64 g;
            cpu->pc = pc;
            if (cpu->rt && cpu->rt->poll) cpu->rt->poll(cpu);
            pc = cpu->pc;
            if (SHOULD_STOP_PC(pc)) {
                cpu->pc = pc;
                return;
            }
            g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
            if (__builtin_expect(cache->gen != g, 0)) (void)cache_sync(cache, g);
        }
    }
    blk = lookup_or_decode(cache, cpu, pc);
    op = blk->ops;
    goto *dispatch[op->op];

L_CHAIN_TARGET:
    if (__builtin_expect(SHOULD_STOP_PC(blk->pc), 0)) {
        cpu->pc = blk->pc;
        return;
    }
    /* Guard chained target against evicted blocks, dynamically installed hooks, and range invalidations */
    if (__builtin_expect(blk->dead != 0u || (!IS_EXEMPT_ORIG_PC(blk->pc) && lookup_disp_hook(cpu, blk->pc) != NULL), 0)) {
        pc = blk->pc;
        goto L_ENTER_PC;
    }
    {
        u64 g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
        if (__builtin_expect(cache->gen != g, 0)) {
            if (cache_sync(cache, g) || blk->dead != 0u) {
                pc = blk->pc;
                goto L_ENTER_PC;
            }
        }
    }
    if (--poll_budget == 0) {
        poll_budget = INTERP_POLL_BUDGET;
#if defined(__OHOS__)
        if (snx_ohos_perf_sync_guest_self) snx_ohos_perf_sync_guest_self();
#endif
        if (atomic_load_explicit(&cpu->poll, memory_order_relaxed)) {
            cpu->pc = blk->pc;
            if (cpu->rt && cpu->rt->poll) cpu->rt->poll(cpu);
            pc = cpu->pc;
            if (SHOULD_STOP_PC(pc)) {
                cpu->pc = pc;
                return;
            }
            goto L_ENTER_PC;
        }
    }
    op = blk->ops;
    goto *dispatch[op->op];

L_NOP:
    DISPATCH_NEXT();

L_ADD_I32: {
    u32 r = (u32)read_sp(cpu, op->rn) + (u32)op->imm;
    write_sp(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_ADD_I64: {
    u64 r = read_sp(cpu, op->rn) + op->imm;
    write_sp(cpu, op->rd, r);
    DISPATCH_NEXT();
}
L_ADDS_I32: {
    u32 a = (u32)read_sp(cpu, op->rn), b = (u32)op->imm, r = a + b;
    set_flags_add32(cpu, a, b, r);
    write_xzr(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_ADDS_I64: {
    u64 a = read_sp(cpu, op->rn), b = op->imm, r = a + b;
    set_flags_add64(cpu, a, b, r);
    write_xzr(cpu, op->rd, r);
    DISPATCH_NEXT();
}
L_SUB_I32: {
    u32 r = (u32)read_sp(cpu, op->rn) - (u32)op->imm;
    write_sp(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_SUB_I64: {
    u64 r = read_sp(cpu, op->rn) - op->imm;
    write_sp(cpu, op->rd, r);
    DISPATCH_NEXT();
}
L_SUBS_I32: {
    u32 a = (u32)read_sp(cpu, op->rn), b = (u32)op->imm, r = a - b;
    set_flags_sub32(cpu, a, b, r);
    write_xzr(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_SUBS_I64: {
    u64 a = read_sp(cpu, op->rn), b = op->imm, r = a - b;
    set_flags_sub64(cpu, a, b, r);
    write_xzr(cpu, op->rd, r);
    DISPATCH_NEXT();
}

L_ADD_S32: {
    u32 a = (u32)read_xzr(cpu, op->rn);
    u32 b = (u32)shift_reg32((u32)read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    write_xzr(cpu, op->rd, (u64)(u32)(a + b));
    DISPATCH_NEXT();
}
L_ADD_S64: {
    u64 a = read_xzr(cpu, op->rn);
    u64 b = shift_reg64(read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    write_xzr(cpu, op->rd, a + b);
    DISPATCH_NEXT();
}
L_ADDS_S32: {
    u32 a = (u32)read_xzr(cpu, op->rn);
    u32 b = (u32)shift_reg32((u32)read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    u32 r = a + b;
    set_flags_add32(cpu, a, b, r);
    write_xzr(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_ADDS_S64: {
    u64 a = read_xzr(cpu, op->rn);
    u64 b = shift_reg64(read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    u64 r = a + b;
    set_flags_add64(cpu, a, b, r);
    write_xzr(cpu, op->rd, r);
    DISPATCH_NEXT();
}
L_SUB_S32: {
    u32 a = (u32)read_xzr(cpu, op->rn);
    u32 b = (u32)shift_reg32((u32)read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    write_xzr(cpu, op->rd, (u64)(u32)(a - b));
    DISPATCH_NEXT();
}
L_SUB_S64: {
    u64 a = read_xzr(cpu, op->rn);
    u64 b = shift_reg64(read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    write_xzr(cpu, op->rd, a - b);
    DISPATCH_NEXT();
}
L_SUBS_S32: {
    u32 a = (u32)read_xzr(cpu, op->rn);
    u32 b = (u32)shift_reg32((u32)read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    u32 r = a - b;
    set_flags_sub32(cpu, a, b, r);
    write_xzr(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_SUBS_S64: {
    u64 a = read_xzr(cpu, op->rn);
    u64 b = shift_reg64(read_xzr(cpu, op->rm), op->aux >> 8, op->aux & 63u);
    u64 r = a - b;
    set_flags_sub64(cpu, a, b, r);
    write_xzr(cpu, op->rd, r);
    DISPATCH_NEXT();
}

L_LOG_32: {
    u32 a = (u32)read_xzr(cpu, op->rn);
    u32 b = (u32)shift_reg32((u32)read_xzr(cpu, op->rm), (op->aux >> 8) & 3u, op->aux & 63u);
    u32 opc = op->aux >> 12;
    u32 r;
    if ((op->aux >> 10) & 1u) b = ~b;
    if (opc == 0u) r = a & b;
    else if (opc == 1u) r = a | b;
    else if (opc == 2u) r = a ^ b;
    else {
        r = a & b;
        cpu->n = (r >> 31) & 1u;
        cpu->z = (r == 0) ? 1u : 0u;
        cpu->cf = 0;
        cpu->vf = 0;
    }
    write_xzr(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_LOG_64: {
    u64 a = read_xzr(cpu, op->rn);
    u64 b = shift_reg64(read_xzr(cpu, op->rm), (op->aux >> 8) & 3u, op->aux & 63u);
    u32 opc = op->aux >> 12;
    u64 r;
    if ((op->aux >> 10) & 1u) b = ~b;
    if (opc == 0u) r = a & b;
    else if (opc == 1u) r = a | b;
    else if (opc == 2u) r = a ^ b;
    else {
        r = a & b;
        cpu->n = (u32)((r >> 63) & 1u);
        cpu->z = (r == 0) ? 1u : 0u;
        cpu->cf = 0;
        cpu->vf = 0;
    }
    write_xzr(cpu, op->rd, r);
    DISPATCH_NEXT();
}

L_MOVZ_32:
    write_xzr(cpu, op->rd, (u64)(u32)op->imm);
    DISPATCH_NEXT();
L_MOVZ_64:
    write_xzr(cpu, op->rd, op->imm);
    DISPATCH_NEXT();
L_MOVN_32:
    write_xzr(cpu, op->rd, (u64)(u32)(~op->imm));
    DISPATCH_NEXT();
L_MOVN_64:
    write_xzr(cpu, op->rd, ~op->imm);
    DISPATCH_NEXT();
L_MOVK_32: {
    u32 cur = (u32)read_xzr(cpu, op->rd);
    u32 mask = ~(0xFFFFu << op->aux);
    write_xzr(cpu, op->rd, (u64)((cur & mask) | (u32)op->imm));
    DISPATCH_NEXT();
}
L_MOVK_64: {
    u64 cur = read_xzr(cpu, op->rd);
    u64 mask = ~(0xFFFFull << op->aux);
    write_xzr(cpu, op->rd, (cur & mask) | op->imm);
    DISPATCH_NEXT();
}
L_ADR:
    write_xzr(cpu, op->rd, op->imm);
    DISPATCH_NEXT();

L_CSEL_32: {
    u32 cond = op->aux & 15u;
    u32 r;
    if (cond_holds(cpu, (u8)cond)) {
        r = (u32)read_xzr(cpu, op->rn);
    } else {
        u32 m = (u32)read_xzr(cpu, op->rm);
        if (op->aux & 0x100u) m = ~m;
        if (op->aux & 0x010u) m += 1u;
        r = m;
    }
    write_xzr(cpu, op->rd, (u64)r);
    DISPATCH_NEXT();
}
L_CSEL_64: {
    u32 cond = op->aux & 15u;
    u64 r;
    if (cond_holds(cpu, (u8)cond)) {
        r = read_xzr(cpu, op->rn);
    } else {
        u64 m = read_xzr(cpu, op->rm);
        if (op->aux & 0x100u) m = ~m;
        if (op->aux & 0x010u) m += 1ull;
        r = m;
    }
    write_xzr(cpu, op->rd, r);
    DISPATCH_NEXT();
}

L_MADD_32: {
    u32 p = (u32)read_xzr(cpu, op->rn) * (u32)read_xzr(cpu, op->rm);
    u32 a = (u32)read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, (u64)(u32)(a + p));
    DISPATCH_NEXT();
}
L_MADD_64: {
    u64 p = read_xzr(cpu, op->rn) * read_xzr(cpu, op->rm);
    u64 a = read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, a + p);
    DISPATCH_NEXT();
}
L_MSUB_32: {
    u32 p = (u32)read_xzr(cpu, op->rn) * (u32)read_xzr(cpu, op->rm);
    u32 a = (u32)read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, (u64)(u32)(a - p));
    DISPATCH_NEXT();
}
L_MSUB_64: {
    u64 p = read_xzr(cpu, op->rn) * read_xzr(cpu, op->rm);
    u64 a = read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, a - p);
    DISPATCH_NEXT();
}
L_SMADDL: {
    i64 p = (i64)(i32)(u32)read_xzr(cpu, op->rn) * (i64)(i32)(u32)read_xzr(cpu, op->rm);
    u64 a = read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, a + (u64)p);
    DISPATCH_NEXT();
}
L_SMSUBL: {
    i64 p = (i64)(i32)(u32)read_xzr(cpu, op->rn) * (i64)(i32)(u32)read_xzr(cpu, op->rm);
    u64 a = read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, a - (u64)p);
    DISPATCH_NEXT();
}
L_UMADDL: {
    u64 p = (u64)(u32)read_xzr(cpu, op->rn) * (u64)(u32)read_xzr(cpu, op->rm);
    u64 a = read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, a + p);
    DISPATCH_NEXT();
}
L_UMSUBL: {
    u64 p = (u64)(u32)read_xzr(cpu, op->rn) * (u64)(u32)read_xzr(cpu, op->rm);
    u64 a = read_xzr(cpu, (u8)op->aux);
    write_xzr(cpu, op->rd, a - p);
    DISPATCH_NEXT();
}
L_UBFM: {
    u64 src = read_xzr(cpu, op->rn);
    u64 field = ((src >> (op->aux & 63u)) & op->imm) << ((op->aux >> 8) & 63u);
    write_xzr(cpu, op->rd, field);
    DISPATCH_NEXT();
}
L_SBFM: {
    u64 src = read_xzr(cpu, op->rn);
    u64 field = ((src >> (op->aux & 63u)) & op->imm) << ((op->aux >> 8) & 63u);
    u32 imms = (op->aux >> 16) & 63u;
    u32 top_pos = (op->aux >> 24) & 0x7Fu;
    u64 reg_mask = (op->aux >> 31) ? ~0ull : 0xFFFFFFFFull;
    if (((src >> imms) & 1ull) && top_pos < 64u) {
        field |= (~0ull << top_pos) & reg_mask;
    }
    write_xzr(cpu, op->rd, field & reg_mask);
    DISPATCH_NEXT();
}
L_BFM: {
    u64 src = read_xzr(cpu, op->rn);
    u64 dst = read_xzr(cpu, op->rd);
    u64 reg_mask = (op->aux >> 31) ? ~0ull : 0xFFFFFFFFull;
    u64 field = ((src >> (op->aux & 63u)) << ((op->aux >> 8) & 63u)) & op->imm;
    write_xzr(cpu, op->rd, ((dst & ~op->imm) | field) & reg_mask);
    DISPATCH_NEXT();
}

L_LDR_UOFF: {
    u64 addr = read_sp(cpu, op->rn) + op->imm;
    write_xzr(cpu, op->rd, load_gpr_mem(mem_base + addr, op->aux));
    DISPATCH_NEXT();
}
L_STR_UOFF: {
    u64 addr = read_sp(cpu, op->rn) + op->imm;
    store_gpr_mem(mem_base + addr, read_xzr(cpu, op->rd), op->aux & 3u);
    DISPATCH_NEXT();
}
L_LDR_WB: {
    u64 base = read_sp(cpu, op->rn);
    u64 next_base = base + op->imm;
    u64 addr = (op->aux & 4u) ? next_base : base;
    u64 v = load_gpr_mem(mem_base + addr, op->aux);
    write_xzr(cpu, op->rd, v);
    write_sp(cpu, op->rn, next_base);
    DISPATCH_NEXT();
}
L_STR_WB: {
    u64 base = read_sp(cpu, op->rn);
    u64 next_base = base + op->imm;
    u64 addr = (op->aux & 4u) ? next_base : base;
    store_gpr_mem(mem_base + addr, read_xzr(cpu, op->rd), op->aux & 3u);
    write_sp(cpu, op->rn, next_base);
    DISPATCH_NEXT();
}
L_LDP: {
    u64 base = read_sp(cpu, op->rn);
    u32 wb = (op->aux >> 1) & 3u; /* 0=off, 1=post, 2=pre */
    u64 addr = (wb == 1u) ? base : (base + op->imm);
    const u8* p = mem_base + addr;
    if (op->aux & 1u) {
        u64 v1 = 0, v2 = 0;
        memcpy(&v1, p, 8);
        memcpy(&v2, p + 8, 8);
        write_xzr(cpu, op->rd, SNX_GUEST64(v1));
        write_xzr(cpu, op->rm, SNX_GUEST64(v2));
    } else if (op->aux & 0x10u) { /* LDPSW */
        u32 v1 = 0, v2 = 0;
        memcpy(&v1, p, 4);
        memcpy(&v2, p + 4, 4);
        write_xzr(cpu, op->rd, (u64)(i64)(i32)SNX_GUEST32(v1));
        write_xzr(cpu, op->rm, (u64)(i64)(i32)SNX_GUEST32(v2));
    } else {
        u32 v1 = 0, v2 = 0;
        memcpy(&v1, p, 4);
        memcpy(&v2, p + 4, 4);
        write_xzr(cpu, op->rd, (u64)SNX_GUEST32(v1));
        write_xzr(cpu, op->rm, (u64)SNX_GUEST32(v2));
    }
    if (wb) write_sp(cpu, op->rn, base + op->imm);
    DISPATCH_NEXT();
}
L_STP: {
    u64 base = read_sp(cpu, op->rn);
    u32 wb = (op->aux >> 1) & 3u;
    u64 addr = (wb == 1u) ? base : (base + op->imm);
    u8* p = mem_base + addr;
    u64 v1 = read_xzr(cpu, op->rd);
    u64 v2 = read_xzr(cpu, op->rm);
    if (op->aux & 1u) {
        u64 t1 = SNX_GUEST64(v1), t2 = SNX_GUEST64(v2);
        memcpy(p, &t1, 8);
        memcpy(p + 8, &t2, 8);
    } else {
        u32 t1 = SNX_GUEST32((u32)v1), t2 = SNX_GUEST32((u32)v2);
        memcpy(p, &t1, 4);
        memcpy(p + 4, &t2, 4);
    }
    if (wb) write_sp(cpu, op->rn, base + op->imm);
    DISPATCH_NEXT();
}
L_LDR_V_UOFF: {
    u64 addr = read_sp(cpu, op->rn) + op->imm;
    const u8* p = mem_base + addr;
    V128* dst = &cpu->v[op->rd];
    dst->d[0] = 0;
    dst->d[1] = 0;
    memcpy(dst, p, op->aux);
    DISPATCH_NEXT();
}
L_STR_V_UOFF: {
    u64 addr = read_sp(cpu, op->rn) + op->imm;
    memcpy(mem_base + addr, &cpu->v[op->rd], op->aux);
    DISPATCH_NEXT();
}
L_LDR_V_WB: {
    u64 base = read_sp(cpu, op->rn);
    u64 next_base = base + op->imm;
    u64 addr = (op->aux & 0x100u) ? next_base : base;
    u32 bytes = op->aux & 0xFFu;
    V128* dst = &cpu->v[op->rd];
    dst->d[0] = 0;
    dst->d[1] = 0;
    memcpy(dst, mem_base + addr, bytes);
    write_sp(cpu, op->rn, next_base);
    DISPATCH_NEXT();
}
L_STR_V_WB: {
    u64 base = read_sp(cpu, op->rn);
    u64 next_base = base + op->imm;
    u64 addr = (op->aux & 0x100u) ? next_base : base;
    u32 bytes = op->aux & 0xFFu;
    memcpy(mem_base + addr, &cpu->v[op->rd], bytes);
    write_sp(cpu, op->rn, next_base);
    DISPATCH_NEXT();
}
L_LDP_V: {
    u64 base = read_sp(cpu, op->rn);
    u32 wb = op->aux >> 1;
    u64 addr = (wb == 1u) ? base : (base + op->imm);
    const u8* p = mem_base + addr;
    V128* d1 = &cpu->v[op->rd];
    V128* d2 = &cpu->v[op->rm];
    if (op->aux & 1u) {
        memcpy(&d1->d[0], p, 8);
        d1->d[1] = 0;
        memcpy(&d2->d[0], p + 8, 8);
        d2->d[1] = 0;
    } else {
        d1->d[0] = 0;
        d1->d[1] = 0;
        memcpy(d1, p, 4);
        d2->d[0] = 0;
        d2->d[1] = 0;
        memcpy(d2, p + 4, 4);
    }
    if (wb) write_sp(cpu, op->rn, base + op->imm);
    DISPATCH_NEXT();
}
L_STP_V: {
    u64 base = read_sp(cpu, op->rn);
    u32 wb = op->aux >> 1;
    u64 addr = (wb == 1u) ? base : (base + op->imm);
    u8* p = mem_base + addr;
    u32 bytes = (op->aux & 1u) ? 8u : 4u;
    memcpy(p, &cpu->v[op->rd], bytes);
    memcpy(p + bytes, &cpu->v[op->rm], bytes);
    if (wb) write_sp(cpu, op->rn, base + op->imm);
    DISPATCH_NEXT();
}
L_LDP_Q: {
    u64 base = read_sp(cpu, op->rn);
    u32 wb = op->aux;
    u64 addr = (wb == 1u) ? base : (base + op->imm);
    const u8* p = mem_base + addr;
    memcpy(&cpu->v[op->rd], p, 16);
    memcpy(&cpu->v[op->rm], p + 16, 16);
    if (wb) write_sp(cpu, op->rn, base + op->imm);
    DISPATCH_NEXT();
}
L_STP_Q: {
    u64 base = read_sp(cpu, op->rn);
    u32 wb = op->aux;
    u64 addr = (wb == 1u) ? base : (base + op->imm);
    u8* p = mem_base + addr;
    memcpy(p, &cpu->v[op->rd], 16);
    memcpy(p + 16, &cpu->v[op->rm], 16);
    if (wb) write_sp(cpu, op->rn, base + op->imm);
    DISPATCH_NEXT();
}
L_LDR_REG: {
    u64 off = extend_reg_off(read_xzr(cpu, op->rm), (op->aux >> 8) & 7u, (op->aux >> 12) & 7u);
    u64 addr = read_sp(cpu, op->rn) + off;
    write_xzr(cpu, op->rd, load_gpr_mem(mem_base + addr, op->aux & 0xFFu));
    DISPATCH_NEXT();
}
L_STR_REG: {
    u64 off = extend_reg_off(read_xzr(cpu, op->rm), (op->aux >> 8) & 7u, (op->aux >> 12) & 7u);
    u64 addr = read_sp(cpu, op->rn) + off;
    store_gpr_mem(mem_base + addr, read_xzr(cpu, op->rd), op->aux & 3u);
    DISPATCH_NEXT();
}
L_LDR_V_REG: {
    u64 off = extend_reg_off(read_xzr(cpu, op->rm), (op->aux >> 8) & 7u, (op->aux >> 12) & 7u);
    u64 addr = read_sp(cpu, op->rn) + off;
    V128* dst = &cpu->v[op->rd];
    dst->d[0] = 0;
    dst->d[1] = 0;
    memcpy(dst, mem_base + addr, op->aux & 0xFFu);
    DISPATCH_NEXT();
}
L_STR_V_REG: {
    u64 off = extend_reg_off(read_xzr(cpu, op->rm), (op->aux >> 8) & 7u, (op->aux >> 12) & 7u);
    u64 addr = read_sp(cpu, op->rn) + off;
    memcpy(mem_base + addr, &cpu->v[op->rd], op->aux & 0xFFu);
    DISPATCH_NEXT();
}

/* ---- Scalar single/double-precision floating-point & 128-bit NEON zero/copy ---- */

L_FMOV_S:
    write_s_bits(cpu, op->rd, read_s_bits(cpu, op->rn));
    DISPATCH_NEXT();
L_FMOV_D:
    write_d_bits(cpu, op->rd, read_d_bits(cpu, op->rn));
    DISPATCH_NEXT();
L_FMOV_IMM_S:
    write_s_bits(cpu, op->rd, op->aux);
    DISPATCH_NEXT();
L_FMOV_IMM_D:
    write_d_bits(cpu, op->rd, op->imm);
    DISPATCH_NEXT();
L_FMOV_GPR:
    switch (op->rm) {
    case 0: write_xzr(cpu, op->rd, (u64)read_s_bits(cpu, op->rn)); break;
    case 1: write_s_bits(cpu, op->rd, (u32)read_xzr(cpu, op->rn)); break;
    case 2: write_xzr(cpu, op->rd, read_d_bits(cpu, op->rn)); break;
    default: write_d_bits(cpu, op->rd, read_xzr(cpu, op->rn)); break;
    }
    DISPATCH_NEXT();
L_FABS_S:
    write_s_bits(cpu, op->rd, read_s_bits(cpu, op->rn) & 0x7FFFFFFFu);
    DISPATCH_NEXT();
L_FABS_D:
    write_d_bits(cpu, op->rd, read_d_bits(cpu, op->rn) & 0x7FFFFFFFFFFFFFFFull);
    DISPATCH_NEXT();
L_FNEG_S:
    write_s_bits(cpu, op->rd, read_s_bits(cpu, op->rn) ^ 0x80000000u);
    DISPATCH_NEXT();
L_FNEG_D:
    write_d_bits(cpu, op->rd, read_d_bits(cpu, op->rn) ^ 0x8000000000000000ull);
    DISPATCH_NEXT();

L_FADD_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u32 rbits = f32_to_bits(bits_to_f32(read_s_bits(cpu, op->rn)) + bits_to_f32(read_s_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7F800000u) == 0x7F800000u, 0)) goto L_SAIL;
    write_s_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FADD_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u64 rbits = f64_to_bits(bits_to_f64(read_d_bits(cpu, op->rn)) + bits_to_f64(read_d_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) goto L_SAIL;
    write_d_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FSUB_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u32 rbits = f32_to_bits(bits_to_f32(read_s_bits(cpu, op->rn)) - bits_to_f32(read_s_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7F800000u) == 0x7F800000u, 0)) goto L_SAIL;
    write_s_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FSUB_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u64 rbits = f64_to_bits(bits_to_f64(read_d_bits(cpu, op->rn)) - bits_to_f64(read_d_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) goto L_SAIL;
    write_d_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FMUL_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u32 rbits = f32_to_bits(bits_to_f32(read_s_bits(cpu, op->rn)) * bits_to_f32(read_s_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7F800000u) == 0x7F800000u, 0)) goto L_SAIL;
    write_s_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FMUL_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u64 rbits = f64_to_bits(bits_to_f64(read_d_bits(cpu, op->rn)) * bits_to_f64(read_d_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) goto L_SAIL;
    write_d_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FDIV_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u32 rbits = f32_to_bits(bits_to_f32(read_s_bits(cpu, op->rn)) / bits_to_f32(read_s_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7F800000u) == 0x7F800000u, 0)) goto L_SAIL;
    write_s_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FDIV_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u64 rbits = f64_to_bits(bits_to_f64(read_d_bits(cpu, op->rn)) / bits_to_f64(read_d_bits(cpu, op->rm)));
    if (__builtin_expect((rbits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) goto L_SAIL;
    write_d_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FMADD_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u8 ra = (u8)((op->aux >> 10) & 31u);
    u32 rbits = fma_f32_exact(read_s_bits(cpu, op->rn), read_s_bits(cpu, op->rm), read_s_bits(cpu, ra));
    if (__builtin_expect((rbits & 0x7F800000u) == 0x7F800000u, 0)) goto L_SAIL;
    write_s_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FMSUB_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u8 ra = (u8)((op->aux >> 10) & 31u);
    u32 rbits = fma_f32_exact(read_s_bits(cpu, op->rn) ^ 0x80000000u, read_s_bits(cpu, op->rm), read_s_bits(cpu, ra));
    if (__builtin_expect((rbits & 0x7F800000u) == 0x7F800000u, 0)) goto L_SAIL;
    write_s_bits(cpu, op->rd, rbits);
    DISPATCH_NEXT();
}
L_FMADD_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u8 ra = (u8)((op->aux >> 10) & 31u);
#if defined(__aarch64__) || defined(__FMA__)
    u64 rbits = f64_to_bits(__builtin_fma(bits_to_f64(read_d_bits(cpu, op->rn)), bits_to_f64(read_d_bits(cpu, op->rm)),
                                          bits_to_f64(read_d_bits(cpu, ra))));
    if (__builtin_expect((rbits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) goto L_SAIL;
    write_d_bits(cpu, op->rd, rbits);
#else
    write_d_bits(cpu, op->rd, snx_fp_fma_c(cpu, read_d_bits(cpu, ra), read_d_bits(cpu, op->rn), read_d_bits(cpu, op->rm), 64));
#endif
    DISPATCH_NEXT();
}
L_FMSUB_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u8 ra = (u8)((op->aux >> 10) & 31u);
#if defined(__aarch64__) || defined(__FMA__)
    u64 rbits = f64_to_bits(__builtin_fma(bits_to_f64(read_d_bits(cpu, op->rn) ^ 0x8000000000000000ull),
                                          bits_to_f64(read_d_bits(cpu, op->rm)), bits_to_f64(read_d_bits(cpu, ra))));
    if (__builtin_expect((rbits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) goto L_SAIL;
    write_d_bits(cpu, op->rd, rbits);
#else
    write_d_bits(cpu, op->rd,
                 snx_fp_fma_c(cpu, read_d_bits(cpu, ra), read_d_bits(cpu, op->rn) ^ 0x8000000000000000ull,
                              read_d_bits(cpu, op->rm), 64));
#endif
    DISPATCH_NEXT();
}
L_FCMP_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u32 ab = read_s_bits(cpu, op->rn);
    u32 bb = (op->aux & 8u) ? 0u : read_s_bits(cpu, op->rm);
    if (__builtin_expect(((ab & 0x7FFFFFFFu) > 0x7F800000u) || ((bb & 0x7FFFFFFFu) > 0x7F800000u), 0)) goto L_SAIL;
    f32 a = bits_to_f32(ab), b = bits_to_f32(bb);
    if (a == b) {
        cpu->n = 0; cpu->z = 1; cpu->cf = 1; cpu->vf = 0;
    } else if (a < b) {
        cpu->n = 1; cpu->z = 0; cpu->cf = 0; cpu->vf = 0;
    } else {
        cpu->n = 0; cpu->z = 0; cpu->cf = 1; cpu->vf = 0;
    }
    DISPATCH_NEXT();
}
L_FCMP_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u64 ab = read_d_bits(cpu, op->rn);
    u64 bb = (op->aux & 8u) ? 0ull : read_d_bits(cpu, op->rm);
    if (__builtin_expect(((ab & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull) ||
                             ((bb & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull),
                         0))
        goto L_SAIL;
    f64 a = bits_to_f64(ab), b = bits_to_f64(bb);
    if (a == b) {
        cpu->n = 0; cpu->z = 1; cpu->cf = 1; cpu->vf = 0;
    } else if (a < b) {
        cpu->n = 1; cpu->z = 0; cpu->cf = 0; cpu->vf = 0;
    } else {
        cpu->n = 0; cpu->z = 0; cpu->cf = 1; cpu->vf = 0;
    }
    DISPATCH_NEXT();
}
L_SCVTF_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    f32 r = op->rm ? (f32)(i64)read_xzr(cpu, op->rn) : (f32)(i32)(u32)read_xzr(cpu, op->rn);
    write_s_bits(cpu, op->rd, f32_to_bits(r));
    DISPATCH_NEXT();
}
L_SCVTF_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    f64 r = op->rm ? (f64)(i64)read_xzr(cpu, op->rn) : (f64)(i32)(u32)read_xzr(cpu, op->rn);
    write_d_bits(cpu, op->rd, f64_to_bits(r));
    DISPATCH_NEXT();
}
L_FCVTZS_S: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u32 sb = read_s_bits(cpu, op->rn);
    u32 lim = op->rm ? ((127u + 63u) << 23) : ((127u + 31u) << 23);
    if (__builtin_expect((sb & 0x7F800000u) >= lim, 0)) goto L_SAIL;
    if (op->rm)
        write_xzr(cpu, op->rd, (u64)(i64)bits_to_f32(sb));
    else
        write_xzr(cpu, op->rd, (u64)(u32)(i32)bits_to_f32(sb));
    DISPATCH_NEXT();
}
L_FCVTZS_D: {
    if (__builtin_expect(cpu->fpcr != 0u, 0)) goto L_SAIL;
    u64 db = read_d_bits(cpu, op->rn);
    u64 lim = op->rm ? ((1023ull + 63ull) << 52) : ((1023ull + 31ull) << 52);
    if (__builtin_expect((db & 0x7FF0000000000000ull) >= lim, 0)) goto L_SAIL;
    if (op->rm)
        write_xzr(cpu, op->rd, (u64)(i64)bits_to_f64(db));
    else
        write_xzr(cpu, op->rd, (u64)(u32)(i32)bits_to_f64(db));
    DISPATCH_NEXT();
}

L_VEC_ZERO: {
    V128* dst = &cpu->v[op->rd];
    dst->d[0] = 0;
    dst->d[1] = 0;
    DISPATCH_NEXT();
}
L_VEC_MOV128:
    cpu->v[op->rd] = cpu->v[op->rn];
    DISPATCH_NEXT();
L_VEC_ORR128: {
    u64 lo = cpu->v[op->rn].d[0] | cpu->v[op->rm].d[0];
    u64 hi = cpu->v[op->rn].d[1] | cpu->v[op->rm].d[1];
    cpu->v[op->rd].d[0] = lo;
    cpu->v[op->rd].d[1] = hi;
    DISPATCH_NEXT();
}
L_VEC_BITWISE: {
    u32 lop = op->aux & 7u;
    u32 q = (op->aux >> 4) & 1u;
    u64 a0 = cpu->v[op->rn].d[0], b0 = cpu->v[op->rm].d[0];
    u64 a1 = cpu->v[op->rn].d[1], b1 = cpu->v[op->rm].d[1];
    u64 r0, r1 = 0ull;
    switch (lop) {
    case 0: r0 = a0 & b0; if (q) r1 = a1 & b1; break;
    case 1: r0 = a0 & ~b0; if (q) r1 = a1 & ~b1; break;
    case 2: r0 = a0 | b0; if (q) r1 = a1 | b1; break;
    case 3: r0 = a0 | ~b0; if (q) r1 = a1 | ~b1; break;
    default: r0 = a0 ^ b0; if (q) r1 = a1 ^ b1; break;
    }
    cpu->v[op->rd].d[0] = r0;
    cpu->v[op->rd].d[1] = r1;
    DISPATCH_NEXT();
}
L_VEC_DUP_ELEM: {
    u32 esz = op->aux & 3u;
    u32 q = (op->aux >> 4) & 1u;
    u32 idx = (op->aux >> 8) & 15u;
    const V128* src = &cpu->v[op->rn];
    V128* dst = &cpu->v[op->rd];
    u64 lane64;
    if (esz == 0u) {
        u64 b = (u64)SNX_VB(*src, idx);
        lane64 = b * 0x0101010101010101ull;
    } else if (esz == 1u) {
        u64 h = (u64)SNX_VH(*src, idx);
        lane64 = h * 0x0001000100010001ull;
    } else if (esz == 2u) {
        u64 s = (u64)SNX_VS(*src, idx);
        lane64 = s | (s << 32);
    } else {
        lane64 = SNX_VD(*src, idx);
    }
    SNX_VSET_D(*dst, 0, lane64);
    SNX_VSET_D(*dst, 1, q ? lane64 : 0ull);
    DISPATCH_NEXT();
}
L_VEC_DUP_GPR: {
    u32 esz = op->aux & 3u;
    u32 q = (op->aux >> 4) & 1u;
    u64 val = read_xzr(cpu, op->rn);
    V128* dst = &cpu->v[op->rd];
    u64 lane64;
    if (esz == 0u) {
        lane64 = (val & 0xFFull) * 0x0101010101010101ull;
    } else if (esz == 1u) {
        lane64 = (val & 0xFFFFull) * 0x0001000100010001ull;
    } else if (esz == 2u) {
        u64 s = val & 0xFFFFFFFFull;
        lane64 = s | (s << 32);
    } else {
        lane64 = val;
    }
    SNX_VSET_D(*dst, 0, lane64);
    SNX_VSET_D(*dst, 1, q ? lane64 : 0ull);
    DISPATCH_NEXT();
}

#if defined(__aarch64__)
#define EXEC_VEC_FP32_3REG(KIND_ID, NEON_OP4, NEON_OP2, HAS_ACC)                                                       \
    do {                                                                                                               \
        u32 q = op->aux & 1u;                                                                                          \
        u32 fpcr = cpu->fpcr;                                                                                          \
        if (__builtin_expect((fpcr & ~0x03000000u) == 0u, 1)) {                                                        \
            u32 lanes = q ? 4u : 2u;                                                                                   \
            if (__builtin_expect(fpcr == 0u, 1) ||                                                                     \
                vec_fz_inputs_ok(&cpu->v[op->rn], &cpu->v[op->rm], &cpu->v[op->rd], lanes, 0, 0u, (HAS_ACC))) {        \
                V128 res;                                                                                              \
                int ok = 1;                                                                                            \
                if (q) {                                                                                               \
                    float32x4_t vn4 = vld1q_f32((const float32_t*)cpu->v[op->rn].f);                                   \
                    float32x4_t vm4 = vld1q_f32((const float32_t*)cpu->v[op->rm].f);                                   \
                    float32x4_t vd4 = (HAS_ACC) ? vld1q_f32((const float32_t*)cpu->v[op->rd].f) : vn4;                 \
                    float32x4_t r4 = NEON_OP4(vd4, vn4, vm4);                                                          \
                    uint32x4_t exp_m = vdupq_n_u32(0x7F800000u);                                                       \
                    uint32x4_t ru4 = vreinterpretq_u32_f32(r4);                                                        \
                    vst1q_f32((float32_t*)res.f, r4);                                                                  \
                    if (__builtin_expect(fpcr == 0u, 1)) {                                                             \
                        ok = (vmaxvq_u32(vceqq_u32(vandq_u32(ru4, exp_m), exp_m)) == 0u);                              \
                    } else {                                                                                           \
                        ok = f32_out_fz_safe(SNX_VS(res, 0)) && f32_out_fz_safe(SNX_VS(res, 1)) &&                     \
                             f32_out_fz_safe(SNX_VS(res, 2)) && f32_out_fz_safe(SNX_VS(res, 3));                       \
                    }                                                                                                  \
                } else {                                                                                               \
                    float32x2_t vn2 = vld1_f32((const float32_t*)cpu->v[op->rn].f);                                    \
                    float32x2_t vm2 = vld1_f32((const float32_t*)cpu->v[op->rm].f);                                    \
                    float32x2_t vd2 = (HAS_ACC) ? vld1_f32((const float32_t*)cpu->v[op->rd].f) : vn2;                  \
                    float32x2_t r2 = NEON_OP2(vd2, vn2, vm2);                                                          \
                    res.d[0] = 0;                                                                                      \
                    res.d[1] = 0;                                                                                      \
                    vst1_f32((float32_t*)res.f, r2);                                                                   \
                    if (__builtin_expect(fpcr == 0u, 1)) {                                                             \
                        ok = ((SNX_VS(res, 0) & 0x7F800000u) != 0x7F800000u) &&                                        \
                             ((SNX_VS(res, 1) & 0x7F800000u) != 0x7F800000u);                                          \
                    } else {                                                                                           \
                        ok = f32_out_fz_safe(SNX_VS(res, 0)) && f32_out_fz_safe(SNX_VS(res, 1));                       \
                    }                                                                                                  \
                }                                                                                                      \
                if (__builtin_expect(ok, 1)) {                                                                         \
                    cpu->v[op->rd] = res;                                                                              \
                    DISPATCH_NEXT();                                                                                   \
                }                                                                                                      \
            }                                                                                                          \
        }                                                                                                              \
        snx_a64_interp_vec_fp32_slow(cpu, (u32)(KIND_ID) | (q << 4), op->rd, op->rn, op->rm);                          \
        DISPATCH_NEXT();                                                                                               \
    } while (0)

#define EXEC_VEC_FP32_IDX(KIND_ID, NEON_OP4, NEON_OP2, HAS_ACC)                                                        \
    do {                                                                                                               \
        u32 q = op->aux & 1u;                                                                                          \
        u32 idx = (op->aux >> 4) & 3u;                                                                                 \
        u32 fpcr = cpu->fpcr;                                                                                          \
        if (__builtin_expect((fpcr & ~0x03000000u) == 0u, 1)) {                                                        \
            u32 lanes = q ? 4u : 2u;                                                                                   \
            if (__builtin_expect(fpcr == 0u, 1) ||                                                                     \
                vec_fz_inputs_ok(&cpu->v[op->rn], &cpu->v[op->rm], &cpu->v[op->rd], lanes, 1, idx, (HAS_ACC))) {       \
                V128 res;                                                                                              \
                float32_t ef = bits_to_f32(SNX_VS(cpu->v[op->rm], idx));                                               \
                int ok = 1;                                                                                            \
                if (q) {                                                                                               \
                    float32x4_t vn4 = vld1q_f32((const float32_t*)cpu->v[op->rn].f);                                   \
                    float32x4_t vm4 = vdupq_n_f32(ef);                                                                 \
                    float32x4_t vd4 = (HAS_ACC) ? vld1q_f32((const float32_t*)cpu->v[op->rd].f) : vn4;                 \
                    float32x4_t r4 = NEON_OP4(vd4, vn4, vm4);                                                          \
                    uint32x4_t exp_m = vdupq_n_u32(0x7F800000u);                                                       \
                    uint32x4_t ru4 = vreinterpretq_u32_f32(r4);                                                        \
                    vst1q_f32((float32_t*)res.f, r4);                                                                  \
                    if (__builtin_expect(fpcr == 0u, 1)) {                                                             \
                        ok = (vmaxvq_u32(vceqq_u32(vandq_u32(ru4, exp_m), exp_m)) == 0u);                              \
                    } else {                                                                                           \
                        ok = f32_out_fz_safe(SNX_VS(res, 0)) && f32_out_fz_safe(SNX_VS(res, 1)) &&                     \
                             f32_out_fz_safe(SNX_VS(res, 2)) && f32_out_fz_safe(SNX_VS(res, 3));                       \
                    }                                                                                                  \
                } else {                                                                                               \
                    float32x2_t vn2 = vld1_f32((const float32_t*)cpu->v[op->rn].f);                                    \
                    float32x2_t vm2 = vdup_n_f32(ef);                                                                  \
                    float32x2_t vd2 = (HAS_ACC) ? vld1_f32((const float32_t*)cpu->v[op->rd].f) : vn2;                  \
                    float32x2_t r2 = NEON_OP2(vd2, vn2, vm2);                                                          \
                    res.d[0] = 0;                                                                                      \
                    res.d[1] = 0;                                                                                      \
                    vst1_f32((float32_t*)res.f, r2);                                                                   \
                    if (__builtin_expect(fpcr == 0u, 1)) {                                                             \
                        ok = ((SNX_VS(res, 0) & 0x7F800000u) != 0x7F800000u) &&                                        \
                             ((SNX_VS(res, 1) & 0x7F800000u) != 0x7F800000u);                                          \
                    } else {                                                                                           \
                        ok = f32_out_fz_safe(SNX_VS(res, 0)) && f32_out_fz_safe(SNX_VS(res, 1));                       \
                    }                                                                                                  \
                }                                                                                                      \
                if (__builtin_expect(ok, 1)) {                                                                         \
                    cpu->v[op->rd] = res;                                                                              \
                    DISPATCH_NEXT();                                                                                   \
                }                                                                                                      \
            }                                                                                                          \
        }                                                                                                              \
        snx_a64_interp_vec_fp32_slow(cpu, (u32)(KIND_ID) | (q << 4) | (idx << 8), op->rd, op->rn, op->rm);             \
        DISPATCH_NEXT();                                                                                               \
    } while (0)

#define NEON_ADD4(vd, vn, vm) ((void)(vd), vaddq_f32((vn), (vm)))
#define NEON_ADD2(vd, vn, vm) ((void)(vd), vadd_f32((vn), (vm)))
#define NEON_SUB4(vd, vn, vm) ((void)(vd), vsubq_f32((vn), (vm)))
#define NEON_SUB2(vd, vn, vm) ((void)(vd), vsub_f32((vn), (vm)))
#define NEON_MUL4(vd, vn, vm) ((void)(vd), vmulq_f32((vn), (vm)))
#define NEON_MUL2(vd, vn, vm) ((void)(vd), vmul_f32((vn), (vm)))

L_VEC_FADD_S:
    EXEC_VEC_FP32_3REG(0u, NEON_ADD4, NEON_ADD2, 0);
L_VEC_FSUB_S:
    EXEC_VEC_FP32_3REG(1u, NEON_SUB4, NEON_SUB2, 0);
L_VEC_FMUL_S:
    EXEC_VEC_FP32_3REG(2u, NEON_MUL4, NEON_MUL2, 0);
L_VEC_FMLA_S:
    EXEC_VEC_FP32_3REG(3u, vfmaq_f32, vfma_f32, 1);
L_VEC_FMLS_S:
    EXEC_VEC_FP32_3REG(4u, vfmsq_f32, vfms_f32, 1);
L_VEC_FMUL_SI:
    EXEC_VEC_FP32_IDX(5u, NEON_MUL4, NEON_MUL2, 0);
L_VEC_FMLA_SI:
    EXEC_VEC_FP32_IDX(6u, vfmaq_f32, vfma_f32, 1);
L_VEC_FMLS_SI:
    EXEC_VEC_FP32_IDX(7u, vfmsq_f32, vfms_f32, 1);

#undef NEON_ADD4
#undef NEON_ADD2
#undef NEON_SUB4
#undef NEON_SUB2
#undef NEON_MUL4
#undef NEON_MUL2
#undef EXEC_VEC_FP32_3REG
#undef EXEC_VEC_FP32_IDX

#else /* Portable bit-identical scalar C fallback for x86_64 host unit tests & non-AArch64 builds */

#define EXEC_VEC_FP32_SCALAR(KIND_ID, INDEXED, HAS_ACC, EXPR)                                                          \
    do {                                                                                                               \
        u32 q = op->aux & 1u;                                                                                          \
        u32 idx = (INDEXED) ? ((op->aux >> 4) & 3u) : 0u;                                                              \
        u32 fpcr = cpu->fpcr;                                                                                          \
        if (__builtin_expect((fpcr & ~0x03000000u) == 0u, 1)) {                                                        \
            u32 lanes = q ? 4u : 2u;                                                                                   \
            const V128* vn_p = &cpu->v[op->rn];                                                                        \
            const V128* vm_p = &cpu->v[op->rm];                                                                        \
            const V128* vd_p = &cpu->v[op->rd];                                                                        \
            if (__builtin_expect(fpcr == 0u, 1) ||                                                                     \
                vec_fz_inputs_ok(vn_p, vm_p, vd_p, lanes, (INDEXED), idx, (HAS_ACC))) {                                \
                V128 res;                                                                                              \
                u32 i;                                                                                                 \
                int ok = 1;                                                                                            \
                res.d[0] = 0;                                                                                          \
                res.d[1] = 0;                                                                                          \
                for (i = 0; i < lanes; ++i) {                                                                          \
                    u32 nb = SNX_VS(*vn_p, i);                                                                         \
                    u32 mb = (INDEXED) ? SNX_VS(*vm_p, idx) : SNX_VS(*vm_p, i);                                        \
                    u32 db = (HAS_ACC) ? SNX_VS(*vd_p, i) : 0u;                                                        \
                    u32 rb = (EXPR);                                                                                   \
                    (void)db;                                                                                          \
                    if (__builtin_expect(fpcr == 0u, 1)) {                                                             \
                        if ((rb & 0x7F800000u) == 0x7F800000u) {                                                       \
                            ok = 0;                                                                                    \
                            break;                                                                                     \
                        }                                                                                              \
                    } else if (!f32_out_fz_safe(rb)) {                                                                 \
                        ok = 0;                                                                                        \
                        break;                                                                                         \
                    }                                                                                                  \
                    SNX_VSET_S(res, i, rb);                                                                            \
                }                                                                                                      \
                if (__builtin_expect(ok, 1)) {                                                                         \
                    cpu->v[op->rd] = res;                                                                              \
                    DISPATCH_NEXT();                                                                                   \
                }                                                                                                      \
            }                                                                                                          \
        }                                                                                                              \
        snx_a64_interp_vec_fp32_slow(cpu, (u32)(KIND_ID) | (q << 4) | (idx << 8), op->rd, op->rn, op->rm);             \
        DISPATCH_NEXT();                                                                                               \
    } while (0)

L_VEC_FADD_S:
    EXEC_VEC_FP32_SCALAR(0u, 0, 0, f32_to_bits(bits_to_f32(nb) + bits_to_f32(mb)));
L_VEC_FSUB_S:
    EXEC_VEC_FP32_SCALAR(1u, 0, 0, f32_to_bits(bits_to_f32(nb) - bits_to_f32(mb)));
L_VEC_FMUL_S:
    EXEC_VEC_FP32_SCALAR(2u, 0, 0, f32_to_bits(bits_to_f32(nb) * bits_to_f32(mb)));
L_VEC_FMLA_S:
    EXEC_VEC_FP32_SCALAR(3u, 0, 1, fma_f32_exact(nb, mb, db));
L_VEC_FMLS_S:
    EXEC_VEC_FP32_SCALAR(4u, 0, 1, fma_f32_exact(nb ^ 0x80000000u, mb, db));
L_VEC_FMUL_SI:
    EXEC_VEC_FP32_SCALAR(5u, 1, 0, f32_to_bits(bits_to_f32(nb) * bits_to_f32(mb)));
L_VEC_FMLA_SI:
    EXEC_VEC_FP32_SCALAR(6u, 1, 1, fma_f32_exact(nb, mb, db));
L_VEC_FMLS_SI:
    EXEC_VEC_FP32_SCALAR(7u, 1, 1, fma_f32_exact(nb ^ 0x80000000u, mb, db));

#undef EXEC_VEC_FP32_SCALAR
#endif

L_SYS: {
    u64 next_pc = op->imm + 4;
    if (exec_sys_word(cpu, op->aux) < 0) {
        cpu->pc = op->imm;
        if (cpu->rt && cpu->rt->undef) cpu->rt->undef(cpu, op->imm, op->aux);
        return;
    }
    /* IC IVAU may have invalidated code cache; sync immediately if generation advanced */
    {
        u64 g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
        if (cache->gen != g && cache_sync(cache, g)) {
            pc = next_pc;
            goto L_ENTER_PC;
        }
    }
    DISPATCH_NEXT();
}

L_SAIL: {
    u64 next_pc = op->imm + 4;
    int rc = snx_a64_interp_sail_exec(cpu, op->aux, op->imm, SNX_A64_TARGET_SWITCH, &next_pc);
    if (__builtin_expect(rc <= 0, 0)) {
        cpu->pc = op->imm;
        if (cpu->rt && cpu->rt->undef) cpu->rt->undef(cpu, op->imm, op->aux);
        return;
    }
    DISPATCH_NEXT();
}

L_SAIL_TERM: {
    u64 next_pc = op->imm + 4;
    int rc = snx_a64_interp_sail_exec(cpu, op->aux, op->imm, SNX_A64_TARGET_SWITCH, &next_pc);
    if (__builtin_expect(rc <= 0, 0)) {
        u64 g;
        cpu->pc = op->imm;
        if (cpu->rt && cpu->rt->undef) cpu->rt->undef(cpu, op->imm, op->aux);
        /* rt_undef returns if self-modifying code replaced the word since pre-decoding */
        g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
        if (cache->gen != g && cache_sync(cache, g)) {
            pc = cpu->pc;
            goto L_ENTER_PC;
        }
        return;
    }
    /* Clear orig_entry_pc on any PAC-authenticated BLR* executed via Sail terminator */
    if ((op->aux & 0xFE1F0000u) == 0xD61F0000u && ((op->aux >> 21) & 3u) == 1u) {
        orig_entry_pc = 0ull;
    }
    pc = next_pc;
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    goto L_ENTER_PC;
}

/* ---- Block terminators with direct block chaining ---- */

L_FALLTHROUGH:
    pc = op->imm;
    if (blk->next_fall) {
        blk = blk->next_fall;
        goto L_CHAIN_TARGET;
    }
    if (!SHOULD_STOP_PC(pc) && !lookup_disp_hook(cpu, pc)) {
        u32 r0 = cache->resets;
        InterpBlock* nb = lookup_or_decode(cache, cpu, pc);
        if (cache->resets == r0 && cache->gen == atomic_load_explicit(&g_inval_gen, memory_order_relaxed))
            blk->next_fall = nb;
        blk = nb;
        goto L_CHAIN_TARGET;
    }
    goto L_ENTER_PC;

L_B:
    pc = op->imm;
    if (pc <= blk->end_pc) poll_budget = 1; /* backward branch: force poll check */
    if (blk->next_taken) {
        blk = blk->next_taken;
        goto L_CHAIN_TARGET;
    }
    if (!SHOULD_STOP_PC(pc) && !lookup_disp_hook(cpu, pc)) {
        u32 r0 = cache->resets;
        InterpBlock* nb = lookup_or_decode(cache, cpu, pc);
        if (cache->resets == r0 && cache->gen == atomic_load_explicit(&g_inval_gen, memory_order_relaxed))
            blk->next_taken = nb;
        blk = nb;
        goto L_CHAIN_TARGET;
    }
    goto L_ENTER_PC;

L_BL:
    orig_entry_pc = 0ull;
    cpu->x[30] = blk->end_pc;
    pc = op->imm;
    if (blk->next_taken) {
        blk = blk->next_taken;
        goto L_CHAIN_TARGET;
    }
    if (!SHOULD_STOP_PC(pc) && !lookup_disp_hook(cpu, pc)) {
        u32 r0 = cache->resets;
        InterpBlock* nb = lookup_or_decode(cache, cpu, pc);
        if (cache->resets == r0 && cache->gen == atomic_load_explicit(&g_inval_gen, memory_order_relaxed))
            blk->next_taken = nb;
        blk = nb;
        goto L_CHAIN_TARGET;
    }
    goto L_ENTER_PC;

#define FINISH_COND_BRANCH(cond_expr)                                                                                  \
    do {                                                                                                               \
        if (cond_expr) {                                                                                               \
            pc = op->imm;                                                                                              \
            if (pc <= blk->end_pc) poll_budget = 1;                                                                    \
            if (blk->next_taken) {                                                                                     \
                blk = blk->next_taken;                                                                                 \
                goto L_CHAIN_TARGET;                                                                                   \
            }                                                                                                          \
            if (!SHOULD_STOP_PC(pc) && !lookup_disp_hook(cpu, pc)) {                                                   \
                u32 r0 = cache->resets;                                                                                \
                InterpBlock* nb = lookup_or_decode(cache, cpu, pc);                                                    \
                if (cache->resets == r0 && cache->gen == atomic_load_explicit(&g_inval_gen, memory_order_relaxed))     \
                    blk->next_taken = nb;                                                                              \
                blk = nb;                                                                                              \
                goto L_CHAIN_TARGET;                                                                                   \
            }                                                                                                          \
            goto L_ENTER_PC;                                                                                           \
        } else {                                                                                                       \
            pc = blk->end_pc;                                                                                          \
            if (blk->next_fall) {                                                                                      \
                blk = blk->next_fall;                                                                                  \
                goto L_CHAIN_TARGET;                                                                                   \
            }                                                                                                          \
            if (!SHOULD_STOP_PC(pc) && !lookup_disp_hook(cpu, pc)) {                                                   \
                u32 r0 = cache->resets;                                                                                \
                InterpBlock* nb = lookup_or_decode(cache, cpu, pc);                                                    \
                if (cache->resets == r0 && cache->gen == atomic_load_explicit(&g_inval_gen, memory_order_relaxed))     \
                    blk->next_fall = nb;                                                                               \
                blk = nb;                                                                                              \
                goto L_CHAIN_TARGET;                                                                                   \
            }                                                                                                          \
            goto L_ENTER_PC;                                                                                           \
        }                                                                                                              \
    } while (0)

L_B_COND:
    FINISH_COND_BRANCH(cond_holds(cpu, op->rm));

L_CBZ_32:
    FINISH_COND_BRANCH((u32)read_xzr(cpu, op->rd) == 0u);

L_CBZ_64:
    FINISH_COND_BRANCH(read_xzr(cpu, op->rd) == 0ull);

L_CBNZ_32:
    FINISH_COND_BRANCH((u32)read_xzr(cpu, op->rd) != 0u);

L_CBNZ_64:
    FINISH_COND_BRANCH(read_xzr(cpu, op->rd) != 0ull);

L_TBZ:
    FINISH_COND_BRANCH(((read_xzr(cpu, op->rd) >> op->aux) & 1ull) == 0ull);

L_TBNZ:
    FINISH_COND_BRANCH(((read_xzr(cpu, op->rd) >> op->aux) & 1ull) != 0ull);

#undef FINISH_COND_BRANCH

L_BR:
    pc = read_xzr(cpu, op->rn);
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    goto L_ENTER_PC;

L_BLR: {
    u64 target = read_xzr(cpu, op->rn);
    orig_entry_pc = 0ull;
    cpu->x[30] = blk->end_pc;
    pc = target;
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    goto L_ENTER_PC;
}

L_RET:
    pc = read_xzr(cpu, op->rn);
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    goto L_ENTER_PC;

L_SVC:
    cpu->pc = blk->end_pc;
    if (cpu->rt && cpu->rt->svc) cpu->rt->svc(cpu, op->aux);
    pc = cpu->pc;
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    {
        u64 g = atomic_load_explicit(&g_inval_gen, memory_order_acquire);
        if (cache->gen != g) (void)cache_sync(cache, g);
    }
    goto L_ENTER_PC;

L_BRK:
    cpu->pc = op->imm;
    if (cpu->rt && cpu->rt->brk) cpu->rt->brk(cpu, op->imm, op->aux);
    pc = cpu->pc;
    if (SHOULD_STOP_PC(pc)) {
        cpu->pc = pc;
        return;
    }
    goto L_ENTER_PC;

L_UNDEF:
    cpu->pc = op->imm;
    if (cpu->rt && cpu->rt->undef) cpu->rt->undef(cpu, op->imm, op->aux);
    return;

#undef DISPATCH_NEXT
#undef IS_EXEMPT_ORIG_PC
#undef SHOULD_STOP_PC
}

void snx_a64_interp_run(CPU* cpu, u64 pc) { interp_run_loop(cpu, pc, 0); }

void snx_a64_interp_run_orig(CPU* cpu, u64 pc) { interp_run_loop(cpu, pc, 1); }
