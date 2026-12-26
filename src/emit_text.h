/* Texts in the fast version, for src/emit.c, which includes this in one place.
 *
 * All variables of the fast version hold small numbers, except those for items
 * of the kind TEXT. Their C type is Text, from src/rt/text.h: a pointer to
 * bytes and a length, or a small number. So a loop over a line of input works
 * on two registers, and nothing is copied or counted. The kind WIDE, which is
 * for numbers, goes the same ways. Its operations are in src/emit_wide.h.
 *
 * An operation that gives a text says so by itself. Where a value comes from
 * somewhere else, such as a cell, a call or the pass before in a loop, only
 * what happens to it later tells if it is a text. For that the fast version is
 * walked a few times without writing anything. Each time an item turns out to
 * be used as a text, or a text goes to a place that expects a number, the place
 * it is from gets a mark in g->marks, and the next walk has a TEXT there. The
 * marks only make programs faster. Without one, a number is what the fast
 * version expects, and a text that is too long for that goes to the slow one. */

/* Item.from is the mark for an item: the operation it is from, how, and which
 * one it is of those. */
enum { AT_START, FROM_IF, FROM_OP, FROM_STACK, MARKS };
/* AT_START: at the start of a loop, an if or a block, from the top, or for a
 *           block from the bottom
 * FROM_IF:  added by the blocks of an if, from the bottom
 * FROM_OP:  left by a call, by g or by G, from the bottom
 * FROM_STACK: taken from the stack in memory by this operation, from the top */
static uint64_t mark_of(uint32_t at, int how, int which) {
    return which >= 0 && which < 64 ? ((uint64_t)at * MARKS + (uint64_t)how) * 64 + (uint64_t)which + 1 : 0;
}
static uint64_t *marks_at(const Gen *g, uint64_t from, int kind) {
    return &g->marks[(from - 1) / 64 * 2 + (kind == WIDE)];
}
static void mark(Gen *g, uint64_t from, int kind) {
    if (!from || !g->learning) return;
    uint64_t *marks = marks_at(g, from, kind), bit = (uint64_t)1 << (from - 1) % 64;
    if (!(*marks & bit)) g->learned = true;
    *marks |= bit;
}
/* The kind that is expected there: TEXT, WIDE or IN_VAR. */
static int marked(const Gen *g, uint32_t at, int how, int which) {
    uint64_t from = mark_of(at, how, which);
    if (!g->fast || !from) return IN_VAR;
    if (*marks_at(g, from, TEXT) >> (from - 1) % 64 & 1) return TEXT;
    return *marks_at(g, from, WIDE) >> (from - 1) % 64 & 1 ? WIDE : IN_VAR;
}

/* The same for an item that is used in a way which says less. It is written or
 * measured, but a loop may well count through the characters it writes. Or it
 * meets a long constant, but a number that counts passes can do that too. */
static void mark_source(Gen *g, uint64_t from, int kind) {
    if (!from) return;
    uint64_t place = (from - 1) / 64;
    uint8_t op = g->p->ops[place / MARKS].kind;
    if (op == OP_GET || op == OP_MAP_GET || op == OP_CALL || op == OP_BLOCK || place % MARKS == FROM_STACK) mark(g, from, kind);
}

/* The bit in Gen.texts for the cell that operation `at` uses. */
static uint64_t text_cell(const Gen *g, uint32_t at) {
    const int own = ranges_owner(g->ranges, at);
    return UINT64_C(1) << (own >= 0 && own < 63 ? own : 63);
}
/* An item is used as a number, but in a way that is as good for a text. If it comes from a
 * cell that gets texts, it most likely is one. */
static void mark_if_text(Gen *g, uint64_t from) {
    if (!from) return;
    const uint64_t place = (from - 1) / 64;
    const uint32_t at = (uint32_t)(place / MARKS);
    const int own = ranges_owner(g->ranges, at);
    if (g->p->ops[at].kind != OP_GET || (own >= 0 ? !ranges_owned_any(g->ranges, own) : ranges_fact(g->ranges, at, FACT_CELL))) return;
    const uint64_t cell = text_cell(g, at);
    g->ask_texts |= cell;
    if (g->texts & cell) mark(g, from, TEXT);
}

