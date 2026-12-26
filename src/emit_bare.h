/* Numbers that are not doubled, for src/emit.c, which includes this after
 * src/emit_wide.h.
 *
 * The word of a small number n is 2n, see src/rt/ppmp.h. That is just as good
 * for sums and comparisons and for storing a number in a cell. But a quotient
 * has to be doubled again, one of two factors has to be halved, and so has a
 * number that says which cell to go to. So the fast version can have a number
 * bare instead: as it is, in a variable iN of the type int64_t.
 *
 * Going from one to the other takes a single instruction and never fails. So it
 * is always right to have either, and only a matter of what is faster. For that
 * the fast version is written twice. The first time goes nowhere, but notes
 * what each operation costs with its numbers in either form. Together that is a
 * graph: a node for each value, and between them links that cost something if
 * one is bare and the other is not. The cheapest way to cut it in two says which
 * ones are bare. Both times make the same nodes in the same order, so that a
 * node is known by its number.
 *
 * A value that is needed in its other form is changed once, however often it is
 * used. So each node gets two more: its value as a Val and as a bare number. */

/* An instruction costs COST, and in a loop this many times more. */
#define COST_LOOP 8
#define COST_MOST (INT64_C(1) << 24)
#define COST_NEVER (INT64_C(1) << 50)
#define NODES_MOST 20000

/* The two ends of the graph: what is a Val for sure, and what is bare for sure. */
#define ALWAYS_VAL 0
#define ALWAYS_BARE UINT32_MAX

/* A new node. Without one, a value is a Val. */
static uint32_t new_node(Gen *g) {
    if (!g->fast || !g->out) return ALWAYS_VAL;
    if (++g->nodes >= g->made_cap) {
        g->made_cap = g->made_cap ? g->made_cap * 2 : 256;
        g->made = realloc(g->made, g->made_cap * sizeof *g->made);
        if (!g->made) ppmp_fatal("out of memory");
    }
    g->made[g->nodes] = g->weight;
    return g->nodes;
}
static bool is_bare(const Gen *g, uint32_t node) { return !g->weighing && node && node <= g->nbare && g->bare[node]; }

/* It costs this much if a is a Val and b is bare. A cost of 0 says instead that
 * b takes a as what it is itself. */
static void add_cost(Gen *g, uint32_t a, uint32_t b, int cost) {
    if (!g->weighing || !g->out || a == b) return;
    if (g->nlinks == g->links_cap) {
        g->links_cap = g->links_cap ? g->links_cap * 2 : 256;
        g->links = realloc(g->links, g->links_cap * sizeof *g->links);
        if (!g->links) ppmp_fatal("out of memory");
    }
    g->links[g->nlinks++] = (Link){a, b, cost * g->weight, g->weight};
}
static void if_val(Gen *g, Item it, int cost) { if (it.kind == IN_VAR) add_cost(g, it.node, ALWAYS_BARE, cost); }
static void if_bare(Gen *g, Item it, int cost) { if (it.kind == IN_VAR) add_cost(g, ALWAYS_VAL, it.node, cost); }
static void if_apart(Gen *g, Item a, Item b, int cost) {
    if (a.kind != IN_VAR || b.kind != IN_VAR) return;
    add_cost(g, a.node, b.node, cost);
    add_cost(g, b.node, a.node, cost);
}
/* It is used as one of the two, */
static void used_as(Gen *g, Item it, uint32_t what) { if (it.kind == IN_VAR) add_cost(g, it.node, what, 0); }
static void used_as_val(Gen *g, Item it) { used_as(g, it, ALWAYS_VAL); }
static void used_as_bare(Gen *g, Item it) { used_as(g, it, ALWAYS_BARE); }
/* or as what `to` is, if that is a variable. */
static void used_for(Gen *g, Item it, Item to) { if (to.kind == IN_VAR) used_as(g, it, to.node); }

/* A factor can be bare for either kind of product, but not a Val for one that is bare. */
static void used_as_bare_for(Gen *g, Item it, Item to) {
    if (it.kind != IN_VAR || to.kind != IN_VAR) return;
    add_cost(g, it.node, to.node, COST);
}

/* A loop begins. */
static void more_weight(Gen *g) { if (g->weight < COST_MOST) g->weight *= COST_LOOP; }

/* ------------------------------------------------------------------ */
/* The cheapest cut                                                    */
/* ------------------------------------------------------------------ */

/* By Dinic's algorithm: as much as possible flows from ALWAYS_VAL to ALWAYS_BARE,
 * and the links that are full then are the ones to cut. */
typedef struct {
    uint32_t to, next;
    int64_t room;
} Pipe;
typedef struct {
    Pipe *pipes; /* a pipe and the one back are 2k and 2k + 1, and 0 is none */
    uint32_t npipes;
    uint32_t *first, *level, *now, *queue;
    uint32_t end;
} Flow;

