/* Input and output: buffers, and the operations w W p P f c C n N i. */
#include "ppmp.h"

#include <string.h>

#define NEED(n)                                                     \
    do {                                                            \
        if (rt->sp < (size_t)(n))                                   \
            return ppmp_fail(rt, "too few values on the stack");    \
    } while (0)

/* ------------------------------------------------------------------ */
/* Buffers                                                             */
/* ------------------------------------------------------------------ */

PPMP_FN void ppmp_feed(Rt *rt, const uint8_t *p, size_t n) {
    /* Make room by dropping the bytes that have been read. */
    if (rt->in_pos == rt->in_len) {
        rt->in_pos = rt->in_len = 0;
    } else if (rt->in_pos >= 4096 && rt->in_pos >= rt->in_len / 2) {
        memmove(rt->in, rt->in + rt->in_pos, rt->in_len - rt->in_pos);
        rt->in_len -= rt->in_pos;
        rt->in_pos = 0;
    }
    if (n > rt->in_cap - rt->in_len) {
        size_t cap = rt->in_cap ? rt->in_cap : 4096;
        while (n > cap - rt->in_len) {
            if (cap > SIZE_MAX / 2) ppmp_fatal("out of memory");
            cap *= 2;
        }
        rt->in = ppmp_realloc(rt->in, rt->in_cap, cap);
        rt->in_cap = cap;
    }
    memcpy(rt->in + rt->in_len, p, n);
    rt->in_len += n;
}

PPMP_FN void ppmp_feed_eof(Rt *rt) { rt->in_eof = true; }

PPMP_FN void ppmp_flush(Rt *rt) {
    if (rt->out_len && rt->out_fn) rt->out_fn(rt->out_ctx, rt->out, rt->out_len);
    rt->out_len = 0;
}

PPMP_FN void ppmp_out(Rt *rt, const uint8_t *p, size_t n) {
    if (rt->tee) ppmp_buf_add(rt->tee, p, n);
    while (n) {
        if (rt->out_len == PPMP_OUT_CAP) {
            ppmp_poll();
            ppmp_flush(rt);
        }
        size_t room = PPMP_OUT_CAP - rt->out_len;
        size_t k = n < room ? n : room;
        memcpy(rt->out + rt->out_len, p, k);
        rt->out_len += k;
        p += k;
        n -= k;
    }
}

/* ------------------------------------------------------------------ */
/* Writing                                                             */
/* ------------------------------------------------------------------ */

static int write_text(Rt *rt, Val t) {
    if (val_is_neg(t)) return ppmp_fail(rt, "negative number used as text");
    uint64_t n = val_text_len(t);
    uint8_t buf[256];
    for (uint64_t i = 0; i < n;) {
        size_t k = n - i < sizeof buf ? (size_t)(n - i) : sizeof buf;
        val_text_copy(t, buf, i, k);
        ppmp_out(rt, buf, k);
        i += k;
    }
    return PPMP_OK;
}

static void write_number(Rt *rt, Val v) {
    size_t len, cap;
    char *s = val_to_dec(v, &len, &cap);
    if (val_is_neg(v)) ppmp_out(rt, (const uint8_t *)"-", 1);
    ppmp_out(rt, (const uint8_t *)s, len);
    ppmp_free(s, cap);
}

PPMP_FN int ppmp_write(Rt *rt) {
    NEED(1);
    Val t = rt->stack[rt->sp - 1];
    if (write_text(rt, t)) return PPMP_ERROR;
    rt->sp--;
    val_drop(t);
    return PPMP_OK;
}

PPMP_FN int ppmp_write_cell(Rt *rt) {
    return write_text(rt, tape_get(&rt->tape, rt->mp));
}

PPMP_FN int ppmp_print(Rt *rt) {
    NEED(1);
    Val v = rt->stack[--rt->sp];
    write_number(rt, v);
    val_drop(v);
    return PPMP_OK;
}

PPMP_FN int ppmp_print_cell(Rt *rt) {
    write_number(rt, tape_get(&rt->tape, rt->mp));
    return PPMP_OK;
}

