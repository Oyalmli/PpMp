/* Values: signed integers of any size, and the text operations on them.
 *
 * Large numbers are kept as a sign and a magnitude in 32-bit limbs, lowest
 * limb first. On every supported machine that is also the order of the bytes
 * of a text, since text keeps its first byte in the lowest digit.
 */
#include "ppmp.h"

#include <string.h>

/* A magnitude and a sign, borrowed from a value. len is 0 for zero. */
typedef struct {
    const uint32_t *d;
    uint32_t len;
    bool neg;
} Num;

#define BIG_MAX_LIMBS 0x40000000u /* 4 GiB of limbs */
#define POLL_LIMBS 64 /* loops over numbers this long call ppmp_poll */

static size_t big_size(uint32_t cap) { return sizeof(Big) + (size_t)cap * 4; }

static Big *big_new(uint64_t cap) {
    if (cap > BIG_MAX_LIMBS || cap > (SIZE_MAX - sizeof(Big)) / 4)
        ppmp_fatal("out of memory");
    if (cap < 2) cap = 2;
    Big *b = ppmp_alloc(big_size((uint32_t)cap));
    b->refs = 1;
    b->len = 0;
    b->cap = (uint32_t)cap;
    b->neg = 0;
    return b;
}

PPMP_FN void ppmp_big_free(Big *b) { ppmp_free(b, big_size(b->cap)); }

/* Turns a freshly built Big into a value: drops leading zero limbs and
 * stores the number small if it fits. */
static Val big_finish(Big *b) {
    uint32_t n = b->len;
    while (n > 0 && b->d[n - 1] == 0) n--;
    b->len = n;
    if (n <= 2) {
        uint64_t m = 0;
        if (n >= 1) m = b->d[0];
        if (n == 2) m |= (uint64_t)b->d[1] << 32;
        if (m <= (uint64_t)VAL_SMALL_MAX + (b->neg ? 1u : 0u)) {
            int64_t s = b->neg ? -(int64_t)m : (int64_t)m;
            ppmp_big_free(b);
            return val_of_small(s);
        }
    }
    if (b->cap > 8 && n < b->cap / 2) {
        b = ppmp_realloc(b, big_size(b->cap), big_size(n));
        b->cap = n;
    }
    return (Val)(uintptr_t)b;
}

static Num num_of(Val v, uint32_t tmp[2]) {
    Num n;
    if (val_is_small(v)) {
        int64_t s = val_small(v);
        uint64_t m = s < 0 ? (uint64_t)0 - (uint64_t)s : (uint64_t)s;
        tmp[0] = (uint32_t)m;
        tmp[1] = (uint32_t)(m >> 32);
        n.d = tmp;
        n.len = tmp[1] ? 2 : (tmp[0] ? 1 : 0);
        n.neg = s < 0;
    } else {
        Big *b = val_big(v);
        n.d = b->d;
        n.len = b->len;
        n.neg = b->neg != 0;
    }
    return n;
}

PPMP_FN Val val_from_i64(int64_t n) {
    if (n >= VAL_SMALL_MIN && n <= VAL_SMALL_MAX) return val_of_small(n);
    uint64_t m = n < 0 ? (uint64_t)0 - (uint64_t)n : (uint64_t)n;
    Big *b = big_new(2);
    b->d[0] = (uint32_t)m;
    b->d[1] = (uint32_t)(m >> 32);
    b->len = 2;
    b->neg = n < 0;
    return (Val)(uintptr_t)b;
}

PPMP_FN Val val_from_u64(uint64_t n) {
    if (n <= (uint64_t)VAL_SMALL_MAX) return val_of_small((int64_t)n);
    Big *b = big_new(2);
    b->d[0] = (uint32_t)n;
    b->d[1] = (uint32_t)(n >> 32);
    b->len = 2;
    return (Val)(uintptr_t)b;
}