static bool is_typed(Item it) { return it.kind == TEXT || it.kind == WIDE; }
/* A long literal that the source has as a text. */
static bool is_quote(const Gen *g, Item it) { return it.kind == LITERAL && g->quotes[it.n]; }

__extension__ typedef unsigned __int128 U128;
static bool wide_literal(const Gen *g, Item it, U128 *n);
static Expr wide_expr(const Gen *g, Item it);

/* The variable of an item. */
static Expr var_of(Item it) {
    Expr e;
    snprintf(e.s, sizeof e.s, "%c%d", it.kind == TEXT ? 't' : it.kind == WIDE ? 'n' : it.bare ? 'i' : 'v', (int)it.n);
    return e;
}
/* Any item as a Text, in C. */
static Expr text_expr(Item it) {
    Expr e;
    if (it.kind == TEXT) snprintf(e.s, sizeof e.s, "t%d", (int)it.n);
    else if (it.kind == LITERAL) snprintf(e.s, sizeof e.s, "t_const(lit%d, sizeof lit%d)", (int)it.n, (int)it.n);
    else snprintf(e.s, sizeof e.s, "t_word(%s)", expr(it).s);
    return e;
}
static Expr as_kind(const Gen *g, Item it, int kind) {
    return kind == TEXT ? text_expr(it) : kind == WIDE ? wide_expr(g, it) : expr(it);
}
static const char *type_of(int kind) { return kind == TEXT ? "Text" : kind == WIDE ? "Wide" : "Val"; }
/* The start of the functions for a kind, such as t_of and t_fits. */
static char letter_of(int kind) { return kind == TEXT ? 't' : 'n'; }

/* The variable of that kind that has the number of an item's variable. */
static Item typed_var(Gen *g, Item it, int kind) {
    it.kind = kind;
    it.bare = false;
    if (kind == TEXT) g->text_vars |= (uint64_t)1 << it.n;
    if (kind == WIDE) g->wide_vars |= (uint64_t)1 << it.n;
    return it;
}

/* Puts the item at place i, which is not a TEXT or WIDE, in a variable of that kind. */
static void make_typed(Gen *g, Held *h, uint32_t at, int i, int kind) {
    Item it = h->v[i], var = it.kind == IN_VAR ? it : new_var(g, h);
    if (kind == TEXT) mark(g, it.from, kind);
    else mark_source(g, it.from, kind);
    var = typed_var(g, var, kind);
    var.at = it.at;
    var.from = it.from;
    line(g, at, "%s = %s;", var_of(var).s, as_kind(g, it, kind).s);
    h->v[i] = var;
}

/* The kind of variable for a long literal, or IN_VAR if the fast version has none.
 * What starts above 64 bits mostly gets products that are too long for a WIDE. */
static int literal_kind(const Gen *g, Item it) {
    U128 n;
    if (is_quote(g, it)) return TEXT;
    return wide_literal(g, it, &n) && (n >> 64 == 0 || (n & (n - 1)) == 0) ? WIDE : IN_VAR;
}

/* Is it better to have this item in a variable of another kind from here on?
 * no_literals() has been there before, so that no literal gets IN_VAR. */
static int kind_at(const Gen *g, Item it, uint32_t at, int which) {
    if (!g->fast || is_typed(it)) return IN_VAR;
    return it.kind == LITERAL ? literal_kind(g, it) : marked(g, at, AT_START, which);
}

/* Makes a small number of the item at place i, which is a TEXT or WIDE. If it is
 * not small, the slow version goes on from before or after the operation. */
static void make_plain_one(Gen *g, Held *h, uint32_t at, bool after, int i) {
    Item var = h->v[i];
    var.kind = IN_VAR;
    line(g, at, "FAST(%s, %c_small(%s, &x_), %s);", expr(var).s, letter_of(h->v[i].kind), var_of(h->v[i]).s,
         slow(g, h, at, after).s);
    h->v[i] = var;
}
/* The same for those of the top n items that are of this kind. */
static void make_plain(Gen *g, Held *h, uint32_t at, bool after, int n, int kind) {
    for (int i = h->n - n; g->fast && i < h->n; i++)
        if (is_typed(h->v[i]) && h->v[i].kind == (unsigned)kind) make_plain_one(g, h, at, after, i);
}

