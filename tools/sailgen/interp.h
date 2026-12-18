/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* sailgen's pure-C evaluating back end for CPU ISAs (copied after bits.h and before interp_a64.h).
   No machine code or PROT_EXEC memory is emitted: every dynamic Sail value is evaluated directly in C.
   - SgB: 3-state bool (0 = unconditional / no origin, 1 = false, 2 = true) so gen.c's `if (!t)` and `path ? ... : 0`
     keep their exact semantics.
   - SgD: arbitrary bitvector up to 512 bits (8 x 64-bit words, covering 4-register TBL/TBX lookups), normalized so
     all bits >= w are always 0.
   - SgI: exact 192-bit two's-complement integer (3 x 64-bit words) so 64x64 unsigned products (UMULH) and
     doubling/rounding vector products (SQDMULH/SQRDMULH) never overflow, plus a 64-bit `SgD v` view for gen.c's
     `(amount).v` dynamic shift emitter. */

#ifndef SNX_SAILGEN_INTERP_H
#define SNX_SAILGEN_INTERP_H

#include <limits.h>

typedef struct SgCtx SgCtx;

/* ---- 3-state dynamic bool: 0 = unconditional/none, 1 = false, 2 = true ---- */
typedef int SgB;

static inline int sgi_bval(SgB b) { return b != 1; }
static inline SgB sg_bool(SgCtx* g, int v) {
    (void)g;
    return v ? 2 : 1;
}
static inline SgB sg_b_not(SgCtx* g, SgB a) {
    (void)g;
    return sgi_bval(a) ? 1 : 2;
}
static inline SgB sg_b_and(SgCtx* g, SgB a, SgB b) {
    (void)g;
    return (sgi_bval(a) && sgi_bval(b)) ? 2 : 1;
}
static inline SgB sg_b_or(SgCtx* g, SgB a, SgB b) {
    (void)g;
    return (sgi_bval(a) || sgi_bval(b)) ? 2 : 1;
}
static inline SgB sg_b_eq(SgCtx* g, int ne, SgB a, SgB b) {
    int eq = (sgi_bval(a) == sgi_bval(b));
    (void)g;
    return (ne ? !eq : eq) ? 2 : 1;
}
static inline SgB sg_b_select(SgCtx* g, SgB c, SgB a, SgB b) {
    (void)g;
    return sgi_bval(c) ? a : b;
}

/* ---- dynamic bitvector up to 512 bits ---- */
#define SGI_MAXDW 8

typedef struct {
    SnxU64 d[SGI_MAXDW];
    unsigned w;
} SgD;

static inline unsigned sgi_ndw(unsigned w) { return (w + 63u) >> 6; }

static inline void sgi_norm(SgD* x) {
    unsigned n = sgi_ndw(x->w), rem = x->w & 63u, k;
    if (x->w == 0) {
        for (k = 0; k < SGI_MAXDW; ++k) x->d[k] = 0;
        return;
    }
    if (rem) x->d[n - 1] &= (1ull << rem) - 1ull;
    for (k = n; k < SGI_MAXDW; ++k) x->d[k] = 0;
}

static inline SgD sgi_d_u64(unsigned w, SnxU64 v) {
    SgD r;
    unsigned k;
    r.w = w;
    r.d[0] = v;
    for (k = 1; k < SGI_MAXDW; ++k) r.d[k] = 0;
    sgi_norm(&r);
    return r;
}

static inline SgD sgi_d_u128(unsigned w, SnxU64 lo, SnxU64 hi) {
    SgD r;
    unsigned k;
    r.w = w;
    r.d[0] = lo;
    r.d[1] = hi;
    for (k = 2; k < SGI_MAXDW; ++k) r.d[k] = 0;
    sgi_norm(&r);
    return r;
}

static inline int sgi_d_bit(const SgD* x, unsigned pos) {
    if (pos >= x->w) return 0;
    return (int)((x->d[pos >> 6] >> (pos & 63u)) & 1ull);
}

static inline SgD sg_d_empty(unsigned w) {
    SgD r;
    unsigned k;
    if (w > 64u * SGI_MAXDW) sg_fail("a bitvector over 512 bits", w, 64 * SGI_MAXDW);
    r.w = w;
    for (k = 0; k < SGI_MAXDW; ++k) r.d[k] = 0;
    return r;
}

static inline SgD sg_d_fill(long long w, int one) {
    SgD r;
    unsigned k;
    SnxU64 fill = one ? ~0ull : 0ull;
    if (w < 0 || w > 64 * SGI_MAXDW) sg_fail("a filled bitvector out of range", w, 64 * SGI_MAXDW);
    r.w = (unsigned)w;
    for (k = 0; k < SGI_MAXDW; ++k) r.d[k] = fill;
    sgi_norm(&r);
    return r;
}

