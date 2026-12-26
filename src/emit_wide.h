/* Numbers of up to 127 bits in the fast version, for src/emit.c, which includes
 * this after src/emit_text.h. Their items have the kind WIDE and their type in C
 * is Wide, from src/rt/wide.h. */

/* A long literal as a Wide, if it fits. */
static bool wide_literal(const Gen *g, Item it, U128 *n) {
    if (it.kind != LITERAL) return false;
    Val v = g->p->lits[it.n];
    uint8_t bytes[16];
    if (val_is_neg(v) || val_bit_len(v) > 127) return false;
    val_text_copy(v, bytes, 0, sizeof bytes);
    memcpy(n, bytes, sizeof bytes);
    return true;
}
static Expr wide_const(U128 n) {
    Expr e;
    snprintf(e.s, sizeof e.s, "n_const(UINT64_C(%llu), UINT64_C(%llu))", (unsigned long long)(n >> 64), (unsigned long long)n);
    return e;
}
/* Any item but a text as a Wide, in C. */
static Expr wide_expr(const Gen *g, Item it) {
    Expr e;
    U128 n;
    if (it.kind == WIDE) snprintf(e.s, sizeof e.s, "n%d", (int)it.n);
    else if (wide_literal(g, it, &n)) e = wide_const(n);
    else snprintf(e.s, sizeof e.s, "n_word(%s)", expr(it).s);
    return e;
}

static bool is_two_power(U128 n) { return n && (n & (n - 1)) == 0; }

/* Do numbers of 127 bits pay for this divisor? What is divided by one of more than
 * 64 bits is mostly a product of two such numbers, which is too long. Only the
 * low bits of a product are always there. */
static bool good_divisor(uint8_t kind, U128 by) { return by >> 64 == 0 || (kind == OP_MOD && is_two_power(by)); }

/* What becomes of the result of operation `at` before `to`, if sums, products and
 * the like are all that is done with it at first. With LOW_BITS, *bits is how many
 * of them count, from the lowest. It looks into blocks that are called on the way, and
 * goes on where the block it is in came from. */
typedef enum { UNKNOWN_END, DIVIDED, LOW_BITS } End;
#define END_STEPS 24
#define END_CALLS 4
static End end_from(const Gen *g, uint32_t at, uint32_t to, uint64_t *bits, uint64_t *shifted) {
    const Program *p = g->p;
    int above = 0; /* values on the stack over the result */
    uint64_t shift = 0;
    Rest calls[END_CALLS];
    int ncalls = 0;
    const Rest *rest = g->rest;
    uint32_t i = at;
    for (int steps = 0; steps < END_STEPS; steps++) {
        for (i++; i >= to;) {
            const Rest *next = ncalls ? &calls[--ncalls] : rest;
            if (!next) return UNKNOWN_END;
            if (next == rest) rest = rest->up;
            i = next->at, to = next->to;
        }
        const uint8_t kind = p->ops[i].kind;
        switch ((OpKind)kind) {
        case OP_PUSH: case OP_GET: case OP_WHERE: above++; break;
        case OP_DUP:
            if (!above) return UNKNOWN_END;
            above++;
            break;
        case OP_OVER:
            if (above == 1) return UNKNOWN_END;
            above++;
            break;
        case OP_SWAP: above = above == 0 ? 1 : above == 1 ? 0 : above; break;
        case OP_ROT: above = above == 0 ? 1 : above == 1 ? 2 : above == 2 ? 0 : above; break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_OR: case OP_XOR: above -= above > 0; break;
        case OP_NEG: case OP_UP: case OP_DOWN: break;
        case OP_GOTO:
            if (!above) return UNKNOWN_END;
            above--;
            break;
        case OP_CALL: { /* the number of the block is on top */
            const uint32_t n = g->target ? g->target[i] : 0;
            if (!above || !n || ncalls == END_CALLS) return UNKNOWN_END;
            above--;
            calls[ncalls++] = (Rest){i + 1, to, NULL};
            i = p->blocks[n - 1].open, to = p->blocks[n - 1].close;
            break;
        }
        case OP_DIV: case OP_MOD: case OP_AND: {
            if (!above && kind == OP_AND) break;
            if (!above) return UNKNOWN_END;
            if (above-- > 1) break;
            if (p->ops[i - 1].kind != OP_PUSH) {
                if (kind == OP_AND) break;
                return DIVIDED;
            }
            Val by = p->lits[p->ops[i - 1].arg];
            uint64_t length = val_bit_len(by), low = 0;
            if (kind == OP_AND) {
                if (val_is_neg(by)) break;
                *bits = length + shift;
                return *bits <= 127 ? LOW_BITS : UNKNOWN_END;
            }
            while (low < length && !(val_text_byte(by, low / 8) >> low % 8 & 1)) low++;
            const bool power = !val_is_neg(by) && length && low + 1 == length;
            if (kind == OP_MOD && power && low + shift <= 127) {
                *bits = low + shift;
                return LOW_BITS;
            }
            if (kind == OP_DIV && power && low + shift <= 60) {
                /* Of a small number that is all that has to be right. */
                *shifted = shift += low;
                break;
            }
            return length <= 64 ? DIVIDED : UNKNOWN_END;
        }
        default: return UNKNOWN_END;
        }
    }
    return UNKNOWN_END;
}
static End end_of(const Gen *g, uint32_t at, uint32_t to, uint64_t *bits) {
    uint64_t shifted = 0;
    End end = end_from(g, at, to, bits, &shifted);
    /* Whatever comes after a division by a power of two, the division has an end. */
    return end == UNKNOWN_END && shifted ? DIVIDED : end;
}
/* Does the result of operation `at` need no test, since what it has over 62 bits
 * goes nowhere? */
