/* Runtime state and the operations that are not input or output. */
#include "ppmp.h"

#include <string.h>

#define NEED(n)                                                     \
    do {                                                            \
        if (rt->sp < (size_t)(n))                                   \
            return ppmp_fail(rt, "too few values on the stack");    \
    } while (0)

#define TOP(i) (rt->stack[rt->sp - 1 - (i)]) /* TOP(0) is the top */

static const char err_text[] = "negative number used as text";
static const char err_byte[] = "byte outside 0-255";
static const char err_mp[] = "MP moved outside the signed 64-bit range";

PPMP_FN void ppmp_init(Rt *rt, uint64_t seed) {
    memset(rt, 0, sizeof *rt);
    rt->cap = 256;
    rt->stack = ppmp_alloc(rt->cap * sizeof *rt->stack);
    rt->out = ppmp_alloc(PPMP_OUT_CAP);
    tape_init(&rt->tape);
    rt->rng = seed;
}

PPMP_FN void ppmp_destroy(Rt *rt) {
    for (size_t i = 0; i < rt->sp; i++) val_drop(rt->stack[i]);
    ppmp_free(rt->stack, rt->cap * sizeof *rt->stack);
    ppmp_free(rt->out, PPMP_OUT_CAP);
    ppmp_free(rt->in, rt->in_cap);
    tape_free(&rt->tape);
    memset(rt, 0, sizeof *rt);
}

PPMP_FN int ppmp_fail(Rt *rt, const char *msg) {
    rt->err = msg;
    return PPMP_ERROR;
}

PPMP_FN int ppmp_push(Rt *rt, Val v) {
    if (rt->sp == rt->cap) {
        if (rt->cap > SIZE_MAX / (2 * sizeof *rt->stack)) ppmp_fatal("out of memory");
        rt->stack = ppmp_realloc(rt->stack, rt->cap * sizeof *rt->stack,
                                 rt->cap * 2 * sizeof *rt->stack);
        rt->cap *= 2;
    }
    rt->stack[rt->sp++] = v;
    return PPMP_OK;
}

/* Replaces the top two values with r. */
static int binary_result(Rt *rt, Val r) {
    Val a = TOP(1), b = TOP(0);
    TOP(1) = r;
    rt->sp--;
    val_drop(a);
    val_drop(b);
    return PPMP_OK;
}

/* ------------------------------------------------------------------ */
/* Math, bits, comparison, random                                      */
/* ------------------------------------------------------------------ */