static inline SgD sg_d_from_s(SgS s) { return sgi_d_u128(s.w, s.v, s.vh); }

static inline SgD sg_d_of_int(long long v, long long hi, long long lo) {
    long long w = hi - lo + 1;
    SnxU64 u;
    if (w < 0 || w > 64) sg_fail("sg_d_of_int width out of range", w, lo);
    if (lo < 0)
        u = (SnxU64)v << (-lo);
    else if (lo >= 64)
        u = v < 0 ? ~0ull : 0ull;
    else
        u = (SnxU64)(v >> lo);
    return sgi_d_u64((unsigned)w, u);
}

static inline SgD sg_d_slice(SgCtx* g, SgD a, long long hi, long long lo) {
    unsigned w, ndw, k, shift, word;
    SgD r;
    (void)g;
    if (lo < 0 || hi < lo || hi >= (long long)a.w) sg_fail("a dynamic slice out of its value", hi, lo);
    w = (unsigned)(hi - lo + 1);
    if (lo == 0 && w == a.w) return a;
    r = sg_d_empty(w);
    word = (unsigned)lo >> 6;
    shift = (unsigned)lo & 63u;
    ndw = sgi_ndw(w);
    for (k = 0; k < ndw; ++k) {
        SnxU64 v = (word + k < SGI_MAXDW) ? (a.d[word + k] >> shift) : 0ull;
        if (shift && word + k + 1 < SGI_MAXDW) v |= a.d[word + k + 1] << (64u - shift);
        r.d[k] = v;
    }
    sgi_norm(&r);
    return r;
}

static inline void sg_d_set_slice(SgCtx* g, SgD* a, long long hi, long long lo, SgD v) {
    unsigned w, word, shift, ndw, k;
    (void)g;
    if (lo < 0 || hi < lo || hi >= (long long)a->w) sg_fail("a dynamic slice write out of range", hi, lo);
    w = (unsigned)(hi - lo + 1);
    if (v.w != w) sg_fail("a dynamic slice write of mismatched width", v.w, w);
    sgi_norm(&v);
    word = (unsigned)lo >> 6;
    shift = (unsigned)lo & 63u;
    ndw = sgi_ndw(w);
    for (k = 0; k < ndw; ++k) {
        unsigned rem = w - 64u * k;
        SnxU64 mask = rem >= 64u ? ~0ull : ((1ull << rem) - 1ull);
        SnxU64 val = v.d[k] & mask;
        if (word + k < SGI_MAXDW) {
            SnxU64 m0 = mask << shift;
            a->d[word + k] = (a->d[word + k] & ~m0) | (val << shift);
        }
        if (shift && word + k + 1 < SGI_MAXDW) {
            SnxU64 m1 = mask >> (64u - shift);
            a->d[word + k + 1] = (a->d[word + k + 1] & ~m1) | (val >> (64u - shift));
        }
    }
    sgi_norm(a);
}

static inline SgD sg_d_concat(SgCtx* g, SgD h, SgD l) {
    SgD r;
    unsigned w = h.w + l.w;
    (void)g;
    if (w > 64u * SGI_MAXDW) sg_fail("a dynamic concatenation over 512 bits", h.w, l.w);
    r = sg_d_empty(w);
    if (l.w) sg_d_set_slice(g, &r, (long long)l.w - 1, 0, l);
    if (h.w) sg_d_set_slice(g, &r, (long long)w - 1, (long long)l.w, h);
    return r;
}

static inline SgD sg_d_zext(SgCtx* g, SgD a, long long w) {
    SgD r = a;
    (void)g;
    if (w < (long long)a.w || w > 64 * SGI_MAXDW) sg_fail("a dynamic zero extension out of range", a.w, w);
    r.w = (unsigned)w;
    sgi_norm(&r);
    return r;
}

static inline SgD sg_d_sext(SgCtx* g, SgD a, long long w) {
    SgD r = a;
    (void)g;
    if (w < (long long)a.w || w > 64 * SGI_MAXDW) sg_fail("a dynamic sign extension out of range", a.w, w);
    if (w == (long long)a.w) return a;
    r.w = (unsigned)w;
    if (a.w && sgi_d_bit(&a, a.w - 1)) {
        unsigned start = a.w >> 6, bit = a.w & 63u, k;
        if (bit) r.d[start] |= (~0ull << bit);
        for (k = start + (bit ? 1u : 0u); k < SGI_MAXDW; ++k) r.d[k] = ~0ull;
    }
    sgi_norm(&r);
    return r;
}

