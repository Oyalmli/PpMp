/* What compiled programs use besides the runtime: operations on values that
 * are in C variables instead of on the stack. src/emit.c writes calls to
 * these. `at` is the operation, for error positions. */

static Rt R;
static void ppmp_stop(const char *msg);

/* Stops the program with the error in R.err. */
PPMP_RARE void r_fail(uint32_t at) {
    R.at = at;
    ppmp_stop(R.err);
}
#define TRY(at, call) do { if (__builtin_expect(call, 0)) r_fail(at); } while (0)

/* Between the variables and the stack. */
PPMP_RARE void r_grow(uint32_t at) {
    R.at = at;
    ppmp_grow(&R);
}
PPMP_HOT void r_push(uint32_t at, Val v) {
    if (__builtin_expect(R.sp == R.cap, 0)) r_grow(at);
    R.stack[R.sp++] = v;
}
/* For when it is known that there is room. */
PPMP_HOT void r_put(Val v) { R.stack[R.sp++] = v; }

/* Several at once, lowest first: one look at the room for all of them. If it is
 * too small they go one by one, so that an error has the right position. SP
 * moves with each value to keep the compiler from storing two values as one
 * pair: popping half a pair right after can take 30 cycles or more. */
PPMP_RARE void r_push_any(uint32_t at, Val v) { r_push(at, v); }
PPMP_HOT void r_push2(uint32_t i, Val a, uint32_t j, Val b) {
    if (__builtin_expect(R.cap - R.sp < 2, 0)) {
        r_push_any(i, a);
        r_push_any(j, b);
        return;
    }
    r_put(a);
    r_put(b);
}
PPMP_HOT void r_push3(uint32_t i, Val a, uint32_t j, Val b, uint32_t k, Val c) {
    if (__builtin_expect(R.cap - R.sp < 3, 0)) {
        r_push_any(i, a);
        r_push_any(j, b);
        r_push_any(k, c);
        return;
    }
    r_put(a);
    r_put(b);
    r_put(c);
}
PPMP_HOT void r_need(uint32_t at, size_t n) {
    if (__builtin_expect(R.sp < n, 0)) {
        ppmp_too_few(&R);
        r_fail(at);
    }
}
PPMP_HOT Val r_pop(void) { return R.stack[--R.sp]; }

/* What the fast paths below leave out goes over the stack. */
__attribute__((noinline)) PPMP_FN Val r_slow(uint32_t at, Val a, int (*op)(Rt *)) {
    R.at = at;
    ppmp_push(&R, a);
    if (op(&R)) ppmp_stop(R.err);
    return r_pop();
}
__attribute__((noinline)) PPMP_FN Val r_slow2(uint32_t at, Val a, Val b, int (*op)(Rt *)) {
    R.at = at;
    ppmp_push(&R, a);
    return r_slow(at, b, op);
}

/* Two results, of which the lower one goes in *rest. */
PPMP_HOT Val r_slow_two(uint32_t at, Val a, int (*op)(Rt *), Val *rest) {
    Val top = r_slow(at, a, op);
    *rest = r_pop();
    return top;
}

/* Large values, with one call that needs as few registers around it as it can. */
__attribute__((noinline)) PPMP_FN Val r_large(uint32_t at, Val a, Val b, Val (*op)(Val, Val)) {
    R.at = at;
    return op(a, b);
}

