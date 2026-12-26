/* Values: signed integers of any size, and the text operations on them.
 *
 * Large numbers are kept as a sign and a magnitude in 64-bit limbs, lowest
 * limb first. On every supported machine that is also the order of the bytes
 * of a text, since text keeps its first byte in the lowest digit.
 *
 * The functions that take their arguments change a value where it is if
 * nothing else holds it. Such a function asks for all the memory it needs
 * before it changes or drops anything, so when that runs out, the arguments
 * are still whole.
 */
#include "ppmp.h"

#include <string.h>

/* A limb can start at any byte: taking bytes off the front of a text only
 * moves the place where it starts. */
typedef uint64_t __attribute__((aligned(1), may_alias)) Limb;

/* For passing a limb to a function. GCC 16 crashes on ARM where it finds that
 * an argument has the type Limb, so there this hides where the value is from. */
static inline uint64_t limb(const Limb *p) {
    uint64_t v = *p;
#if defined(__GNUC__) && !defined(__clang__)
    __asm__("" : "+r"(v));
#endif
    return v;
}

__extension__ typedef unsigned __int128 U128;

/* A magnitude and a sign, borrowed from a value. len is 0 for zero. */
typedef struct {
    const Limb *d;
    uint32_t len;
    bool neg;
} Num;

#define BIG_MAX_LIMBS 0x1fffffffu /* 4 GiB of limbs */
#define POLL_LIMBS 32 /* loops over numbers this long call ppmp_poll */

static size_t big_size(uint32_t cap) { return sizeof(Big) + (size_t)cap * 8; }
static Limb *big_limbs(Big *b) { return (Limb *)((uint8_t *)b->d + b->start); }

/* Is this a large number that nothing else holds? */
static bool val_owned(Val v) { return !val_is_small(v) && val_big(v)->refs == 1; }

static Big *big_new(uint64_t cap) {
    if (cap > BIG_MAX_LIMBS || cap > (SIZE_MAX - sizeof(Big)) / 8 - 1)
        ppmp_fatal("out of memory");
    if (cap < 2) cap = 2;
    cap += cap & 1; /* malloc would round up the same way */
    Big *b = ppmp_alloc(big_size((uint32_t)cap));
    b->refs = 1;
    b->len = 0;
    b->cap = (uint32_t)cap;
    b->neg = 0;
    b->start = 0;
    return b;
}

PPMP_FN PPMP_KEEPS void ppmp_big_free(Big *b) { ppmp_free(b, big_size(b->cap)); }

/* Moves the limbs to the start of the memory. */
static void big_settle(Big *b) {
    if (b->start) memmove(b->d, big_limbs(b), (size_t)b->len * 8);
    b->start = 0;
}

/* Makes room for `limbs` limbs in b, where they are or somewhere else. Half
 * as many again are added, so that adding to a value over and over does not
 * move it every time. */
static Big *big_room(Big *b, uint64_t limbs) {
    if (b->start + limbs * 8 <= (uint64_t)b->cap * 8) return b;
    if (limbs + limbs / 4 < b->cap) {
        big_settle(b);
        return b;
    }
    if (limbs > BIG_MAX_LIMBS) ppmp_fatal("out of memory");
    uint64_t cap = limbs + limbs / 2;
    if (cap > BIG_MAX_LIMBS) cap = limbs;
    if (b->start) {
        Big *r = big_new(cap);
        memcpy(r->d, big_limbs(b), (size_t)b->len * 8);
        r->len = b->len;
        r->neg = b->neg;
        ppmp_big_free(b);
        return r;
    }
    cap += cap & 1;
    b = ppmp_realloc(b, big_size(b->cap), big_size((uint32_t)cap));
    b->cap = (uint32_t)cap & 0x7fffffffu;
    return b;
}

/* Turns a freshly built Big into a value: drops leading zero limbs, stores
 * the number small if it fits, and gives back memory if there is far too much. */
static Val big_finish(Big *b) {
    const Limb *d = big_limbs(b);
    uint32_t n = b->len;
    while (n > 0 && d[n - 1] == 0) n--;
    b->len = n;
    if (n <= 1) {
        uint64_t m = n ? d[0] : 0;
        if (m <= (uint64_t)VAL_SMALL_MAX + b->neg) {
            int64_t s = b->neg ? -(int64_t)m : (int64_t)m;
            ppmp_big_free(b);
            return val_of_small(s);
        }
    }
    if (b->cap > 8 && n < b->cap / 3) {
        uint32_t cap = n + (n & 1);
        big_settle(b);
        b = ppmp_realloc(b, big_size(b->cap), big_size(cap));
        b->cap = cap & 0x7fffffffu;
    }
    return val_of_big(b);
}

/* The number with this magnitude and sign, in the place of a and b. */
static Val from_two(U128 m, bool neg, Val a, Val b) {
    if (m <= (uint64_t)VAL_SMALL_MAX + (neg ? 1u : 0u)) {
        val_drop(a);
        val_drop(b);
        return val_of_small(neg ? -(int64_t)m : (int64_t)m);
    }
    Big *r;
    if (val_owned(a)) {
        r = val_big(a);
        val_drop(b);
    } else if (val_owned(b)) {
        r = val_big(b);
        val_drop(a);
    } else {
        r = big_new(2);
        val_drop(a);
        val_drop(b);
    }
    r->start = 0;
    r->d[0] = (uint64_t)m;
    r->d[1] = (uint64_t)(m >> 64);
    r->len = r->d[1] ? 2 : 1;
    r->neg = neg;
    return r->cap > 8 ? big_finish(r) : val_of_big(r);
}

static inline Num num_of(Val v, uint64_t *tmp) {
    Num n;
    if (val_is_small(v)) {
        int64_t s = val_small(v);
        *tmp = s < 0 ? (uint64_t)0 - (uint64_t)s : (uint64_t)s;
        n.d = tmp;
        n.len = *tmp != 0;
        n.neg = s < 0;
    } else {
        Big *b = val_big(v);
        n.d = big_limbs(b);
        n.len = b->len;
        n.neg = b->neg;
    }
    return n;
}
/* The magnitude of a number of at most two limbs. */
static inline U128 num_two(Num n) {
    return (n.len ? n.d[0] : 0) | (U128)(n.len > 1 ? n.d[1] : 0) << 64;
}

PPMP_FN Val val_from_i64(int64_t n) {
    if (n >= VAL_SMALL_MIN && n <= VAL_SMALL_MAX) return val_of_small(n);
    return from_two(n < 0 ? (uint64_t)0 - (uint64_t)n : (uint64_t)n, n < 0, VAL_ZERO, VAL_ZERO);
}

PPMP_FN Val val_from_u64(uint64_t n) { return from_two(n, false, VAL_ZERO, VAL_ZERO); }

PPMP_FN bool val_to_i64(Val v, int64_t *out) {
    if (val_is_small(v)) {
        *out = val_small(v);
        return true;
    }
    Big *b = val_big(v);
    if (b->len > 1) return false;
    uint64_t m = big_limbs(b)[0];
    if (m > (uint64_t)INT64_MAX + b->neg) return false;
    *out = (int64_t)(b->neg ? (uint64_t)0 - m : m);
    return true;
}

/* ------------------------------------------------------------------ */
/* Magnitudes                                                          */
/* ------------------------------------------------------------------ */

static uint32_t mag_trim(const Limb *d, uint32_t n) {
    while (n > 0 && d[n - 1] == 0) n--;
    return n;
}