static inline SgD sg_d_replicate(SgCtx* g, SgD a, long long n) {
    SgD r;
    long long i;
    if (n < 0 || (long long)a.w * n > 64 * SGI_MAXDW) sg_fail("a dynamic replicate out of range", a.w, n);
    r = sg_d_empty((unsigned)((long long)a.w * n));
    if (a.w == 0 || n == 0) return r;
    for (i = 0; i < n; ++i)
        sg_d_set_slice(g, &r, (i + 1) * (long long)a.w - 1, i * (long long)a.w, a);
    return r;
}

static inline SgD sg_d_not(SgCtx* g, SgD a) {
    unsigned k, n = sgi_ndw(a.w);
    (void)g;
    for (k = 0; k < n; ++k) a.d[k] = ~a.d[k];
    sgi_norm(&a);
    return a;
}

static inline SgD sg_d_and(SgCtx* g, SgD a, SgD b) {
    unsigned k, n = sgi_ndw(a.w);
    (void)g;
    for (k = 0; k < n; ++k) a.d[k] &= b.d[k];
    sgi_norm(&a);
    return a;
}

static inline SgD sg_d_or(SgCtx* g, SgD a, SgD b) {
    unsigned k, n = sgi_ndw(a.w);
    (void)g;
    for (k = 0; k < n; ++k) a.d[k] |= b.d[k];
    sgi_norm(&a);
    return a;
}

static inline SgD sg_d_xor(SgCtx* g, SgD a, SgD b) {
    unsigned k, n = sgi_ndw(a.w);
    (void)g;
    for (k = 0; k < n; ++k) a.d[k] ^= b.d[k];
    sgi_norm(&a);
    return a;
}

static inline SgD sg_d_add(SgCtx* g, SgD a, SgD b) {
    unsigned k, n = sgi_ndw(a.w);
    SnxU64 carry = 0;
    (void)g;
    for (k = 0; k < n; ++k) {
        unsigned __int128 s = (unsigned __int128)a.d[k] + b.d[k] + carry;
        a.d[k] = (SnxU64)s;
        carry = (SnxU64)(s >> 64);
    }
    sgi_norm(&a);
    return a;
}

static inline SgD sg_d_sub(SgCtx* g, SgD a, SgD b) {
    unsigned k, n = sgi_ndw(a.w);
    SnxU64 borrow = 0;
    (void)g;
    for (k = 0; k < n; ++k) {
        unsigned __int128 sub = (unsigned __int128)b.d[k] + borrow;
        borrow = (a.d[k] < sub) ? 1ull : 0ull;
        a.d[k] = (SnxU64)((unsigned __int128)a.d[k] - sub);
    }
    sgi_norm(&a);
    return a;
}

static inline SgD sg_d_add_int(SgCtx* g, SgD a, long long n) {
    SgD k = sg_d_of_int(n, (long long)a.w - 1, 0);
    return sg_d_add(g, a, k);
}

static inline SgD sg_d_lsl(SgCtx* g, SgD a, long long n) {
    SgD r;
    unsigned k, ndw, wshift, bshift;
    (void)g;
    if (n <= 0) return a;
    if ((unsigned long long)n >= a.w) return sg_d_empty(a.w);
    r = sg_d_empty(a.w);
    ndw = sgi_ndw(a.w);
    wshift = (unsigned)n >> 6;
    bshift = (unsigned)n & 63u;
    for (k = wshift; k < ndw; ++k) {
        SnxU64 v = a.d[k - wshift] << bshift;
        if (bshift && k > wshift) v |= a.d[k - wshift - 1] >> (64u - bshift);
        r.d[k] = v;
    }
    sgi_norm(&r);
    return r;
}

static inline SgD sg_d_lsr(SgCtx* g, SgD a, long long n) {
    SgD r;
    unsigned k, ndw, wshift, bshift;
    (void)g;
    if (n <= 0) return a;
    if ((unsigned long long)n >= a.w) return sg_d_empty(a.w);
    r = sg_d_empty(a.w);
    ndw = sgi_ndw(a.w);
    wshift = (unsigned)n >> 6;
    bshift = (unsigned)n & 63u;
    for (k = 0; k + wshift < ndw; ++k) {
        SnxU64 v = a.d[k + wshift] >> bshift;
        if (bshift && k + wshift + 1 < ndw) v |= a.d[k + wshift + 1] << (64u - bshift);
        r.d[k] = v;
    }
    sgi_norm(&r);
    return r;
}

