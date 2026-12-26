/* ---- texts in the fast version ---- */

/* The fast version of a compiled function keeps a text as a pointer to its
 * bytes and a length, so that taking bytes off the front, cutting and splitting
 * only make new pointers. The bytes can be in the input buffer, in a constant
 * or in a Big. They are not changed while more than one place holds them.
 *
 * `own` holds the Big, with a reference, or is 0 for the other two. The input
 * buffer only moves when more is read. That is done by the slow version, which
 * has no Text, so before a call to a function that reads t_own makes a copy.
 *
 * With p == NULL it is a small number, whose word is in n. A program can use a
 * number as a text and the other way round, and most short texts are small. */
typedef struct {
    const uint8_t *p;
    uint64_t n; /* bytes, the last of which is not 0 */
    Val own;
} Text;

PPMP_HOT Text t_word(Val v) { return (Text){NULL, v, VAL_ZERO}; }
PPMP_HOT Text t_const(const uint8_t *p, uint64_t n) { return (Text){p, n, VAL_ZERO}; }

/* Is it small or a text? */
PPMP_HOT bool t_fits(Val v) { return val_is_small(v) || !val_big(v)->neg; }
PPMP_HOT Text t_of(Val v) {
    if (val_is_small(v)) return t_word(v);
    const Big *b = val_big(v);
    const uint8_t *p = (const uint8_t *)b->d + b->start;
    uint64_t top;
    memcpy(&top, p + ((size_t)b->len - 1) * 8, 8);
    return (Text){p, (uint64_t)b->len * 8 - (uint64_t)__builtin_clzll(top) / 8, v};
}

/* The text in a cell. `take` is for a cell that is set before anything else
 * looks at it, as in tape_take. */
#define t_get(mp, take, out) t_get_as(mp, take, out, CELLS_HERE)
PPMP_HOT bool t_get_as(int64_t mp, bool take, Text *out, int kind) {
    Val v = tape_get_as(&R.tape, mp, kind);
    if (!t_fits(v)) return false;
    *out = t_of(take ? tape_take_as(&R.tape, mp, kind) : val_keep(v));
    return true;
}

PPMP_HOT Text t_keep(Text t) {
    val_keep(t.own);
    return t;
}
/* The same bytes without counting, for as long as t is there, see is_lent. */
PPMP_HOT Text t_lend(Text t) { return (Text){t.p, t.n, VAL_ZERO}; }
PPMP_HOT void t_drop(Text t) { val_drop(t.own); }
PPMP_HOT bool t_take(Text t) { /* is it not 0? */
    val_drop(t.own);
    return t.n != 0;
}

PPMP_HOT uint64_t t_eight(const uint8_t *p) {
    uint64_t w;
    memcpy(&w, p, 8);
    return w;
}
/* Up to 8 bytes as a number. */
PPMP_HOT uint64_t t_load_exact(const uint8_t *p, uint64_t n) {
    if (n >= 4) {
        uint32_t lo, hi;
        memcpy(&lo, p, 4);
        memcpy(&hi, p + n - 4, 4);
        return lo | (uint64_t)hi << (n - 4) * 8;
    }
    return n ? p[0] | (uint64_t)p[n / 2] << n / 2 * 8 | (uint64_t)p[n - 1] << (n - 1) * 8 : 0;
}
/* The same without a branch on how many there are, for 1 to 8 bytes and with anything after
 * them. All of the page that a byte is in can be read. The C compiler must not see that this
 * may be more than the text has. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define T_EXACT 1
#endif
#endif
#if !defined(T_EXACT) && defined(__GNUC__) && !defined(__wasm__)
#define T_CAN_READ_ON(p) PPMP_USUAL(((uintptr_t)(p) & 4095) <= 4096 - 8)
#define T_HIDE(p) __asm__("" : "+r"(p))
#else
#define T_CAN_READ_ON(p) false
#define T_HIDE(p) ((void)0)
#endif
PPMP_HOT uint64_t t_near(const uint8_t *p, uint64_t n) {
    if (!T_CAN_READ_ON(p)) return t_load_exact(p, n);
    T_HIDE(p);
    return t_eight(p);
}
PPMP_HOT uint64_t t_load(const uint8_t *p, uint64_t n) {
    if (__builtin_constant_p(n)) return t_load_exact(p, n);
    return n ? t_near(p, n) & ~(uint64_t)0 >> (64 - n * 8) : 0;
}

/* As a small number. */
PPMP_HOT bool t_small(Text t, Val *out) {
    if (!t.p) {
        *out = t.n;
        return true;
    }
    if (t.n > 8) return false;
    uint64_t w = t_load(t.p, t.n);
    if (w > (uint64_t)VAL_SMALL_MAX) return false;
    val_drop(t.own);
    *out = val_of_small((int64_t)w);
    return true;
}