static int mag_cmp(const Limb *a, uint32_t an, const Limb *b, uint32_t bn) {
    if (an != bn) return an < bn ? -1 : 1;
    for (uint32_t i = an; i-- > 0;)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* a + b and a - b with a carry in and out. Compilers see that several of
 * these in a row are a chain of add-with-carry instructions, but not in a
 * loop, so the loops below do four or eight limbs at a time. */
static inline uint64_t add_carry(uint64_t a, uint64_t b, bool *c) {
    uint64_t x;
    bool c1 = __builtin_add_overflow(a, b, &x), c2 = __builtin_add_overflow(x, (uint64_t)*c, &x);
    *c = c1 | c2;
    return x;
}
static inline uint64_t sub_carry(uint64_t a, uint64_t b, bool *c) {
    uint64_t x;
    bool c1 = __builtin_sub_overflow(a, b, &x), c2 = __builtin_sub_overflow(x, (uint64_t)*c, &x);
    *c = c1 | c2;
    return x;
}

/* r = a + b or a - b, where an >= bn. r gets an limbs and may be a or b.
 * Returns the carry or the borrow. */
#define MAG_FOUR(step, k)                                                    \
    do {                                                                     \
        r[i + k] = step(limb(a + i + k), limb(b + i + k), &c);               \
        r[i + k + 1] = step(limb(a + i + k + 1), limb(b + i + k + 1), &c);   \
        r[i + k + 2] = step(limb(a + i + k + 2), limb(b + i + k + 2), &c);   \
        r[i + k + 3] = step(limb(a + i + k + 3), limb(b + i + k + 3), &c);   \
    } while (0)
#define MAG_LINEAR(name, step)                                               \
    static uint64_t name(Limb *r, const Limb *a, uint32_t an, const Limb *b, \
                         uint32_t bn) {                                      \
        bool c = 0;                                                          \
        uint32_t i = 0;                                                      \
        for (; i + 8 <= bn; i += 8) {                                        \
            MAG_FOUR(step, 0);                                               \
            MAG_FOUR(step, 4);                                               \
        }                                                                    \
        if (i + 4 <= bn) {                                                   \
            MAG_FOUR(step, 0);                                               \
            i += 4;                                                          \
        }                                                                    \
        for (; i < bn; i++) r[i] = step(limb(a + i), limb(b + i), &c);       \
        for (; c && i < an; i++) r[i] = step(limb(a + i), 0, &c);            \
        if (r != a && i < an) memcpy(r + i, a + i, (size_t)(an - i) * 8);    \
        return c;                                                            \
    }
MAG_LINEAR(mag_add, add_carry)
MAG_LINEAR(mag_sub, sub_carry)
#undef MAG_LINEAR
#undef MAG_FOUR

/* p = a * x + c for four limbs. Returns the limb above. */
static inline uint64_t mul_four(uint64_t p[4], const Limb *a, uint64_t x, uint64_t c) {
    U128 t0 = (U128)a[0] * x, t1 = (U128)a[1] * x, t2 = (U128)a[2] * x, t3 = (U128)a[3] * x;
    bool k = 0;
    p[0] = add_carry((uint64_t)t0, c, &k);
    p[1] = add_carry((uint64_t)t1, (uint64_t)(t0 >> 64), &k);
    p[2] = add_carry((uint64_t)t2, (uint64_t)(t1 >> 64), &k);
    p[3] = add_carry((uint64_t)t3, (uint64_t)(t2 >> 64), &k);
    return (uint64_t)(t3 >> 64) + k;
}

/* r = a * x + c. Returns the limb above. r may be a. */
static uint64_t mag_mul1(Limb *r, const Limb *a, uint32_t n, uint64_t x, uint64_t c) {
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint64_t p[4];
        c = mul_four(p, a + i, x, c);
        r[i] = p[0], r[i + 1] = p[1], r[i + 2] = p[2], r[i + 3] = p[3];
    }
    for (; i < n; i++) {
        U128 t = (U128)a[i] * x + c;
        r[i] = (uint64_t)t;
        c = (uint64_t)(t >> 64);
    }
    return c;
}

/* r += a * x or r -= a * x. Returns what to add to the limb above, or to
 * take from it. */
#define MAG_MUL1(name, step)                                                 \
    static uint64_t name(Limb *r, const Limb *a, uint32_t n, uint64_t x) {   \
        uint64_t c = 0;                                                      \
        uint32_t i = 0;                                                      \
        for (; i + 4 <= n; i += 4) {                                         \
            uint64_t p[4];                                                   \
            bool k = 0;                                                      \
            c = mul_four(p, a + i, x, c);                                    \
            r[i] = step(limb(r + i), p[0], &k);                              \
            r[i + 1] = step(limb(r + i + 1), p[1], &k);                      \
            r[i + 2] = step(limb(r + i + 2), p[2], &k);                      \
            r[i + 3] = step(limb(r + i + 3), p[3], &k);                      \
            c += k;                                                          \
        }                                                                    \
        for (; i < n; i++) {                                                 \
            U128 t = (U128)a[i] * x + c;                                     \
            bool k = 0;                                                      \
            r[i] = step(limb(r + i), (uint64_t)t, &k);                       \
            c = (uint64_t)(t >> 64) + k;                                     \
        }                                                                    \
        return c;                                                            \
    }
MAG_MUL1(mag_addmul1, add_carry)
MAG_MUL1(mag_submul1, sub_carry)
#undef MAG_MUL1

/* r = a * b by rows. r gets an + bn limbs. */
static void mag_mul_rows(Limb *r, const Limb *a, uint32_t an, const Limb *b, uint32_t bn) {
    r[bn] = mag_mul1(r, b, bn, limb(a), 0);
    for (uint32_t i = 1; i < an; i++) {
        if (bn >= POLL_LIMBS) ppmp_poll();
        r[i + bn] = mag_addmul1(r + i, b, bn, limb(a + i));
    }
}

/* r = a * a. Every product of two different limbs is needed twice. */
static void mag_square_rows(Limb *r, const Limb *a, uint32_t n) {
    r[0] = 0;
    r[n] = mag_mul1(r + 1, a + 1, n - 1, limb(a), 0);
    for (uint32_t i = 1; i < n; i++) r[n + i] = mag_addmul1(r + 2 * i + 1, a + i + 1, n - i - 1, limb(a + i));
    uint64_t c = 0, top = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t lo = r[2 * i], hi = r[2 * i + 1];
        U128 sq = (U128)a[i] * a[i];
        U128 t = (U128)(lo << 1 | top) + (uint64_t)sq + c;
        r[2 * i] = (uint64_t)t;
        t = (U128)(hi << 1 | lo >> 63) + (uint64_t)(sq >> 64) + (uint64_t)(t >> 64);
        r[2 * i + 1] = (uint64_t)t;
        c = (uint64_t)(t >> 64);
        top = hi >> 63;
    }
}

#ifndef KARATSUBA_LIMBS
#define KARATSUBA_LIMBS 32
#endif
#ifndef SQUARE_LIMBS
#define SQUARE_LIMBS 48
#endif

/* r = |a - b|, where a has n limbs and b has bn, at most n. Returns true if
 * a - b is below 0. */
static bool mag_diff(Limb *r, const Limb *a, uint32_t n, const Limb *b, uint32_t bn) {
    if (mag_trim(a + bn, n - bn) || mag_cmp(a, bn, b, bn) >= 0) {
        mag_sub(r, a, n, b, bn);
        return false;
    }
    mag_sub(r, b, bn, a, bn);
    memset(r + bn, 0, (size_t)(n - bn) * 8);
    return true;
}

/* r = a * b, both of n limbs, with Karatsuba's three products of half the
 * size. s is scratch space of karatsuba_scratch(n) limbs. */
static uint32_t karatsuba_scratch(uint32_t n) { return 2 * n + 64; }
static void mag_mul_same(Limb *r, const Limb *a, const Limb *b, uint32_t n, Limb *s) {
    if (n < (a == b ? SQUARE_LIMBS : KARATSUBA_LIMBS)) {
        ppmp_poll();
        if (a == b) mag_square_rows(r, a, n);
        else mag_mul_rows(r, a, n, b, n);
        return;
    }
    uint32_t lo = (n + 1) / 2, hi = n - lo;
    /* The middle is a0*b0 + a1*b1 - (a0 - a1) * (b0 - b1). */
    bool neg = mag_diff(r, a, lo, a + lo, hi);
    if (a == b) {
        neg = false;
        mag_mul_same(s, r, r, lo, s + 2 * lo);
    } else {
        neg ^= mag_diff(r + lo, b, lo, b + lo, hi);
        mag_mul_same(s, r, r + lo, lo, s + 2 * lo);
    }
    mag_mul_same(r, a, b, lo, s + 2 * lo);
    mag_mul_same(r + 2 * lo, a + lo, a == b ? a + lo : b + lo, hi, s + 2 * lo);
    uint64_t c = neg ? mag_add(s, s, 2 * lo, r, 2 * lo) : (uint64_t)0 - mag_sub(s, r, 2 * lo, s, 2 * lo);
    c += mag_add(s, s, 2 * lo, r + 2 * lo, 2 * hi);
    c += mag_add(r + lo, r + lo, 2 * lo, s, 2 * lo);
    for (uint32_t i = 3 * lo; c && i < 2 * n; i++) c = __builtin_add_overflow(r[i], c, &r[i]);
}