static inline SgD sg_d_asr(SgCtx* g, SgD a, long long n) {
    int neg;
    SgD r;
    if (n <= 0 || a.w == 0) return a;
    neg = sgi_d_bit(&a, a.w - 1);
    if ((unsigned long long)n >= a.w) return sg_d_fill(a.w, neg);
    r = sg_d_lsr(g, a, n);
    if (neg) {
        unsigned fill_from = a.w - (unsigned)n;
        unsigned start = fill_from >> 6, bit = fill_from & 63u, k;
        if (bit) r.d[start] |= (~0ull << bit);
        for (k = start + (bit ? 1u : 0u); k < SGI_MAXDW; ++k) r.d[k] = ~0ull;
        sgi_norm(&r);
    }
    return r;
}

static inline SgD sg_d_ror(SgCtx* g, SgD a, long long n) {
    long long m;
    if (a.w == 0) return a;
    m = sg_mod(n, (long long)a.w);
    if (m == 0) return a;
    return sg_d_or(g, sg_d_lsr(g, a, m), sg_d_lsl(g, a, (long long)a.w - m));
}

static inline SgD sg_d_shift_dyn(SgCtx* g, SgD a, SgD amount, int kind) {
    long long n;
    if (a.w != 32 && a.w != 64) sg_fail("a dynamic shift of a value not of 32 or 64 bits", a.w, kind);
    n = (long long)(amount.d[0] & (a.w - 1u));
    switch (kind) {
    case 0: return sg_d_lsl(g, a, n);
    case 1: return sg_d_lsr(g, a, n);
    case 2: return sg_d_asr(g, a, n);
    case 3: return sg_d_ror(g, a, n);
    default: sg_fail("unknown dynamic shift kind", kind, a.w);
    }
}

static inline SgB sg_d_eq(SgCtx* g, SgD a, SgD b) {
    unsigned k, n = sgi_ndw(a.w);
    (void)g;
    if (a.w != b.w) return 1;
    for (k = 0; k < n; ++k)
        if (a.d[k] != b.d[k]) return 1;
    return 2;
}

static inline SgB sg_d_is_zero(SgCtx* g, SgD a) {
    unsigned k, n = sgi_ndw(a.w);
    (void)g;
    for (k = 0; k < n; ++k)
        if (a.d[k] != 0) return 1;
    return 2;
}

static inline SgD sg_d_is_zero_bit(SgCtx* g, SgD x) { return sgi_d_u64(1, sgi_bval(sg_d_is_zero(g, x)) ? 1ull : 0ull); }

static inline SgD sg_d_logic_flags(SgCtx* g, SgD r) {
    SnxU64 n = (r.w && sgi_d_bit(&r, r.w - 1)) ? 1ull : 0ull;
    SnxU64 z = sgi_bval(sg_d_is_zero(g, r)) ? 1ull : 0ull;
    return sgi_d_u64(4, (n << 3) | (z << 2));
}

static inline SgD sg_d_select(SgCtx* g, SgB c, SgD a, SgD b) {
    (void)g;
    return sgi_bval(c) ? a : b;
}

static inline SgD sg_d_bitreverse(SgCtx* g, SgD a) {
    SgD r = sg_d_empty(a.w);
    unsigned i;
    (void)g;
    for (i = 0; i < a.w; ++i) {
        if (sgi_d_bit(&a, i)) {
            unsigned dst = a.w - 1u - i;
            r.d[dst >> 6] |= 1ull << (dst & 63u);
        }
    }
    return r;
}

static inline SgD sg_d_reduce_add(SgCtx* g, SgD x, unsigned size) {
    SgD sum;
    unsigned k;
    if (!size || size > 64 || x.w % size) sg_fail("a reduce add of mismatched element size", x.w, size);
    sum = sg_d_slice(g, x, (long long)size - 1, 0);
    for (k = size; k < x.w; k += size)
        sum = sg_d_add(g, sum, sg_d_slice(g, x, (long long)(k + size - 1), (long long)k));
    return sum;
}