/* As a value, which takes the text. The Big becomes the value if nothing else
 * holds it, or if the text is all of it. */
__attribute__((noinline)) PPMP_FN Val t_value(const uint8_t *p, uint64_t n, Val own) {
    if (own == VAL_ZERO) return val_from_bytes(p, (size_t)n);
    Big *b = val_big(own);
    uint64_t start = (uint64_t)(p - (const uint8_t *)b->d);
    if (n > 8 && b->refs == 1 && start + (n + 7) / 8 * 8 <= (uint64_t)b->cap * 8) {
        b->start = (uint32_t)start;
        return big_of_bytes(b, n);
    }
    /* Its start and length may be from before the last change, and a new Big has the length 0. */
    if (n > 8 && b->refs > 1 && start == b->start && (n + 7) / 8 == b->len && n == val_text_len(own)) return own;
    Val v = val_from_bytes(p, (size_t)n);
    val_drop(own);
    return v;
}
PPMP_HOT Val t_val(Text t) { return t.p ? t_value(t.p, t.n, t.own) : t.n; }

/* The same with the usual case for a long text right there: the Big that it is
 * in only gets another start and length, and zeros after the last byte. */
PPMP_HOT Val t_val_here(Text t) {
    if (t.own != VAL_ZERO && t.n > 8 && t.p) {
        Big *b = val_big(t.own);
        uint64_t start = (uint64_t)(t.p - (const uint8_t *)b->d), len = (t.n + 7) / 8;
        if (b->refs == 1 && start + len * 8 <= (uint64_t)b->cap * 8 && (b->cap <= 8 || len >= b->cap / 3)) {
            uint8_t *last = (uint8_t *)b->d + start + (len - 1) * 8;
            uint64_t top = t_eight(last) & ~(uint64_t)0 >> (0 - t.n) % 8 * 8;
            memcpy(last, &top, 8);
            b->start = (uint32_t)start;
            b->len = (uint32_t)len;
            return t.own;
        }
    }
    return t_val(t);
}

/* Stores a text in the cell at mp. If the cell has the text that this one is a
 * part of, it lets go of that first, so that nothing needs to be copied. */
#define t_store(mp, t) t_store_as(mp, t, CELLS_HERE)
PPMP_HOT void t_store_as(int64_t mp, Text t, int kind) {
    if (t.own != VAL_ZERO && val_big(t.own)->refs == 2 && tape_get_as(&R.tape, mp, kind) == t.own)
        tape_set_as(&R.tape, mp, VAL_ZERO, kind);
    tape_set_as(&R.tape, mp, t_val_here(t), kind);
}

/* The same for a cell that is a C variable. */
#define OWN_SET_TEXT(name, text)                                                              \
    do {                                                                                      \
        const Text t_ = (text);                                                               \
        if (t_.own != VAL_ZERO && val_big(t_.own)->refs == 2 && (name) == t_.own) OWN_SET(name, VAL_ZERO); \
        OWN_SET(name, t_val_here(t_));                                                        \
    } while (0)

/* A text whose bytes stay where they are when more input is read. */
PPMP_FN Text t_own(Text t) {
    if (!t.p || t.own != VAL_ZERO) return t;
    return t_of(val_from_bytes(t.p, (size_t)t.n));
}

/* The place of the first newline, or have. Most lines are short, and without a branch on how
 * short they are. */