PPMP_FN bool val_to_i64(Val v, int64_t *out) {
    if (val_is_small(v)) {
        *out = val_small(v);
        return true;
    }
    Big *b = val_big(v);
    if (b->len > 2) return false;
    uint64_t m = b->d[0];
    if (b->len == 2) m |= (uint64_t)b->d[1] << 32;
    if (b->neg) {
        if (m > (uint64_t)1 << 63) return false;
        *out = (int64_t)((uint64_t)0 - m);
    } else {
        if (m > (uint64_t)INT64_MAX) return false;
        *out = (int64_t)m;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Magnitudes                                                          */
/* ------------------------------------------------------------------ */

static int mag_cmp(const uint32_t *a, uint32_t an, const uint32_t *b,
                   uint32_t bn) {
    if (an != bn) return an < bn ? -1 : 1;
    for (uint32_t i = an; i-- > 0;)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* r = a + b, where an >= bn. r gets an + 1 limbs. */
static void mag_add(uint32_t *r, const uint32_t *a, uint32_t an,
                    const uint32_t *b, uint32_t bn) {
    uint64_t c = 0;
    uint32_t i = 0;
    /* Two limbs at a time for as long as there are two in both. */
    for (; i + 2 <= bn; i += 2) {
        uint64_t x, y;
        memcpy(&x, a + i, 8);
        memcpy(&y, b + i, 8);
        x += c;
        c = x < c;
        x += y;
        c += x < y;
        memcpy(r + i, &x, 8);
    }
    for (; i < bn; i++) {
        c += (uint64_t)a[i] + b[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
    for (; i < an; i++) {
        c += a[i];
        r[i] = (uint32_t)c;
        c >>= 32;
    }
    r[an] = (uint32_t)c;
}

/* r = a - b, where a >= b. r gets an limbs. */
static void mag_sub(uint32_t *r, const uint32_t *a, uint32_t an,
                    const uint32_t *b, uint32_t bn) {
    uint64_t borrow = 0;
    uint32_t i;
    for (i = 0; i < bn; i++) {
        uint64_t t = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)t;
        borrow = (t >> 32) & 1;
    }
    for (; i < an; i++) {
        uint64_t t = (uint64_t)a[i] - borrow;
        r[i] = (uint32_t)t;
        borrow = (t >> 32) & 1;
    }
}

/* r = a * b. r gets an + bn limbs and must not overlap a or b. */
static void mag_mul(uint32_t *r, const uint32_t *a, uint32_t an,
                    const uint32_t *b, uint32_t bn) {
    if (an > bn) { /* the long one goes in the inner loop */
        const uint32_t *t = a;
        uint32_t tn = an;
        a = b, an = bn;
        b = t, bn = tn;
    }
    memset(r, 0, ((size_t)an + bn) * 4);
#if defined(__SIZEOF_INT128__) && !defined(__wasm__)
    /* Two limbs of a times two limbs of b for as long as both have two. */
    for (; an >= 2 && bn >= 2; a += 2, an -= 2, r += 2) {
        uint64_t x, carry = 0;
        memcpy(&x, a, 8);
        if (bn >= POLL_LIMBS) ppmp_poll();
        uint32_t j = 0;
        for (; j + 2 <= bn; j += 2) {
            uint64_t y, z;
            memcpy(&y, b + j, 8);
            memcpy(&z, r + j, 8);
            __extension__ unsigned __int128 t = (unsigned __int128)x * y + z + carry;
            z = (uint64_t)t;
            carry = (uint64_t)(t >> 64);
            memcpy(r + j, &z, 8);
        }
        if (j < bn) { /* the last limb of b, and three limbs of r */
            __extension__ unsigned __int128 t = (unsigned __int128)x * b[j] + r[j] + carry;
            r[j] = (uint32_t)t;
            carry = (uint64_t)(t >> 32);
            j++;
        }
        memcpy(r + j, &carry, 8);
    }
#endif
    for (uint32_t i = 0; i < an; i++) {
        uint64_t ai = a[i], carry = 0;
        if (!ai) continue;
        if (bn >= POLL_LIMBS) ppmp_poll();
        for (uint32_t j = 0; j < bn; j++) {
            uint64_t t = ai * b[j] + r[i + j] + carry;
            r[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        r[i + bn] = (uint32_t)carry;
    }
}

/* q = a / d and returns a % d. q may be a. */
static uint32_t mag_divmod1(uint32_t *q, const uint32_t *a, uint32_t an,
                            uint32_t d) {
    uint64_t rem = 0;
    for (uint32_t i = an; i-- > 0;) {
        uint64_t cur = (rem << 32) | a[i];
        q[i] = (uint32_t)(cur / d);
        rem = cur % d;
    }
    return (uint32_t)rem;
}

/* Knuth's Algorithm D. Divides u (m limbs) by v (n limbs), where n >= 2,
 * m >= n and the top limb of v is not 0. q gets m - n + 1 limbs and r gets n.
 * un (m + 1 limbs) and vn (n limbs) are scratch space. */
static void mag_divmod(uint32_t *q, uint32_t *r, const uint32_t *u, uint32_t m,
                       const uint32_t *v, uint32_t n, uint32_t *un,
                       uint32_t *vn) {
    const uint64_t base = (uint64_t)1 << 32;
    int s = __builtin_clz(v[n - 1]);
    uint32_t i;

    /* Shift both left so the top bit of the divisor is set. The casts to 64
     * bits make a shift by 32 well defined when s is 0. */
    for (i = n - 1; i > 0; i--)
        vn[i] = (v[i] << s) | (uint32_t)((uint64_t)v[i - 1] >> (32 - s));
    vn[0] = v[0] << s;
    un[m] = (uint32_t)((uint64_t)u[m - 1] >> (32 - s));
    for (i = m - 1; i > 0; i--)
        un[i] = (u[i] << s) | (uint32_t)((uint64_t)u[i - 1] >> (32 - s));
    un[0] = u[0] << s;

    for (uint32_t j = m - n + 1; j-- > 0;) {
        if (n >= POLL_LIMBS) ppmp_poll();
        /* Estimate one limb of the quotient from the top limbs. */
        uint64_t num = ((uint64_t)un[j + n] << 32) | un[j + n - 1];
        uint64_t qhat = num / vn[n - 1];
        uint64_t rhat = num % vn[n - 1];
        while (qhat >= base ||
               qhat * vn[n - 2] > ((rhat << 32) | un[j + n - 2])) {
            qhat--;
            rhat += vn[n - 1];
            if (rhat >= base) break;
        }

        /* Multiply and subtract. */
        int64_t borrow = 0, t;
        for (i = 0; i < n; i++) {
            uint64_t p = qhat * vn[i];
            t = (int64_t)un[i + j] - borrow - (int64_t)(p & 0xffffffffu);
            un[i + j] = (uint32_t)t;
            borrow = (int64_t)(p >> 32) - (t >> 32);
        }
        t = (int64_t)un[j + n] - borrow;
        un[j + n] = (uint32_t)t;

        /* The estimate was one too high: add the divisor back. */
        if (t < 0) {
            qhat--;
            uint64_t carry = 0;
            for (i = 0; i < n; i++) {
                carry += (uint64_t)un[i + j] + vn[i];
                un[i + j] = (uint32_t)carry;
                carry >>= 32;
            }
            un[j + n] += (uint32_t)carry;
        }
        q[j] = (uint32_t)qhat;
    }

    for (i = 0; i < n - 1; i++)
        r[i] = (un[i] >> s) | (uint32_t)((uint64_t)un[i + 1] << (32 - s));
    r[n - 1] = un[n - 1] >> s;
}

/* ------------------------------------------------------------------ */
/* Arithmetic                                                          */
/* ------------------------------------------------------------------ */

static Val num_add(Num a, Num b) {
    if (a.neg == b.neg) {
        if (a.len < b.len) {
            Num t = a;
            a = b;
            b = t;
        }
        Big *r = big_new((uint64_t)a.len + 1);
        mag_add(r->d, a.d, a.len, b.d, b.len);
        r->len = a.len + 1;
        r->neg = a.neg;
        return big_finish(r);
    }
    int c = mag_cmp(a.d, a.len, b.d, b.len);
    if (c == 0) return VAL_ZERO;
    if (c < 0) {
        Num t = a;
        a = b;
        b = t;
    }
    Big *r = big_new(a.len);
    mag_sub(r->d, a.d, a.len, b.d, b.len);
    r->len = a.len;
    r->neg = a.neg;
    return big_finish(r);
}

PPMP_FN Val val_add(Val a, Val b) {
    if (val_is_small(a) && val_is_small(b))
        return val_from_i64(val_small(a) + val_small(b));
    uint32_t ta[2], tb[2];
    return num_add(num_of(a, ta), num_of(b, tb));
}

PPMP_FN Val val_sub(Val a, Val b) {
    if (val_is_small(a) && val_is_small(b))
        return val_from_i64(val_small(a) - val_small(b));
    uint32_t ta[2], tb[2];
    Num nb = num_of(b, tb);
    if (nb.len) nb.neg = !nb.neg;
    return num_add(num_of(a, ta), nb);
}

PPMP_FN Val val_mul(Val a, Val b) {
    if (val_is_small(a) && val_is_small(b)) {
        int64_t r;
        if (!__builtin_mul_overflow(val_small(a), val_small(b), &r))
            return val_from_i64(r);
    }
    uint32_t ta[2], tb[2];
    Num na = num_of(a, ta), nb = num_of(b, tb);
    if (na.len == 0 || nb.len == 0) return VAL_ZERO;
    Big *r = big_new((uint64_t)na.len + nb.len);
    mag_mul(r->d, na.d, na.len, nb.d, nb.len);
    r->len = na.len + nb.len;
    r->neg = na.neg != nb.neg;
    return big_finish(r);
}

static uint32_t mag_trim(const uint32_t *d, uint32_t n) {
    while (n > 0 && d[n - 1] == 0) n--;
    return n;
}

PPMP_FN void val_divmod(Val a, Val b, Val *q, Val *r) {
    if (val_is_small(a) && val_is_small(b)) {
        int64_t x = val_small(a), y = val_small(b);
        int64_t qq = x / y, rr = x % y;
        if (rr != 0 && (rr < 0) != (y < 0)) {
            qq -= 1;
            rr += y;
        }
        if (q) *q = val_from_i64(qq);
        if (r) *r = val_of_small(rr);
        return;
    }

    uint32_t ta[2], tb[2];
    Num na = num_of(a, ta), nb = num_of(b, tb);

    /* Divide the magnitudes: |a| = |b| * qm + rm. qm has room for one more
     * limb, in case 1 is added to it below. */
    Big *qm, *rm;
    if (mag_cmp(na.d, na.len, nb.d, nb.len) < 0) {
        qm = big_new(2);
        rm = big_new(na.len);
        if (na.len) memcpy(rm->d, na.d, (size_t)na.len * 4);
        rm->len = na.len;
    } else if (nb.len == 1) {
        qm = big_new((uint64_t)na.len + 1);
        rm = big_new(2);
        rm->d[0] = mag_divmod1(qm->d, na.d, na.len, nb.d[0]);
        rm->len = 1;
        qm->len = na.len;
    } else {
        uint32_t qn = na.len - nb.len + 1;
        qm = big_new((uint64_t)qn + 1);
        rm = big_new(nb.len);
        size_t scratch = ((size_t)na.len + 1 + nb.len) * 4;
        uint32_t *un = ppmp_alloc(scratch);
        mag_divmod(qm->d, rm->d, na.d, na.len, nb.d, nb.len, un,
                   un + na.len + 1);
        ppmp_free(un, scratch);
        qm->len = qn;
        rm->len = nb.len;
    }
    qm->len = mag_trim(qm->d, qm->len);
    rm->len = mag_trim(rm->d, rm->len);

    /* Round towards negative infinity, so the remainder gets the sign of b. */
    if (na.neg == nb.neg) {
        rm->neg = nb.neg;
    } else if (rm->len == 0) {
        qm->neg = 1;
    } else {
        /* q = -(qm + 1) and r = |b| - rm, with the sign of b. */
        uint32_t i = 0;
        while (i < qm->len && ++qm->d[i] == 0) i++;
        if (i == qm->len) qm->d[qm->len++] = 1;
        qm->neg = 1;
        Big *adj = big_new(nb.len);
        mag_sub(adj->d, nb.d, nb.len, rm->d, rm->len);
        adj->len = nb.len;
        adj->neg = nb.neg;
        ppmp_big_free(rm);
        rm = adj;
    }

    if (q) *q = big_finish(qm);
    else ppmp_big_free(qm);
    if (r) *r = big_finish(rm);
    else ppmp_big_free(rm);
}

PPMP_FN Val val_neg(Val a) {
    if (val_is_small(a)) return val_from_i64(-val_small(a));
    Big *b = val_big(a);
    Big *r = big_new(b->len);
    memcpy(r->d, b->d, (size_t)b->len * 4);
    r->len = b->len;
    r->neg = !b->neg;
    return big_finish(r);
}

/* Xor on two's complement numbers whose sign bit repeats without end. A
 * negative x has the bits of not(|x| - 1), and not(p) xor q = not(p xor q),
 * so the work is done on |x| - 1 and the result is negated back if exactly
 * one operand was negative. */
PPMP_FN Val val_xor(Val a, Val b) {
    if (val_is_small(a) && val_is_small(b))
        return val_of_small(val_small(a) ^ val_small(b));
    uint32_t ta[2], tb[2];
    Num na = num_of(a, ta), nb = num_of(b, tb);
    uint32_t n = na.len > nb.len ? na.len : nb.len;
    Big *r = big_new((uint64_t)n + 1);
    uint64_t borrow_a = na.neg, borrow_b = nb.neg;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t x = (uint64_t)(i < na.len ? na.d[i] : 0) - borrow_a;
        uint64_t y = (uint64_t)(i < nb.len ? nb.d[i] : 0) - borrow_b;
        borrow_a = (x >> 32) & 1;
        borrow_b = (y >> 32) & 1;
        r->d[i] = (uint32_t)x ^ (uint32_t)y;
    }
    r->len = n;
    if (na.neg != nb.neg) {
        uint32_t i = 0;
        while (i < n && ++r->d[i] == 0) i++;
        if (i == n) r->d[r->len++] = 1;
        r->neg = 1;
    }
    return big_finish(r);
}

PPMP_FN int val_cmp(Val a, Val b) {
    if (val_is_small(a) && val_is_small(b)) {
        int64_t x = val_small(a), y = val_small(b);
        return x < y ? -1 : x > y;
    }
    uint32_t ta[2], tb[2];
    Num na = num_of(a, ta), nb = num_of(b, tb);
    if (na.neg != nb.neg) return na.neg ? -1 : 1;
    int c = mag_cmp(na.d, na.len, nb.d, nb.len);
    return na.neg ? -c : c;
}

PPMP_FN bool val_eq(Val a, Val b) {
    if (a == b) return true;
    if (val_is_small(a) || val_is_small(b)) return false;
    return val_cmp(a, b) == 0;
}

PPMP_FN uint64_t val_bit_len(Val v) {
    uint32_t tmp[2];
    Num n = num_of(v, tmp);
    if (n.len == 0) return 0;
    return (uint64_t)(n.len - 1) * 32 + (32 - __builtin_clz(n.d[n.len - 1]));
}

/* ------------------------------------------------------------------ */
/* Decimal and hexadecimal                                             */
/* ------------------------------------------------------------------ */

PPMP_FN char *val_to_dec(Val v, size_t *len, size_t *cap) {
    uint32_t tmp[2];
    Num n = num_of(v, tmp);
    if (n.len == 0) {
        char *s = ppmp_alloc(*cap = 1);
        s[0] = '0';
        *len = 1;
        return s;
    }
    /* 32 bits are at most 10 decimal digits. Peel off nine digits at a time
     * from the low end and fill the buffer from the back. */
    size_t size = (size_t)n.len * 10;
    size_t work_size = (size_t)n.len * 4;
    char *s = ppmp_alloc(size);
    uint32_t *work = ppmp_alloc(work_size);
    memcpy(work, n.d, work_size);
    uint32_t wn = n.len;
    size_t pos = size;
    while (wn > 0) {
        if (wn >= POLL_LIMBS) ppmp_poll();
        uint32_t chunk = mag_divmod1(work, work, wn, 1000000000u);
        wn = mag_trim(work, wn);
        for (int i = 0; i < 9; i++) {
            if (wn == 0 && chunk == 0) break;
            s[--pos] = (char)('0' + chunk % 10);
            chunk /= 10;
        }
    }
    ppmp_free(work, work_size);
    *len = size - pos;
    memmove(s, s + pos, *len);
    *cap = size;
    return s;
}

PPMP_FN Val val_from_dec(const char *digits, size_t n, bool neg) {
    while (n > 1 && digits[0] == '0') {
        digits++;
        n--;
    }
    if (n <= 18) {
        int64_t x = 0;
        for (size_t i = 0; i < n; i++) x = x * 10 + (digits[i] - '0');
        return val_of_small(neg ? -x : x);
    }
    /* Nine digits are less than 2^32, so they never need more than a limb. */
    Big *b = big_new((uint64_t)n / 9 + 2);
    uint32_t len = 0;
    size_t i = 0, take = n % 9 ? n % 9 : 9;
    while (i < n) {
        uint32_t chunk = 0;
        for (size_t k = 0; k < take; k++) chunk = chunk * 10 + (uint32_t)(digits[i + k] - '0');
        i += take;
        take = 9;
        if (len >= POLL_LIMBS) ppmp_poll();
        uint64_t carry = chunk;
        for (uint32_t k = 0; k < len; k++) {
            carry += (uint64_t)b->d[k] * 1000000000u;
            b->d[k] = (uint32_t)carry;
            carry >>= 32;
        }
        if (carry) b->d[len++] = (uint32_t)carry;
    }
    b->len = len;
    b->neg = neg;
    return big_finish(b);
}

PPMP_FN char *val_to_hex(Val v, size_t *len, size_t *cap) {
    static const char hex[] = "0123456789abcdef";
    uint32_t tmp[2];
    Num n = num_of(v, tmp);
    size_t size = 4 + (size_t)n.len * 8;
    char *s = ppmp_alloc(size);
    size_t pos = 0;
    if (n.neg) s[pos++] = '-';
    s[pos++] = '0';
    s[pos++] = 'x';
    if (n.len == 0) s[pos++] = '0';
    bool started = false;
    for (uint32_t i = n.len; i-- > 0;) {
        for (int sh = 28; sh >= 0; sh -= 4) {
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
    if (val_is_small(t))
        return i < 8 ? (uint8_t)((uint64_t)val_small(t) >> (i * 8)) : 0;
    Big *b = val_big(t);
    if (i >> 2 >= b->len) return 0;
    return (uint8_t)(b->d[i >> 2] >> ((i & 3) * 8));
}

PPMP_FN void val_text_copy(Val t, uint8_t *out, uint64_t from, size_t n) {
    uint64_t word;
    const uint8_t *p = val_text_bytes(t, &word);
    uint64_t len = val_text_len(t);
    size_t have = from >= len ? 0 : n < len - from ? n : (size_t)(len - from);
    memcpy(out, p + (have ? from : 0), have);
    memset(out + have, 0, n - have);
}

PPMP_FN Val val_from_bytes(const uint8_t *p, size_t n) {
    while (n > 0 && p[n - 1] == 0) n--;
    if (n <= 7) {
        uint64_t x = 0;
        for (size_t i = 0; i < n; i++) x |= (uint64_t)p[i] << (i * 8);
        return val_of_small((int64_t)x);
    }
    uint64_t limbs = ((uint64_t)n + 3) / 4;
    Big *b = big_new(limbs);
    b->d[limbs - 1] = 0;
    memcpy(b->d, p, n);
    b->len = (uint32_t)limbs;
    return big_finish(b);
}

/* Bytes from..from+count-1 of t as a new text. */
PPMP_FN Val val_text_sub(Val t, uint64_t from, uint64_t count) {
    uint64_t total = val_text_len(t);
    if (from >= total || count == 0) return VAL_ZERO;
    if (count > total - from) count = total - from;
    if (from == 0 && count == total) return val_keep(t);
    if (val_is_small(t)) {
        uint64_t x = (uint64_t)val_small(t) >> (from * 8);
        if (count < 8) x &= ((uint64_t)1 << (count * 8)) - 1;
        return val_of_small((int64_t)x);
    }
    return val_from_bytes((const uint8_t *)val_big(t)->d + from, (size_t)count);
}

/* The text t without its first `from` bytes. Takes t, and shortens it where it
 * is if nothing else holds it. */
PPMP_FN Val val_text_rest(Val t, uint64_t from) {
    uint64_t total = val_text_len(t);
    if (from == 0) return t;
    if (val_is_small(t) || from >= total || total - from <= 7 || val_big(t)->refs > 1) {
        Val r = from < total ? val_text_sub(t, from, total - from) : VAL_ZERO;
        val_drop(t);
        return r;
    }
    Big *b = val_big(t);
    uint8_t *p = (uint8_t *)b->d;
    size_t n = (size_t)(total - from), limbs = (n + 3) / 4;
    memmove(p, p + from, n);
    memset(p + n, 0, limbs * 4 - n);
    b->len = (uint32_t)limbs;
    return big_finish(b);
}

/* t followed by u, which is t + u * 256^len(t). */
PPMP_FN Val val_text_join(Val t, Val u) {
    uint64_t tl = val_text_len(t), ul = val_text_len(u);
    if (ul == 0) return val_keep(t);
    if (tl == 0) return val_keep(u);
    uint64_t total = tl + ul;
    if (total <= 7)
        return val_of_small(val_small(t) | (int64_t)((uint64_t)val_small(u) << (tl * 8)));
    uint32_t tt[2], tu[2];
    Num nt = num_of(t, tt), nu = num_of(u, tu);
    uint64_t limbs = (total + 3) / 4;
    Big *r = big_new(limbs);
    memset(r->d, 0, (size_t)limbs * 4);
    memcpy(r->d, nt.d, (size_t)nt.len * 4);
    uint64_t off = tl >> 2;
    unsigned sh = (unsigned)(tl & 3) * 8;
    for (uint32_t i = 0; i < nu.len; i++) {
        r->d[off + i] |= nu.d[i] << sh;
        if (sh && off + i + 1 < limbs) r->d[off + i + 1] |= nu.d[i] >> (32 - sh);
    }
    r->len = (uint32_t)limbs;
    return big_finish(r);
}

/* The byte c followed by rest, which is rest * 256 + c. Unlike a join, this
 * keeps a NUL byte put in front. */
PPMP_FN Val val_text_prepend(Val rest, uint8_t c) {
    if (val_is_small(rest) && val_small(rest) < ((int64_t)1 << 54))
        return val_of_small((val_small(rest) << 8) | c);
    uint32_t tmp[2];
    Num n = num_of(rest, tmp);
    Big *r = big_new((uint64_t)n.len + 1);
    uint32_t carry = c;
    for (uint32_t i = 0; i < n.len; i++) {
        r->d[i] = (n.d[i] << 8) | carry;
        carry = n.d[i] >> 24;
    }
    r->d[n.len] = carry;
    r->len = n.len + 1;
    return big_finish(r);
}

/* ------------------------------------------------------------------ */
/* Random                                                              */
/* ------------------------------------------------------------------ */

static uint64_t splitmix64(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

PPMP_FN Val val_random(uint64_t *state, Val n) {
    Val top = val_sub(n, VAL_ONE);
    uint64_t k = val_bit_len(top); /* bits needed for n - 1 */
    val_drop(top);
    if (k == 0) return VAL_ZERO;

    if (k <= 64) {
        uint64_t mask = k == 64 ? ~(uint64_t)0 : ((uint64_t)1 << k) - 1;
        for (;;) {
            Val r = val_from_u64(splitmix64(state) & mask);
            if (val_cmp(r, n) < 0) return r;
            val_drop(r);
        }
    }

    uint64_t limbs = (k + 63) / 64 * 2;
    for (;;) {
        Big *b = big_new(limbs);
        for (uint64_t i = 0; i < limbs; i += 2) {
            uint64_t x = splitmix64(state); /* the first draw is lowest */
            b->d[i] = (uint32_t)x;
            b->d[i + 1] = (uint32_t)(x >> 32);
        }
        for (uint64_t i = k / 32; i < limbs; i++) {
            uint64_t keep = k > i * 32 ? k - i * 32 : 0; /* bits kept in limb i */
            if (keep < 32) b->d[i] &= ((uint32_t)1 << keep) - 1;
        }
        b->len = (uint32_t)limbs;
        Val r = big_finish(b);
        if (val_cmp(r, n) < 0) return r;
        val_drop(r);
    }
}