PPMP_FN int ppmp_add(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_add(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_sub(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_sub(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_mul(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_mul(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_div(Rt *rt) {
    NEED(2);
    if (val_is_zero(TOP(0))) return ppmp_fail(rt, "division by zero");
    Val q;
    val_divmod(TOP(1), TOP(0), &q, NULL);
    return binary_result(rt, q);
}

PPMP_FN int ppmp_mod(Rt *rt) {
    NEED(2);
    if (val_is_zero(TOP(0))) return ppmp_fail(rt, "remainder by zero");
    Val r;
    val_divmod(TOP(1), TOP(0), NULL, &r);
    return binary_result(rt, r);
}

PPMP_FN int ppmp_negate(Rt *rt) {
    NEED(1);
    Val a = TOP(0);
    TOP(0) = val_neg(a);
    val_drop(a);
    return PPMP_OK;
}

PPMP_FN int ppmp_xor(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_xor(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_equal(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_eq(TOP(1), TOP(0)) ? VAL_ONE : VAL_ZERO);
}

PPMP_FN int ppmp_less(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_cmp(TOP(1), TOP(0)) < 0 ? VAL_ONE : VAL_ZERO);
}

PPMP_FN int ppmp_greater(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_cmp(TOP(1), TOP(0)) > 0 ? VAL_ONE : VAL_ZERO);
}

PPMP_FN int ppmp_not(Rt *rt) {
    NEED(1);
    Val a = TOP(0);
    TOP(0) = val_is_zero(a) ? VAL_ONE : VAL_ZERO;
    val_drop(a);
    return PPMP_OK;
}

PPMP_FN int ppmp_random(Rt *rt) {
    NEED(1);
    Val n = TOP(0);
    if (val_cmp(n, VAL_ONE) < 0)
        return ppmp_fail(rt, "random number from a range below 1");
    TOP(0) = val_random(&rt->rng, n);
    val_drop(n);
    return PPMP_OK;
}

/* ------------------------------------------------------------------ */
/* Stack                                                               */
/* ------------------------------------------------------------------ */

PPMP_FN int ppmp_dup(Rt *rt) {
    NEED(1);
    return ppmp_push(rt, val_keep(TOP(0)));
}

PPMP_FN int ppmp_drop(Rt *rt) {
    NEED(1);
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_swap(Rt *rt) {
    NEED(2);
    Val t = TOP(0);
    TOP(0) = TOP(1);
    TOP(1) = t;
    return PPMP_OK;
}

PPMP_FN int ppmp_over(Rt *rt) {
    NEED(2);
    return ppmp_push(rt, val_keep(TOP(1)));
}

PPMP_FN int ppmp_rot(Rt *rt) {
    NEED(3);
    Val a = TOP(2);
    TOP(2) = TOP(1);
    TOP(1) = TOP(0);
    TOP(0) = a;
    return PPMP_OK;
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

PPMP_FN int ppmp_get(Rt *rt) {
    return ppmp_push(rt, val_keep(tape_get(&rt->tape, rt->mp)));
}

PPMP_FN int ppmp_set(Rt *rt) {
    NEED(1);
    tape_set(&rt->tape, rt->mp, rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_clear(Rt *rt) {
    NEED(1);
    Val n = rt->stack[--rt->sp];
    if (!val_is_zero(n)) {
        /* n cells starting at MP, upwards or downwards. Positions past the
         * ends of the tape do not exist, so the range stops there. */
        int64_t first = rt->mp, last = rt->mp, k;
        bool fits = val_to_i64(n, &k);
        if (!val_is_neg(n)) {
            if (!fits || __builtin_add_overflow(rt->mp, k - 1, &last))
                last = INT64_MAX;
        } else {
            if (!fits || __builtin_add_overflow(rt->mp, k + 1, &first))
                first = INT64_MIN;
        }
        tape_clear(&rt->tape, first, last);
        rt->cleared = true;
        rt->clear_first = first;
        rt->clear_last = last;
    }
    val_drop(n);
    return PPMP_OK;
}

PPMP_FN int ppmp_where(Rt *rt) { return ppmp_push(rt, val_from_i64(rt->mp)); }

PPMP_FN int ppmp_goto(Rt *rt) {
    NEED(1);
    int64_t pos;
    if (!val_to_i64(TOP(0), &pos)) return ppmp_fail(rt, err_mp);
    rt->mp = pos;
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_up(Rt *rt) {
    if (rt->mp == INT64_MAX) return ppmp_fail(rt, err_mp);
    rt->mp++;
    return PPMP_OK;
}

PPMP_FN int ppmp_down(Rt *rt) {
    if (rt->mp == INT64_MIN) return ppmp_fail(rt, err_mp);
    rt->mp--;
    return PPMP_OK;
}

static int move_by(Rt *rt, Val n) {
    int64_t k, pos;
    if (!val_to_i64(n, &k) || __builtin_add_overflow(rt->mp, k, &pos))
        return ppmp_fail(rt, err_mp);
    rt->mp = pos;
    return PPMP_OK;
}

PPMP_FN int ppmp_move(Rt *rt) {
    NEED(1);
    if (move_by(rt, TOP(0))) return PPMP_ERROR;
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_move_cell(Rt *rt) {
    return move_by(rt, tape_get(&rt->tape, rt->mp));
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

/* True if v is a byte, which it then stores in *c. */
static bool as_byte(Val v, uint8_t *c) {
    if (!val_is_small(v) || val_small(v) < 0 || val_small(v) > 255) return false;
    *c = (uint8_t)val_small(v);
    return true;
}

PPMP_FN int ppmp_join(Rt *rt) {
    NEED(2);
    if (val_is_neg(TOP(1)) || val_is_neg(TOP(0))) return ppmp_fail(rt, err_text);
    return binary_result(rt, val_text_join(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_length(Rt *rt) {
    NEED(1);
    Val t = TOP(0);
    if (val_is_neg(t)) return ppmp_fail(rt, err_text);
    TOP(0) = val_from_u64(val_text_len(t));
    val_drop(t);
    return PPMP_OK;
}

PPMP_FN int ppmp_split(Rt *rt) {
    NEED(2);
    Val t = TOP(1);
    uint8_t c;
    if (val_is_neg(t)) return ppmp_fail(rt, err_text);
    if (!as_byte(TOP(0), &c)) return ppmp_fail(rt, err_byte);
    uint64_t len = val_text_len(t), at = 0;
    while (at < len && val_text_byte(t, at) != c) at++;
    if (at < len) {
        TOP(0) = val_text_sub(t, 0, at);
        TOP(1) = val_text_sub(t, at + 1, len - at - 1);
        val_drop(t);
    } else {
        TOP(0) = t;
        TOP(1) = VAL_ZERO;
    }
    return PPMP_OK;
}

PPMP_FN int ppmp_cut(Rt *rt) {
    NEED(2);
    Val t = TOP(1), n = TOP(0);
    if (val_is_neg(t)) return ppmp_fail(rt, err_text);
    if (val_is_neg(n)) return ppmp_fail(rt, "text cut at a negative position");
    uint64_t len = val_text_len(t);
    int64_t k;
    uint64_t at = val_to_i64(n, &k) && (uint64_t)k < len ? (uint64_t)k : len;
    TOP(0) = val_text_sub(t, 0, at);
    TOP(1) = val_text_sub(t, at, len - at);
    val_drop(t);
    val_drop(n);
    return PPMP_OK;
}

PPMP_FN int ppmp_first(Rt *rt) {
    NEED(1);
    Val t = TOP(0);
    if (val_is_neg(t)) return ppmp_fail(rt, err_text);
    uint64_t len = val_text_len(t);
    uint8_t c = val_text_byte(t, 0);
    TOP(0) = len > 1 ? val_text_sub(t, 1, len - 1) : VAL_ZERO;
    val_drop(t);
    return ppmp_push(rt, val_of_small(c));
}

PPMP_FN int ppmp_prepend(Rt *rt) {
    NEED(2);
    uint8_t c;
    if (val_is_neg(TOP(1))) return ppmp_fail(rt, err_text);
    if (!as_byte(TOP(0), &c)) return ppmp_fail(rt, err_byte);
    return binary_result(rt, val_text_prepend(TOP(1), c));
}

/* ------------------------------------------------------------------ */
/* Control flow                                                        */
/* ------------------------------------------------------------------ */

/* Checks that p is a block and that one more call may be made. */
static int call_check(Rt *rt, Val p, uint32_t nblocks, bool tail,
                      uint32_t *target) {
    if (!val_is_small(p) || val_small(p) < 1 || val_small(p) > (int64_t)nblocks) {
        /* "call to N, which is not a block", with a long N cut short. */
        size_t len, cap, pos = 0;
        char *digits = val_to_dec(p, &len, &cap);
        const char *head = val_is_neg(p) ? "call to -" : "call to ";
        const char *tail_text = len > 30 ? "..., which is not a block"
                                         : ", which is not a block";
        if (len > 30) len = 30;
        while (*head) rt->errbuf[pos++] = *head++;
        memcpy(rt->errbuf + pos, digits, len);
        pos += len;
        while (*tail_text) rt->errbuf[pos++] = *tail_text++;
        rt->errbuf[pos] = 0;
        ppmp_free(digits, cap);
        return ppmp_fail(rt, rt->errbuf);
    }
    if (!tail) {
        if (rt->depth >= PPMP_MAX_DEPTH)
            return ppmp_fail(rt, "too many nested calls");
        rt->depth++;
    }
    *target = (uint32_t)val_small(p);
    return PPMP_OK;
}

PPMP_FN int ppmp_call(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target) {
    NEED(1);
    if (call_check(rt, TOP(0), nblocks, tail, target)) return PPMP_ERROR;
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_if(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target) {
    NEED(2);
    *target = 0;
    if (!val_is_zero(TOP(1)) &&
        call_check(rt, TOP(0), nblocks, tail, target))
        return PPMP_ERROR;
    val_drop(rt->stack[--rt->sp]);
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_if_else(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target) {
    NEED(3);
    Val chosen = val_is_zero(TOP(2)) ? TOP(0) : TOP(1);
    if (call_check(rt, chosen, nblocks, tail, target)) return PPMP_ERROR;
    val_drop(rt->stack[--rt->sp]);
    val_drop(rt->stack[--rt->sp]);
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_loop_test(Rt *rt, bool *again) {
    NEED(1);
    Val f = rt->stack[--rt->sp];
    *again = !val_is_zero(f);
    val_drop(f);
    return PPMP_OK;
}

PPMP_FN bool ppmp_cell_test(Rt *rt) {
    return !val_is_zero(tape_get(&rt->tape, rt->mp));
}