PPMP_HOT uint64_t t_newline(const uint8_t *p, uint64_t have) {
    uint64_t skip = 0;
#if defined(__aarch64__) && defined(__clang__)
    if (PPMP_USUAL(have >= 16)) {
        typedef uint8_t Bytes __attribute__((vector_size(16)));
        typedef uint16_t Pairs __attribute__((vector_size(16)));
        typedef uint8_t Halves __attribute__((vector_size(8)));
        Bytes b;
        memcpy(&b, p, 16);
        const Halves h = __builtin_convertvector((Pairs)(b == '\n') >> 4, Halves); /* 4 bits of each byte */
        uint64_t found;
        memcpy(&found, &h, 8);
        if (PPMP_USUAL(found != 0)) return (uint64_t)__builtin_ctzll(found) / 4;
        skip = 16;
    }
#endif
    const uint8_t *nl = have > skip ? memchr(p + skip, '\n', (size_t)(have - skip)) : NULL;
    return nl ? (uint64_t)(nl - p) : have;
}
/* The next line, if all of it is in the buffer. */
PPMP_HOT bool t_line(Text *out) {
    if (R.in_scan) return false;
    const uint8_t *p = R.in + R.in_pos;
    const uint64_t have = R.in_len - R.in_pos, n = t_newline(p, have);
    if (n == have) return false;
#ifdef __clang__
    __builtin_assume(p != NULL && p[n] == '\n');
#endif
    *out = t_const(p, n + 1);
    R.in_pos += out->n;
    return true;
}

/* A number from the input, if it is small and all of it is in the buffer. */
PPMP_FN bool t_number(Val *out) {
    if (R.in_pos == R.in_len) return false;
    const size_t pos = R.in_pos, scan = R.in_scan;
    Val v;
    if (read_number(&R, &v)) return false;
    if (val_is_small(v)) {
        *out = v;
        return true;
    }
    val_drop(v);
    R.in_pos = pos;
    R.in_scan = scan;
    return false;
}

PPMP_HOT Val t_length(Text t) {
    val_drop(t.own);
    return val_of_small(t.p ? (int64_t)t.n : f_bytes(t.n));
}
/* For a negative number the slow version has the error. */
PPMP_HOT bool t_is_text(Text t) { return t.p || (int64_t)t.n >= 0; }

PPMP_HOT bool t_first(Text t, Text *rest, Val *c) {
    if (t.p) {
        *c = 0;
        if (t.n) {
            *c = val_of_small(*t.p++);
            t.n--;
        }
        *rest = t;
        return true;
    }
    if ((int64_t)t.n < 0) return false;
    *c = t.n & 0x1fe;
    *rest = t_word(t.n >> 8 & ~(Val)1);
    return true;
}

/* The bits of the first 8 bytes that are in the mask, which is what & and % with a power
 * of two need. */
PPMP_HOT Val t_low(Text t, uint64_t mask) {
    if (!t.p) return val_of_small((int64_t)((uint64_t)val_small(t.n) & mask));
    const uint64_t w = mask < 256 ? (t.n ? *t.p : 0) : PPMP_USUAL(t.n >= 8) ? t_eight(t.p) : t_load(t.p, t.n);
    val_drop(t.own);
    return val_of_small((int64_t)(w & mask));
}
/* Without the first n bytes, for n below 8, which is a division by 256^n. */
PPMP_HOT Text t_skip(Text t, uint64_t n) {
    if (!t.p) return t_word(val_of_small(val_small(t.n) >> n * 8));
    if (n > t.n) n = t.n;
    t.p += n, t.n -= n;
    return t;
}

/* A word that has the top bit of the first byte that is c set, and none before
 * it, or 0 if there is no such byte. */