/* From these lengths on, of the shorter number and of both together, the method in
 * ntt.c is faster. */
#ifndef NTT_LIMBS
#define NTT_LIMBS 1400
#endif
#ifndef NTT_BOTH_LIMBS
#define NTT_BOTH_LIMBS 5400
#endif

/* r = a * b. r gets an + bn limbs and must not overlap a or b. */
static void mag_mul(Limb *r, const Limb *a, uint32_t an, const Limb *b, uint32_t bn) {
    if (an > bn) { /* the long one goes in the inner loop */
        const Limb *t = a;
        uint32_t tn = an;
        a = b, an = bn;
        b = t, bn = tn;
    }
    if (an == 2 && bn == 2) {
        U128 low = (U128)a[0] * b[0], x = (U128)a[1] * b[0], y = (U128)a[0] * b[1];
        U128 middle = (low >> 64) + (uint64_t)x + (uint64_t)y;
        U128 high = (U128)a[1] * b[1] + (x >> 64) + (y >> 64) + (middle >> 64);
        r[0] = (uint64_t)low, r[1] = (uint64_t)middle;
        r[2] = (uint64_t)high, r[3] = (uint64_t)(high >> 64);
        return;
    }
    if (an < KARATSUBA_LIMBS) {
        if (an == 0) memset(r, 0, (size_t)bn * 8);
        else mag_mul_rows(r, a, an, b, bn);
        return;
    }
    if (an >= NTT_LIMBS && (uint64_t)an + bn >= NTT_BOTH_LIMBS && ppmp_mem_plenty((size_t)an * 9 * 12 * 8)) {
        if (bn / 8 <= an) {
            ntt_mul(r, a, an, b, bn);
            return;
        }
        /* Pieces of b that are 8 times as long as a, and a shorter one at the end. */
        const uint32_t piece = an * 8;
        const size_t size = ((size_t)an + piece) * 8;
        Limb *part = ppmp_alloc(size);
        ntt_mul(r, a, an, b, piece);
        for (uint32_t at = piece, n; at < bn; at += n) {
            n = bn - at < piece ? bn - at : piece;
            mag_mul(part, a, an, b + at, n);
            uint64_t c = mag_add(r + at, part, an + n, r + at, an);
            (void)c; /* the product fits */
        }
        ppmp_free(part, size);
        return;
    }
    /* Pieces of b as long as a, and a shorter one at the end. */
    size_t size = ((size_t)karatsuba_scratch(an) + 2 * (size_t)an) * 8;
    Limb *s = ppmp_alloc(size), *part = s + karatsuba_scratch(an);
    mag_mul_same(r, a, b, an, s);
    for (uint32_t at = an; at < bn; at += an) {
        uint32_t n = bn - at < an ? bn - at : an;
        if (n == an) mag_mul_same(part, a, b + at, an, s);
        else mag_mul(part, a, an, b + at, n);
        uint64_t c = mag_add(r + at, part, an + n, r + at, an);
        (void)c; /* the product fits */
    }
    ppmp_free(s, size);
}

/* (hi:lo) / d, where hi < d. The remainder goes in *rem. */
static uint64_t div_two(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *rem) {
#if defined(__x86_64__)
    uint64_t q;
    __asm__("divq %4" : "=a"(q), "=d"(*rem) : "a"(lo), "d"(hi), "r"(d) : "cc");
    return q;
#else
    if (hi == 0) {
        *rem = lo % d;
        return lo / d;
    }
    /* Two digits of 32 bits, each estimated from the top digit of d. */
    int s = __builtin_clzll(d);
    if (s) {
        d <<= s;
        hi = hi << s | lo >> (64 - s);
        lo <<= s;
    }
    uint64_t d1 = d >> 32, d0 = (uint32_t)d, q[2], next[2] = {(uint32_t)lo, lo >> 32};
    for (int i = 1; i >= 0; i--) {
        uint64_t qh = hi / d1, r = hi - qh * d1;
        while (qh >> 32 || qh * d0 > (r << 32 | next[i])) {
            qh--;
            r += d1;
            if (r >> 32) break;
        }
        hi = (hi << 32 | next[i]) - qh * d;
        q[i] = qh;
    }
    *rem = hi >> s;
    return q[1] << 32 | q[0];
#endif
}

/* Dividing by the same limbs many times goes with multiplications by a
 * reciprocal, as in "Improved division by invariant integers" by Möller and
 * Granlund. d must have its top bit set. */
static uint64_t reciprocal(uint64_t d) {
    uint64_t rem;
    return div_two(~d, ~(uint64_t)0, d, &rem);
}
/* (hi:lo) / d, where hi < d and v is the reciprocal of d. */
static inline uint64_t div_by(uint64_t hi, uint64_t lo, uint64_t d, uint64_t v, uint64_t *rem) {
    U128 q = (U128)v * hi + ((U128)hi << 64 | lo);
    uint64_t q1 = (uint64_t)(q >> 64) + 1, r = lo - q1 * d;
    if (r > (uint64_t)q) {
        q1--;
        r += d;
    }
    if (__builtin_expect(r >= d, 0)) {
        q1++;
        r -= d;
    }
    *rem = r;
    return q1;
}

/* The reciprocal of a divisor of two limbs or more, from its top two. */
static uint64_t reciprocal_two(uint64_t d1, uint64_t d0) {
    uint64_t v = reciprocal(d1), p = d1 * v + d0;
    if (p < d0) {
        v--;
        if (p >= d1) {
            v--;
            p -= d1;
        }
        p -= d1;
    }
    U128 t = (U128)v * d0;
    p += (uint64_t)(t >> 64);
    if (p < (uint64_t)(t >> 64)) {
        v--;
        if (((U128)p << 64 | (uint64_t)t) >= ((U128)d1 << 64 | d0)) v--;
    }
    return v;
}

/* (u2:u1:u0) / (d1:d0), where (u2:u1) < (d1:d0) and v is their reciprocal. */
static inline uint64_t div_three(uint64_t u2, uint64_t u1, uint64_t u0, U128 d, uint64_t v, U128 *rem) {
    U128 t = (U128)v * u2 + ((U128)u2 << 64 | u1);
    uint64_t q = (uint64_t)(t >> 64);
    U128 r = ((U128)(u1 - q * (uint64_t)(d >> 64)) << 64 | u0) - (U128)(uint64_t)d * q - d;
    q++;
    if ((uint64_t)(r >> 64) >= (uint64_t)t) {
        q--;
        r += d;
    }
    if (__builtin_expect(r >= d, 0)) {
        q++;
        r -= d;
    }
    *rem = r;
    return q;
}

static void mag_shr(Limb *r, const Limb *a, uint32_t n, int s) {
    for (uint32_t i = 0; i < n; i++) r[i] = a[i] >> s | (i + 1 < n ? a[i + 1] << 1 << (63 - s) : 0);
}

/* q = a / d. Returns the remainder. q may be a, or NULL. */
static uint64_t mag_div1(Limb *q, const Limb *a, uint32_t n, uint64_t d) {
    uint64_t rem = 0;
    if ((d & (d - 1)) == 0) {
        rem = n ? a[0] & (d - 1) : 0;
        if (q) mag_shr(q, a, n, __builtin_ctzll(d));
        return rem;
    }
    if (n <= 2) {
        for (uint32_t i = n; i-- > 0;) {
            uint64_t x = div_two(rem, limb(a + i), d, &rem);
            if (q) q[i] = x;
        }
        return rem;
    }
    int s = __builtin_clzll(d);
    d <<= s;
    uint64_t v = reciprocal(d), limb = a[n - 1];
    rem = limb >> 1 >> (63 - s);
    for (uint32_t i = n; i-- > 0;) {
        uint64_t below = i ? a[i - 1] : 0;
        uint64_t x = div_by(rem, limb << s | below >> 1 >> (63 - s), d, v, &rem);
        if (q) q[i] = x;
        limb = below;
    }
    return rem >> s;
}

