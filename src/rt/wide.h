/* ---- numbers of up to 127 bits in the fast version ---- */

/* The fast version of a compiled function has these where a number most likely
 * does not stay small: a product before `%` or `/`, and what is computed with
 * constants above 2^62, as in many hashes and random generators. */
__extension__ typedef __int128 Wide;

PPMP_HOT Wide n_word(Val v) { return val_small(v); }
PPMP_HOT Wide n_const(uint64_t high, uint64_t low) { return (Wide)((U128)high << 64 | low); }

PPMP_HOT bool n_fits(Val v) {
    if (val_is_small(v)) return true;
    const Big *b = val_big(v);
    return b->len == 1 || (b->len == 2 && t_eight((const uint8_t *)b->d + b->start + 8) >> 63 == 0);
}
PPMP_HOT Wide n_look(Val v) { /* does not take v */
    if (val_is_small(v)) return val_small(v);
    const Big *b = val_big(v);
    const uint8_t *p = (const uint8_t *)b->d + b->start;
    Wide a = n_const(b->len > 1 ? t_eight(p + 8) : 0, t_eight(p));
    return b->neg ? -a : a;
}
PPMP_HOT Wide n_of(Val v) {
    Wide a = n_look(v);
    val_drop(v);
    return a;
}
#define n_get(mp, out) n_get_as(mp, out, CELLS_HERE)
PPMP_HOT bool n_get_as(int64_t mp, Wide *out, int kind) {
    Val v = tape_get_as(&R.tape, mp, kind);
    if (!n_fits(v)) return false;
    *out = n_look(v);
    return true;
}

PPMP_HOT bool n_small(Wide a, Val *out) {
    int64_t n = (int64_t)a;
    if (n != a || n > VAL_SMALL_MAX || n < VAL_SMALL_MIN) return false;
    *out = val_of_small(n);
    return true;
}
__attribute__((noinline)) PPMP_FN Val n_value(Wide a) {
    return from_two(a < 0 ? (U128)0 - (U128)a : (U128)a, a < 0, VAL_ZERO, VAL_ZERO);
}
PPMP_HOT Val n_val(Wide a) {
    Val v;
    return n_small(a, &v) ? v : n_value(a);
}
/* Stores it in the cell at mp, in the Big that is there if there is one. */
#define n_store(mp, a) n_store_as(mp, a, CELLS_HERE)
PPMP_HOT void n_store_as(int64_t mp, Wide a, int kind) {
    Val v, old = tape_get_as(&R.tape, mp, kind);
    if (n_small(a, &v)) {
        tape_set_as(&R.tape, mp, v, kind);
    } else if (!PPMP_WORDS && !val_is_small(old) && val_big(old)->refs == 1 && val_big(old)->cap <= 8) {
        Big *b = val_big(old);
        U128 m = a < 0 ? (U128)0 - (U128)a : (U128)a;
        b->start = 0;
        b->d[0] = (uint64_t)m;
        b->d[1] = (uint64_t)(m >> 64);
        b->len = b->d[1] ? 2 : 1;
        b->neg = a < 0;
    } else {
        tape_set_as(&R.tape, mp, n_value(a), kind);
    }
}

/* For a cell that only gets numbers from 0 to 2^64 - 1. */
PPMP_HOT uint64_t n_word_of(Val v) {
    SURE(n_fits(v) && n_look(v) >= 0 && n_look(v) >> 64 == 0);
    return (uint64_t)n_of(v);
}
/* A cell that is a C variable of the type Wide, with a Val beside it for what does not fit.
 * Then it is N_FAR. A few numbers next to that count as too long, which makes the test shorter. */
#define N_FAR ((Wide)((U128)1 << 127))
PPMP_HOT bool n_is_far(Wide a) { return (int64_t)(uint64_t)((U128)a >> 64) == INT64_MIN; }
#define OWN_GET(name) (n_is_far(name##_w) ? val_keep(name) : n_val(name##_w))
#define OWN_SET_WIDE(name, val)                                                  \
    do {                                                                         \
        const Val new_ = (val);                                                  \
        const bool fits_ = n_fits(new_) && !n_is_far(n_look(new_));              \
        name##_w = fits_ ? n_look(new_) : N_FAR;                                 \
        val_drop(name);                                                          \
        (name) = VAL_ZERO;                                                       \
        if (fits_) val_drop(new_);                                               \
        else (name) = new_;                                                      \
    } while (0)

#if PPMP_WORDS
/* The same for a tape of words, as a_get and a_set are for small numbers. */
PPMP_HOT bool a_get_word(Near *cell0, int64_t mp, uint32_t *room, Wide *out) {
    PPMP_ON_TAPE(mp, mp);
    if (!IN_ROOM(mp, *room)) {
        *room = R.tape.nleast;
        return n_get(mp, out);
    }
    *out = cell0[mp];
    return true;
}
PPMP_HOT void a_set_word(Near *cell0, int64_t mp, Wide a, uint32_t *room) {
    PPMP_ON_TAPE(mp, mp);
    SURE((U128)a >> 64 == 0);
    if (!IN_ROOM(mp, *room)) {
        n_store(mp, a);
        *room = R.tape.nleast;
        return;
    }
    cell0[mp] = (uint64_t)a;
}
PPMP_HOT Wide u_get_word(Near *cell0, int64_t mp) {
    PPMP_ON_TAPE(mp, mp);
    SURE(tape_in_window(&R.tape, mp));
    return cell0[mp];
}
PPMP_HOT void u_set_word(Near *cell0, int64_t mp, Wide a) {
    PPMP_ON_TAPE(mp, mp);
    SURE(tape_in_window(&R.tape, mp) && (U128)a >> 64 == 0);
    cell0[mp] = (uint64_t)a;
}
#endif