#define R_MATH(name, any)                                                    \
    PPMP_HOT Val r_##name(uint32_t at, Val a, Val b) {                       \
        Val r;                                                               \
        if (PPMP_USUAL(val_small_##name(a, b, &r))) return r;                \
        return any;                                                          \
    }
/* Is a below b, or the same, or above it? Takes both. */
__attribute__((noinline)) PPMP_FN Val r_compare(Val a, Val b, int wanted) {
    bool yes = wanted ? val_cmp(a, b) == wanted : val_eq(a, b);
    val_drop(a);
    val_drop(b);
    return yes ? VAL_ONE : VAL_ZERO;
}
/* Only a 0 to divide by is an error, and that goes over the stack. */
R_MATH(div, val_is_zero(b) ? r_slow2(at, a, b, ppmp_div_any) : r_large(at, a, b, val_div))
R_MATH(mod, val_is_zero(b) ? r_slow2(at, a, b, ppmp_mod_any) : r_large(at, a, b, val_mod))
R_MATH(add, r_large(at, a, b, val_add))
R_MATH(sub, r_large(at, a, b, val_sub))
R_MATH(mul, r_large(at, a, b, val_mul))
R_MATH(xor, r_large(at, a, b, val_xor))
R_MATH(equal, r_compare(a, b, 0))
R_MATH(less, r_compare(a, b, -1))
R_MATH(greater, r_compare(a, b, 1))
#undef R_MATH

/* The word of n is 2n, so that of -n is 0 minus it. */
PPMP_HOT Val r_negate(uint32_t at, Val a) {
    if (PPMP_USUAL(val_is_small(a) && val_small(a) != VAL_SMALL_MIN)) return 0 - a;
    return r_slow(at, a, ppmp_negate);
}
PPMP_HOT bool r_take(Val v) { /* is it not 0? */
    bool yes = !val_is_zero(v);
    val_drop(v);
    return yes;
}
PPMP_HOT Val r_not(Val v) { return r_take(v) ? VAL_ZERO : VAL_ONE; }

/* These take MP and return where it is afterwards. */
PPMP_RARE int64_t r_mp_slow(uint32_t at, int64_t mp, Val v, int (*op)(Rt *)) {
    R.mp = mp;
    r_push(at, v);
    TRY(at, op(&R));
    return R.mp;
}
PPMP_HOT int64_t r_goto(uint32_t at, int64_t mp, Val v) {
    return val_is_small(v) ? val_small(v) : r_mp_slow(at, mp, v, ppmp_goto_any);
}
PPMP_HOT int64_t r_move(uint32_t at, int64_t mp, Val v) { return r_mp_slow(at, mp, v, ppmp_move); }
PPMP_HOT int64_t r_up(uint32_t at, int64_t mp) {
    if (mp == INT64_MAX) TRY(at, ppmp_off_tape(&R));
    return mp + 1;
}
PPMP_HOT int64_t r_down(uint32_t at, int64_t mp) {
    if (mp == INT64_MIN) TRY(at, ppmp_off_tape(&R));
    return mp - 1;
}

/* Before a call that is not the last operation of its block. */
PPMP_HOT void r_enter(uint32_t at, uint32_t depth) {
    if (__builtin_expect(depth >= PPMP_MAX_DEPTH, 0)) TRY(at, ppmp_too_deep(&R));
}

/* The blocks that `@`, `;` and `?` call when they are computed. r_maybe
 * returns 0 for no block. */
PPMP_HOT uint32_t r_block(uint32_t at, Val p) {
    if (__builtin_expect(!val_is_small(p) || val_small(p) < 1 || val_small(p) > NBLOCKS, 0)) {
        ppmp_bad_call(&R, p);
        r_fail(at);
    }
    return (uint32_t)val_small(p);
}
PPMP_HOT uint32_t r_either(uint32_t at, Val flag, Val p, Val q) {
    bool yes = r_take(flag);
    uint32_t t = r_block(at, yes ? p : q);
    val_drop(yes ? q : p);
    return t;
}
PPMP_HOT uint32_t r_maybe(uint32_t at, Val flag, Val p) {
    if (r_take(flag)) return r_block(at, p);
    val_drop(p);
    return 0;
}

/* What a block that leaves several values returns, lowest first. */
typedef struct { Val v[2]; } Val2;
typedef struct { Val v[3]; } Val3;
typedef struct { Val v[4]; } Val4;
typedef struct { Val v[5]; } Val5;
typedef struct { Val v[6]; } Val6;

/* The fast version of a function knows that all its variables are small. The
 * operations here take that for granted, and where one returns false because
 * its result is not small either, the program goes on in the slow version. */
#define RARELY(x) __builtin_expect(x, 0)
#define FAST(var, call, slow)            \
    do {                                 \
        Val x_;                          \
        if (RARELY(!(call))) goto slow;  \
        (var) = x_;                      \
    } while (0)
#define FAST2(var, top, call, slow)      \
    do {                                 \
        Val x_, y_;                      \
        if (RARELY(!(call))) goto slow;  \
        (var) = x_;                      \
        (top) = y_;                      \
    } while (0)
#define FAST_MOVE(n, slow)                                         \
    do {                                                           \
        int64_t y_;                                                \
        if (RARELY(__builtin_add_overflow(mp, n, &y_))) goto slow; \
        mp = y_;                                                   \
    } while (0)

/* Are there n values on the stack, all of them small? */
PPMP_HOT bool r_top_small(size_t n) {
    Val all = 0; /* the bit that marks a large value stays in it */
    if (R.sp < n) return false;
    for (size_t i = 1; i <= n; i++) all |= R.stack[R.sp - i];
    return val_is_small(all);
}

#define F_MATH(name, expr)                                  \
    PPMP_HOT bool f_##name(Val va, Val vb, Val *out) {      \
        int64_t a = (int64_t)va, b = (int64_t)vb, r;        \
        if (expr) return false;                             \
        *out = (Val)r;                                      \
        return true;                                        \
    }