/* Finds how far each node is from `start`, over pipes with room in them, or over
 * those with room towards `start` if `back` is set. */
static void find_levels(Flow *f, uint32_t start, bool back) {
    uint32_t head = 0, tail = 0;
    memset(f->level, 0, ((size_t)f->end + 1) * sizeof *f->level);
    f->level[start] = 1;
    f->queue[tail++] = start;
    while (head < tail) {
        uint32_t at = f->queue[head++];
        for (uint32_t k = f->first[at]; k; k = f->pipes[k].next)
            if (!f->level[f->pipes[k].to] && f->pipes[back ? k ^ 1 : k].room > 0) {
                f->level[f->pipes[k].to] = f->level[at] + 1;
                f->queue[tail++] = f->pipes[k].to;
            }
    }
}
static int64_t push_flow(Flow *f, uint32_t at, int64_t most) {
    int64_t sum = 0;
    if (at == f->end) return most;
    for (uint32_t *k = &f->now[at]; *k && sum < most; *k = f->pipes[*k].next) {
        Pipe *pipe = &f->pipes[*k];
        if (pipe->room <= 0 || f->level[pipe->to] != f->level[at] + 1) continue;
        int64_t got = push_flow(f, pipe->to, most - sum < pipe->room ? most - sum : pipe->room);
        pipe->room -= got;
        f->pipes[*k ^ 1].room += got;
        sum += got;
        if (sum == most) break;
    }
    return sum;
}

static void add_pipe(Flow *f, uint32_t a, uint32_t b, int64_t room) {
    f->pipes[f->npipes] = (Pipe){b, f->first[a], room};
    f->first[a] = f->npipes++;
    f->pipes[f->npipes] = (Pipe){a, f->first[b], 0};
    f->first[b] = f->npipes++;
}

/* Decides which nodes are bare, from the links that were noted. */
static void choose_bare(Gen *g) {
    const uint32_t nodes = g->nodes;
    const size_t n = (size_t)nodes * 3 + 2;
    g->nbare = 0;
    if (!nodes || nodes > NODES_MOST || !g->nlinks) return;
    Flow f = {.end = nodes * 3 + 1, .npipes = 2};
    f.pipes = malloc((g->nlinks * 4 + (size_t)nodes * 4 + 2) * sizeof *f.pipes);
    f.first = calloc(n * 4, sizeof *f.first);
    int64_t *used = calloc((size_t)nodes + 1, sizeof *used); /* the largest weight of a use */
    g->bare = realloc(g->bare, (size_t)nodes + 1);
    if (!f.pipes || !f.first || !used || !g->bare) ppmp_fatal("out of memory");
    f.level = f.first + n, f.now = f.level + n, f.queue = f.now + n;
    for (size_t i = 0; i < g->nlinks; i++) {
        const Link *l = &g->links[i];
        const uint32_t b = l->b == ALWAYS_BARE ? f.end : l->b;
        if (l->cost) {
            add_pipe(&f, l->a, b, l->cost);
        } else if (!l->a) {
            add_pipe(&f, l->a, b, l->weight * COST);
        } else { /* as a bare number for one that is bare, and as a Val for one that is not */
            if (b != ALWAYS_VAL) add_pipe(&f, nodes + l->a, b, COST_NEVER);
            if (b != f.end) add_pipe(&f, b, nodes * 2 + l->a, COST_NEVER);
            if (used[l->a] < l->weight) used[l->a] = l->weight;
        }
    }
    for (uint32_t i = 1; i <= nodes; i++) { /* the C compiler changes it where that is done less often */
        const int64_t cost = (used[i] < g->made[i] ? used[i] : g->made[i]) * COST;
        if (!cost) continue;
        add_pipe(&f, i, nodes + i, cost);
        add_pipe(&f, nodes * 2 + i, i, cost);
    }
    free(used);
    for (;;) {
        find_levels(&f, ALWAYS_VAL, false);
        if (!f.level[f.end]) break;
        memcpy(f.now, f.first, n * sizeof *f.now);
        while (push_flow(&f, ALWAYS_VAL, INT64_MAX)) {}
    }
    /* Where it makes no difference, a Val is better. */
    find_levels(&f, f.end, true);
    g->nbare = nodes;
    for (uint32_t i = 1; i <= nodes; i++) g->bare[i] = f.level[i] != 0;
    free(f.pipes);
    free(f.first);
}

/* ------------------------------------------------------------------ */
/* Writing them                                                        */
/* ------------------------------------------------------------------ */

