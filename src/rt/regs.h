/* What compiled programs use besides the runtime: operations on values that
 * are in C variables instead of on the stack. src/emit.c writes calls to
 * these. `at` is the operation, for error positions. */

#ifdef PPMP_APART /* from here on nothing was compiled beforehand */
#undef PPMP_FN
#define PPMP_FN PPMP_IN
#endif

#if PPMP_THREADS
/* No function of the program goes on in another thread than it began in. So this says that
 * it always comes to the same, and then the C compiler does it once in each function. */
#if PPMP_HERE_SLOT
PPMP_HOT PpmpHere *here_same(void) {
    PpmpHere *here;
    __asm__("mrs %0, TPIDRRO_EL0\n\tldr x16, [%1]\n\tand %0, %0, #0xfffffffffffffff8\n\tldr %0, [%0, x16]"
            : "=&r"(here) : "r"(&ppmp_here_slot) : "x16");
    return here;
}
#undef HERE
#define HERE here_same()
#endif
#define R (HERE->rt)
static Tape *u_main; /* the main tape */
static void u_main_begin(void) {
    ppmp_here_begin();
    u_main = &ppmp_threads_main()->rt.tape;
}
#else
static Rt R;
#endif

/* What ends in _as below works on a tape with that kind of cell. The program leaves the _as
 * and the kind out, and then it is CELLS_HERE, for the tape that the function runs on. In a
 * program with threads src/emit.c defines that again before each function where it is
 * another one. CELLS_MAIN is for the main tape in any of them. */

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
R_MATH(and, r_large(at, a, b, val_and))
R_MATH(or, r_large(at, a, b, val_or))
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
/* What is known to be true. Compiled with -DPPMP_CHECK, a program stops if it is not. */
#ifdef PPMP_CHECK
#define SURE(x) do { if (!(x) && !in_vain) fprintf(stderr, "a proof of ppmp build is wrong: %s\n", #x), abort(); } while (0)
/* Around a way of an if that is worked out although it is not the one taken, if x is 1. Then
 * what is known to be true there may not be. See as_choice in src/emit.c. */
static _Thread_local int in_vain;
#define IN_VAIN(x) (in_vain += (x))
#define NOT_IN_VAIN(x) (in_vain -= (x))
#else
#define SURE(x) ((void)0)
#define IN_VAIN(x) ((void)0)
#define NOT_IN_VAIN(x) ((void)0)
#endif
/* What the C compiler cannot see, but needs. A number that comes from a cell and is part of
 * where another cell is would keep it from using several cells at once. */
#if defined __clang__
#define IT_IS_KNOWN(x) __builtin_assume(x)
#else
#define IT_IS_KNOWN(x) do { if (!(x)) __builtin_unreachable(); } while (0)
#endif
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

/* The map. In the fast version the numbers are small, but the key in k can be
 * any value. It stays with the caller. */
PPMP_HOT bool f_map_get(Val key, Val *out) {
    *out = map_get(&R.map, key);
    return PPMP_USUAL(val_is_small(*out));
}
__attribute__((noinline)) PPMP_FN bool f_map_add_any(Val n, Val k, Val *out) {
    Val sum, v = map_get_any(&R.map, k);
    if (!val_small_add(v, n, &sum)) return false;
    *out = map_add_any(&R.map, k, n);
    return true;
}
PPMP_HOT bool f_map_add(Val n, Val key, Val *out) {
    return PPMP_USUAL(map_add(&R.map, key, n, out)) || f_map_add_any(n, key, out);
}
/* The slow version, where the operations take their values. */
PPMP_FN Val r_map_get(uint32_t at, Val key) {
    R.at = at;
    Val v = val_keep(map_get_any(&R.map, key));
    val_drop(key);
    return v;
}
PPMP_FN void r_map_set(uint32_t at, Val v, Val key) {
    R.at = at;
    map_set_any(&R.map, key, v);
    val_drop(key);
}
PPMP_FN Val r_map_add(uint32_t at, Val n, Val key) {
    R.at = at;
    Val sum = map_add_any(&R.map, key, n);
    val_drop(key);
    return sum;
}

/* The fast version of a function has the end of the stack in the variable `sp`,
 * and where it begins and how far it can go in `bot` and `lim`. R has the right
 * height only between L_OUT and L_IN. The stores are volatile to keep the
 * compiler from storing two values as one pair, as for r_push2. */
#define L_IN() do { if (STACKED) bot = R.stack, sp = bot + R.sp, lim = bot + R.cap; } while (0)
#define L_OUT() do { if (STACKED) R.sp = (size_t)(sp - bot); } while (0)
/* Are there fewer than n values? n is small. */
#define L_LESS(n) ((uintptr_t)sp < (uintptr_t)(bot + (n)))
#define L_PUSH(at, v)                                        \
    do {                                                     \
        if (RARELY(sp == lim)) {                             \
            L_OUT();                                         \
            r_grow(at);                                      \
            L_IN();                                          \
        }                                                    \
        *(volatile Val *)sp++ = (v);                         \
    } while (0)