PPMP_HOT uint64_t t_match(uint64_t w, uint8_t c) {
    const uint64_t ones = 0x0101010101010101;
    w ^= ones * c;
    return (w - ones) & ~w & ones << 7;
}
__attribute__((noinline)) PPMP_FN uint64_t t_find_far(const uint8_t *p, uint64_t n, uint8_t c) {
    const uint8_t *found = memchr(p, c, (size_t)n);
    return found ? (uint64_t)(found - p) : n;
}
/* Where the byte c is first, or n. Most pieces are short. */
PPMP_HOT uint64_t t_find(const uint8_t *p, uint64_t n, uint8_t c) {
    uint64_t i = 0, x;
    for (; i + 8 <= n; i += 8) {
        if (i == 32) return 32 + t_find_far(p + 32, n - 32, c);
        x = t_match(t_eight(p + i), c);
        if (x) return i + (uint64_t)__builtin_ctzll(x) / 8;
    }
    if (n >= 8) { /* the last 8, some of them for the second time */
        x = t_match(t_eight(p + n - 8), c);
        return x ? n - 8 + (uint64_t)__builtin_ctzll(x) / 8 : n;
    }
    x = t_match(t_load(p, n), c);
    i = x ? (uint64_t)__builtin_ctzll(x) / 8 : n;
    return i < n ? i : n;
}

/* The two parts of t around the bytes from at to from. */
PPMP_HOT void t_parts(Text t, uint64_t at, uint64_t from, Text *rest, Text *first) {
    if (!t.p) {
        uint64_t w = t.n >> 1;
        *first = t_word(val_of_small((int64_t)(at < 8 ? w & (((uint64_t)1 << at * 8) - 1) : w)));
        *rest = t_word(from < 8 ? val_of_small((int64_t)(w >> from * 8)) : VAL_ZERO);
        return;
    }
    const uint8_t *p = t.p;
    *rest = from < t.n ? (Text){p + from, t.n - from, val_keep(t.own)} : t_word(VAL_ZERO);
    while (at && RARELY(p[at - 1] == 0)) at--; /* these are zeros in front of a number */
    *first = (Text){p, at, t.own};
}
PPMP_HOT bool t_split(Text t, Val c, Text *rest, Text *first) {
    if (c >> 9) return false; /* not a byte */
    uint64_t n = t.n, at;
    if (t.p) {
        at = t_find(t.p, n, (uint8_t)(c >> 1));
    } else {
        if ((int64_t)n < 0) return false;
        uint64_t x = t_match(n >> 1, (uint8_t)(c >> 1));
        n = (uint64_t)f_bytes(n);
        at = x ? (uint64_t)__builtin_ctzll(x) / 8 : n;
        if (at > n) at = n;
    }
    t_parts(t, at, at + 1, rest, first);
    return true;
}
PPMP_HOT bool t_cut(Text t, Val n, Text *rest, Text *first) {
    if ((int64_t)n < 0 || !t_is_text(t)) return false;
    uint64_t len = t.p ? t.n : (uint64_t)f_bytes(t.n), at = n >> 1;
    if (at > len) at = len;
    t_parts(t, at, at, rest, first);
    return true;
}

/* Reads a text as a number. The slow version does long numbers. */
__attribute__((noinline)) PPMP_FN bool t_to_int_any(const uint8_t *p, uint64_t len, Val own, Val *n, Val *ok) {
    uint8_t bytes[8];
    if (!p) { /* a small one */
        if ((int64_t)len < 0) return false;
        uint64_t w = len >> 1;
        memcpy(bytes, &w, 8);
        p = bytes;
        len = (uint64_t)f_bytes(len);
    }
    const uint8_t *end = p + len;
    while (p < end && is_space(*p)) p++;
    bool neg = p < end && *p == '-';
    p += neg;
    const uint8_t *digits = p;
    uint64_t sum;
    p = read_digits(p, end, &sum);
    int64_t count = p - digits;
    while (p < end && is_space(*p)) p++;
    bool good = count > 0 && p == end;
    if (good && count > DIGITS_SMALL) return false;
    val_drop(own);
    *n = good ? val_of_small(neg ? -(int64_t)sum : (int64_t)sum) : VAL_ZERO;
    *ok = good ? VAL_ONE : VAL_ZERO;
    return true;
}
/* Most have up to 8 characters, with nothing but a newline after them. This has no branch on
 * how many digits there are, as in read_digits. */