/* A number that is held, as an int64_t. */
static Expr bare_expr(Item it) {
    Expr e;
    if (it.kind != IN_VAR) snprintf(e.s, sizeof e.s, "INT64_C(%lld)", (long long)it.n);
    else snprintf(e.s, sizeof e.s, it.bare ? "i%d" : "val_small(v%d)", (int)it.n);
    return e;
}
/* The same if it is not below 0, which lets the C compiler do more. */
static Expr natural_expr(Item it) {
    Expr e;
    if (it.kind != IN_VAR || it.bare) return bare_expr(it);
    snprintf(e.s, sizeof e.s, "(int64_t)(v%d >> 1)", (int)it.n);
    return e;
}

/* The variable of that number, for a value with this node. */
static Item with_node(Gen *g, Item it, uint32_t node) {
    it.node = node;
    it.bare = is_bare(g, node);
    it.low = false;
    if (it.bare) g->bare_vars |= (uint64_t)1 << it.n;
    return it;
}
/* A number that is a Val by now becomes what its node says. */
static Item settled(Gen *g, uint32_t at, Item it) {
    if (it.kind != IN_VAR) return it;
    Item to = with_node(g, it, new_node(g));
    used_for(g, it, to);
    if (to.bare != it.bare) line(g, at, "%s = %s;", var_of(to).s, to.bare ? bare_expr(it).s : expr(it).s);
    return to;
}
/* Where a loop starts, all its variables get new nodes: what comes from the pass
 * before counts more than what was there. */
static void settle(Gen *g, Held *h, uint32_t at) {
    for (int i = 0; i < h->n; i++) h->v[i] = settled(g, at, h->v[i]);
}

static bool is_number(Item it) { return it.kind == IN_VAR || it.kind == NUMBER || it.kind == BLOCK; }
static bool two_power(Item it) { return it.kind == NUMBER && it.n > 0 && (it.n & (it.n - 1)) == 0; }

/* The end of the name of the function for a % where nearness says that it is easy. */
static const char *near_name(Nearness near) { return (const char *[]){"", "", "below", "above", "both"}[near]; }

/* Operation i of the fast version, with n numbers. `low` says that only the low
 * bits of its result count, and `by` is not 0 for a * b % by. Notes what it costs,
 * and gives the result its node. Returns false if that is a Val, for walk() to
 * write. If one factor is bare, it comes second then. */
