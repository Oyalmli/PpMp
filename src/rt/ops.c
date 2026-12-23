/* Runtime state and the operations that are not input or output. */
#include "ppmp.h"

#include <string.h>

#define NEED(n)                                                     \
    do {                                                            \
        if (rt->sp < (size_t)(n))                                   \
            return ppmp_too_few(rt);                                \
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
    map_free(&rt->map);
    memset(rt, 0, sizeof *rt);
}

PPMP_FN int ppmp_fail(Rt *rt, const char *msg) {
    rt->err = msg;
    return PPMP_ERROR;
}

PPMP_FN int ppmp_too_few(Rt *rt) { return ppmp_fail(rt, "too few values on the stack"); }

/* Makes room for more values on the stack. */
PPMP_FN void ppmp_grow(Rt *rt) {
    if (rt->cap > SIZE_MAX / (2 * sizeof *rt->stack)) ppmp_fatal("out of memory");
    rt->stack = ppmp_realloc(rt->stack, rt->cap * sizeof *rt->stack,
                             rt->cap * 2 * sizeof *rt->stack);
    rt->cap *= 2;
}

/* Replaces the top two values, which something has taken, with r. */
static int binary_result(Rt *rt, Val r) {
    TOP(1) = r;
    rt->sp--;
    return PPMP_OK;
}
/* The same for a comparison, which has not taken them. */
static int compare_result(Rt *rt, bool r) {
    val_drop(TOP(1));
    val_drop(TOP(0));
    return binary_result(rt, r ? VAL_ONE : VAL_ZERO);
}

/* ------------------------------------------------------------------ */
/* Math, bits, comparison, random                                      */
/* ------------------------------------------------------------------ */

PPMP_FN int ppmp_add_any(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_add(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_sub_any(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_sub(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_mul_any(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_mul(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_div_any(Rt *rt) {
    NEED(2);
    if (val_is_zero(TOP(0))) return ppmp_fail(rt, "division by zero");
    return binary_result(rt, val_div(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_mod_any(Rt *rt) {
    NEED(2);
    if (val_is_zero(TOP(0))) return ppmp_fail(rt, "remainder by zero");
    return binary_result(rt, val_mod(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_negate(Rt *rt) {
    NEED(1);
    TOP(0) = val_neg(TOP(0));
    return PPMP_OK;
}

PPMP_FN int ppmp_and_any(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_and(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_or_any(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_or(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_xor_any(Rt *rt) {
    NEED(2);
    return binary_result(rt, val_xor(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_equal_any(Rt *rt) {
    NEED(2);
    return compare_result(rt, val_eq(TOP(1), TOP(0)));
}

PPMP_FN int ppmp_less_any(Rt *rt) {
    NEED(2);
    return compare_result(rt, val_cmp(TOP(1), TOP(0)) < 0);
}

PPMP_FN int ppmp_greater_any(Rt *rt) {
    NEED(2);
    return compare_result(rt, val_cmp(TOP(1), TOP(0)) > 0);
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
/* Memory                                                              */
/* ------------------------------------------------------------------ */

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

PPMP_FN int ppmp_goto_any(Rt *rt) {
    NEED(1);
    int64_t pos;
    if (!val_to_i64(TOP(0), &pos)) return ppmp_fail(rt, err_mp);
    rt->mp = pos;
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}

PPMP_FN int ppmp_off_tape(Rt *rt) { return ppmp_fail(rt, err_mp); }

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

/* ------------------------------------------------------------------ */
/* The map                                                             */
/* ------------------------------------------------------------------ */

PPMP_FN int ppmp_map_get(Rt *rt) {
    NEED(1);
    Val key = TOP(0);
    TOP(0) = val_keep(map_get_any(&rt->map, key));
    val_drop(key);
    return PPMP_OK;
}

PPMP_FN int ppmp_map_set(Rt *rt) {
    NEED(2);
    Val key = TOP(0);
    map_set_any(&rt->map, key, TOP(1));
    val_drop(key);
    rt->sp -= 2;
    return PPMP_OK;
}

PPMP_FN int ppmp_map_add(Rt *rt) {
    NEED(2);
    Val key = TOP(0);
    TOP(1) = map_add_any(&rt->map, key, TOP(1));
    val_drop(key);
    rt->sp--;
    return PPMP_OK;
}

PPMP_FN int ppmp_split(Rt *rt) {
    NEED(2);
    Val t = TOP(1);
    uint8_t c;
    if (val_is_neg(t)) return ppmp_fail(rt, err_text);
    if (!as_byte(TOP(0), &c)) return ppmp_fail(rt, err_byte);
    uint64_t len = val_text_len(t), at = val_text_find(t, len, c);
    if (at < len) {
        TOP(0) = val_text_split(t, at, 1, &TOP(1));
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
    TOP(0) = val_text_split(t, at, 0, &TOP(1));
    val_drop(n);
    return PPMP_OK;
}

PPMP_FN int ppmp_first(Rt *rt) {
    NEED(1);
    if (val_is_neg(TOP(0))) return ppmp_fail(rt, err_text);
    if (rt->sp == rt->cap) ppmp_grow(rt);
    uint8_t c = val_text_first(&TOP(0));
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

PPMP_FN int ppmp_too_deep(Rt *rt) { return ppmp_fail(rt, "too many nested calls"); }

PPMP_FN int ppmp_bad_call(Rt *rt, Val p) {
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