static bool only_low(const Gen *g, uint32_t at, uint32_t to) {
    uint64_t bits;
    return end_of(g, at, to, &bits) == LOW_BITS && bits <= 62;
}

/* A product that needs no more, or hardly ever, since one factor is short. */
static bool stays_small(Gen *g, const Item *in, uint32_t at) {
    for (int k = 0; k < 2; k++)
        if (in[k].kind == NUMBER && in[k].n > -(1 << 16) && in[k].n < 1 << 16) return true;
    return sure(g, at, NO_OVERFLOW);
}

/* Does operation i of the fast version if it needs more than 63 bits, or most
 * likely does. Its values are held. */
static int wide_op(Gen *g, Held *h, uint32_t i, uint32_t to) {
    const uint8_t kind = g->p->ops[i].kind;
    if (!is_math(kind) && kind != OP_NEG && kind != OP_NOT && !is_bits(kind)) return NOT_DONE;
    const int n = op_info[kind].pops;
    const Item *in = h->v + h->n - n;
    const bool compares = kind == OP_EQ || kind == OP_LT || kind == OP_GT;
    bool wide = false, all_consts = true;
    U128 by = 0;
    for (int k = 0; k < n; k++) {
        bool literal = in[k].kind == LITERAL;
        if (literal && !wide_literal(g, in[k], &by)) return NOT_DONE;
        if (compares && in[k].kind == TEXT) return NOT_DONE;
        wide |= literal || in[k].kind == WIDE;
        all_consts &= literal || in[k].kind == NUMBER;
    }
    if (compares && !wide) return NOT_DONE;
    if (compares && ((in[0].kind == LITERAL && is_quote(g, in[0])) || is_quote(g, in[1]))) return NOT_DONE;
    if (all_consts) return NOT_DONE;
    uint64_t low = 0;
    End end = n == 2 && kind != OP_DIV && kind != OP_MOD && !compares ? end_of(g, i, to, &low) : UNKNOWN_END;
    if (!wide && end == LOW_BITS && low <= 62) return NOT_DONE; /* a Val can do that */
    /* Whatever comes next, this is better than to start with a Val each time. */
    if (!wide && end == UNKNOWN_END && kind == OP_MUL && ranges_too_long(g->ranges, i)) end = DIVIDED;
    if (!wide && !(kind == OP_MUL && end != UNKNOWN_END && !stays_small(g, in, i))) return NOT_DONE;
    /* With a constant of more than 64 bits, products get too long as well. */
    if (!compares && !is_two_power(by) && by >> 64 && end != LOW_BITS) return NOT_DONE;
    /* A product of small numbers with % right after it is one step in walk(). */
    const Op *op = &g->p->ops[i];
    if (!wide && i + 2 < to && op[1].kind == OP_PUSH && op[2].kind == OP_MOD) {
        Val v = g->p->lits[op[1].arg];
        if (val_is_small(v) && val_small(v) > 0) return NOT_DONE;
    }
    for (int k = 0; k < n; k++)
        if (in[k].kind == IN_VAR && !compares && wide) mark_source(g, in[k].from, WIDE);
    make_plain(g, h, i, false, n, TEXT);

    /* A constant to divide by. */
    bool divides = kind == OP_DIV || kind == OP_MOD, constant = false;
    if (divides) {
        constant = in[1].kind == NUMBER || in[1].kind == LITERAL;
        if (in[1].kind == NUMBER) by = in[1].n > 0 ? (U128)in[1].n : 0;
        if (constant && (by == 0 || !good_divisor(kind, by))) {
            make_plain(g, h, i, false, n, WIDE); /* 0 is for a negative one or the error */
            return NOT_DONE;
        }
        if (!constant && in[1].kind == WIDE) make_plain(g, h, i, false, 1, WIDE);
    }

    Held was = *h;
    in = was.v + h->n - n;
    h->n -= n;
    Item got;
    results(g, h, i, 1, &got);
    const int v = (int)got.n;
    Expr a = wide_expr(g, in[0]), b = n > 1 && !(divides && !constant) ? wide_expr(g, in[1]) : (Expr){""};
    bool small = false; /* is the result one that needs no more than a Val? */
    switch ((OpKind)kind) {
    case OP_EQ: case OP_LT: case OP_GT:
        line(g, i, "v%d = n_flag(%s %s %s);", v, a.s, kind == OP_EQ ? "==" : kind == OP_LT ? "<" : ">", b.s);
        small = true;
        break;
    case OP_NOT:
        line(g, i, "v%d = n_flag(%s == 0);", v, a.s);
        small = true;
        break;
    case OP_NEG: /* the lowest number of 128 bits is too long afterwards */
        line(g, i, "if (RARELY(!n_sub(0, %s, &n%d))) goto %s;", a.s, v, slow(g, &was, i, false).s);
        break;
    case OP_AND:
        /* With a longer constant, there is most likely more to come. */
        for (int k = 0; k < 2; k++) small |= in[k].kind == NUMBER && in[k].n >= 0 && in[k].n >> 48 == 0;
        line(g, i, small ? "v%d = val_of_small((int64_t)(%s & %s));" : "n%d = %s & %s;", v, a.s, b.s);
        break;
    case OP_OR: line(g, i, "n%d = %s | %s;", v, a.s, b.s); break;
    case OP_XOR: line(g, i, "n%d = %s ^ %s;", v, a.s, b.s); break;
    case OP_ADD: case OP_SUB: case OP_MUL: {
        const char *name = kind == OP_ADD ? "add" : kind == OP_SUB ? "sub" : "mul";
        if (end == LOW_BITS || !wide) line(g, i, "n%d = n_%s_low(%s, %s);", v, name, a.s, b.s);
        else line(g, i, "if (RARELY(!n_%s(%s, %s, &n%d))) goto %s;", name, a.s, b.s, v, slow(g, &was, i, false).s);
        break;
    }
    case OP_MOD:
        if (!constant) {
            line(g, i, "if (RARELY((int64_t)%s <= 0)) goto %s;", expr(in[1]).s, slow(g, &was, i, false).s);
            line(g, i, "v%d = n_mod_by(%s, val_small(%s));", v, a.s, expr(in[1]).s);
            small = true;
        } else {
            small = by <= (U128)1 << 62;
            const char *form = small ? "v%d = val_of_small((int64_t)(%s));" : "n%d = (Wide)(%s);";
            char value[sizeof(Expr) * 2];
            if (is_two_power(by)) {
                snprintf(value, sizeof value, "%s & %s", a.s, wide_const(by - 1).s);
            } else if (by >> 64) {
                snprintf(value, sizeof value, "n_mod_far(%s, (U128)%s)", a.s, wide_const(by).s);
            } else {
                int s = __builtin_clzll((uint64_t)by);
                uint64_t d = (uint64_t)by << s;
                snprintf(value, sizeof value, "n_mod(%s, UINT64_C(%llu), UINT64_C(%llu), %d)", a.s, (unsigned long long)by,
                         (unsigned long long)(~(U128)0 / d - ((U128)1 << 64)), s);
            }
            line(g, i, form, v, value);
        }
        break;
    default: { /* OP_DIV */
        char value[sizeof(Expr) * 2];
        if (!constant) {
            line(g, i, "if (RARELY((int64_t)%s <= 0)) goto %s;", expr(in[1]).s, slow(g, &was, i, false).s);
            snprintf(value, sizeof value, "n_div(%s, (U128)val_small(%s))", a.s, expr(in[1]).s);
        } else if (is_two_power(by)) {
            int s = by >> 64 ? 64 + __builtin_ctzll((uint64_t)(by >> 64)) : __builtin_ctzll((uint64_t)by);
            snprintf(value, sizeof value, "%s >> %d", a.s, s);
        } else {
            snprintf(value, sizeof value, "n_div(%s, (U128)%s)", a.s, wide_const(by).s);
        }
        /* What is left is mostly small, and good to know as such. */
        small = !constant || by >= 4;
        if (small) line(g, i, "FAST(v%d, n_small(%s, &x_), %s);", v, value, slow(g, &was, i, false).s);
        else line(g, i, "n%d = %s;", v, value);
        break;
    }
    }
    if (!small) got = typed_var(g, got, WIDE);
    return push(g, h, i, got) ? DONE : NO_ROOM;
}