PPMP_HOT bool t_to_int(const uint8_t *p, uint64_t len, Val own, Val *n, Val *ok) {
    uint64_t w, k = len;
    if (p) {
        k -= len && p[len - 1] == '\n';
        if (k == 0) { /* an empty line */
            val_drop(own);
            *n = *ok = VAL_ZERO;
            return true;
        }
        if (RARELY(k > 8)) return t_to_int_any(p, len, own, n, ok);
        w = t_near(p, k);
    } else {
        if (RARELY((int64_t)len <= 0)) return t_to_int_any(p, len, own, n, ok);
        w = len >> 1;
        k = (uint64_t)f_bytes(len);
    }
    const uint64_t neg = (uint8_t)w == '-';
    w >>= neg * 8;
    k -= neg; /* if that leaves none, it finds a byte that is not a digit */
    w = (w ^ EVERY_BYTE('0')) << (-k * 8 & 63);
    if (RARELY(((w + EVERY_BYTE(6)) | w) & EVERY_BYTE(0xf0))) return t_to_int_any(p, len, own, n, ok);
    w = (w * 10 + (w >> 8)) & 0x00ff00ff00ff00ffull;
    w = (w * 100 + (w >> 16)) & 0x0000ffff0000ffffull;
    w = (w * 10000 + (w >> 32)) & 0xffffffffull;
    val_drop(own);
    *n = val_of_small(neg ? -(int64_t)w : (int64_t)w);
    *ok = VAL_ONE;
    return true;
}

__attribute__((noinline)) PPMP_FN void t_put(const uint8_t *p, uint64_t n) {
    if (RARELY(n > PPMP_OUT_CAP - R.out_len)) {
        ppmp_out(&R, p, (size_t)n);
        return;
    }
    copy_bytes(R.out + R.out_len, p, n);
    out_add(&R, n);
}
PPMP_HOT bool t_write(Text t) {
    if (!t.p) return f_write(t.n);
    t_put(t.p, t.n);
    val_drop(t.own);
    return true;
}
/* Writes the cell at mp, whatever text it holds. */
PPMP_FN bool t_write_cell(int64_t mp) {
    Val v = tape_get(&R.tape, mp);
    if (val_is_small(v)) return f_write(v);
    if (val_big(v)->neg) return false;
    Text t = t_of(v);
    t_put(t.p, t.n);
    return true;
}
/* A constant, whose length the C compiler can see. */
PPMP_HOT void t_write_const(const uint8_t *p, uint64_t n) {
    if (RARELY(n > PPMP_OUT_CAP - R.out_len) || n > 256) {
        t_put(p, n);
        return;
    }
    memcpy(R.out + R.out_len, p, (size_t)n);
    out_add(&R, n);
}

/* Takes both and says whether they are the same. */
PPMP_HOT Val t_same_word(Text t, Val v) {
    if (!t.p) return t.n == v ? VAL_ONE : VAL_ZERO;
    bool same;
    if (__builtin_constant_p(v) && (int64_t)v > 0) { /* only one length will do */
        const uint64_t n = (uint64_t)f_bytes(v);
        uint64_t w = 0;
        same = t.n == n && (memcpy(&w, t.p, (size_t)n), w == v >> 1);
    } else {
        same = t.n <= 8 && (int64_t)v >= 0 && t_load(t.p, t.n) == v >> 1;
    }
    val_drop(t.own);
    return same ? VAL_ONE : VAL_ZERO;
}
PPMP_HOT Val t_same_const(Text t, const uint8_t *p, uint64_t n) {
    bool same = t.p && t.n == n && memcmp(t.p, p, (size_t)n) == 0;
    val_drop(t.own);
    return same ? VAL_ONE : VAL_ZERO;
}
PPMP_HOT Val t_same(Text t, Text u) {
    if (!t.p) return t_same_word(u, t.n);
    if (!u.p) return t_same_word(t, u.n);
    bool same = t.n == u.n && memcmp(t.p, u.p, (size_t)t.n) == 0;
    val_drop(t.own);
    val_drop(u.own);
    return same ? VAL_ONE : VAL_ZERO;
}
/* -1, 0 or 1 as t is below u, the same or above it. The last byte counts most. */
__attribute__((noinline)) PPMP_FN int t_compare(const Text *t, const Text *u) {
    int64_t x = (int64_t)t->n >> 1, y = (int64_t)u->n >> 1;
    int way;
    if (t->p && t->n <= 8 && u->p && u->n <= 8) {
        uint64_t a = t_load(t->p, t->n), b = t_load(u->p, u->n);
        way = a < b ? -1 : a > b;
    } else if (t->p && u->p) {
        uint64_t i = t->n;
        way = t->n < u->n ? -1 : t->n > u->n;
        while (!way && i >= 8) {
            uint64_t a = t_eight(t->p + i - 8), b = t_eight(u->p + i - 8);
            way = a < b ? -1 : a > b;
            i -= 8;
        }
        if (!way) {
            uint64_t a = t_load(t->p, i), b = t_load(u->p, i);
            way = a < b ? -1 : a > b;
        }
    } else if (t->p) {
        uint64_t a = t->n > 8 ? ~(uint64_t)0 : t_load(t->p, t->n);
        way = y < 0 || a > (uint64_t)y ? 1 : a == (uint64_t)y ? 0 : -1;
    } else if (u->p) {
        uint64_t b = u->n > 8 ? ~(uint64_t)0 : t_load(u->p, u->n);
        way = x < 0 || b > (uint64_t)x ? -1 : b == (uint64_t)x ? 0 : 1;
    } else {
        way = x < y ? -1 : x > y;
    }
    val_drop(t->own);
    val_drop(u->own);
    return way;
}
PPMP_HOT Val t_less(Text t, Text u) { return t_compare(&t, &u) < 0 ? VAL_ONE : VAL_ZERO; }
PPMP_HOT Val t_greater(Text t, Text u) { return t_compare(&t, &u) > 0 ? VAL_ONE : VAL_ZERO; }