static inline void sg_add_with_carry(SgCtx* g, SgD a, SgD b, SgD cin, SgD* result, SgD* nzcv) {
    unsigned w = a.w;
    unsigned __int128 ua, ub, usum, mask, sign_bit;
    __int128 sa, sb, ssum;
    SnxU64 res, n, z, c, v;
    (void)g;
    if (w == 0 || w > 64) sg_fail("AddWithCarry of unsupported width", w, 64);
    mask = (w == 64) ? ~((unsigned __int128)0) >> 64 : (((unsigned __int128)1 << w) - 1);
    sign_bit = (unsigned __int128)1 << (w - 1);
    ua = a.d[0] & (SnxU64)mask;
    ub = b.d[0] & (SnxU64)mask;
    usum = ua + ub + (cin.d[0] & 1ull);
    sa = (ua & sign_bit) ? (__int128)(ua | ~mask) : (__int128)ua;
    sb = (ub & sign_bit) ? (__int128)(ub | ~mask) : (__int128)ub;
    ssum = sa + sb + (__int128)(cin.d[0] & 1ull);
    res = (SnxU64)(usum & mask);
    n = (res >> (w - 1)) & 1ull;
    z = (res == 0) ? 1ull : 0ull;
    c = ((unsigned __int128)res != usum) ? 1ull : 0ull;
    {
        __int128 sres = (res & (SnxU64)sign_bit) ? (__int128)((unsigned __int128)res | ~mask) : (__int128)res;
        v = (sres != ssum) ? 1ull : 0ull;
    }
    *result = sgi_d_u64(w, res);
    *nzcv = sgi_d_u64(4, (n << 3) | (z << 2) | (c << 1) | v);
}

static inline void sg_d_shift_c(SgCtx* g, SgD x, long long n, int kind, SgD* result, SgD* carry) {
    long long w = (long long)x.w;
    if (n <= 0 || !w || w > 64) sg_fail("a shift with carry out of range", n, kind);
    switch (kind) {
    case 0:
        *result = n >= w ? sg_d_empty((unsigned)w) : sg_d_lsl(g, x, n);
        *carry = n <= w ? sg_d_slice(g, x, w - n, w - n) : sg_d_empty(1);
        return;
    case 1:
        *result = n >= w ? sg_d_empty((unsigned)w) : sg_d_lsr(g, x, n);
        *carry = n <= w ? sg_d_slice(g, x, n - 1, n - 1) : sg_d_empty(1);
        return;
    case 2:
        *result = sg_d_asr(g, x, n);
        *carry = n < w ? sg_d_slice(g, x, n - 1, n - 1) : sg_d_slice(g, x, w - 1, w - 1);
        return;
    case 3:
        *result = sg_d_ror(g, x, n);
        *carry = sg_d_slice(g, *result, w - 1, w - 1);
        return;
    default: sg_fail("unknown shift_c kind", kind, w);
    }
}

/* ---- exact 192-bit signed dynamic integer SgI ---- */
typedef struct {
    SnxU64 w[3]; /* 192-bit two's complement, little-endian word order */
    SgD v;       /* low 64 bits as SgD(64), read by gen.c's (amount).v */
} SgI;

static inline SgI sgi_make3(SnxU64 w0, SnxU64 w1, SnxU64 w2) {
    SgI r;
    r.w[0] = w0;
    r.w[1] = w1;
    r.w[2] = w2;
    r.v = sgi_d_u64(64, w0);
    return r;
}

static inline int sgi_is_neg(const SgI* a) { return (a->w[2] >> 63) != 0; }

static inline SgI sg_i_const(SgCtx* g, long long v) {
    SnxU64 ext = v < 0 ? ~0ull : 0ull;
    (void)g;
    return sgi_make3((SnxU64)v, ext, ext);
}

static inline SgI sg_i_uint(SgCtx* g, SgD x) {
    (void)g;
    if (x.w > 128) sg_fail("UInt of over 128 bits", x.w, 128);
    return sgi_make3(x.d[0], x.w > 64 ? x.d[1] : 0ull, 0ull);
}

static inline SgI sg_i_sint(SgCtx* g, SgD x) {
    SgD e;
    SnxU64 ext;
    if (x.w == 0) return sgi_make3(0, 0, 0);
    if (x.w > 128) sg_fail("SInt of over 128 bits", x.w, 128);
    e = sg_d_sext(g, x, 128);
    ext = (e.d[1] >> 63) ? ~0ull : 0ull;
    return sgi_make3(e.d[0], e.d[1], ext);
}

static inline SgD sg_i_slice(SgCtx* g, SgI i, long long hi, long long lo) {
    SgD tmp;
    (void)g;
    if (lo < 0 || hi < lo || hi >= 192) sg_fail("sg_i_slice out of 192 bits", hi, lo);
    tmp = sg_d_empty(192);
    tmp.d[0] = i.w[0];
    tmp.d[1] = i.w[1];
    tmp.d[2] = i.w[2];
    return sg_d_slice(g, tmp, hi, lo);
}