/* `out` is often where a or b came from, and the slow version goes on from there
 * if the result is too long. So nothing is stored then. */
PPMP_HOT bool n_add(Wide a, Wide b, Wide *out) {
    Wide sum;
    if (__builtin_add_overflow(a, b, &sum)) return false;
    *out = sum;
    return true;
}
PPMP_HOT bool n_sub(Wide a, Wide b, Wide *out) {
    Wide rest;
    if (__builtin_sub_overflow(a, b, &rest)) return false;
    *out = rest;
    return true;
}
__attribute__((noinline)) PPMP_FN bool n_mul_far(Wide a, Wide b, Wide *out) {
    U128 x = a < 0 ? (U128)0 - (U128)a : (U128)a, y = b < 0 ? (U128)0 - (U128)b : (U128)b;
    uint64_t xh = (uint64_t)(x >> 64), yh = (uint64_t)(y >> 64);
    if (xh && yh) return false;
    U128 low = (U128)(uint64_t)x * (uint64_t)y, high = (U128)(xh ? xh : yh) * (uint64_t)(xh ? y : x);
    if (high >> 63 || (low >> 64) + high >> 63) return false;
    low += high << 64;
    *out = (a < 0) != (b < 0) ? -(Wide)low : (Wide)low;
    return true;
}
PPMP_HOT bool n_mul(Wide a, Wide b, Wide *out) {
    if (__builtin_expect((int64_t)a != a || (int64_t)b != b, 0)) return n_mul_far(a, b, out);
    *out = (Wide)(int64_t)a * (int64_t)b;
    return true;
}
/* For where only the low bits of the result matter in the end. */
PPMP_HOT Wide n_add_low(Wide a, Wide b) { return (Wide)((U128)a + (U128)b); }
PPMP_HOT Wide n_sub_low(Wide a, Wide b) { return (Wide)((U128)a - (U128)b); }
PPMP_HOT Wide n_mul_low(Wide a, Wide b) { return (Wide)((U128)a * (U128)b); }

/* Divides the magnitude of a, and rounds down like all of PPMP. d is above 0. */
__attribute__((noinline)) PPMP_FN Wide n_div_far(Wide a, U128 d) {
    if (a >= 0) return (Wide)((U128)a / d);
    return -(Wide)(((U128)0 - (U128)a + d - 1) / d);
}
PPMP_HOT Wide n_div(Wide a, U128 d) {
    int64_t n = (int64_t)a;
    if (__builtin_expect(n != a || d >> 63, 0)) return n_div_far(a, d);
    int64_t turn = n >> 63;
    return (Wide)((int64_t)((uint64_t)(n ^ turn) / (uint64_t)d) ^ turn);
}
__attribute__((noinline)) PPMP_FN U128 n_mod_far(Wide a, U128 d) {
    U128 r = (a < 0 ? (U128)0 - (U128)a : (U128)a) % d;
    return a < 0 && r ? d - r : r;
}
/* The remainder for a d that the C compiler can see. v is the reciprocal of
 * d << s, which has its top bit set. */
PPMP_HOT uint64_t n_mod(Wide a, uint64_t d, uint64_t v, int s) {
    int64_t n = (int64_t)a;
    if (n == a && d >> 63 == 0) {
        int64_t turn = n >> 63, q = (int64_t)((uint64_t)(n ^ turn) / d) ^ turn;
        return (uint64_t)n - (uint64_t)q * d;
    }
    uint64_t high = (uint64_t)((U128)a >> 64), low = (uint64_t)a, r;
    if (__builtin_expect(high >= d, 0)) return (uint64_t)n_mod_far(a, d); /* a negative one too */
    div_by(high << s | low >> 1 >> (63 - s), low << s, d << s, v, &r);
    return r >> s;
}
/* The same for one that only the running program knows. It must be above 0. */
PPMP_HOT Val n_mod_by(Wide a, int64_t d) {
    int64_t n = (int64_t)a;
    if (n == a) {
        int64_t r = n % d;
        return val_of_small(r < 0 ? r + d : r);
    }
    return val_of_small((int64_t)n_mod_far(a, (U128)d));
}

PPMP_HOT Val n_flag(bool yes) { return yes ? VAL_ONE : VAL_ZERO; }

#ifdef PPMP_CELLS_APART
/* What the functions of the program do with R.tape themselves. */
#undef tape_look
#undef tape_get
#undef tape_put
#undef tape_set
#undef tape_take
#define tape_look(t, pos) tape_look_as(t, pos, CELLS_HERE)
#define tape_get(t, pos) tape_get_as(t, pos, CELLS_HERE)
#define tape_put(t, pos, v) tape_put_as(t, pos, v, CELLS_HERE)
#define tape_set(t, pos, v) tape_set_as(t, pos, v, CELLS_HERE)
#define tape_take(t, pos) tape_take_as(t, pos, CELLS_HERE)
#endif