/* ---- building ---- */

/* A Big that this text holds alone, or NULL. It can grow where it is. */
PPMP_HOT Big *t_alone(Text t) { return t.own != VAL_ZERO && val_big(t.own)->refs == 1 ? val_big(t.own) : NULL; }

/* t followed by u, in new memory unless one of them has room for the other.
 * The room that a new one gets is on the side of the shorter part, since that
 * is the side where a text that is made of many pieces grows. The arguments
 * are those of two Texts, one by one to have them in registers. */
__attribute__((noinline)) PPMP_FN Text t_join_long(const uint8_t *tp, uint64_t tn, Val town, const uint8_t *up,
                                                   uint64_t un, Val uown, uint32_t at) {
    uint64_t tw = tn >> 1, uw = un >> 1;
    if (!tp) tp = (const uint8_t *)&tw, tn = (uint64_t)f_bytes(tn);
    if (!up) up = (const uint8_t *)&uw, un = (uint64_t)f_bytes(un);
    if (tn == 0 || un == 0) { /* the other has no bytes, but may hold a Big */
        val_drop(tn ? uown : town);
        if (tn) return tp == (const uint8_t *)&tw ? t_word(tw << 1) : (Text){tp, tn, town};
        return up == (const uint8_t *)&uw ? t_word(uw << 1) : (Text){up, un, uown};
    }
    if (town != VAL_ZERO && val_big(town)->refs == 1) {
        Big *b = val_big(town);
        if (tp + tn + un <= (const uint8_t *)(b->d + b->cap)) {
            copy_bytes((uint8_t *)(uintptr_t)tp + tn, up, un);
            val_drop(uown);
            return (Text){tp, tn + un, town};
        }
    }
    if (uown != VAL_ZERO && val_big(uown)->refs == 1 && (uint64_t)(up - (const uint8_t *)val_big(uown)->d) >= tn) {
        copy_bytes((uint8_t *)(uintptr_t)up - tn, tp, tn);
        val_drop(town);
        return (Text){up - tn, tn + un, uown};
    }
    R.at = at;
    uint64_t total = tn + un, spare = total / 2 + 24, limbs = (total + spare) / 8 + 1;
    if (limbs > BIG_MAX_LIMBS) limbs = total / 8 + 1;
    Big *b = big_new(limbs);
    uint8_t *to = (uint8_t *)b->d;
    /* A limb is left at the end, as whole limbs from any start must fit. */
    if (un > tn && (uint64_t)b->cap * 8 >= total + 8) to += (uint64_t)b->cap * 8 - total - 8;
    copy_bytes(to, tp, tn);
    copy_bytes(to + tn, up, un);
    val_drop(town);
    val_drop(uown);
    return (Text){to, total, val_of_big(b)};
}
PPMP_HOT bool t_join(uint32_t at, Text t, Text u, Text *out) {
    if (!u.p) {
        if ((int64_t)u.n < 0) return false;
        if (!t.p) {
            if ((int64_t)t.n < 0) return false;
            Val r;
            if (f_join(t.n, u.n, &r)) {
                *out = t_word(r);
                return true;
            }
        } else if (t.n) {
            Big *b = t_alone(t);
            if (b && t.p + t.n + 8 <= (const uint8_t *)(b->d + b->cap)) {
                uint64_t w = u.n >> 1;
                memcpy((uint8_t *)(uintptr_t)t.p + t.n, &w, 8);
                t.n += (uint64_t)f_bytes(u.n);
                *out = t;
                return true;
            }
        }
    } else if (!t.p && (int64_t)t.n < 0) {
        return false;
    }
    *out = t_join_long(t.p, t.n, t.own, u.p, u.n, u.own, at);
    return true;
}

