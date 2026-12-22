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

#define R_MATH(name)                                                         \
    PPMP_HOT Val r_##name(uint32_t at, Val a, Val b) {                       \
        Val r;                                                               \
        return val_small_##name(a, b, &r) ? r                                \
                                          : r_slow2(at, a, b, ppmp_##name##_any); \
    }
R_MATH(add)
R_MATH(sub)
R_MATH(mul)
R_MATH(div)
R_MATH(mod)
R_MATH(equal)
R_MATH(less)
R_MATH(greater)

/* The word of n is 2n + 1, so that of -n is 2 minus it. */
PPMP_HOT Val r_negate(uint32_t at, Val a) {
    if (val_is_small(a) && val_small(a) != VAL_SMALL_MIN) return 2 - a;
    return r_slow(at, a, ppmp_negate);
}
PPMP_HOT bool r_take(Val v) { /* is it not 0? */
    bool yes = !val_is_zero(v);
    val_drop(v);
    return yes;
}
PPMP_HOT Val r_not(Val v) { return r_take(v) ? VAL_ZERO : VAL_ONE; }

PPMP_HOT void r_goto(uint32_t at, Val v) {
    if (__builtin_expect(val_is_small(v), 1)) {
        R.mp = val_small(v);
        return;
    }
    r_push(at, v);
    TRY(at, ppmp_goto_any(&R));
}

/* Around a call that is not the last operation of its block. */
PPMP_HOT void r_enter(uint32_t at) {
    if (__builtin_expect(R.depth >= PPMP_MAX_DEPTH, 0)) {
        ppmp_too_deep(&R);
        r_fail(at);
    }
    R.depth++;
}

/* A block that leaves several values returns the top one and puts the others
 * here, lowest first. */
static Val O[8];