/* The same for a divisor of two limbs. */
static U128 mag_div2(Limb *q, const Limb *a, uint32_t n, uint64_t d1, uint64_t d0) {
    int s = __builtin_clzll(d1);
    U128 d = (U128)(d1 << s | d0 >> 1 >> (63 - s)) << 64 | d0 << s, rem;
    uint64_t v = reciprocal_two((uint64_t)(d >> 64), (uint64_t)d), high = a[n - 1], low = a[n - 2];
    rem = (U128)(high >> 1 >> (63 - s)) << 64 | (high << s | low >> 1 >> (63 - s));
    for (uint32_t i = n - 1; i-- > 0;) {
        uint64_t below = i ? a[i - 1] : 0;
        uint64_t x = div_three((uint64_t)(rem >> 64), (uint64_t)rem, low << s | below >> 1 >> (63 - s), d, v, &rem);
        if (q) q[i] = x;
        low = below;
    }
    return ((U128)(uint64_t)(rem >> 64) >> s) << 64 | ((uint64_t)rem >> s | (uint64_t)(rem >> 64) << 1 << (63 - s));
}

/* r = a shifted left by s bits, less than 64. Returns the bits shifted out. */
static uint64_t mag_shl(Limb *r, const Limb *a, uint32_t n, int s) {
    uint64_t low = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t x = a[i];
        r[i] = x << s | low;
        low = x >> 1 >> (63 - s);
    }
    return low;
}

/* The two divisions below divide u, of n + qn limbs, by d, of n >= 2 limbs
 * and with its top bit set. The quotient goes in q, which may be NULL, and
 * the remainder stays in the low n limbs of u. They return the limb of the
 * quotient above the qn, which is 0 or 1. */

/* Knuth's Algorithm D. */
static uint64_t mag_div_rows(Limb *q, uint32_t qn, Limb *u, const Limb *d, uint32_t n) {
    uint64_t d1 = limb(d + n - 1), d0 = limb(d + n - 2), v = reciprocal_two(d1, d0);
    uint64_t above = mag_cmp(u + qn, n, d, n) >= 0;
    if (above) mag_sub(u + qn, u + qn, n, d, n);
    for (uint32_t j = qn; j-- > 0;) {
        if (n >= POLL_LIMBS) ppmp_poll();
        uint64_t u2 = u[j + n], u1 = u[j + n - 1], u0 = u[j + n - 2], x;
        if (__builtin_expect(u2 == d1 && u1 == d0, 0)) {
            x = ~(uint64_t)0;
            mag_submul1(u + j, d, n, x);
        } else {
            U128 r;
            x = div_three(u2, u1, u0, (U128)d1 << 64 | d0, v, &r);
            /* The other limbs of d. The estimate may be one too high. */
            uint64_t c = mag_submul1(u + j, d, n - 2, x);
            bool low = r < c;
            r -= c;
            u[j + n - 2] = (uint64_t)r;
            u[j + n - 1] = (uint64_t)(r >> 64);
            if (__builtin_expect(low, 0)) {
                x--;
                mag_add(u + j, u + j, n, d, n);
            }
        }
        if (q) q[j] = x;
    }
    return above;
}

#ifndef DIVIDE_LIMBS
#define DIVIDE_LIMBS 32
#endif

/* Halves the quotient until it is short, with as much of the work as possible
 * in multiplications (Burnikel and Ziegler). s has room for n limbs. */
static uint64_t mag_div_halves(Limb *q, uint32_t qn, Limb *u, const Limb *d, uint32_t n, Limb *s) {
    if (qn < DIVIDE_LIMBS || n < DIVIDE_LIMBS) return mag_div_rows(q, qn, u, d, n);
    if (qn > n / 2) {
        uint32_t lo = qn / 2;
        uint64_t above = mag_div_halves(q + lo, qn - lo, u + lo, d, n, s);
        mag_div_halves(q, lo, u, d, n, s);
        return above;
    }
    /* Divide by the top qn limbs of d, then take away the quotient times the
     * others. The quotient may be a little too high at first. */
    uint32_t k = n - qn;
    uint64_t above = mag_div_halves(q, qn, u + k, d + k, qn, s);
    mag_mul(s, q, qn, d, k);
    uint64_t c = mag_sub(u, u, n, s, n);
    if (above) c += mag_sub(u + qn, u + qn, k, d, k);
    while (c) {
        const uint64_t one = 1;
        above -= mag_sub(q, q, qn, (const Limb *)&one, 1);
        c -= mag_add(u, u, n, d, n);
    }
    return above;
}

/* A quotient of one limb, for a >= b, both of n >= 2 limbs. r gets the
 * remainder and may be a. Euclid's algorithm divides like this, and nearly
 * always the quotient is so short that the top 64 bits are enough for it. */
static uint64_t mag_div_same(Limb *r, const Limb *a, const Limb *b, uint32_t n) {
    int s = __builtin_clzll(a[n - 1]);
    uint64_t u = a[n - 1] << s | a[n - 2] >> 1 >> (63 - s), d = b[n - 1] << s | b[n - 2] >> 1 >> (63 - s), q;
    if (d >> 32) {
        q = u / d;
    } else {
        uint64_t rem;
        u = a[n - 1], d = b[n - 1];
        s = __builtin_clzll(d);
        q = div_two(u >> 1 >> (63 - s), u << s | a[n - 2] >> 1 >> (63 - s), d << s | b[n - 2] >> 1 >> (63 - s), &rem);
    }
    /* That is never too low, and at most two too high. */
    if (r != a) memcpy(r, a, (size_t)n * 8);
    if (mag_submul1(r, b, n, q))
        do q--;
        while (!mag_add(r, r, n, b, n));
    return q;
}

/* q = a / b and r = a % b, where an >= bn >= 1 and the top limb of b is not 0.
 * q gets an - bn + 1 limbs and r gets bn. Either may be NULL and may be a.
 * Returns true if the remainder is not 0. */
static bool mag_divmod(Limb *q, Limb *r, const Limb *a, uint32_t an, const Limb *b, uint32_t bn) {
    if (bn == 1) {
        uint64_t rem = mag_div1(q, a, an, limb(b));
        if (r) r[0] = rem;
        return rem != 0;
    }
    uint32_t qn = an - bn + 1;
    /* A power of two, such as 2^64, only takes a shift. */
    uint64_t top = b[bn - 1];
    if ((top & (top - 1)) == 0 && mag_trim(b, bn - 1) == 0) {
        uint64_t rest = a[bn - 1] & (top - 1);
        bool some = rest || mag_trim(a, bn - 1);
        int s = __builtin_ctzll(top);
        if (q) mag_shr(q, a + bn - 1, qn, s);
        if (r) {
            if (r != a) memcpy(r, a, (size_t)(bn - 1) * 8);
            r[bn - 1] = rest;
        }
        return some;
    }

    uint64_t some[64];
    if (qn == 1 && (r || an <= 64)) {
        if (!r) r = (Limb *)some;
        uint64_t x = mag_div_same(r, a, b, an);
        if (q) q[0] = x;
        return mag_trim(r, bn) != 0;
    }
    if (bn == 2) {
        U128 rem = mag_div2(q, a, an, top, limb(b));
        if (r) {
            r[0] = (uint64_t)rem;
            r[1] = (uint64_t)(rem >> 64);
        }
        return rem != 0;
    }

    bool halves = qn >= DIVIDE_LIMBS && bn >= DIVIDE_LIMBS;
    size_t size = ((size_t)an + 1 + bn + (halves ? (size_t)bn + (q ? 0 : qn) : 0)) * 8;
    Limb *u = size <= sizeof some ? (Limb *)some : ppmp_alloc(size), *d = u + an + 1;
    int s = __builtin_clzll(top);
    u[an] = mag_shl(u, a, an, s);
    mag_shl(d, b, bn, s);
    if (halves) mag_div_halves(q ? q : d + 2 * (size_t)bn, qn, u, d, bn, d + bn);
    else mag_div_rows(q, qn, u, d, bn);
    bool left = mag_trim(u, bn) != 0;
    if (r) mag_shr(r, u, bn, s);
    if (size > sizeof some) ppmp_free(u, size);
    return left;
}