F_MATH(add, __builtin_add_overflow(a, b, &r))
F_MATH(sub, __builtin_sub_overflow(a, b, &r))
F_MATH(mul, __builtin_mul_overflow(a, b >> 1, &r))
F_MATH(equal, (r = (a == b) * 2, 0))
F_MATH(less, (r = (a < b) * 2, 0))
F_MATH(greater, (r = (a > b) * 2, 0))
#undef F_MATH

PPMP_HOT bool f_not(Val a, Val *out) {
    *out = val_is_zero(a) ? VAL_ONE : VAL_ZERO;
    return true;
}
PPMP_HOT bool f_div(Val va, Val vb, Val *out) { return val_small_div(va, vb, out); }
PPMP_HOT bool f_mod(Val va, Val vb, Val *out) { return val_small_mod(va, vb, out); }

/* The same by a number above 0 that the C compiler can see, so that it has no
 * need to divide. Rounding down is shifting for a power of two. For others it
 * comes from turning the bits of a negative number around and back. */
PPMP_HOT Val f_div_by(Val a, int64_t n) {
    if ((n & (n - 1)) == 0) return (Val)((int64_t)a >> __builtin_ctzll((uint64_t)n)) & ~(Val)1;
    int64_t x = val_small(a), turn = x >> 63;
    return val_of_small((int64_t)((uint64_t)(x ^ turn) / (uint64_t)n) ^ turn);
}
PPMP_HOT Val f_mod_by(Val a, int64_t n) {
    if ((n & (n - 1)) == 0) return a & (Val)(2 * n - 1);
    return val_of_small(val_small(a) - val_small(f_div_by(a, n)) * n);
}

/* a * b % n, for an n above 0 that the C compiler can see. The result is small
 * even where a * b is not. */
PPMP_HOT Val f_mul_mod(Val a, Val b, int64_t n) {
    int64_t r;
    if (RARELY(__builtin_mul_overflow((int64_t)a, val_small(b), &r))) return val_small_mul_mod(a, b, val_of_small(n));
    return f_mod_by((Val)r, n);
}

PPMP_HOT bool f_negate(Val a, Val *out) {
    int64_t r;
    if (__builtin_sub_overflow((int64_t)0, (int64_t)a, &r)) return false;
    *out = (Val)r;
    return true;
}
PPMP_HOT bool f_get(int64_t mp, Val *out) {
    *out = tape_get(&R.tape, mp);
    return val_is_small(*out);
}
PPMP_HOT bool f_where(int64_t mp, Val *out) {
    *out = val_of_small(mp);
    return val_small(*out) == mp;
}