/* Before the held values from place `first` on move to the places in `to`. If
 * `first` is below 0, the lowest places get others later. */
static void make_fit_at(Gen *g, Held *h, uint32_t at, bool after, const Held *to, int first) {
    if (!g->fast) return;
    for (int k = 0; k < to->n; k++) {
        const int i = first + k;
        if (i < 0 || i >= h->n) continue;
        Item it = h->v[i];
        const int kind = to->v[k].kind;
        U128 n;
        const bool wide = wide_literal(g, it, &n);
        if (kind == TEXT) mark(g, it.from, kind);
        if (kind == WIDE) mark_source(g, it.from, kind);
        if (is_typed(it) && it.kind != (unsigned)kind) {
            if (kind == IN_VAR || it.kind == TEXT) mark(g, to->v[k].from, it.kind);
            make_plain_one(g, h, at, after, i);
        } else if (it.kind == LITERAL && kind != TEXT && !(kind == WIDE && wide)) {
            if (is_quote(g, it)) mark(g, to->v[k].from, TEXT);
            else if (wide) mark(g, to->v[k].from, WIDE);
            line(g, at, "goto %s;", slow(g, h, at, after).s);
        }
    }
}
static void make_fit(Gen *g, Held *h, uint32_t at, bool after, const Held *to) {
    make_fit_at(g, h, at, after, to, 0);
}

/* The n items from place `first` on have come from somewhere as a Val. Each gets
 * the kind that is expected there. */
static void take_kinds(Gen *g, Held *h, uint32_t at, bool after, int first, int n, bool sure_small) {
    Held small = {.n = 0};
    int kinds[MAX_HELD];
    Expr typed = {""};
    size_t len = 0;
    for (int i = 0; i < n; i++) {
        Item it = h->v[first + i];
        uint64_t place = it.from ? (it.from - 1) / 64 : 0;
        kinds[i] = it.from ? marked(g, (uint32_t)(place / MARKS), (int)(place % MARKS), (int)((it.from - 1) % 64)) : IN_VAR;
        if (kinds[i] == IN_VAR) small.v[small.n++] = it;
        else len += (size_t)snprintf(typed.s + len, sizeof typed.s - len, " && %c_fits(v%d)", letter_of(kinds[i]), (int)it.n);
    }
    if (sure_small || (g->ranges && ranges_all_small(g->ranges))) small.n = 0;
    if (small.n || len) line(g, at, "if (RARELY(!(%s%s))) goto %s;", all_small(small.v, small.n).s, typed.s, slow(g, h, at, after).s);
    for (int i = 0; i < n; i++) {
        Item *it = &h->v[first + i];
        if (kinds[i] == IN_VAR) continue;
        *it = typed_var(g, *it, kinds[i]);
        line(g, at, "%s = %c_of(v%d);", var_of(*it).s, letter_of(kinds[i]), (int)it->n);
    }
}

/* The n values under the held ones have been taken from the stack in memory. */
static void check_taken(Gen *g, Held *h, uint32_t at, int n) {
    if (!g->fast) return;
    for (int i = 0; i < n; i++) h->v[i].from = mark_of(at, FROM_STACK, n - 1 - i);
    take_kinds(g, h, at, false, 0, n, false);
}

/* Is there an operation g or G in from..to-1 that most likely gets no small number? */
static bool reads_text(const Gen *g, uint32_t from, uint32_t to) {
    for (uint32_t i = from; g->fast && i < to; i++)
        if ((g->p->ops[i].kind == OP_GET || g->p->ops[i].kind == OP_MAP_GET) && marked(g, i, FROM_OP, 0) != IN_VAR) return true;
    return false;
}

/* New variables for the n results of an operation that has taken its values. */
static void results(Gen *g, const Held *h, uint32_t at, int n, Item *got) {
    for (int j = n; j-- > 0;) {
        int var = 0;
        for (bool used = true; used;) { /* free of the held and the new ones */
            used = j + 1 < n && got[j + 1].n == var;
            for (int m = 0; m < h->n; m++) used |= in_c(h->v[m]) && h->v[m].n == var;
            var += used;
        }
        if (var >= g->vars) g->vars = var + 1;
        got[j] = (Item){.kind = IN_VAR, .n = var, .at = at};
    }
}