/* The byte c in front of rest. */
PPMP_HOT bool t_prepend(uint32_t at, Text rest, Val c, Text *out) {
    if (c >> 9) return false;
    if (rest.p && rest.n) {
        Big *b = t_alone(rest);
        if (b && rest.p > (const uint8_t *)b->d) {
            uint8_t *p = (uint8_t *)(uintptr_t)rest.p - 1;
            *p = (uint8_t)(c >> 1);
            *out = (Text){p, rest.n + 1, rest.own};
            return true;
        }
    } else {
        Val r;
        if (rest.p) { /* nothing */
            val_drop(rest.own);
            rest = t_word(VAL_ZERO);
        }
        if (f_prepend(rest.n, c, &r)) {
            *out = t_word(r);
            return true;
        }
        if ((int64_t)rest.n < 0) return false;
    }
    /* A join, but one that keeps a NUL byte in front. */
    const uint8_t byte = (uint8_t)(c >> 1);
    *out = t_join_long(&byte, 1, VAL_ZERO, rest.p, rest.n, rest.own, at);
    return true;
}

/* ---- texts as keys of the map ---- */

/* A text of up to 7 bytes is a small number, and those are quick to find. The
 * operations below take the text, but not if they return false. */
PPMP_HOT bool t_key(Text t, Val *out) {
    if (!t.p) {
        *out = t.n;
        return true;
    }
    if (t.n > 7) return false;
    *out = val_of_small((int64_t)t_load(t.p, t.n));
    return true;
}
/* What the map has for t. This one does not take it, and gives no count. */
__attribute__((noinline)) PPMP_FN Val t_map_look_long(Text t) {
    const Val k = t_val(t_keep(t)), v = map_get_any(&R.map, k);
    val_drop(k);
    return v;
}
PPMP_HOT Val t_map_look(Text t) {
    Val k;
    return PPMP_USUAL(t_key(t, &k)) ? map_get(&R.map, k) : t_map_look_long(t);
}
__attribute__((noinline)) PPMP_FN void t_map_set_long(Text t, Val v) {
    const Val k = t_val(t);
    map_set_any(&R.map, k, v);
    val_drop(k);
}
PPMP_HOT void t_map_set(Text t, Val v) {
    Val k;
    if (!PPMP_USUAL(t_key(t, &k))) {
        t_map_set_long(t, v);
        return;
    }
    if (val_is_small(v)) map_set(&R.map, k, v);
    else map_set_any(&R.map, k, v);
    t_drop(t);
}
__attribute__((noinline)) PPMP_FN bool t_map_add_long(Val n, Text t, Val *out) {
    const Val k = t_val(t_keep(t));
    const bool ok = f_map_add_any(n, k, out);
    val_drop(k);
    return ok;
}
PPMP_HOT bool t_map_add(Val n, Text t, Val *out) {
    Val k;
    if (!(PPMP_USUAL(t_key(t, &k)) ? f_map_add(n, k, out) : t_map_add_long(n, t, out))) return false;
    t_drop(t);
    return true;
}