static inline SgI sg_i_add(SgCtx* g, SgI a, SgI b) {
    unsigned __int128 s0 = (unsigned __int128)a.w[0] + b.w[0];
    unsigned __int128 s1 = (unsigned __int128)a.w[1] + b.w[1] + (SnxU64)(s0 >> 64);
    SnxU64 s2 = a.w[2] + b.w[2] + (SnxU64)(s1 >> 64);
    (void)g;
    return sgi_make3((SnxU64)s0, (SnxU64)s1, s2);
}

static inline SgI sg_i_sub(SgCtx* g, SgI a, SgI b) {
    SnxU64 b0 = (a.w[0] < b.w[0]) ? 1ull : 0ull;
    SnxU64 r0 = a.w[0] - b.w[0];
    unsigned __int128 sub1 = (unsigned __int128)b.w[1] + b0;
    SnxU64 b1 = (a.w[1] < sub1) ? 1ull : 0ull;
    SnxU64 r1 = (SnxU64)((unsigned __int128)a.w[1] - sub1);
    SnxU64 r2 = a.w[2] - b.w[2] - b1;
    (void)g;
    return sgi_make3(r0, r1, r2);
}

static inline SgI sg_i_neg(SgCtx* g, SgI a) {
    SgI z = sgi_make3(0, 0, 0);
    return sg_i_sub(g, z, a);
}

static inline SgI sg_i_abs(SgCtx* g, SgI a) { return sgi_is_neg(&a) ? sg_i_neg(g, a) : a; }

static inline SgI sg_i_mul(SgCtx* g, SgI a, SgI b) {
    /* 192-bit modulo 2^192 product equals signed 192-bit product whenever result fits in 192 bits */
    unsigned __int128 p00 = (unsigned __int128)a.w[0] * b.w[0];
    unsigned __int128 p01 = (unsigned __int128)a.w[0] * b.w[1];
    unsigned __int128 p10 = (unsigned __int128)a.w[1] * b.w[0];
    unsigned __int128 mid = (p00 >> 64) + (SnxU64)p01 + (SnxU64)p10;
    SnxU64 r0 = (SnxU64)p00;
    SnxU64 r1 = (SnxU64)mid;
    SnxU64 r2 = (SnxU64)(mid >> 64) + (SnxU64)(p01 >> 64) + (SnxU64)(p10 >> 64) +
                a.w[0] * b.w[2] + a.w[1] * b.w[1] + a.w[2] * b.w[0];
    (void)g;
    return sgi_make3(r0, r1, r2);
}

static inline int sgi_cmp192(const SgI* a, const SgI* b) {
    int na = sgi_is_neg(a), nb = sgi_is_neg(b);
    if (na != nb) return na ? -1 : 1;
    if (a->w[2] != b->w[2]) return a->w[2] < b->w[2] ? -1 : 1;
    if (a->w[1] != b->w[1]) return a->w[1] < b->w[1] ? -1 : 1;
    if (a->w[0] != b->w[0]) return a->w[0] < b->w[0] ? -1 : 1;
    return 0;
}

static inline SgB sg_i_cmp(SgCtx* g, int op, SgI a, SgI b) {
    int c = sgi_cmp192(&a, &b), r = 0;
    (void)g;
    switch (op) {
    case 0: r = (c == 0); break;
    case 1: r = (c != 0); break;
    case 2: r = (c < 0); break;
    case 3: r = (c <= 0); break;
    case 4: r = (c > 0); break;
    case 5: r = (c >= 0); break;
    default: sg_fail("unknown sg_i_cmp op", op, 0);
    }
    return r ? 2 : 1;
}

static inline SgI sg_i_minmax(SgCtx* g, SgI a, SgI b, int minimum) {
    int c = sgi_cmp192(&a, &b);
    (void)g;
    return (minimum ? (c <= 0) : (c >= 0)) ? a : b;
}

static inline SgI sg_i_select(SgCtx* g, SgB c, SgI a, SgI b) {
    (void)g;
    return sgi_bval(c) ? a : b;
}

static inline SgI sg_i_mod(SgCtx* g, SgI a, long long m) {
    (void)g;
    if (m <= 0 || (m & (m - 1))) sg_fail("sg_i_mod by non-power-of-two", m, 0);
    return sgi_make3(a.w[0] & (SnxU64)(m - 1), 0, 0);
}

static inline SgI sg_i_shl(SgCtx* g, SgI a, long long k);
static inline SgI sg_i_shr(SgCtx* g, SgI a, long long k);