static bool bare_op(Gen *g, const Held *was, uint32_t i, Item *in, int n, Item *got, bool low, int64_t by) {
    const uint8_t kind = g->p->ops[i].kind;
    for (int k = 0; k < n; k++)
        if (!is_number(in[k])) return false;
    if (n == 2 && !by && in[0].kind != IN_VAR && in[1].kind != IN_VAR) return false;
    const bool one = n == 2 && (in[0].kind != IN_VAR || in[1].kind != IN_VAR); /* the other is a constant */
    const bool proven = sure(g, i, NO_OVERFLOW), above = ranges_fact(g->ranges, i, FACT_ABOVE);
    const bool natural = ranges_fact(g->ranges, by ? i + 2 : i, FACT_NATURAL);
    const Item a = in[0], b = n > 1 ? in[1] : in[0];
    Item to = *got;
    to.node = new_node(g);
    switch ((OpKind)kind) {
    case OP_ADD: case OP_SUB:
        /* Adding one to twice the other is a single instruction. */
        if (one) used_for(g, a, to), used_for(g, b, to);
        else if_apart(g, a, to, 1), if_apart(g, b, to, 1);
        if (!low && !proven) if_bare(g, to, COST);
        break;
    case OP_MUL:
        if (by && (by & (by - 1)) == 0) {
            if (!one) if_val(g, a, 2), if_val(g, b, 2);
            break;
        }
        used_as_bare_for(g, a, to);
        used_as_bare_for(g, b, to);
        if (!one) if_val(g, to, 2);
        if (!low && !proven && !by) if_bare(g, to, COST);
        break;
    case OP_NEG:
        if_apart(g, a, to, 1);
        if (!low && !proven) if_bare(g, to, COST);
        break;
    case OP_DIV:
        if_val(g, to, COST);
        if (b.kind == IN_VAR) if_apart(g, a, b, COST);
        break;
    case OP_MOD:
        if (two_power(b)) break;
        used_for(g, a, to);
        used_for(g, b, to);
        break;
    case OP_AND: case OP_OR: case OP_XOR:
        if (kind == OP_AND && ((a.kind != IN_VAR && a.n >= 0) || (b.kind != IN_VAR && b.n >= 0))) break;
        if (one) used_for(g, a, to), used_for(g, b, to);
        else if_apart(g, a, to, 2), if_apart(g, b, to, 2);
        break;
    case OP_EQ: case OP_LT: case OP_GT:
        if_apart(g, a, b, 1);
        if_val(g, to, 2);
        break;
    case OP_NOT: if_val(g, to, 2); break;
    case OP_WHERE: if_val(g, to, COST); break;
    default: return false;
    }
    to = with_node(g, to, to.node);
    /* The high bits stay lost until something cuts them off. */
    const bool cuts = kind == OP_MOD || by || (kind == OP_AND && ((a.kind != IN_VAR && a.n >= 0) || (b.kind != IN_VAR && b.n >= 0)));
    to.low = !cuts && (low || a.low || b.low);
    *got = to;
    if (!to.bare) {
        if (kind == OP_MUL && a.bare && !b.bare && b.kind == IN_VAR) in[0] = b, in[1] = a;
        return false;
    }

    char result[16];
    snprintf(result, sizeof result, "i%d", (int)to.n);
    const Expr x = n ? bare_expr(a) : (Expr){""}, y = n > 1 ? bare_expr(b) : (Expr){""};
    const char *name = op_fn[kind] + strlen("ppmp_");
    const bool wraps = low || g->choosing; /* it may be worked out in vain, with any numbers */
    switch ((OpKind)kind) {
    case OP_MUL:
        if (by) {
            if ((by & (by - 1)) == 0) line(g, i, "%s = bl_mul(%s, %s) & INT64_C(%lld);", result, x.s, y.s, (long long)by - 1);
            else if (proven && natural) line(g, i, "%s = b_mod_natural(b_mul(%s, %s), INT64_C(%lld));", result, x.s, y.s, (long long)by);
            else if (proven) line(g, i, "%s = b_mod_by(b_mul(%s, %s), INT64_C(%lld));", result, x.s, y.s, (long long)by);
            else line(g, i, "%s = b_mul_mod(%s, %s, INT64_C(%lld));", result, x.s, y.s, (long long)by);
            break;
        } /* fall through */
    case OP_ADD: case OP_SUB:
        if (low || proven) line(g, i, "%s = %s_%s(%s, %s);", result, wraps ? "bl" : "b", name, x.s, y.s);
        else line(g, i, "FAST(%s, b_try_%s(%s, %s, &x_), %s);", result, name, x.s, y.s, slow(g, was, i, false).s);
        break;
    case OP_NEG:
        if (low || proven) line(g, i, "%s = %s_negate(%s);", result, wraps ? "bl" : "b", x.s);
        else line(g, i, "FAST(%s, b_try_sub(0, %s, &x_), %s);", result, x.s, slow(g, was, i, false).s);
        break;
    case OP_DIV: case OP_MOD:
        if (kind == OP_MOD && ranges_near(g->ranges, i) == NEAR) line(g, i, "%s = %s;", result, x.s);
        else if (kind == OP_MOD && ranges_near(g->ranges, i)) line(g, i, "%s = b_mod_%s(%s, INT64_C(%lld));", result, near_name(ranges_near(g->ranges, i)), x.s, (long long)b.n);
        else if (two_power(b)) line(g, i, "%s = b_%s_by(%s, INT64_C(%lld));", result, name, x.s, (long long)b.n);
        else if (above && natural) line(g, i, "%s = b_%s_natural(%s, %s);", result, name, natural_expr(a).s, natural_expr(b).s);
        else if (b.kind != IN_VAR && b.n > 0) line(g, i, "%s = b_%s_by(%s, INT64_C(%lld));", result, name, x.s, (long long)b.n);
        else if (above) line(g, i, "%s = b_%s(%s, %s);", result, name, x.s, y.s);
        else line(g, i, "FAST(%s, b_try_%s(%s, %s, &x_), %s);", result, name, x.s, y.s, slow(g, was, i, false).s);
        break;
    case OP_AND: line(g, i, "%s = %s & %s;", result, x.s, y.s); break;
    case OP_OR: line(g, i, "%s = %s | %s;", result, x.s, y.s); break;
    case OP_XOR: line(g, i, "%s = %s ^ %s;", result, x.s, y.s); break;
    case OP_EQ: case OP_LT: case OP_GT: {
        const char *sign = kind == OP_EQ ? "==" : kind == OP_LT ? "<" : ">";
        if ((a.kind == IN_VAR && !a.bare) || (b.kind == IN_VAR && !b.bare))
            line(g, i, "%s = (int64_t)%s %s (int64_t)%s;", result, expr(a).s, sign, expr(b).s);
        else line(g, i, "%s = %s %s %s;", result, x.s, sign, y.s);
        break;
    }
    case OP_NOT: line(g, i, "%s = val_is_zero(%s);", result, expr(a).s); break;
    default: /* OP_WHERE */
        if (!proven) line(g, i, "if (RARELY(!b_fits(mp))) goto %s;", slow(g, was, i, false).s);
        line(g, i, "%s = mp;", result);
        break;
    }
    return true;
}