/* ------------------------------------------------------------------ */
/* Arithmetic                                                          */
/* ------------------------------------------------------------------ */

/* a + b, or a - b if `minus`. Takes both. */
static Val add_any(Val a, Val b, bool minus) {
    uint64_t ta, tb;
    Num na = num_of(a, &ta), nb = num_of(b, &tb);
    nb.neg ^= minus;
    if (na.len <= 2 && nb.len <= 2) {
        U128 x = num_two(na), y = num_two(nb), r;
        if (na.neg != nb.neg)
            return x >= y ? from_two(x - y, na.neg && x != y, a, b) : from_two(y - x, nb.neg, a, b);
        if (!__builtin_add_overflow(x, y, &r)) return from_two(r, na.neg, a, b);
    }
    if (mag_cmp(na.d, na.len, nb.d, nb.len) < 0) { /* the larger one first */
        Num tn = na;
        na = nb;
        nb = tn;
        Val tv = a;
        a = b;
        b = tv;
    }
    bool sum = na.neg == nb.neg;
    /* The sum of the top limbs shows if there may be one more. */
    uint64_t top = na.len == nb.len ? nb.d[nb.len - 1] : 0;
    uint64_t room = (uint64_t)na.len + (sum && na.d[na.len - 1] >= ~top);
    Big *r;
    Val rest = b;
    if (val_owned(a)) {
        r = big_room(val_big(a), room);
        na.d = big_limbs(r);
    } else if (val_owned(b) && val_big(b)->cap >= room) {
        r = val_big(b);
        big_settle(r);
        nb.d = r->d;
        rest = a;
    } else {
        r = big_new(room);
        val_drop(a);
        a = VAL_ZERO;
    }
    Limb *d = big_limbs(r);
    if ((sum ? mag_add : mag_sub)(d, na.d, na.len, nb.d, nb.len)) d[na.len++] = 1;
    r->len = na.len;
    r->neg = na.neg;
    val_drop(rest);
    return big_finish(r);
}

PPMP_FN Val val_add(Val a, Val b) { return add_any(a, b, false); }
PPMP_FN Val val_sub(Val a, Val b) { return add_any(a, b, true); }

PPMP_FN Val val_mul(Val a, Val b) {
    uint64_t ta, tb;
    Num na = num_of(a, &ta), nb = num_of(b, &tb);
    bool neg = na.neg != nb.neg;
    if (na.len <= 1 && nb.len <= 1) return from_two((U128)num_two(na) * (uint64_t)num_two(nb), neg && na.len && nb.len, a, b);
    if (na.len < nb.len) {
        Num tn = na;
        na = nb;
        nb = tn;
        Val tv = a;
        a = b;
        b = tv;
    }
    if (nb.len == 0) {
        val_drop(a);
        return VAL_ZERO;
    }
    if (nb.len == 1 && val_owned(a)) {
        uint64_t x = nb.d[0];
        Big *r = big_room(val_big(a), (uint64_t)na.len + 1);
        Limb *d = big_limbs(r);
        uint64_t top = mag_mul1(d, d, na.len, x, 0);
        d[na.len] = top;
        r->len = na.len + (top != 0);
        r->neg = neg;
        val_drop(b);
        return val_of_big(r);
    }
    Big *r = big_new((uint64_t)na.len + nb.len);
    /* Powers of 2 and 10, and what comes from them, end in many zeros. */
    uint32_t za = 0, zb = 0;
    while (na.d[za] == 0) za++;
    while (nb.d[zb] == 0) zb++;
    if (za + zb) memset(r->d, 0, (size_t)(za + zb) * 8);
    if (nb.len - zb == 1) {
        r->d[na.len + nb.len - 1] = mag_mul1(r->d + za + zb, na.d + za, na.len - za, limb(&nb.d[zb]), 0);
    } else {
        mag_mul(r->d + za + zb, na.d + za, na.len - za, nb.d + zb, nb.len - zb);
    }
    r->len = na.len + nb.len;
    r->neg = neg;
    val_drop(a);
    val_drop(b);
    return big_finish(r);
}

/* Floor division: a / b, or the remainder, which has the sign of b. */
static Val divide(Val a, Val b, bool mod) {
    uint64_t ta, tb;
    Num na = num_of(a, &ta), nb = num_of(b, &tb);
    bool differ = na.neg != nb.neg;
    int c = mag_cmp(na.d, na.len, nb.d, nb.len);
    if (na.len == 0 || (c < 0 && !differ)) { /* 0, and a is what is left */
        val_drop(mod ? b : a);
        if (mod) return a;
        val_drop(b);
        return VAL_ZERO;
    }
    if (c < 0) { /* -1, and a + b is left */
        if (mod) return add_any(a, b, false);
        val_drop(a);
        val_drop(b);
        return val_of_small(-1);
    }

    if (na.len <= 2 && (nb.len == 1 || nb.d[1] >> 63 == 0)) {
        U128 x = num_two(na), y = num_two(nb), q, r;
        if (nb.len == 2 && (y & (y - 1)) == 0) { /* a power of two, such as 2^64 */
            q = na.d[1] >> __builtin_ctzll(nb.d[1]);
            r = x & (y - 1);
        } else if (nb.len == 1) {
            uint64_t rem, d = limb(nb.d), hi = na.len > 1 ? limb(na.d + 1) : 0, qh = 0;
            if (hi >= d) {
                qh = hi / d;
                hi %= d;
            }
            q = (U128)qh << 64 | div_two(hi, limb(na.d), d, &rem);
            r = rem;
        } else {
            /* Estimate from the top 64 bits of y. At most one too low. */
            int s = __builtin_clzll(nb.d[1]);
            uint64_t rem, d = nb.d[1] << s | nb.d[0] >> (64 - s);
            uint64_t qh = div_two(limb(na.d + 1) >> 1, limb(na.d + 1) << 63 | limb(na.d) >> 1, d, &rem) >> (63 - s);
            if (qh) qh--;
            r = x - y * qh;
            if (r >= y) {
                qh++;
                r -= y;
            }
            q = qh;
        }
        if (differ && r) {
            q++;
            r = y - r;
        }
        return mod ? from_two(r, nb.neg && r, a, b) : from_two(q, differ, a, b);
    }

    uint32_t qn = na.len - nb.len + 1;
    Big *r;
    bool left;
    /* A short division cannot be interrupted, so it may change a. */
    bool here = na.len < POLL_LIMBS && val_owned(a);
    if (here) {
        r = val_big(a);
        big_settle(r);
        na.d = r->d;
    } else {
        r = big_new(mod ? nb.len : (uint64_t)qn + 1);
    }
    if (mod) {
        left = mag_divmod(NULL, r->d, na.d, na.len, nb.d, nb.len);
        r->len = nb.len;
        r->neg = nb.neg;
        if (differ && left) mag_sub(r->d, nb.d, nb.len, r->d, nb.len);
    } else {
        left = mag_divmod(r->d, NULL, na.d, na.len, nb.d, nb.len);
        r->len = qn;
        r->neg = differ;
        if (differ && left) {
            /* a has a limb to spare, or the quotient is shorter than it. */
            uint32_t i = 0;
            while (i < qn && ++r->d[i] == 0) i++;
            if (i == qn) r->d[r->len++] = 1;
        }
    }
    if (!here) val_drop(a);
    val_drop(b);
    return big_finish(r);
}

PPMP_FN Val val_div(Val a, Val b) { return divide(a, b, false); }
PPMP_FN Val val_mod(Val a, Val b) { return divide(a, b, true); }