/* Text. Up to 7 bytes are always small, and no negative number is a text. */
PPMP_HOT bool f_xor(Val a, Val b, Val *out) {
    *out = a ^ b;
    return true;
}
PPMP_HOT int f_bytes(Val t) { /* its length, if it is not negative */
    return t == VAL_ZERO ? 0 : (71 - __builtin_clzll(t >> 1)) >> 3;
}
PPMP_HOT bool f_length(Val t, Val *out) {
    if ((int64_t)t < 0) return false;
    *out = val_of_small(f_bytes(t));
    return true;
}
PPMP_HOT bool f_join(Val t, Val u, Val *out) {
    if ((int64_t)(t | u) < 0) return false;
    int len = f_bytes(t);
    if (len + f_bytes(u) > 7) return false;
    *out = t | (u >> 1) << (len * 8 + 1);
    return true;
}
PPMP_HOT bool f_first(Val t, Val *rest, Val *c) {
    if ((int64_t)t < 0) return false;
    *c = t & 0x1fe;
    *rest = t >> 8 & ~(Val)1;
    return true;
}
PPMP_HOT bool f_prepend(Val rest, Val c, Val *out) {
    if (rest >> 55 || c >> 9) return false;
    *out = rest << 8 | c;
    return true;
}

/* Output that has room in the buffer. */
PPMP_HOT bool f_write(Val t) {
    if ((int64_t)t < 0 || R.out_len > PPMP_OUT_CAP - 8) return false;
    uint64_t bytes = t >> 1;
    for (int i = 0, n = f_bytes(t); i < n; i++, bytes >>= 8) R.out[R.out_len++] = (uint8_t)bytes;
    return true;
}
__attribute__((noinline)) PPMP_FN bool f_print(Val v) {
    if (R.out_len > PPMP_OUT_CAP - 20) return false;
    int64_t n = val_small(v);
    if (n < 0) R.out[R.out_len++] = '-';
    R.out_len += put_digits(R.out + R.out_len, (uint64_t)(n < 0 ? -n : n));
    return true;
}

/* More for the slow version. What is small is done as in the fast one. */
PPMP_HOT Val r_mul_mod(uint32_t at, Val a, Val b, int64_t n) {
    if (PPMP_USUAL(val_is_small(a | b))) return f_mul_mod(a, b, n);
    R.at = at;
    return val_mod(val_mul(a, b), val_of_small(n));
}
PPMP_HOT Val r_join(uint32_t at, Val t, Val u) {
    Val r;
    if (val_is_small(t | u) && f_join(t, u, &r)) return r;
    if (val_is_neg(t) || val_is_neg(u)) return r_slow2(at, t, u, ppmp_join);
    R.at = at;
    return val_text_join(t, u);
}
PPMP_HOT Val r_length(uint32_t at, Val t) {
    Val r;
    if (val_is_small(t) && f_length(t, &r)) return r;
    return r_slow(at, t, ppmp_length);
}
PPMP_HOT Val r_first(uint32_t at, Val t, Val *rest) {
    Val left, c;
    if (val_is_small(t) && f_first(t, &left, &c)) {
        *rest = left;
        return c;
    }
    if (val_is_neg(t)) return r_slow_two(at, t, ppmp_first, rest);
    R.at = at;
    left = t;
    c = val_of_small(val_text_first(&left));
    *rest = left;
    return c;
}
PPMP_HOT Val r_prepend(uint32_t at, Val rest, Val c) {
    Val r;
    if (val_is_small(rest | c) && f_prepend(rest, c, &r)) return r;
    if (val_is_neg(rest) || !val_is_small(c) || c > val_of_small(255)) return r_slow2(at, rest, c, ppmp_prepend);
    R.at = at;
    return val_text_prepend(rest, (uint8_t)val_small(c));
}
PPMP_HOT Val r_split(uint32_t at, Val t, Val c, Val *rest) {
    r_push(at, t);
    return r_slow_two(at, c, ppmp_split, rest);
}
PPMP_HOT Val r_cut(uint32_t at, Val t, Val n, Val *rest) {
    r_push(at, t);
    return r_slow_two(at, n, ppmp_cut, rest);
}

/* ---- sweeps ---- */

/* A sweep does many passes of a loop at once, see src/sweep.c. It works on the
 * words of values as signed numbers, so 2n stands for n. These add without
 * looking for a result that is too large: the sweep has made sure that there is
 * none, or finds out before it uses the result. */