PPMP_FN int ppmp_fixed(Rt *rt) {
    NEED(2);
    Val a = rt->stack[rt->sp - 2], d = rt->stack[rt->sp - 1];
    if (val_is_neg(d)) return ppmp_fail(rt, "negative number of decimals");
    int64_t places;
    if (!val_to_i64(d, &places)) return ppmp_fail(rt, "out of memory");

    size_t len, cap;
    char *s = val_to_dec(a, &len, &cap);
    if (val_is_neg(a)) ppmp_out(rt, (const uint8_t *)"-", 1);
    if (places == 0) {
        ppmp_out(rt, (const uint8_t *)s, len);
    } else if ((uint64_t)places < len) {
        size_t whole = len - (size_t)places;
        ppmp_out(rt, (const uint8_t *)s, whole);
        ppmp_out(rt, (const uint8_t *)".", 1);
        ppmp_out(rt, (const uint8_t *)s + whole, len - whole);
    } else {
        uint8_t zeros[64];
        memset(zeros, '0', sizeof zeros);
        ppmp_out(rt, (const uint8_t *)"0.", 2);
        for (uint64_t pad = (uint64_t)places - len; pad;) {
            size_t k = pad < sizeof zeros ? (size_t)pad : sizeof zeros;
            ppmp_out(rt, zeros, k);
            pad -= k;
        }
        ppmp_out(rt, (const uint8_t *)s, len);
    }
    ppmp_free(s, cap);
    rt->sp -= 2;
    val_drop(a);
    val_drop(d);
    return PPMP_OK;
}

/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

static bool is_space(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
static bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

/* Reads up to and including the next newline. Gives 0 at the end of input. */
static int read_line(Rt *rt, Val *out) {
    const uint8_t *start = rt->in + rt->in_pos;
    size_t avail = rt->in_len - rt->in_pos;
    const uint8_t *nl = avail > rt->in_scan
        ? memchr(start + rt->in_scan, '\n', avail - rt->in_scan) : NULL;
    size_t take;
    if (nl) {
        take = (size_t)(nl - start) + 1;
    } else if (rt->in_eof) {
        take = avail;
    } else {
        rt->in_scan = avail;
        return PPMP_WAIT;
    }
    *out = val_from_bytes(start, take);
    rt->in_pos += take;
    rt->in_scan = 0;
    return PPMP_OK;
}

/* Skips whitespace, reads an optional - and digits, and takes the newline
 * right after them if there is one. Gives 0 at the end of input. */
static int read_number(Rt *rt, Val *out) {
    const uint8_t *p = rt->in + rt->in_pos, *end = rt->in + rt->in_len;
    while (p < end && is_space(*p)) p++;
    if (p == end) {
        if (!rt->in_eof) return PPMP_WAIT;
        rt->in_pos = rt->in_len;
        rt->in_scan = 0;
        *out = VAL_ZERO;
        return PPMP_OK;
    }
    bool neg = *p == '-';
    if (neg) p++;
    const uint8_t *digits = p;
    while (p < end && is_digit(*p)) p++;
    if (p == end && !rt->in_eof) return PPMP_WAIT; /* it may go on */
    if (p == digits) return ppmp_fail(rt, "input is not a number");
    *out = val_from_dec((const char *)digits, (size_t)(p - digits), neg);
    if (p < end && *p == '\n') p++;
    rt->in_pos = (size_t)(p - rt->in);
    rt->in_scan = 0;
    return PPMP_OK;
}

PPMP_FN int ppmp_line(Rt *rt) {
    Val v;
    int st = read_line(rt, &v);
    return st ? st : ppmp_push(rt, v);
}

PPMP_FN int ppmp_line_cell(Rt *rt) {
    Val v;
    int st = read_line(rt, &v);
    if (!st) tape_set(&rt->tape, rt->mp, v);
    return st;
}

PPMP_FN int ppmp_number(Rt *rt) {
    Val v;
    int st = read_number(rt, &v);
    return st ? st : ppmp_push(rt, v);
}

PPMP_FN int ppmp_number_cell(Rt *rt) {
    Val v;
    int st = read_number(rt, &v);
    if (!st) tape_set(&rt->tape, rt->mp, v);
    return st;
}

/* i: text to number. Pushes the number and 1, or 0 and 0 if the text is not
 * a whole number with optional whitespace around it. */
PPMP_FN int ppmp_to_int(Rt *rt) {
    NEED(1);
    Val t = rt->stack[rt->sp - 1];
    if (val_is_neg(t)) return ppmp_fail(rt, "negative number used as text");

    uint8_t small[64];
    size_t n = (size_t)val_text_len(t);
    uint8_t *buf = n <= sizeof small ? small : ppmp_alloc(n);
    val_text_copy(t, buf, 0, n);

    const uint8_t *p = buf, *end = buf + n;
    while (p < end && is_space(*p)) p++;
    bool neg = p < end && *p == '-';
    if (neg) p++;
    const uint8_t *digits = p;
    while (p < end && is_digit(*p)) p++;
    const uint8_t *digits_end = p;
    while (p < end && is_space(*p)) p++;
    bool ok = digits_end > digits && p == end;

    Val num = ok ? val_from_dec((const char *)digits,
                                (size_t)(digits_end - digits), neg)
                 : VAL_ZERO;
    if (buf != small) ppmp_free(buf, n);
    rt->stack[rt->sp - 1] = num;
    val_drop(t);
    return ppmp_push(rt, ok ? VAL_ONE : VAL_ZERO);
}
