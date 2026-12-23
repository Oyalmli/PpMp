/* Where MP is, as far as that is known while src/emit.c writes a function. It is
 * at a cell whose number is known, or a known number of cells from where it was
 * when the function began. A block that calls itself mostly keeps its values in
 * cells around MP, and moves on by a few cells for the next call. So one look at
 * the window is enough for all cells of a call: they are its frame. */

/* What a block does to MP. It starts as NO_RETURN and can only move down. */
typedef struct Shift {
    enum { NO_RETURN, MOVES_BY, GOES_TO, GOES_ANYWHERE } kind;
    int64_t n;
} Shift;

/* The cells of a frame are at most this far from where MP was at the start. */
#define FRAME_MOST 4096

static bool same_shift(Shift a, Shift b) { return a.kind == b.kind && (a.kind == NO_RETURN || a.kind == GOES_ANYWHERE || a.n == b.n); }
static Shift shift_of_both(Shift a, Shift b) {
    if (a.kind == NO_RETURN || same_shift(a, b)) return b;
    return b.kind == NO_RETURN ? a : (Shift){GOES_ANYWHERE, 0};
}
static Shift then_by(Shift s, int64_t n) {
    if (s.kind != MOVES_BY && s.kind != GOES_TO) return s;
    return __builtin_add_overflow(s.n, n, &s.n) ? (Shift){GOES_ANYWHERE, 0} : s;
}
static Shift then(Shift s, Shift next) {
    if (s.kind == NO_RETURN) return s;
    return next.kind == MOVES_BY ? then_by(s, next.n) : next;
}

/* The small number that operation `at` finds on the stack, if it stands there. */
static bool number_before(const Program *p, uint32_t at, int64_t *n) {
    const bool negate = at > 1 && p->ops[at - 1].kind == OP_NEG;
    at -= negate;
    if (!at || p->ops[at - 1].kind != OP_PUSH || !val_is_small(p->lits[p->ops[at - 1].arg])) return false;
    *n = val_small(p->lits[p->ops[at - 1].arg]);
    if (negate) *n = -*n;
    return true;
}
/* The block that ends right before operation `at`, or 0. */
static uint32_t block_before(const Program *p, uint32_t at) {
    return at && p->ops[at - 1].kind == OP_RETURN ? p->ops[at - 1].arg : 0;
}

static Shift walk_shift(Gen *g, Shift s, uint32_t from, uint32_t to) {
    const Program *p = g->p;
    const Shift anywhere = {GOES_ANYWHERE, 0};
    int64_t n;
    for (uint32_t i = from; i < to && s.kind != NO_RETURN; i++) {
        const Op *op = &p->ops[i];
        switch ((OpKind)op->kind) {
        case OP_BLOCK: i = p->blocks[op->arg - 1].close; break;
        case OP_GOTO: s = number_before(p, i, &n) ? (Shift){GOES_TO, n} : anywhere; break;
        case OP_MOVE: s = number_before(p, i, &n) ? then_by(s, n) : anywhere; break;
        case OP_MOVE_CELL: s = anywhere; break;
        case OP_UP: s = then_by(s, 1); break;
        case OP_DOWN: s = then_by(s, -1); break;
        case OP_CALL: {
            uint32_t to_block = block_before(p, i) ? block_before(p, i) : g->target[i];
            s = to_block ? then(s, g->shift[to_block]) : anywhere;
            break;
        }
        case OP_IF: case OP_IF_ELSE: {
            uint32_t last = block_before(p, i), first = 0;
            if (op->kind == OP_IF_ELSE && last) first = block_before(p, p->blocks[last - 1].open);
            if (!last || (op->kind == OP_IF_ELSE && !first)) s = anywhere;
            else s = shift_of_both(then(s, g->shift[last]), first ? then(s, g->shift[first]) : s);
            break;
        }
        case OP_LOOP: case OP_MLOOP: {
            /* Is MP in the same place at the start of each pass? Once the answer is
             * no it stays that way, so that nested loops are not walked too often. */
            if (g->stays[i] == 2) s = anywhere;
            Shift end = walk_shift(g, s, i + 1, op->arg);
            if (end.kind != NO_RETURN && !same_shift(s, end)) {
                g->stays[i] = 2;
                s = anywhere;
                end = walk_shift(g, s, i + 1, op->arg);
            } else if (s.kind != GOES_ANYWHERE) {
                g->stays[i] = 1;
            }
            s = end;
            i = op->arg;
            break;
        }
        default: break;
        }
    }
    return s;
}

static void find_shifts(Gen *g) {
    const Program *p = g->p;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t n = p->nblocks; n > 0; n--) {
            const Block *b = &p->blocks[n - 1];
            Shift s = shift_of_both(g->shift[n], walk_shift(g, (Shift){MOVES_BY, 0}, b->open + 1, b->close));
            if (same_shift(s, g->shift[n])) continue;
            g->shift[n] = s;
            changed = true;
        }
    }
    walk_shift(g, (Shift){GOES_TO, 0}, 0, p->nops);
    /* x can make the window smaller, while a function counts on its size. */
    g->frames = true;
    for (uint32_t i = 0; i < p->nops; i++) g->frames &= p->ops[i].kind != OP_CLEAR;
}

/* ---- while writing ---- */

static void mp_lost(Held *h) { h->mp.known = h->mp.framed = false; }
static bool same_mp(const Held *a, const Held *b) {
    return a->mp.known == b->mp.known && a->mp.framed == b->mp.framed && a->mp.pos == b->mp.pos;
}
static void mp_by(Held *h, int64_t n) {
    if (__builtin_add_overflow(h->mp.pos, n, &h->mp.pos)) mp_lost(h);
}
static void mp_to(Held *h, int64_t n) {
    h->mp.known = true;
    h->mp.framed = false;
    h->mp.pos = n;
}

/* At the start of a loop, for all passes. */
static void mp_in_loop(const Gen *g, Held *h, uint32_t at) {
    if (may_move(g->p, at + 1, g->p->ops[at].arg) && g->stays[at] != 1) mp_lost(h);
}

/* A block that may move MP has returned. All leave the new one in R.mp, but that
 * is slower than to know it. */
static void mp_after(Gen *g, Held *h, uint32_t at, Shift s) {
    if (s.kind == MOVES_BY) {
        if (s.n) line(g, at, "mp += INT64_C(%lld);", (long long)s.n);
        line(g, at, "SURE(mp == R.mp);");
        mp_by(h, s.n);
    } else if (s.kind == GOES_TO) {
        line(g, at, "mp = INT64_C(%lld);", (long long)s.n);
        line(g, at, "SURE(mp == R.mp);");
        mp_to(h, s.n);
    } else {
        line(g, at, "mp = R.mp;");
        mp_lost(h);
    }
}

/* Is the cell at MP one of the frame? The fast version makes the frame large
 * enough for all cells it uses. What is written later has to do with that. */
static bool in_frame(Gen *g, const Held *h) {
    const int64_t pos = h->mp.pos;
    if (!g->frames || !g->block || !h->mp.framed || pos < -FRAME_MOST || pos > FRAME_MOST) return false;
    if (!g->fast) return g->framed && pos >= g->frame_low && pos <= g->frame_high;
    if (!g->out) return true;
    if (!g->framed) g->frame_low = g->frame_high = pos;
    g->framed = true;
    if (pos < g->frame_low) g->frame_low = pos;
    if (pos > g->frame_high) g->frame_high = pos;
    return true;
}