#define L_PUSH2(i, a, j, b)                                  \
    do {                                                     \
        L_PUSH(i, a);                                        \
        L_PUSH(j, b);                                        \
    } while (0)
#define L_PUSH3(i, a, j, b, k, c)                            \
    do {                                                     \
        L_PUSH(i, a);                                        \
        L_PUSH(j, b);                                        \
        L_PUSH(k, c);                                        \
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

/* As val_random does it: it takes as many bits as n - 1 has until that is below n. */
PPMP_HOT Val u_random(Val n) {
    const uint64_t top = (uint64_t)val_small(n) - 1;
    SURE(val_is_small(n) && val_small(n) > 0);
    if (!top) return VAL_ZERO;
    const uint64_t mask = ~(uint64_t)0 >> __builtin_clzll(top);
    uint64_t state = R.rng, r;
    do r = ppmp_draw(&state) & mask; while (r > top);
    R.rng = state;
    return val_of_small((int64_t)r);
}
PPMP_HOT bool f_random(Val n, Val *out) {
    if (val_small(n) <= 0) return false;
    *out = u_random(n);
    return true;
}
PPMP_HOT bool f_not(Val a, Val *out) {
    *out = val_is_zero(a) ? VAL_ONE : VAL_ZERO;
    return true;
}
/* Mostly both numbers are above 0. Rounding down is then what the processor does,
 * and what comes next does not have to wait for a test of the rest. Where numbers
 * below 0 are known to come, u_div takes the same time for all, since a wrong
 * guess of the processor costs more than that test. */
PPMP_HOT bool f_div(Val va, Val vb, Val *out) {
    SURE(val_is_small(va | vb));
    if (PPMP_USUAL((int64_t)va >= 0 && (int64_t)vb > 0)) {
        *out = va / vb << 1;
        return true;
    }
    __asm__ volatile(""); /* keeps the C compiler from joining the two */
    return val_small_div(va, vb, out);
}
PPMP_HOT bool f_mod(Val va, Val vb, Val *out) {
    SURE(val_is_small(va | vb));
    if (PPMP_USUAL((int64_t)va >= 0 && (int64_t)vb > 0)) {
        *out = va % vb;
        return true;
    }
    __asm__ volatile("");
    return val_small_mod(va, vb, out);
}

/* a / b for an a below 2^63. The C compiler multiplies instead, by 2^k / b. But it
 * takes care of all numbers of 64 bits, and for many b that takes a few steps more.
 * Where it knows that a is below 2^40, it does better on its own. */
__extension__ typedef unsigned __int128 FTwice;
PPMP_HOT uint64_t f_quotient(uint64_t a, uint64_t b) {
    if (__builtin_constant_p(b) && !__builtin_constant_p(a >> 40) && b > 2 && (b & (b - 1))) {
        const int shift = 63 - __builtin_clzll(b);
        const uint64_t by = (uint64_t)(((FTwice)1 << (64 + shift)) / b) + 1;
        if (by * b > (uint64_t)1 << shift) return (uint64_t)((FTwice)a * by >> 64) >> shift;
    }
    return a / b;
}

PPMP_HOT uint64_t f_rest(uint64_t a, uint64_t b) {
    return __builtin_constant_p(a >> 40) ? a % b : a - f_quotient(a, b) * b;
}

/* The same by a number above 0 that the C compiler can see, so that it has no
 * need to divide. Rounding down is shifting for a power of two. For others it
 * comes from turning the bits of a negative number around and back. */
PPMP_HOT Val f_div_by(Val a, int64_t n) {
    if ((n & (n - 1)) == 0) return (Val)((int64_t)a >> __builtin_ctzll((uint64_t)n)) & ~(Val)1;
    int64_t x = val_small(a), turn = x >> 63;
    return val_of_small((int64_t)f_quotient((uint64_t)(x ^ turn), (uint64_t)n) ^ turn);
}
/* a % n for one that is so near that n has to be added or subtracted once at most. */
PPMP_HOT Val f_mod_below(Val a, int64_t n) {
    SURE((int64_t)a >= -2 * n && (int64_t)a < 2 * n);
    return (int64_t)a < 0 ? a + 2 * (Val)n : a;
}
PPMP_HOT Val f_mod_above(Val a, int64_t n) {
    SURE((int64_t)a >= 0 && (int64_t)(a - 2 * (Val)n) < 2 * n);
    return (int64_t)a >= 2 * n ? a - 2 * (Val)n : a;
}
PPMP_HOT Val f_mod_both(Val a, int64_t n) {
    SURE((int64_t)a >= -2 * n && (a >> 63 || (int64_t)(a - 2 * (Val)n) < 2 * n));
    return (int64_t)a < 0 ? a + 2 * (Val)n : (int64_t)a >= 2 * n ? a - 2 * (Val)n : a;
}
PPMP_HOT Val f_mod_by(Val a, int64_t n) {
    if ((n & (n - 1)) == 0) return a & (Val)(2 * n - 1);
    return val_of_small(val_small(a) - val_small(f_div_by(a, n)) * n);
}

/* a * b % n, for an n above 0 that the C compiler can see. The result is small
 * even where a * b is not. */
PPMP_HOT Val f_mul_mod(Val a, Val b, int64_t n) {
    int64_t r;
    if ((n & (n - 1)) == 0) return a * (Val)val_small(b) & (Val)(2 * n - 1);
    if (RARELY(__builtin_mul_overflow((int64_t)a, val_small(b), &r))) return val_small_mul_mod(a, b, val_of_small(n));
    return f_mod_by((Val)r, n);
}

PPMP_HOT bool f_negate(Val a, Val *out) {
    int64_t r;
    if (__builtin_sub_overflow((int64_t)0, (int64_t)a, &r)) return false;
    *out = (Val)r;
    return true;
}
#define f_get(mp, out) f_get_as(mp, out, CELLS_HERE)
PPMP_HOT bool f_get_as(int64_t mp, Val *out, int kind) {
    *out = tape_get_as(&R.tape, mp, kind);
    return val_is_small(*out);
}
PPMP_HOT bool f_where(int64_t mp, Val *out) {
    *out = val_of_small(mp);
    return val_small(*out) == mp;
}

/* Text. Up to 7 bytes are always small, and no negative number is a text. */
PPMP_HOT bool f_and(Val a, Val b, Val *out) {
    *out = a & b;
    return true;
}
PPMP_HOT bool f_or(Val a, Val b, Val *out) {
    *out = a | b;
    return true;
}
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

/* For a result of which only the low 62 bits or fewer matter in the end. */
PPMP_HOT Val l_add(Val a, Val b) { return a + b; }
PPMP_HOT Val l_sub(Val a, Val b) { return a - b; }
PPMP_HOT Val l_mul(Val a, Val b) { return a * (Val)val_small(b); }
PPMP_HOT Val l_negate(Val a) { return VAL_ZERO - a; }

/* The same without a test, for where src/ranges.c has shown that there is no
 * need for it. */
/* For a cell that is a C variable. */
#define OWNED(name, mp) SURE((mp) == at_##name)
/* One that can get any value takes this one. */
#define OWN_SET(name, val)          \
    do {                            \
        const Val new_ = (val);     \
        val_drop(name);             \
        (name) = new_;              \
    } while (0)
PPMP_HOT Val u_add(Val a, Val b) {
    SURE(!__builtin_add_overflow((int64_t)a, (int64_t)b, &(int64_t){0}));
    return (Val)((int64_t)a + (int64_t)b);
}
PPMP_HOT Val u_sub(Val a, Val b) {
    SURE(!__builtin_sub_overflow((int64_t)a, (int64_t)b, &(int64_t){0}));
    return (Val)((int64_t)a - (int64_t)b);
}
PPMP_HOT Val u_mul(Val a, Val b) {
    SURE(!__builtin_mul_overflow((int64_t)a, val_small(b), &(int64_t){0}));
    return (Val)((int64_t)a * val_small(b));
}
PPMP_HOT Val u_negate(Val a) { return u_sub(VAL_ZERO, a); }
/* The divisor is above 0, and with _natural the other one is not below 0. */
PPMP_HOT Val u_div(Val a, Val b) {
    SURE((int64_t)b > 0);
    int64_t x = (int64_t)a, y = (int64_t)b, q = x / y;
    return val_of_small(q - (x % y < 0));
}
PPMP_HOT Val u_mod(Val a, Val b) {
    SURE((int64_t)b > 0);
    int64_t r = (int64_t)a % (int64_t)b;
    return (Val)(r + (r < 0 ? (int64_t)b : 0));
}
PPMP_HOT Val u_div_natural(Val a, Val b) {
    SURE((int64_t)a >= 0 && (int64_t)b > 0);
    return f_quotient(a, b) << 1;
}
PPMP_HOT Val u_mod_natural(Val a, Val b) {
    SURE((int64_t)a >= 0 && (int64_t)b > 0);
    return f_rest(a, b);
}
PPMP_HOT Val u_mul_mod(Val a, Val b, int64_t n) { return f_mod_by(u_mul(a, b), n); }
PPMP_HOT Val u_mul_mod_natural(Val a, Val b, int64_t n) { return u_mod_natural(u_mul(a, b), val_of_small(n)); }
/* Numbers as they are, not doubled, see src/emit_bare.h. In the word of a number a
 * bit is lost at the top, which does not matter with _low. */
PPMP_HOT bool b_fits(int64_t n) { return val_small(val_of_small(n)) == n; }
PPMP_HOT Val b_val(int64_t n) {
    SURE(b_fits(n));
    return (Val)(n * 2);
}
PPMP_HOT Val b_val_low(int64_t n) { return (Val)n << 1; }
PPMP_HOT int64_t bl_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
PPMP_HOT int64_t bl_sub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
PPMP_HOT int64_t bl_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
PPMP_HOT int64_t bl_negate(int64_t a) { return bl_sub(0, a); }
PPMP_HOT int64_t b_add(int64_t a, int64_t b) {
    SURE(b_fits(a + b));
    return a + b;
}
PPMP_HOT int64_t b_sub(int64_t a, int64_t b) {
    SURE(b_fits(a - b));
    return a - b;
}
PPMP_HOT int64_t b_mul(int64_t a, int64_t b) {
    SURE(!__builtin_mul_overflow(a, b, &(int64_t){0}) && b_fits(a * b));
    return a * b;
}
PPMP_HOT int64_t b_negate(int64_t a) { return b_sub(0, a); }
/* These find out if the result is small, by doubling it. */
PPMP_HOT bool b_try_add(int64_t a, int64_t b, Val *out) {
    *out = (Val)(a + b);
    return !__builtin_add_overflow(a + b, a + b, &(int64_t){0});
}
PPMP_HOT bool b_try_sub(int64_t a, int64_t b, Val *out) {
    *out = (Val)(a - b);
    return !__builtin_add_overflow(a - b, a - b, &(int64_t){0});
}
PPMP_HOT bool b_try_mul(int64_t a, int64_t b, Val *out) {
    int64_t r;
    if (__builtin_constant_p(b) ? __builtin_mul_overflow(a, b * 2, &r) : __builtin_mul_overflow(a * 2, b, &r)) return false;
    *out = (Val)(r >> 1);
    return true;
}
/* Division as with f_, u_ and u_ with _natural above. */
PPMP_HOT int64_t b_div_by(int64_t a, int64_t n) {
    if ((n & (n - 1)) == 0) return a >> __builtin_ctzll((uint64_t)n);
    int64_t turn = a >> 63;
    return (int64_t)f_quotient((uint64_t)(a ^ turn), (uint64_t)n) ^ turn;
}
PPMP_HOT int64_t b_mod_below(int64_t a, int64_t n) {
    SURE(a >= -n && a < n);
    return a < 0 ? a + n : a;
}
PPMP_HOT int64_t b_mod_above(int64_t a, int64_t n) {
    SURE(a >= 0 && a - n < n);
    return a >= n ? a - n : a;
}
PPMP_HOT int64_t b_mod_both(int64_t a, int64_t n) {
    SURE(a >= -n && a - n < n);
    return a < 0 ? a + n : a >= n ? a - n : a;
}
PPMP_HOT int64_t b_mod_by(int64_t a, int64_t n) {
    if ((n & (n - 1)) == 0) return a & (n - 1);
    return a - b_div_by(a, n) * n;
}
PPMP_HOT int64_t b_div_natural(int64_t a, int64_t b) {
    SURE(a >= 0 && b > 0);
    return (int64_t)f_quotient((uint64_t)a, (uint64_t)b);
}
PPMP_HOT int64_t b_mod_natural(int64_t a, int64_t b) {
    SURE(a >= 0 && b > 0);
    return (int64_t)f_rest((uint64_t)a, (uint64_t)b);
}
PPMP_HOT int64_t b_div(int64_t a, int64_t b) {
    SURE(b > 0);
    return a / b - (a % b < 0);
}
PPMP_HOT int64_t b_mod(int64_t a, int64_t b) {
    SURE(b > 0);
    int64_t r = a % b;
    return r + (r < 0 ? b : 0);
}
PPMP_HOT bool b_try_div(int64_t a, int64_t b, Val *out) {
    if (PPMP_USUAL(a >= 0 && b > 0)) {
        *out = (Val)a / (Val)b;
        return true;
    }
    __asm__ volatile("");
    if (!val_small_div(b_val(a), b_val(b), out)) return false;
    *out = (Val)val_small(*out);
    return true;
}
PPMP_HOT bool b_try_mod(int64_t a, int64_t b, Val *out) {
    if (PPMP_USUAL(a >= 0 && b > 0)) {
        *out = (Val)a % (Val)b;
        return true;
    }
    __asm__ volatile("");
    if (!val_small_mod(b_val(a), b_val(b), out)) return false;
    *out = (Val)val_small(*out);
    return true;
}
PPMP_HOT int64_t b_mul_mod(int64_t a, int64_t b, int64_t n) {
    int64_t r;
    if (RARELY(__builtin_mul_overflow(a, b, &r))) return val_small(val_small_mul_mod(b_val(a), b_val(b), val_of_small(n)));
    return b_mod_by(r, n);
}
/* A small number is in the cell, or takes its place. */
#if PPMP_WORDS
PPMP_HOT bool near_is_small(uint64_t c) { return c >> 62 == 0; }
PPMP_HOT void near_put(void *cell0, int64_t mp, Val v, int kind) { cell_store(cell0, mp, near_of_small(v, kind), kind); }
#else
PPMP_HOT bool near_is_small(uint64_t c) { return val_is_small(near_val(c)); }
PPMP_HOT void near_put(void *cell0, int64_t mp, Val v, int kind) {
    const Val old = near_val(cell_load(cell0, mp, kind));
    cell_store(cell0, mp, near_of(v, kind), kind);
    val_drop(old);
}
#endif
/* The cell is in the window, */
#define u_get_any(cell0, mp, out) u_get_any_as(cell0, mp, out, CELLS_HERE)
#define u_replace(cell0, mp, v) u_replace_as(cell0, mp, v, CELLS_HERE)
PPMP_HOT bool u_get_any_as(const void *cell0, int64_t mp, Val *out, int kind) {
    PPMP_ON_TAPE(mp, mp);
    SURE(tape_in_window(&R.tape, mp));
    const uint64_t c = cell_load(cell0, mp, kind);
    *out = near_small(c);
    return near_is_small(c);
}
PPMP_HOT void u_replace_as(void *cell0, int64_t mp, Val v, int kind) {
    PPMP_ON_TAPE(mp, mp);
    SURE(tape_in_window(&R.tape, mp));
    near_put(cell0, mp, v, kind);
}
/* or holds a small number, */
#define u_tape_get(mp) u_tape_get_as(mp, CELLS_HERE)
#define u_tape_set(t, pos, v) u_tape_set_as(t, pos, v, CELLS_HERE)
PPMP_HOT Val u_tape_get_as(int64_t mp, int kind) {
    Val v = tape_get_as(&R.tape, mp, kind);
    SURE(val_is_small(v));
    return v;
}
PPMP_HOT void u_tape_set_as(Tape *t, int64_t pos, Val v, int kind) {
    if (tape_in_window(t, pos)) {
        SURE(near_is_small(cell_load(t->cell0, pos, kind)) && NEAR_FITS(v, kind));
        cell_store(t->cell0, pos, near_of_small(v, kind), kind);
    } else {
        tape_set_as(t, pos, v, kind);
    }
}
/* Most likely the cell is in the part of the window that is there for good. `room` is where
 * the function has how many cells that is, so this looks at nothing in memory. If the cell is
 * not there, the function looks how many it is by now. */
#define IN_ROOM(mp, room) __builtin_expect((uint64_t)(mp) + PPMP_BELOW < (room), 1)
#define a_get(cell0, mp, room) a_get_as(cell0, mp, room, CELLS_HERE)
#define a_get_any(cell0, mp, room, out) a_get_any_as(cell0, mp, room, out, CELLS_HERE)
#define a_set(cell0, mp, v, room) a_set_as(cell0, mp, v, room, CELLS_HERE)
#define a_replace(cell0, mp, v, room) a_replace_as(cell0, mp, v, room, CELLS_HERE)
PPMP_RARE PPMP_KEEPS Val a_far_get(int64_t mp, int kind) { return tape_get_as(&R.tape, mp, kind); }
PPMP_RARE PPMP_KEEPS void a_far_set(int64_t mp, Val v, int kind) { tape_set_as(&R.tape, mp, v, kind); }
PPMP_HOT Val a_get_as(const void *cell0, int64_t mp, uint32_t *room, int kind) {
    PPMP_ON_TAPE(mp, mp);
    if (!IN_ROOM(mp, *room)) {
        const Val v = a_far_get(mp, kind);
        SURE(val_is_small(v));
        *room = R.tape.nleast;
        return v;
    }
    const uint64_t c = cell_load(cell0, mp, kind);
    SURE(near_is_small(c));
    return near_small(c);
}
PPMP_HOT bool a_get_any_as(const void *cell0, int64_t mp, uint32_t *room, Val *out, int kind) {
    PPMP_ON_TAPE(mp, mp);
    if (!IN_ROOM(mp, *room)) {
        *out = a_far_get(mp, kind);
        *room = R.tape.nleast;
        return val_is_small(*out);
    }
    const uint64_t c = cell_load(cell0, mp, kind);
    *out = near_small(c);
    return near_is_small(c);
}
PPMP_HOT void a_set_as(void *cell0, int64_t mp, Val v, uint32_t *room, int kind) {
    PPMP_ON_TAPE(mp, mp);
    if (!IN_ROOM(mp, *room)) {
        a_far_set(mp, v, kind);
        *room = R.tape.nleast;
        return;
    }
    SURE(near_is_small(cell_load(cell0, mp, kind)) && NEAR_FITS(v, kind));
    cell_store(cell0, mp, near_of_small(v, kind), kind);
}
PPMP_HOT void a_replace_as(void *cell0, int64_t mp, Val v, uint32_t *room, int kind) {
    PPMP_ON_TAPE(mp, mp);
    if (!IN_ROOM(mp, *room)) {
        a_far_set(mp, v, kind);
        *room = R.tape.nleast;
        return;
    }
    near_put(cell0, mp, v, kind);
}
/* or both. */
#define u_get(cell0, mp) u_get_as(cell0, mp, CELLS_HERE)
#define u_set(cell0, mp, v) u_set_as(cell0, mp, v, CELLS_HERE)
PPMP_HOT Val u_get_as(const void *cell0, int64_t mp, int kind) {
    PPMP_ON_TAPE(mp, mp);
    const uint64_t c = cell_load(cell0, mp, kind);
    SURE(tape_in_window(&R.tape, mp) && near_is_small(c));
    return near_small(c);
}
PPMP_HOT void u_set_as(void *cell0, int64_t mp, Val v, int kind) {
    PPMP_ON_TAPE(mp, mp);
    SURE(tape_in_window(&R.tape, mp) && near_is_small(cell_load(cell0, mp, kind)) && NEAR_FITS(v, kind));
    cell_store(cell0, mp, near_of_small(v, kind), kind);
}

/* Are the cells from MP + low to MP + high in the window? It is made large
 * enough if they are not too far from cell 0. The cells of a function's frame are looked at once then. */
__attribute__((noinline, cold)) PPMP_FN bool f_frame_far(uint64_t first, uint64_t last) {
    return first <= last && last < PPMP_BELOW + PPMP_WORTH && tape_open(&R.tape, (uint32_t)(last < PPMP_BELOW ? 1 : last - PPMP_BELOW + 1));
}
PPMP_HOT bool f_frame_is_there(int64_t mp, int64_t low, int64_t high) {
    uint64_t first = (uint64_t)mp + (uint64_t)low + PPMP_BELOW, last = (uint64_t)mp + (uint64_t)high + PPMP_BELOW;
    return !RARELY(first > last || last >= R.tape.nnear) || f_frame_far(first, last);
}
#define f_frame(mp, low, high, to) (f_frame_is_there(mp, low, high) && (*(to) = R.tape.cell0, true))

#if PPMP_THREADS
/* R K and D for small numbers and cells in the window. All threads may do this at the
 * same time, and ppmp_main_get and the others too, see threads.c. Only D has to come out
 * right if two of them use the same cell. So R and K are as plain as g and s, since then
 * the C compiler can do several at once. */
PPMP_HOT Val f_main_look(Val n) { return near_val(cell_load(u_main->cell0, val_small(n), CELLS_MAIN)); }
/* D may have kept something for this cell, see PpmpAdd. This comes before an R or K if no
 * proof says that no D uses that cell. */
PPMP_HOT PpmpAdd *f_main_kept(Val n) { return &HERE->adds[val_small(n) & (PPMP_ADDS - 1)]; }
PPMP_HOT void f_main_now(Val n) {
    PpmpAdd *a = f_main_kept(n);
    if (RARELY(a->cell == (n | 1))) ppmp_adds_end(a);
}
PPMP_HOT bool f_main_get(Val n, Val *out) {
    if (!tape_in_window(u_main, val_small(n))) return false;
    *out = f_main_look(n);
    return val_is_small(*out);
}
PPMP_HOT Val u_main_get(Val n) {
    SURE(tape_in_window(u_main, val_small(n)) && (!PPMP_USES_D || f_main_kept(n)->cell != (n | 1)));
    const Val v = f_main_look(n);
    SURE(val_is_small(v));
    IT_IS_KNOWN(val_is_small(v));
    return v;
}
PPMP_HOT void u_main_set(Val v, Val n) {
    SURE(tape_in_window(u_main, val_small(n)) && NEAR_FITS(v, CELLS_MAIN) && (!PPMP_USES_D || f_main_kept(n)->cell != (n | 1)));
    cell_store(u_main->cell0, val_small(n), near_of(v, CELLS_MAIN), CELLS_MAIN);
}
PPMP_HOT bool f_main_set(Val v, Val n) {
    if (!tape_in_window(u_main, val_small(n))) return false;
    if (CELLS_MAIN == CELLS_VAL && !val_is_small(__atomic_load_n((Val *)u_main->cell0 + val_small(n), __ATOMIC_RELAXED))) return false;
    u_main_set(v, n);
    return true;
}
PPMP_HOT bool f_main_add(Val v, Val n) {
    PpmpAdd *a = f_main_kept(n);
    if (a->cell == (n | 1)) {
        int64_t sum;
        if (__builtin_add_overflow(a->sum, (int64_t)v, &sum)) return false;
        a->sum = sum;
        return true;
    }
    if (!tape_in_window(u_main, val_small(n))) return false;
    if (HERE->worker) {
        ppmp_adds_begin(a, v, n);
        return true;
    }
    if (CELLS_MAIN != CELLS_VAL) {
        cell_add(u_main->cell0, val_small(n), v, CELLS_MAIN);
        return true;
    }
    Val *cell = (Val *)u_main->cell0 + val_small(n), old = __atomic_load_n(cell, __ATOMIC_RELAXED), sum;
    do {
        if (!val_is_small(old) || __builtin_add_overflow((int64_t)old, (int64_t)v, (int64_t *)&sum)) return false;
    } while (!__atomic_compare_exchange_n(cell, &old, sum, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return true;
}
#endif

/* Fast versions that count on a window of a certain size run with fewer nested
 * calls than this, which is none if there is no such window. A small one is always there. */
static uint32_t u_deepest = PPMP_MAX_DEPTH + 1;
PPMP_FN void u_open(uint32_t cells, uint32_t room) {
    R.tape.stays = room; /* that is, no operation of the program makes it smaller */
    if (cells < PPMP_SURE && room) cells = PPMP_SURE; /* all that IN_ROOM may count on */
    if (cells && !tape_open(&R.tape, cells)) {
        if (cells <= PPMP_SURE || (room && !tape_open(&R.tape, PPMP_SURE))) ppmp_fatal("out of memory");
        u_deepest = 0;
    }
    /* A larger window makes the program faster, but it can do without. */
    while (room > cells && !tape_open(&R.tape, room)) room /= 2;
}

/* Output that has room in the buffer. */
PPMP_HOT bool f_write(Val t) {
    if ((int64_t)t < 0 || R.out_len > PPMP_OUT_CAP - 8) return false;
    uint64_t bytes = t >> 1;
    memcpy(R.out + R.out_len, &bytes, 8);
    out_add(&R, (size_t)f_bytes(t));
    return true;
}
__attribute__((noinline)) PPMP_FN bool f_print(Val v) {
    if (R.out_len > PPMP_OUT_CAP - 20) return false;
    int64_t n = val_small(v);
    if (n < 0) R.out[R.out_len++] = '-';
    out_add(&R, put_digits(R.out + R.out_len, (uint64_t)(n < 0 ? -n : n)));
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
#ifndef SWEEP_LEAST
#define SWEEP_LEAST 8          /* fewer passes are not worth it */
#endif
#ifndef SWEEP_FEW
#define SWEEP_FEW 4            /* the same for passes in order */
#endif
#define SWEEP_MOST (INT64_C(1) << 40)
#if defined(__GNUC__) && !defined(__clang__)
#define SWEEP __attribute__((noinline, optimize("tree-vectorize", "vect-cost-model=dynamic"))) static int64_t
#define SWEEP_APART _Pragma("GCC ivdep") /* no pass of the next loop needs what another stores */
#else
#define SWEEP __attribute__((noinline)) static int64_t
#define SWEEP_APART _Pragma("clang loop vectorize(assume_safety)")
#endif

/* Sweeps that compute with fewer than 64 bits. C does that with at least 32, and
 * W_LANE cuts the result off, where src/sweep.c has made sure that nothing gets
 * lost. With PPMP_CHECK these look. */
#ifdef PPMP_CHECK
typedef int64_t WLane;
PPMP_HOT int64_t w_fits(int64_t n, int bits) {
    if (bits < 64 && (n < -(INT64_C(1) << (bits - 1)) || n >= INT64_C(1) << (bits - 1))) __builtin_trap();
    return n;
}
#define W_LANE(bits, x) ((int##bits##_t)w_fits(x, bits))
#define W_NEAR(x) near_of((Val)(int64_t)(x), CELLS_HERE)
#define W_NEAR_MAIN(x) near_of((Val)(int64_t)(x), CELLS_MAIN)
#else
typedef int WLane;
#define W_LANE(bits, x) ((int##bits##_t)(x))
#define W_NEAR(x) ((Near)(x))
#define W_NEAR_MAIN(x) ((NearMain)(x))
#endif

/* For tests/sweep_fuzz.py, which wants to know what the sweeps do. */
#ifdef SWEEP_COUNT
static int64_t sweep_count[2], sweep_passes[2];
#define SWEPT(kind, n) (sweep_count[kind]++, sweep_passes[kind] += (n))
__attribute__((destructor)) static void sweep_report(void) {
    fprintf(stderr, "sweeps: %lld %lld %lld %lld\n", (long long)sweep_count[0], (long long)sweep_count[1],
            (long long)sweep_passes[0], (long long)sweep_passes[1]);
}
#else
#define SWEPT(kind, n) ((void)0)
#endif

PPMP_HOT int64_t w_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
PPMP_HOT int64_t w_sub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
PPMP_HOT int64_t w_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)(b >> 1)); }
PPMP_HOT int64_t w_mul_short(int64_t a, int64_t b) { return (int64_t)(int32_t)a * (int32_t)(b >> 1); }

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
PPMP_HOT int64_t w_inside_of(const Tape *t, int64_t p, int64_t by, int64_t n) {
    if (!tape_in_window(t, p) || by == 0) return 0;
    /* Mostly they are, and then there is no need to divide. */
    const int64_t some = INT64_C(1) << 30;
    if (n < some && by < some && by > -some && tape_in_window(t, p + (n - 1) * by)) return n;
    int64_t last = (int64_t)t->nnear - PPMP_BELOW - 1;
    return w_least(n, by > 0 ? (last - p) / by + 1 : (p + PPMP_BELOW) / -by + 1);
}
PPMP_HOT int64_t w_inside(int64_t p, int64_t by, int64_t n) { return w_inside_of(&R.tape, p, by, n); }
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
#define w_small(c, by, m) w_small_of(&R.tape, c, by, m, CELLS_HERE)
PPMP_HOT bool w_small_of(const Tape *t, const void *c, int64_t by, int64_t m, int kind) {
    if ((kind != CELLS_VAL && kind != CELLS_WORD) || !__builtin_expect(t->big, 0)) return true;
    Val any = 0;
    for (int64_t k = 0; k < m; k++) any |= near_val(cell_load(c, k * by, kind));
    return val_is_small(any);
}
#if PPMP_THREADS
/* The same for R and K in a thread. */
PPMP_HOT int64_t w_inside_main(int64_t p, int64_t by, int64_t n) { return w_inside_of(u_main, p, by, n); }
#define w_small_main(c, by, m) w_small_of(u_main, c, by, m, CELLS_MAIN)
#endif
/* Division by a number that the C compiler can see. Numbers below 0 are rare, and
 * guessing right about them is faster than rounding down in any case. The empty
 * asm keeps the C compiler from computing both and then choosing. The word of a
 * is 2a, so that by 2n gives the same. */
PPMP_HOT int64_t w_div_by(int64_t a, int64_t n) {
    if ((n & (n - 1)) == 0) return (int64_t)f_div_by((Val)a, n);
    if (!RARELY(a < 0)) return (int64_t)((uint64_t)a / (uint64_t)(2 * n) * 2);
    __asm__ volatile("");
    return (int64_t)f_div_by((Val)a, n);
}
/* As f_mod_below and the others, but a pass may leave an if out that has this in it, and
 * then a can be any number. */
PPMP_HOT int64_t w_mod_below(int64_t a, int64_t n) { return a < 0 ? (int64_t)((uint64_t)a + 2 * (uint64_t)n) : a; }
PPMP_HOT int64_t w_mod_above(int64_t a, int64_t n) { return a >= 2 * n ? a - 2 * n : a; }
PPMP_HOT int64_t w_mod_both(int64_t a, int64_t n) { return a < 0 ? (int64_t)((uint64_t)a + 2 * (uint64_t)n) : a >= 2 * n ? a - 2 * n : a; }
PPMP_HOT int64_t w_mod_by(int64_t a, int64_t n) {
    if ((n & (n - 1)) == 0) return (int64_t)f_mod_by((Val)a, n);
    if (!RARELY(a < 0)) return (int64_t)((uint64_t)a % (uint64_t)(2 * n));
    __asm__ volatile("");
    return (int64_t)f_mod_by((Val)a, n);
}
/* p, without letting the C compiler know. Where an if does not store, a sweep in
 * order stores here, and the C compiler is not to make that a jump again. */
PPMP_HOT void *w_hide(void *p) {
    __asm__("" : "+r"(p));
    return p;
}
/* Division by b, which the sweep makes sure is above 0 before it uses the result.
 * With _signed, a is below 0 at times, see f_div. */
PPMP_HOT int64_t w_mod_signed(int64_t a, int64_t b) {
    int64_t r = a % (b > 0 ? b : 2);
    return r + (r < 0 ? b : 0);
}
PPMP_HOT int64_t w_div_signed(int64_t a, int64_t b) {
    int64_t q = a / (b > 0 ? b : 2);
    return (q - (q * b > a)) * 2;
}
PPMP_HOT int64_t w_mod(int64_t a, int64_t b) {
    if (PPMP_USUAL(a >= 0 && b > 0)) return (int64_t)((uint64_t)a % (uint64_t)b);
    __asm__ volatile("");
    return w_mod_signed(a, b);
}
PPMP_HOT int64_t w_div(int64_t a, int64_t b) {
    if (PPMP_USUAL(a >= 0 && b > 0)) return (int64_t)((uint64_t)a / (uint64_t)b * 2);
    __asm__ volatile("");
    return w_div_signed(a, b);
}
/* Is n outside the window, given the word 2n? Large values are too. */
PPMP_HOT bool w_outside(int64_t w, uint64_t cells) {
    uint64_t n = (uint64_t)w + 2 * PPMP_BELOW;
    return (n >> 1 | n << 63) >= cells;
}
/* The cell at n, given the word 2n. */
#define W_CELL_OF(type, cell0, w) \
    ((type *)((char *)(cell0) + (sizeof(type) > 1 ? (w) * (int64_t)(sizeof(type) / 2) : (w) >> 1)))
#define W_CELL(w) W_CELL_OF(Near, cell0, w)
#define W_CELL_MAIN(w) W_CELL_OF(NearMain, main0, w)
/* A sweep that did nothing. The loop runs for longer and longer before the
 * next try, so that trying costs next to nothing where it never works. */
PPMP_HOT int64_t w_none(int64_t *wait) {
    *wait = *wait < 8 ? 8 : *wait < 4096 ? *wait * 2 : *wait;
    return *wait;
}
/* A sweep that did n passes. A few are not worth the start. */
PPMP_HOT int64_t w_done(int64_t *wait, int64_t n, int64_t least) {
    if (n < least) return w_none(wait);
    return *wait = 0;
}