#define SWEEP_CHUNK 256        /* passes between two looks at the values */
#define SWEEP_LEAST 16         /* fewer passes are not worth it */
#define SWEEP_MOST (INT64_C(1) << 40)
#if defined(__GNUC__) && !defined(__clang__)
#define SWEEP __attribute__((noinline, optimize("tree-vectorize", "vect-cost-model=dynamic"))) static int64_t
#else
#define SWEEP __attribute__((noinline)) static int64_t
#endif

PPMP_HOT int64_t w_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
PPMP_HOT int64_t w_sub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
PPMP_HOT int64_t w_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)(b >> 1)); }

/* The passes that go on for sure, starting with one where a value is d, which
 * grows by `by` each time: as long as it is below 0, or is not 0. */
PPMP_HOT int64_t w_below(int64_t d, int64_t by) {
    if (d >= 0) return 0;
    return by <= 0 ? SWEEP_MOST : (by - 1 - d) / by;
}
PPMP_HOT int64_t w_not_zero(int64_t d, int64_t by) {
    if (d == 0) return 0;
    return d < 0 ? w_below(d, by) : w_below(-d, -by);
}
/* As long as it stays from -most to most, where it is now. */
PPMP_HOT int64_t w_within(int64_t d, int64_t by, int64_t most) {
    if (by == 0) return SWEEP_MOST;
    return by > 0 ? (most - d) / by : (most + d) / -by;
}
/* As long as x % m grows by `by` too. */
PPMP_HOT int64_t w_no_wrap(int64_t x, int64_t by, int64_t m) {
    int64_t r = x % m;
    r += r < 0 ? m : 0;
    return by > 0 ? (m - 1 - r) / by + 1 : r / -by + 1;
}
PPMP_HOT int64_t w_least(int64_t a, int64_t b) { return a < b ? a : b; }

/* The passes, at most n, whose cells p, p + by, ... are all in the window. */
PPMP_HOT int64_t w_inside(int64_t p, int64_t by, int64_t n) {
    if (!tape_in_window(&R.tape, p) || by == 0) return 0;
    int64_t last = (int64_t)R.tape.nnear - PPMP_BELOW - 1;
    return w_least(n, by > 0 ? (last - p) / by + 1 : (p + PPMP_BELOW) / -by + 1);
}
/* The passes, at most n, before one of them gets to cell p, which is not to
 * change on the way or to be read. The passes use q, q + by, ... */
PPMP_HOT int64_t w_before(int64_t p, int64_t q, int64_t by, int64_t n) {
    int64_t far = by > 0 ? p - q : q - p, step = by > 0 ? by : -by;
    if (far < 0 || far / step >= n || far % step) return n;
    return far / step;
}
/* The passes, at most `most`, that can go together if they set the cells
 * p, p + by, ... and use q, q + qby, ... and first all read and then all write.
 * `same` says whether a pass may have both on one cell. */
PPMP_HOT int64_t w_apart(int64_t p, int64_t by, int64_t q, int64_t qby, int64_t n, int64_t most, bool same) {
    if (by == qby) {
        int64_t d = p - q;
        if (d % by) return most;
        d /= by; /* what one pass sets is used by the one that comes d later */
        return d < 0 || (d == 0 && same) ? most : w_least(d, most);
    }
    int64_t pend = p + (n - 1) * by, qend = q + (n - 1) * qby;
    int64_t plow = by < 0 ? pend : p, phigh = by < 0 ? p : pend;
    int64_t qlow = qby < 0 ? qend : q, qhigh = qby < 0 ? q : qend;
    return phigh < qlow || qhigh < plow ? most : 0;
}
/* Do the cells c, c + by, ... that the next m passes set hold small numbers? */
PPMP_HOT bool w_small(const Val *c, int64_t by, int64_t m) {
    if (!__builtin_expect(R.tape.big, 0)) return true;
    Val any = 0;
    for (int64_t k = 0; k < m; k++) any |= c[k * by];
    return val_is_small(any);
}
/* A sweep that did nothing. The loop runs for longer and longer before the
 * next try, so that trying costs next to nothing where it never works. */
PPMP_HOT int64_t w_none(int64_t *wait) {
    *wait = *wait < 8 ? 8 : *wait < 4096 ? *wait * 2 : *wait;
    return *wait;
}
