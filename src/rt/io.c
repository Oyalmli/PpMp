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

/* Where the next n bytes of output go, for n up to PPMP_OUT_CAP. The caller
 * writes there and calls out_done with how many there really are. */
PPMP_HOT uint8_t *out_room(Rt *rt, size_t n) {
    if (__builtin_expect(n > PPMP_OUT_CAP - rt->out_len, 0)) {
        ppmp_poll();
        ppmp_flush(rt);
    }
    return rt->out + rt->out_len;
}
PPMP_HOT void out_done(Rt *rt, size_t n) {
    if (rt->tee) ppmp_buf_add(rt->tee, rt->out + rt->out_len, n);
    out_add(rt, n);
}

PPMP_FN void ppmp_out(Rt *rt, const uint8_t *p, size_t n) {
    if (n <= PPMP_OUT_CAP) {
        memcpy(out_room(rt, n), p, n);
        out_done(rt, n);
        return;
    }
    /* More than the buffer holds goes out from where it is. */
    if (rt->tee) ppmp_buf_add(rt->tee, p, n);
    ppmp_poll();
    ppmp_flush(rt);
    if (rt->out_fn) rt->out_fn(rt->out_ctx, p, n);
}

/* ------------------------------------------------------------------ */
/* Writing                                                             */
/* ------------------------------------------------------------------ */

static int write_text(Rt *rt, Val t) {
    if (val_is_neg(t)) return ppmp_fail(rt, "negative number used as text");
    if (val_is_small(t)) { /* all 8 bytes, of which the first few count */
        uint64_t word = (uint64_t)val_small(t);
        memcpy(out_room(rt, sizeof word), &word, sizeof word);
        out_done(rt, word ? (size_t)(71 - __builtin_clzll(word)) / 8 : 0);
        return PPMP_OK;
    }
    uint64_t word;
    ppmp_out(rt, val_text_bytes(t, &word), (size_t)val_text_len(t));
    return PPMP_OK;
}

#define DIGITS_MAX 20 /* digits in 64 bits */

/* Writes n in decimal at p and returns the number of digits. */
static size_t put_digits(uint8_t *p, uint64_t n) {
    static const char pairs[] =
        "0001020304050607080910111213141516171819"
        "2021222324252627282930313233343536373839"
        "4041424344454647484950515253545556575859"
        "6061626364656667686970717273747576777879"
        "8081828384858687888990919293949596979899";
    size_t len = 1;
    for (uint64_t top = n; top >= 10; top /= 100) len += top >= 100 ? 2 : 1;
    size_t i = len;
    while (n >= 100) {
        memcpy(p + (i -= 2), pairs + n % 100 * 2, 2);
        n /= 100;
    }
    if (n >= 10) memcpy(p, pairs + n * 2, 2);
    else p[0] = (uint8_t)('0' + n);
    return len;
}

static void write_number(Rt *rt, Val v) {
    if (val_is_small(v)) {
        int64_t n = val_small(v);
        uint8_t *p = out_room(rt, DIGITS_MAX + 1);
        size_t sign = n < 0;
        p[0] = '-';
        out_done(rt, sign + put_digits(p + sign, (uint64_t)(n < 0 ? -n : n)));
        return;
    }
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

    size_t len, cap = 0;
    uint8_t small[DIGITS_MAX];
    char *s = (char *)small;
    if (val_is_small(a)) len = put_digits(small, (uint64_t)(val_is_neg(a) ? -val_small(a) : val_small(a)));
    else s = val_to_dec(a, &len, &cap);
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
    if (cap) ppmp_free(s, cap);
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

#define DIGITS_SMALL 18 /* a number with this many digits is small */
#define EVERY_BYTE(c) ((uint64_t)(c) * 0x0101010101010101ull)

/* Skips the digits at p and returns the place after them. *n gets their value
 * if there are no more than DIGITS_SMALL. */
static const uint8_t *read_digits(const uint8_t *p, const uint8_t *end, uint64_t *n) {
    static const uint32_t power[] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000};
    uint64_t sum = 0, w;
    /* Eight bytes at a time, without a branch on how many are digits. */
    while (end - p >= 8) {
        memcpy(&w, p, 8);
        /* The first byte that is no digit gets its top bit set. Bytes after
         * it can be wrong, but they do not matter. */
        uint64_t other = ((w + EVERY_BYTE(0x46)) | (w - EVERY_BYTE('0'))) & EVERY_BYTE(0x80);
        unsigned k = other ? (unsigned)__builtin_ctzll(other) / 8 : 8;
        if (k == 0) break;
        /* Zeros in front make it 8 digits. Then join them to numbers of two
         * digits, those to numbers of four, and those to one of eight. */
        w = (w - EVERY_BYTE('0')) << (8 - k) * 8;
        w = (w * 10 + (w >> 8)) & 0x00ff00ff00ff00ffull;
        w = (w * 100 + (w >> 16)) & 0x0000ffff0000ffffull;
        w = (w * 10000 + (w >> 32)) & 0xffffffffull;
        sum = sum * power[k] + w;
        p += k;
        if (k < 8) goto done;
    }
    for (; p < end && is_digit(*p); p++) sum = sum * 10 + (uint64_t)(*p - '0');
done:
    *n = sum;
    return p;
}

/* The number with these digits, which read_digits gave the value n. */
static Val from_digits(const uint8_t *digits, const uint8_t *end, uint64_t n, bool neg) {
    if (end - digits <= DIGITS_SMALL) return val_of_small(neg ? -(int64_t)n : (int64_t)n);
    return val_from_dec((const char *)digits, (size_t)(end - digits), neg);
}

static const char err_thread[] = "a thread cannot read input";

/* Reads up to and including the next newline. Gives 0 at the end of input. */
static int read_line(Rt *rt, Val *out) {
    if (ppmp_in_thread(rt)) return ppmp_fail(rt, err_thread);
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
    if (ppmp_in_thread(rt)) return ppmp_fail(rt, err_thread);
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
    uint64_t n;
    p = read_digits(p, end, &n);
    if (p == end && !rt->in_eof) return PPMP_WAIT; /* it may go on */
    if (p == digits) return ppmp_fail(rt, "input is not a number");
    *out = from_digits(digits, p, n, neg);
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

    uint64_t word;
    const uint8_t *p = val_text_bytes(t, &word), *end = p + val_text_len(t);
    while (p < end && is_space(*p)) p++;
    bool neg = p < end && *p == '-';
    if (neg) p++;
    const uint8_t *digits = p;
    uint64_t n;
    p = read_digits(p, end, &n);
    const uint8_t *digits_end = p;
    while (p < end && is_space(*p)) p++;
    bool ok = digits_end > digits && p == end;

    Val num = ok ? from_digits(digits, digits_end, n, neg) : VAL_ZERO;
    rt->stack[rt->sp - 1] = num;
    val_drop(t);
    return ppmp_push(rt, ok ? VAL_ONE : VAL_ZERO);
}