/* For a % or & with this number, which bits of the other one count? 0 if those are not
 * just some of the low ones. */
static uint64_t low_mask(uint8_t kind, Item by) {
    if (by.kind != NUMBER || by.n <= 0) return 0;
    if (kind == OP_AND) return (uint64_t)by.n;
    return kind == OP_MOD && (by.n & (by.n - 1)) == 0 ? (uint64_t)by.n - 1 : 0;
}
/* A / by this number takes so many bytes off, or 0. */
static int bytes_off(uint8_t kind, Item by) {
    if (kind != OP_DIV || by.kind != NUMBER || by.n < 256 || (by.n & (by.n - 1))) return 0;
    const int bits = __builtin_ctzll((uint64_t)by.n);
    return bits % 8 ? 0 : bits / 8;
}

/* Does operation i of the fast version if it works on texts. Its values are
 * held. Otherwise the values are small numbers afterwards. */
enum { NOT_DONE, DONE, NO_ROOM };
static int text_op(Gen *g, Held *h, uint32_t i) {
    const uint8_t kind = g->p->ops[i].kind;
    const OpInfo *info = &op_info[kind];
    const int n = (int)op_pops(&g->p->ops[i]);
    make_plain(g, h, i, false, n, WIDE);
    const Item *in = h->v + h->n - n;
    const bool first = n > 0 && (in[0].kind == TEXT || in[0].kind == LITERAL);
    const bool second = n > 1 && (in[1].kind == TEXT || in[1].kind == LITERAL);
    unsigned at = (unsigned)i;

    switch ((OpKind)kind) {
    case OP_FIRST:
        mark(g, in[0].from, TEXT);
        if (!first) return NOT_DONE;
        break;
    case OP_SPLIT: case OP_CUT: case OP_TO_INT:
        mark(g, in[0].from, TEXT);
        if (n > 1) make_plain(g, h, i, false, 1, TEXT);
        if (n > 1 && in[1].kind == LITERAL) return NOT_DONE;
        break;
    case OP_PREPEND:
        make_plain(g, h, i, false, 1, TEXT);
        if (in[1].kind == LITERAL) return NOT_DONE;
        break;
    case OP_LENGTH: case OP_WRITE:
        mark_source(g, in[0].from, TEXT);
        if (!first) return NOT_DONE;
        break;
    case OP_EQ: case OP_LT: case OP_GT:
        if (!first && !second) return NOT_DONE;
        mark(g, in[0].from, TEXT);
        mark(g, in[1].from, TEXT);
        break;
    case OP_NOT:
        if (!first) return NOT_DONE;
        break;
    case OP_JOIN: case OP_LINE: case OP_NUMBER:
        break;
    case OP_MOD: case OP_AND: case OP_DIV:
        if (low_mask(kind, in[1]) || bytes_off(kind, in[1])) {
            if (in[0].kind == TEXT) break;
            if (low_mask(kind, in[1]) % 256 == 255 || kind == OP_DIV) mark_if_text(g, in[0].from);
        }
        make_plain(g, h, i, false, n, TEXT);
        return NOT_DONE;
    default:
        make_plain(g, h, i, false, n, TEXT);
        return NOT_DONE;
    }

    if (does_io(kind)) {
        store_cell(g, h);
        g->tape = true;
    }
    Held was = *h;
    in = was.v + h->n - n;
    h->n -= n;
    Item got[2];
    results(g, h, i, info->pushes, got);
    Expr a = n ? text_expr(in[0]) : (Expr){""}, b = n > 1 ? text_expr(in[1]) : (Expr){""};
    const Expr result = info->pushes ? expr(got[0]) : (Expr){""};
    const char *out = result.s;
    bool goes_back = !has_fast(kind);
    switch ((OpKind)kind) {
    case OP_FIRST:
        got[0] = typed_var(g, got[0], TEXT);
        got[0].lent = in[0].kind == TEXT && in[0].lent;
        line(g, i, "if (RARELY(!t_first(%s, &t%d, &v%d))) goto %s;", a.s, (int)got[0].n, (int)got[1].n, slow(g, &was, i, false).s);
        break;
    case OP_SPLIT: case OP_CUT:
        got[0] = typed_var(g, got[0], TEXT);
        got[1] = typed_var(g, got[1], TEXT);
        got[0].lent = got[1].lent = in[0].kind == TEXT && in[0].lent;
        line(g, i, "if (RARELY(!t_%s(%s, %s, &t%d, &t%d))) goto %s;", kind == OP_CUT ? "cut" : "split", a.s,
             expr(in[1]).s, (int)got[0].n, (int)got[1].n, slow(g, &was, i, false).s);
        break;
    case OP_TO_INT:
        line(g, i, "{ Text x_ = %s;", a.s);
        line(g, i, "if (RARELY(!t_to_int(x_.p, x_.n, x_.own, &v%d, &v%d))) goto %s; }", (int)got[0].n, (int)got[1].n,
             slow(g, &was, i, false).s);
        break;
    case OP_MOD: case OP_AND:
        line(g, i, "%s = t_low(%s, UINT64_C(%llu));", out, a.s, (unsigned long long)low_mask(kind, in[1]));
        break;
    case OP_DIV:
        got[0] = typed_var(g, got[0], TEXT);
        got[0].lent = in[0].kind == TEXT && in[0].lent;
        line(g, i, "t%d = t_skip(%s, %d);", (int)got[0].n, a.s, bytes_off(kind, in[1]));
        break;
    case OP_LENGTH:
        line(g, i, "if (RARELY(!t_is_text(%s))) goto %s;", a.s, slow(g, &was, i, false).s);
        line(g, i, "%s = t_length(%s);", out, a.s);
        break;
    case OP_NOT: line(g, i, "%s = t_take(%s) ? VAL_ZERO : VAL_ONE;", out, a.s); break;
    case OP_WRITE:
        if (in[0].kind == LITERAL) line(g, i, "t_write_const(lit%d, sizeof lit%d);", (int)in[0].n, (int)in[0].n);
        else line(g, i, "if (RARELY(!t_write(%s))) goto %s;", a.s, slow(g, &was, i, false).s);
        break;
    case OP_EQ: case OP_LT: case OP_GT:
        if (kind != OP_EQ) {
            line(g, i, "%s = t_%s(%s, %s);", out, kind == OP_LT ? "less" : "greater", a.s, b.s);
        } else if (first && second && (in[0].kind == LITERAL) != (in[1].kind == LITERAL)) {
            int text = in[0].kind == LITERAL;
            line(g, i, "%s = t_same_const(%s, lit%d, sizeof lit%d);", out, text ? b.s : a.s, (int)in[!text].n,
                 (int)in[!text].n);
        } else {
            line(g, i, "%s = t_same(%s, %s);", out, a.s, b.s);
        }
        break;
    case OP_JOIN: case OP_PREPEND:
        got[0] = typed_var(g, got[0], TEXT);
        line(g, i, "if (RARELY(!t_%s(%u, %s, %s, &t%d))) goto %s;", kind == OP_JOIN ? "join" : "prepend", at, a.s,
             kind == OP_JOIN ? b.s : expr(in[1]).s, (int)got[0].n, slow(g, &was, i, false).s);
        break;
    case OP_LINE:
        got[0] = typed_var(g, got[0], TEXT);
        line(g, i, "if (RARELY(!t_line(&t%d))) goto %s;", (int)got[0].n, slow(g, &was, i, false).s);
        break;
    default:
        line(g, i, "if (RARELY(!t_number(&%s))) goto %s;", out, slow(g, &was, i, false).s);
        break;
    }
    for (int j = 0; j < info->pushes; j++)
        if (!push(g, h, i, got[j])) return NO_ROOM;
    if (goes_back) go_back(g, h, i, true);
    return DONE;
}

/* Walks the fast version until there is nothing new to learn about its texts. */
static void emit_version(Gen *g, bool fast, uint32_t from, uint32_t to);
static void learn_texts(Gen *g, uint32_t from, uint32_t to) {
    FILE *out = g->out;
    g->out = NULL;
    g->learning = g->learned = true;
    for (int i = 0; i < 12 && g->learned; i++) {
        g->learned = false;
        emit_version(g, true, from, to);
    }
    g->text_vars = g->wide_vars = 0;
    g->learning = false;
    g->out = out;
}