static inline SgI sg_i_shl(SgCtx* g, SgI a, long long k) {
    if (k == 0) return a;
    if (k < 0) return sg_i_shr(g, a, -k);
    if (k >= 192) return sgi_make3(0, 0, 0);
    if (k >= 128) return sgi_make3(0, 0, a.w[0] << (k - 128));
    if (k >= 64) {
        unsigned s = (unsigned)(k - 64);
        SnxU64 w2 = s ? ((a.w[1] << s) | (a.w[0] >> (64u - s))) : a.w[1];
        return sgi_make3(0, a.w[0] << s, w2);
    } else {
        unsigned s = (unsigned)k;
        return sgi_make3(a.w[0] << s, (a.w[1] << s) | (a.w[0] >> (64u - s)), (a.w[2] << s) | (a.w[1] >> (64u - s)));
    }
}

static inline SgI sg_i_shr(SgCtx* g, SgI a, long long k) {
    SnxU64 ext = sgi_is_neg(&a) ? ~0ull : 0ull;
    if (k == 0) return a;
    if (k < 0) return sg_i_shl(g, a, -k);
    if (k >= 192) return sgi_make3(ext, ext, ext);
    if (k >= 128) {
        unsigned s = (unsigned)(k - 128);
        SnxU64 w0 = s ? ((a.w[2] >> s) | (ext << (64u - s))) : a.w[2];
        return sgi_make3(w0, ext, ext);
    }
    if (k >= 64) {
        unsigned s = (unsigned)(k - 64);
        SnxU64 w0 = s ? ((a.w[1] >> s) | (a.w[2] << (64u - s))) : a.w[1];
        SnxU64 w1 = s ? ((a.w[2] >> s) | (ext << (64u - s))) : a.w[2];
        return sgi_make3(w0, w1, ext);
    } else {
        unsigned s = (unsigned)k;
        return sgi_make3((a.w[0] >> s) | (a.w[1] << (64u - s)), (a.w[1] >> s) | (a.w[2] << (64u - s)),
                         (a.w[2] >> s) | (ext << (64u - s)));
    }
}

static inline long long sgi_clamp_shift(const SgI* k) {
    if (sgi_is_neg(k)) {
        if (k->w[2] != ~0ull || k->w[1] != ~0ull || (long long)k->w[0] < -256) return -256;
        return (long long)k->w[0];
    }
    if (k->w[2] || k->w[1] || k->w[0] > 256) return 256;
    return (long long)k->w[0];
}

static inline SgI sg_i_shl_dyn(SgCtx* g, SgI a, SgI k) { return sg_i_shl(g, a, sgi_clamp_shift(&k)); }
static inline SgI sg_i_shr_dyn(SgCtx* g, SgI a, SgI k) { return sg_i_shr(g, a, sgi_clamp_shift(&k)); }

static inline SgI sg_i_div(SgCtx* g, SgI a, SgI b) {
    /* Truncated toward zero (Arm SDIV/UDIV); divide by zero yields 0 */
    int na, nb, neg;
    SgI ua, ub;
    unsigned __int128 da, db, q;
    if (b.w[0] == 0 && b.w[1] == 0 && b.w[2] == 0) return sgi_make3(0, 0, 0);
    na = sgi_is_neg(&a);
    nb = sgi_is_neg(&b);
    neg = na ^ nb;
    ua = na ? sg_i_neg(g, a) : a;
    ub = nb ? sg_i_neg(g, b) : b;
    if (ua.w[2] == 0 && ub.w[2] == 0) {
        da = ((unsigned __int128)ua.w[1] << 64) | ua.w[0];
        db = ((unsigned __int128)ub.w[1] << 64) | ub.w[0];
        q = da / db;
        {
            SgI r = sgi_make3((SnxU64)q, (SnxU64)(q >> 64), 0ull);
            return neg ? sg_i_neg(g, r) : r;
        }
    }
    /* Fallback bit-by-bit 192-bit unsigned division (rare) */
    {
        SgI quot = sgi_make3(0, 0, 0), rem = sgi_make3(0, 0, 0);
        int bit;
        for (bit = 191; bit >= 0; --bit) {
            rem = sg_i_shl(g, rem, 1);
            rem.w[0] |= (ua.w[bit >> 6] >> (bit & 63)) & 1ull;
            if (sgi_cmp192(&rem, &ub) >= 0) {
                rem = sg_i_sub(g, rem, ub);
                quot.w[bit >> 6] |= 1ull << (bit & 63);
            }
        }
        quot.v = sgi_d_u64(64, quot.w[0]);
        return neg ? sg_i_neg(g, quot) : quot;
    }
}