/* a * b modulo m without making a large number of a * b if it is one. */
PPMP_FN Val val_small_mul_mod(Val a, Val b, Val m) {
    int64_t x = val_small(a), y = val_small(b), z = val_small(m);
    uint64_t d = (uint64_t)(z < 0 ? -z : z), rem;
    U128 t = (U128)(uint64_t)(x < 0 ? -x : x) * (uint64_t)(y < 0 ? -y : y);
    uint64_t high = (uint64_t)(t >> 64);
    div_two(high < d ? high : high % d, (uint64_t)t, d, &rem);
    if (rem && (x < 0) != (y < 0) != (z < 0)) rem = d - rem;
    return val_of_small(z < 0 ? -(int64_t)rem : (int64_t)rem);
}

PPMP_FN Val val_neg(Val a) {
    if (val_is_small(a)) return val_from_i64(-val_small(a));
    Big *b = val_big(a);
    if (b->refs > 1) {
        Big *r = big_new(b->len);
        memcpy(r->d, big_limbs(b), (size_t)b->len * 8);
        r->len = b->len;
        r->neg = b->neg;
        val_drop(a);
        b = r;
    }
    b->neg ^= 1;
    return big_finish(b);
}

/* And, or and xor on two's complement numbers whose sign bit repeats without
 * end. A negative x has the bits of not(|x| - 1), and so does the result. */
PPMP_HOT uint64_t two_bits(uint64_t a, uint64_t b, int op) { return op == BITS_AND ? a & b : op == BITS_OR ? a | b : a ^ b; }
PPMP_FN Val val_bits(Val a, Val b, int op) {
    if (val_is_small(a) && val_is_small(b)) return val_of_small((int64_t)two_bits((uint64_t)val_small(a), (uint64_t)val_small(b), op));
    uint64_t ta, tb;
    Num na = num_of(a, &ta), nb = num_of(b, &tb);
    if (na.len <= 2 && nb.len <= 2 && !na.neg && !nb.neg) {
        const U128 x = num_two(na), y = num_two(nb);
        return from_two(op == BITS_AND ? x & y : op == BITS_OR ? x | y : x ^ y, false, a, b);
    }
    if (na.len < nb.len) {
        Num tn = na;
        na = nb;
        nb = tn;
        Val tv = a;
        a = b;
        b = tv;
    }
    /* What is over the end of a number that is not below 0 does not matter to an and. */
    uint32_t n = op == BITS_AND && !nb.neg ? nb.len : na.len, i = 0;
    bool here = val_owned(a);
    Big *r = here ? big_room(val_big(a), (uint64_t)n + 1) : big_new((uint64_t)n + 1);
    if (here) na.d = big_limbs(r);
    Limb *d = big_limbs(r);
    r->neg = (uint32_t)two_bits(na.neg, nb.neg, op);
    if (!na.neg && !nb.neg) {
        for (; i < nb.len; i++) d[i] = two_bits(na.d[i], nb.d[i], op);
        if (!here && i < n) memcpy(d + i, na.d + i, (size_t)(n - i) * 8);
    } else {
        const uint64_t flip_a = 0 - (uint64_t)na.neg, flip_b = 0 - (uint64_t)nb.neg, flip = 0 - (uint64_t)r->neg;
        uint64_t borrow_a = na.neg, borrow_b = nb.neg;
        for (; i < n; i++) {
            uint64_t x = na.d[i], y = i < nb.len ? nb.d[i] : 0;
            d[i] = two_bits((x - borrow_a) ^ flip_a, (y - borrow_b) ^ flip_b, op) ^ flip;
            borrow_a &= x == 0;
            borrow_b &= y == 0;
        }
    }
    r->len = n;
    if (r->neg) {
        for (i = 0; i < n && ++d[i] == 0;) i++;
        if (i == n) d[r->len++] = 1;
    }
    if (!here) val_drop(a);
    val_drop(b);
    return big_finish(r);
}

PPMP_FN Val val_and(Val a, Val b) { return val_bits(a, b, BITS_AND); }
PPMP_FN Val val_or(Val a, Val b) { return val_bits(a, b, BITS_OR); }
PPMP_FN Val val_xor(Val a, Val b) { return val_bits(a, b, BITS_XOR); }

PPMP_FN int val_cmp(Val a, Val b) {
    if (val_is_small(a) && val_is_small(b)) {
        int64_t x = val_small(a), y = val_small(b);
        return x < y ? -1 : x > y;
    }
    uint64_t ta, tb;
    Num na = num_of(a, &ta), nb = num_of(b, &tb);
    if (na.neg != nb.neg) return na.neg ? -1 : 1;
    int c = mag_cmp(na.d, na.len, nb.d, nb.len);
    return na.neg ? -c : c;
}

PPMP_FN bool val_eq(Val a, Val b) {
    if (a == b) return true;
    if (val_is_small(a) || val_is_small(b)) return false;
    Big *x = val_big(a), *y = val_big(b);
    if (x->len != y->len || x->neg != y->neg) return false;
    const Limb *p = big_limbs(x), *q = big_limbs(y);
    uint32_t i = 0;
    while (i < x->len && p[i] == q[i]) i++;
    return i == x->len;
}

PPMP_FN uint64_t val_hash(Val v) {
    Big *b = val_big(v);
    const Limb *d = big_limbs(b);
    uint64_t h = b->neg + 1;
    for (uint32_t i = 0; i < b->len; i++) {
        h = (h ^ limb(d + i)) * 0x9e3779b97f4a7c15ull;
        h ^= h >> 32;
    }
    return h;
}

PPMP_FN uint64_t val_bit_len(Val v) {
    if (val_is_small(v)) {
        int64_t s = val_small(v);
        return s ? 64 - (uint64_t)__builtin_clzll(s < 0 ? (uint64_t)0 - (uint64_t)s : (uint64_t)s) : 0;
    }
    Big *b = val_big(v);
    return (uint64_t)b->len * 64 - (uint64_t)__builtin_clzll(big_limbs(b)[b->len - 1]);
}

/* ------------------------------------------------------------------ */
/* Decimal and hexadecimal                                             */
/* ------------------------------------------------------------------ */

#define DEC_DIGITS 19 /* of a limb that holds only whole digits */
#define DEC_LIMB 10000000000000000000u
#ifndef TO_DEC_LIMBS
#define TO_DEC_LIMBS 24
#endif
#ifndef FROM_DEC_LIMBS
#define FROM_DEC_LIMBS 80
#endif

/* Writes the digits of x so that they end at `end`, and at least `least` of
 * them. Returns where they start. */
static char *dec_put(char *end, uint64_t x, int least) {
    static const char pairs[] =
        "00010203040506070809101112131415161718192021222324252627282930313233343536373839"
        "40414243444546474849505152535455565758596061626364656667686970717273747576777879"
        "8081828384858687888990919293949596979899";
    char *s = end;
    while (x >= 100) {
        memcpy(s -= 2, pairs + x % 100 * 2, 2);
        x /= 100;
    }
    if (x >= 10) memcpy(s -= 2, pairs + x * 2, 2);
    else if (x) *--s = (char)('0' + x);
    while (end - s < least) *--s = '0';
    return s;
}

/* The number that n digits make, where n is at most 19. */
static uint64_t dec_digits(const char *s, size_t n) {
    uint64_t x = 0;
    for (; n >= 8; s += 8, n -= 8) { /* eight at once: pairs, fours, all */
        uint64_t w;
        memcpy(&w, s, 8);
        w = (w & 0x0f0f0f0f0f0f0f0f) * (10 << 8 | 1) >> 8;
        w = (w & 0x00ff00ff00ff00ff) * (100 << 16 | 1) >> 16;
        w = (w & 0x0000ffff0000ffff) * ((uint64_t)10000 << 32 | 1) >> 32;
        x = x * 100000000 + w;
    }
    while (n--) x = x * 10 + (uint64_t)(*s++ - '0');
    return x;
}

/* 10^19, its square, the square of that and so on. Long numbers are split at
 * these, so that most of the work is in multiplications. */
typedef struct {
    Limb *d[40];
    uint32_t len[40];
    int n;
} Powers;
static size_t power_digits(int k) { return (size_t)DEC_DIGITS << k; }