static inline SgI sg_i_bitcount(SgCtx* g, SgD x) {
    unsigned k, n = sgi_ndw(x.w);
    long long count = 0;
    for (k = 0; k < n; ++k) count += __builtin_popcountll(x.d[k]);
    return sg_i_const(g, count);
}

static inline SgI sg_i_clz(SgCtx* g, SgD a) {
    long long i;
    for (i = (long long)a.w - 1; i >= 0; --i)
        if (sgi_d_bit(&a, (unsigned)i)) return sg_i_const(g, (long long)a.w - 1 - i);
    return sg_i_const(g, (long long)a.w);
}

static inline SgI sg_i_cls(SgCtx* g, SgD a) {
    int sign;
    long long i, n = 0;
    if (a.w == 0) return sg_i_const(g, 0);
    sign = sgi_d_bit(&a, a.w - 1);
    for (i = (long long)a.w - 2; i >= 0; --i) {
        if (sgi_d_bit(&a, (unsigned)i) == sign)
            ++n;
        else
            break;
    }
    return sg_i_const(g, n);
}

static inline SgD sg_d_elem_dyn(SgCtx* g, SgD a, SgI e, long long size) {
    long long idx, lo;
    if (size != 8 && size != 16 && size != 32 && size != 64) sg_fail("an element of this size", size, 0);
    if (sgi_is_neg(&e) || e.w[1] || e.w[2]) return sg_d_empty((unsigned)size);
    idx = (long long)e.w[0];
    lo = idx * size;
    if (lo < 0 || lo + size > (long long)a.w) return sg_d_empty((unsigned)size);
    return sg_d_slice(g, a, lo + size - 1, lo);
}

static inline void sg_d_shift_c_dyn(SgCtx* g, SgD x, SgI n, int kind, SgD* result, SgD* carry) {
    long long amt;
    if (x.w != 32) sg_fail("a dynamic shift with carry of width != 32", x.w, kind);
    if (sgi_is_neg(&n) || (!n.w[0] && !n.w[1] && !n.w[2])) {
        *result = x;
        *carry = sg_d_empty(1);
        return;
    }
    amt = (n.w[1] || n.w[2] || n.w[0] > 255) ? 255 : (long long)n.w[0];
    sg_d_shift_c(g, x, amt, kind, result, carry);
}

static inline void sg_SatQ(SgCtx* g, SgI i, long long n, int is_unsigned, SgD* result, SgB* saturated) {
    if (n < 1 || n > 64) sg_fail("a saturation to these bits", n, is_unsigned);
    if (is_unsigned) {
        SgI zero = sgi_make3(0, 0, 0);
        SnxU64 maxv = n == 64 ? ~0ull : ((1ull << n) - 1ull);
        SgI max_i = sgi_make3(maxv, 0, 0);
        if (sgi_cmp192(&i, &zero) < 0) {
            *result = sgi_d_u64((unsigned)n, 0);
            *saturated = 2;
        } else if (sgi_cmp192(&i, &max_i) > 0) {
            *result = sgi_d_u64((unsigned)n, maxv);
            *saturated = 2;
        } else {
            *result = sgi_d_u64((unsigned)n, i.w[0]);
            *saturated = 1;
        }
    } else {
        SnxU64 maxv = (n == 64) ? 0x7fffffffffffffffull : ((1ull << (n - 1)) - 1ull);
        SnxU64 minv = (n == 64) ? 0x8000000000000000ull : (~0ull << (n - 1));
        SgI max_i = sgi_make3(maxv, 0, 0);
        SgI min_i = sgi_make3(minv, ~0ull, ~0ull);
        if (sgi_cmp192(&i, &max_i) > 0) {
            *result = sgi_d_u64((unsigned)n, maxv);
            *saturated = 2;
        } else if (sgi_cmp192(&i, &min_i) < 0) {
            *result = sgi_d_u64((unsigned)n, minv);
            *saturated = 2;
        } else {
            *result = sgi_d_u64((unsigned)n, i.w[0]);
            *saturated = 1;
        }
    }
    (void)g;
}

static inline void sg_SignedSatQ(SgCtx* g, SgI i, long long n, SgD* result, SgB* saturated) {
    sg_SatQ(g, i, n, 0, result, saturated);
}

static inline void sg_UnsignedSatQ(SgCtx* g, SgI i, long long n, SgD* result, SgB* saturated) {
    sg_SatQ(g, i, n, 1, result, saturated);
}

#endif /* SNX_SAILGEN_INTERP_H */