static void powers_next(Powers *p) {
    int k = p->n;
    uint32_t len = k ? p->len[k - 1] * 2 : 1;
    p->d[k] = ppmp_alloc((size_t)len * 8);
    if (k) mag_mul(p->d[k], p->d[k - 1], len / 2, p->d[k - 1], len / 2);
    else p->d[0][0] = DEC_LIMB;
    p->len[k] = len; /* what was allocated, and one limb may be 0 */
    p->n++;
}
static uint32_t power_len(const Powers *p, int k) { return mag_trim(p->d[k], p->len[k]); }
static void powers_free(Powers *p) {
    while (p->n--) ppmp_free(p->d[p->n], (size_t)p->len[p->n] * 8);
}

/* Writes a, which this overwrites, so that it ends at `end`. Fills up with
 * zeros to `start` if that is not NULL. a must be below 10^19 squared k times.
 * Returns where the digits start. */
static char *dec_write(Limb *a, uint32_t n, const Powers *p, int k, char *start, char *end) {
    n = mag_trim(a, n);
    if (n >= TO_DEC_LIMBS && k > 0) {
        const Limb *b = p->d[--k];
        uint32_t bn = power_len(p, k);
        if (mag_cmp(a, n, b, bn) < 0) return dec_write(a, n, p, k, start, end);
        size_t size = (size_t)(n - bn + 1) * 8;
        Limb *q = ppmp_alloc(size);
        mag_divmod(q, a, a, n, b, bn);
        char *middle = end - power_digits(k);
        dec_write(a, bn, p, k, middle, end);
        char *s = dec_write(q, n - bn + 1, p, k, start, middle);
        ppmp_free(q, size);
        return s;
    }
    while (n > 0) {
        uint64_t x = mag_div1(a, a, n, DEC_LIMB);
        n = mag_trim(a, n);
        end = dec_put(end, x, n ? DEC_DIGITS : 0);
    }
    if (start && end > start) {
        memset(start, '0', (size_t)(end - start));
        end = start;
    }
    return end;
}

PPMP_FN char *val_to_dec(Val v, size_t *len, size_t *cap) {
    uint64_t tmp;
    Num n = num_of(v, &tmp);
    /* 28 / 93 is a little more than the digits in a bit. */
    size_t size = *cap = (size_t)n.len * 64 * 28 / 93 + 2, work_size = (size_t)n.len * 8;
    char *s = ppmp_alloc(size), *start = s + size;
    if (n.len == 0) {
        *--start = '0';
    } else {
        Limb *work = ppmp_alloc(work_size);
        Powers p;
        p.n = 0;
        if (n.len >= TO_DEC_LIMBS) {
            do powers_next(&p);
            while (power_len(&p, p.n - 1) * 2 - 1 <= n.len);
        }
        memcpy(work, n.d, work_size);
        start = dec_write(work, n.len, &p, p.n, NULL, start);
        ppmp_free(work, work_size);
        powers_free(&p);
    }
    *len = (size_t)(s + size - start);
    memmove(s, start, *len);
    return s;
}

/* Puts the number that n digits make in r, which has room for n / 19 + 2
 * limbs. Returns how many it takes. */
static uint32_t dec_read(Limb *r, const char *s, size_t n, const Powers *p, int k) {
    uint32_t len = 0;
    if (n <= FROM_DEC_LIMBS * DEC_DIGITS) {
        for (size_t take = n % DEC_DIGITS; n; take = DEC_DIGITS) {
            if (!take) continue;
            uint64_t c = mag_mul1(r, r, len, take == DEC_DIGITS ? DEC_LIMB : 1, dec_digits(s, take));
            if (c) r[len++] = c;
            s += take;
            n -= take;
        }
        return len;
    }
    while (power_digits(k) >= n) k--;
    size_t low = power_digits(k), size = ((n - low) / DEC_DIGITS + 2) * 8;
    Limb *high = ppmp_alloc(size);
    uint32_t hn = dec_read(high, s, n - low, p, k), pn = power_len(p, k);
    size_t product = ((size_t)hn + pn + 1) * 8;
    Limb *t = ppmp_alloc(product);
    mag_mul(t, high, hn, p->d[k], pn);
    ppmp_free(high, size);
    t[hn + pn] = 0;
    len = dec_read(r, s + n - low, low, p, k);
    /* A power has at least as many limbs as a number below it. */
    mag_add(t, t, hn + pn + 1, r, len);
    len = mag_trim(t, hn + pn + 1);
    memcpy(r, t, (size_t)len * 8);
    ppmp_free(t, product);
    return len;
}

PPMP_FN Val val_from_dec(const char *digits, size_t n, bool neg) {
    while (n > 1 && digits[0] == '0') {
        digits++;
        n--;
    }
    if (n <= DEC_DIGITS) {
        uint64_t x = dec_digits(digits, n);
        return from_two(x, neg && x, VAL_ZERO, VAL_ZERO);
    }
    Powers p;
    p.n = 0;
    if (n > FROM_DEC_LIMBS * DEC_DIGITS)
        while (power_digits(p.n) < n) powers_next(&p);
    Big *b = big_new((uint64_t)n / DEC_DIGITS + 2);
    b->len = dec_read(b->d, digits, n, &p, p.n - 1);
    b->neg = neg;
    powers_free(&p);
    return big_finish(b);
}

PPMP_FN char *val_to_hex(Val v, size_t *len, size_t *cap) {
    static const char hex[] = "0123456789abcdef";
    uint64_t tmp;
    Num n = num_of(v, &tmp);
    size_t size = 4 + (size_t)n.len * 16;
    char *s = ppmp_alloc(size);
    size_t pos = 0;
    if (n.neg) s[pos++] = '-';
    s[pos++] = '0';
    s[pos++] = 'x';
    if (n.len == 0) s[pos++] = '0';
    bool started = false;
    for (uint32_t i = n.len; i-- > 0;) {
        for (int sh = 60; sh >= 0; sh -= 4) {
            unsigned digit = (n.d[i] >> sh) & 15;
            if (!started && digit == 0) continue;
            started = true;
            s[pos++] = hex[digit];
        }
    }
    *len = pos;
    *cap = size;
    return s;
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

PPMP_FN uint64_t val_text_len(Val t) { return (val_bit_len(t) + 7) / 8; }

PPMP_FN uint8_t val_text_byte(Val t, uint64_t i) {
    uint64_t word;
    const uint8_t *p = val_text_bytes(t, &word);
    return i < (val_is_small(t) ? 8 : (uint64_t)val_big(t)->len * 8) ? p[i] : 0;
}

PPMP_FN void val_text_copy(Val t, uint8_t *out, uint64_t from, size_t n) {
    uint64_t word;
    const uint8_t *p = val_text_bytes(t, &word);
    uint64_t len = val_text_len(t);
    size_t have = from >= len ? 0 : n < len - from ? n : (size_t)(len - from);
    memcpy(out, p + (have ? from : 0), have);
    memset(out + have, 0, n - have);
}

/* At most 8 bytes as a number. */
static uint64_t load_bytes(const uint8_t *p, size_t n) {
    if (n >= 4) {
        uint32_t lo, hi;
        memcpy(&lo, p, 4);
        memcpy(&hi, p + n - 4, 4);
        return lo | (uint64_t)hi << (n - 4) * 8;
    }
    /* Bytes that may be the same, so that the length takes few branches. */
    return n ? p[0] | (uint64_t)p[n / 2] << n / 2 * 8 | (uint64_t)p[n - 1] << (n - 1) * 8 : 0;
}

/* memcpy for a few bytes, without a call. */
static inline void copy_bytes(uint8_t *to, const uint8_t *from, uint64_t n) {
    if (n > 64) {
        memcpy(to, from, (size_t)n);
    } else if (n >= 8) {
        for (uint64_t i = 0; i < n - 8; i += 8) memcpy(to + i, from + i, 8);
        memcpy(to + n - 8, from + n - 8, 8);
    } else {
        for (uint64_t i = 0; i < n; i++) to[i] = from[i];
    }
}

/* Sets the length of b to n bytes from where it starts, with zeros in the
 * rest of the last limb, and makes a value of it. */
static Val big_of_bytes(Big *b, uint64_t n) {
    b->len = (uint32_t)((n + 7) / 8);
    big_limbs(b)[b->len - 1] &= ~(uint64_t)0 >> (0 - n) % 8 * 8;
    return big_finish(b);
}

PPMP_FN Val val_from_bytes(const uint8_t *p, size_t n) {
    while (n > 0 && p[n - 1] == 0) n--;
    if (n <= 8) return val_from_u64(load_bytes(p, n));
    Big *b = big_new((uint64_t)n / 8 + (n % 8 != 0));
    copy_bytes((uint8_t *)b->d, p, n);
    return big_of_bytes(b, n);
}

/* Where the byte c is first in the n bytes of t, or n. */
PPMP_FN uint64_t val_text_find(Val t, uint64_t n, uint8_t c) {
    uint64_t word, i = 0;
    const uint8_t *p = val_text_bytes(t, &word);
    /* Words are short, so the first 32 bytes are searched here. There are
     * always whole limbs. A byte that matches becomes 0, and the lowest 0
     * gets its top bit set by the subtraction. */
    const uint64_t ones = 0x0101010101010101;
    for (; i < n && i < 32; i += 8) {
        uint64_t x = *(const Limb *)(p + i) ^ ones * c;
        x = (x - ones) & ~x & ones << 7;
        if (x) {
            i += (uint64_t)__builtin_ctzll(x) / 8;
            return i < n ? i : n;
        }
    }
    const uint8_t *found = i < n ? memchr(p + i, c, (size_t)(n - i)) : NULL;
    return found ? (uint64_t)(found - p) : n;
}

/* The first n bytes of t as a new text, where n is at most its length. */
static Val text_head(Val t, uint64_t total, uint64_t n) {
    if (n == total) return val_keep(t);
    uint64_t word;
    return val_from_bytes(val_text_bytes(t, &word), (size_t)n);
}

/* The text t, of `total` bytes, without its first `from` bytes. Takes t. */
static Val text_rest(Val t, uint64_t total, uint64_t from) {
    if (from == 0) return t;
    if (from >= total) {
        val_drop(t);
        return VAL_ZERO;
    }
    uint64_t n = total - from;
    if (val_is_small(t)) return val_of_small(val_small(t) >> (from * 8));
    Big *b = val_big(t);
    if (n <= 8 || b->refs > 1) {
        Val r = val_from_bytes((const uint8_t *)big_limbs(b) + from, (size_t)n);
        val_drop(t);
        return r;
    }
    /* Only the start moves, but whole limbs from there on must still fit. */
    if (b->start + from + (n + 7) / 8 * 8 > (uint64_t)b->cap * 8) {
        uint32_t cap = b->cap + 2;
        b = ppmp_realloc(b, big_size(b->cap), big_size(cap));
        b->cap = cap & 0x7fffffffu;
    }
    b->start += (uint32_t)from;
    return big_of_bytes(b, n);
}

/* Splits t, which it takes, after its first `at` bytes and leaves out the
 * next `skip`. The longer part stays where it is if nothing else holds t. */
PPMP_FN Val val_text_split(Val t, uint64_t at, uint64_t skip, Val *rest) {
    uint64_t total = val_text_len(t), from = at + skip;
    if (at > total / 2 && at < total && val_owned(t)) {
        uint64_t word;
        *rest = from < total ? val_from_bytes(val_text_bytes(t, &word) + from, (size_t)(total - from)) : VAL_ZERO;
        /* The text may end in NUL bytes now, which go. */
        return big_of_bytes(val_big(t), at);
    }
    Val first = text_head(t, total, at);
    *rest = text_rest(t, total, from);
    return first;
}

/* The first byte of t is taken off and returned. */
PPMP_FN uint8_t val_text_first(Val *t) {
    uint8_t c;
    if (val_is_small(*t)) {
        c = (uint8_t)val_small(*t);
        *t = val_of_small(val_small(*t) >> 8);
    } else {
        c = *(const uint8_t *)big_limbs(val_big(*t));
        *t = text_rest(*t, val_text_len(*t), 1);
    }
    return c;
}

/* n bytes followed by u, which is not 0. Takes u. */
static Val text_in_front(const uint8_t *p, uint64_t n, Val u) {
    uint64_t un = val_text_len(u), total = n + un, limbs = total / 8 + (total % 8 != 0);
    Big *b;
    if (val_owned(u) && val_big(u)->start >= n &&
        val_big(u)->start - n + limbs * 8 <= (uint64_t)val_big(u)->cap * 8) {
        b = val_big(u);
        b->start -= (uint32_t)n;
    } else {
        /* A text that grows to the front gets half as much space there. */
        uint64_t spare = val_owned(u) && un > n ? total / 16 : 0, word;
        if (limbs + spare + 2 > BIG_MAX_LIMBS) spare = 0;
        b = big_new(limbs + (spare ? spare + 1 : 0));
        /* A limb is left at the end, as whole limbs from any start must fit. */
        if (spare) b->start = (uint32_t)(b->cap - limbs - 1) * 8;
        copy_bytes((uint8_t *)big_limbs(b) + n, val_text_bytes(u, &word), un);
        val_drop(u);
    }
    copy_bytes((uint8_t *)big_limbs(b), p, n);
    return big_of_bytes(b, total);
}

/* t followed by u, which is t + u * 256^len(t). Takes both. */
PPMP_FN Val val_text_join(Val t, Val u) {
    if (val_is_zero(u)) return t;
    if (val_is_zero(t)) return u;
    uint64_t tn = val_text_len(t), un = val_text_len(u), total = tn + un, word;
    if (total <= 7) return val_of_small(val_small(t) | (int64_t)((uint64_t)val_small(u) << (tn * 8)));
    if (total <= 16) {
        uint64_t tt, tu;
        U128 x = num_two(num_of(t, &tt)), y = num_two(num_of(u, &tu));
        /* The bytes of y moved up by tn, in steps of less than a limb. */
        if (tn >= 8) y = (U128)(uint64_t)y << 64;
        int s = (int)(tn % 8 * 8);
        y = (U128)((uint64_t)(y >> 64) << s | (uint64_t)y >> 1 >> (63 - s)) << 64 | (uint64_t)y << s;
        return from_two(x | y, false, t, u);
    }
    if (!val_owned(t) || (val_owned(u) && un > tn)) {
        Val r = text_in_front(val_text_bytes(t, &word), tn, u);
        val_drop(t);
        return r;
    }
    Big *b = big_room(val_big(t), total / 8 + (total % 8 != 0));
    copy_bytes((uint8_t *)big_limbs(b) + tn, val_text_bytes(u, &word), un);
    val_drop(u);
    return big_of_bytes(b, total);
}

/* The byte c followed by rest, which is rest * 256 + c. Unlike a join, this
 * keeps a NUL byte put in front. Takes rest. */
PPMP_FN Val val_text_prepend(Val rest, uint8_t c) {
    if (val_is_small(rest) && val_small(rest) < ((int64_t)1 << 54))
        return val_of_small((val_small(rest) << 8) | c);
    return text_in_front(&c, 1, rest);
}

/* ------------------------------------------------------------------ */
/* Random                                                              */
/* ------------------------------------------------------------------ */

PPMP_FN uint64_t ppmp_threads_seed(uint64_t *state) { return ppmp_draw(state); }
PPMP_FN uint64_t ppmp_thread_rng(uint64_t seed, int64_t thread) {
    uint64_t state = seed ^ (uint64_t)thread * 0xd6e8feb86659fd93ull;
    return ppmp_draw(&state);
}

PPMP_FN Val val_random(uint64_t *state, Val n) {
    Val top = val_sub(val_keep(n), VAL_ONE);
    uint64_t k = val_bit_len(top); /* bits needed for n - 1 */
    val_drop(top);
    if (k == 0) return VAL_ZERO;

    uint64_t limbs = (k + 63) / 64, mask = ~(uint64_t)0 >> (limbs * 64 - k);
    for (;;) {
        Val r;
        if (limbs == 1) {
            r = val_from_u64(ppmp_draw(state) & mask);
        } else {
            Big *b = big_new(limbs);
            /* The first draw is lowest. */
            for (uint64_t i = 0; i < limbs; i++) b->d[i] = ppmp_draw(state);
            b->d[limbs - 1] &= mask;
            b->len = (uint32_t)limbs;
            r = big_finish(b);
        }
        if (val_cmp(r, n) < 0) return r;
        val_drop(r);
    }
}
