/* Sweeps, for `ppmp build`.
 *
 * The C that src/emit.c writes for a loop looks at everything on every pass:
 * is the cell in the window, is its value small, is the result small? Each of
 * these can leave the loop, and a C compiler cannot do several passes at once
 * with SIMD if it may have to stop at any of them.
 *
 * For an innermost loop that goes along the tape in even steps, this file
 * writes a second version, a sweep. It works out how many passes the loop will
 * make and which cells they use, and looks at all that once. Then it does the
 * passes in chunks. A chunk first computes everything without a change to the
 * tape, while it collects the bits of all values that it reads. If these show
 * that a value was large, nothing has happened yet, and the ordinary loop does
 * the rest. Otherwise the chunk stores its results. Both halves are plain C
 * loops that C compilers turn into SIMD where that is possible.
 *
 * To find out what a loop does, one pass of it is run on expressions instead of
 * numbers. What it leaves on the stack, in MP and in cells then shows what each
 * of these is from one pass to the next: always the same, a fixed step more, a
 * sum, or something else. */
#include "sweep.h"

#include <stdarg.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

typedef enum {
    CONST,  /* the number n */
    STATE,  /* what state n is when a pass begins */
    LOAD,   /* what the cells at place n hold when a pass begins */
    ADD, SUB, MUL, XOR,
    DIV, MOD, /* a by the number n, which is above 0 */
    LESS, EQUAL, /* 1 or 0 */
    SELECT  /* b if a is not 0, or else c */
} Kind;

typedef struct {
    Kind kind;
    int a, b, c; /* other nodes, or -1 */
    int64_t n;
} Node;

/* Something that a pass leaves for the next one. */
typedef enum {
    SAME,    /* it never changes */
    STEPS,   /* it grows by the same number each time */
    SUM,     /* something is added to it that does not depend on it */
    LOWEST, HIGHEST, /* of itself and something else */
    LAST,    /* what it was does not matter */
    CARRIED  /* anything else */
} Class;

typedef struct {
    Class class;
    int place; /* where the cell is that holds it, or -1 */
    int end;   /* what it is after a pass */
    int part;  /* the step, what is added, or what it is compared to */
} State;

/* A place on the tape that a pass uses. */
typedef struct {
    int pos;   /* the position */
    int state; /* for a cell that stays the same one: its state, or -1 */
    int step;  /* how far it moves each time */
    int value; /* what the pass stores there, or -1 */
    int first_set, last_get; /* when, counted in operations */
    bool loaded; /* the sweep needs what was there */
} Place;

/* i % m, which goes up in even steps until it is m */
typedef struct {
    int of, by;
    int64_t m;
} Wrap;

#define MAX_NODES 600
#define MAX_PLACES 24
#define MAX_STATES (SWEEP_HELD + 1 + MAX_PLACES)
#define MAX_STACK 40
#define MAX_OPS 400 /* in one pass */
#define MAX_WRAPS 16
#define LIMIT 4.6e18 /* a little less than 2^62, where small numbers end */
#define SUM_BITS 60  /* sums stay below 2^60, and what a chunk adds to them too */

typedef struct {
    const Program *p;
    Node nodes[MAX_NODES];
    int nnodes;
    bool failed;

    int held;
    State states[MAX_STATES];
    int nstates;
    Place places[MAX_PLACES];
    int nplaces;
    Wrap wraps[MAX_WRAPS];
    int nwraps;

    /* The states that a pass was seen to change, for the next try. Cells are
     * known by the first operation that uses them. */
    bool held_changes[SWEEP_HELD + 1];
    uint32_t moved[MAX_PLACES];
    int nmoved;

    int time, depth;
    bool live[MAX_NODES];
    bool printed[MAX_NODES];
    int bits; /* all values that are read are from -2^bits to 2^bits */
    FILE *out;
} Sweep;

/* The stack, MP and the tape in the middle of a pass. */
typedef struct {
    int stack[MAX_STACK];
    int n, mp;
    int value[MAX_PLACES]; /* or -1 if the pass has not used it */
    bool set[MAX_PLACES];
} Pass;

static int fail(Sweep *s) {
    s->failed = true;
    return 0; /* there is always a node 0 */
}

static int add_node(Sweep *s, Node node) {
    for (int i = 0; i < s->nnodes; i++) {
        const Node *old = &s->nodes[i];
        if (old->kind == node.kind && old->a == node.a && old->b == node.b && old->c == node.c && old->n == node.n)
            return i;
    }
    if (s->nnodes == MAX_NODES) return fail(s);
    s->nodes[s->nnodes] = node;
    return s->nnodes++;
}
static int number(Sweep *s, int64_t n) {
    if (n > INT64_C(1) << 60 || n < -(INT64_C(1) << 60)) return fail(s);
    return add_node(s, (Node){CONST, -1, -1, -1, n});
}
static bool is_number(const Sweep *s, int a) { return s->nodes[a].kind == CONST; }
static bool is_the_number(const Sweep *s, int a, int64_t n) { return is_number(s, a) && s->nodes[a].n == n; }

/* The results are exact whatever the order of the additions, so numbers go
 * last. That way the same position mostly becomes the same node. */
static int add(Sweep *s, int a, int b) {
    if (is_number(s, a)) {
        int other = a;
        a = b;
        b = other;
    }
    const Node *na = &s->nodes[a], *nb = &s->nodes[b];
    if (nb->kind == CONST) {
        if (nb->n == 0) return a;
        if (na->kind == CONST) return number(s, na->n + nb->n);
        if (na->kind == ADD && is_number(s, na->b)) return add(s, na->a, number(s, s->nodes[na->b].n + nb->n));
        return add_node(s, (Node){ADD, a, b, -1, 0});
    }
    if (na->kind == ADD && is_number(s, na->b)) return add(s, add(s, na->a, b), na->b);
    if (nb->kind == ADD && is_number(s, nb->b)) return add(s, add(s, a, nb->a), nb->b);
    return add_node(s, (Node){ADD, a < b ? a : b, a < b ? b : a, -1, 0});
}
static int sub(Sweep *s, int a, int b) {
    if (a == b) return number(s, 0);
    if (is_number(s, b)) return add(s, a, number(s, -s->nodes[b].n));
    const Node *na = &s->nodes[a];
    if (na->kind == ADD && is_number(s, na->b)) return add(s, sub(s, na->a, b), na->b);
    return add_node(s, (Node){SUB, a, b, -1, 0});
}
static int mul(Sweep *s, int a, int b) {
    if (is_number(s, a)) {
        int other = a;
        a = b;
        b = other;
    }
    if (is_number(s, b)) {
        int64_t n = s->nodes[b].n, r;
        if (n == 0 || n == 1) return n ? a : b;
        if (is_number(s, a)) return __builtin_mul_overflow(s->nodes[a].n, n, &r) ? fail(s) : number(s, r);
        return add_node(s, (Node){MUL, a, b, -1, 0});
    }
    return add_node(s, (Node){MUL, a < b ? a : b, a < b ? b : a, -1, 0});
}
static int less(Sweep *s, int a, int b) {
    if (is_number(s, a) && is_number(s, b)) return number(s, s->nodes[a].n < s->nodes[b].n);
    return add_node(s, (Node){LESS, a, b, -1, 0});
}
static int equal(Sweep *s, int a, int b) {
    if (a == b) return number(s, 1);
    if (is_number(s, a) && is_number(s, b)) return number(s, 0);
    if (is_number(s, a) || (!is_number(s, b) && b < a)) return add_node(s, (Node){EQUAL, b, a, -1, 0});
    return add_node(s, (Node){EQUAL, a, b, -1, 0});
}
static int by_number(Sweep *s, Kind kind, int a, int b) {
    int64_t m = s->nodes[b].n;
    if (!is_number(s, b) || m < 1) return fail(s);
    if (is_number(s, a)) {
        int64_t n = s->nodes[a].n, r = n % m;
        r += r < 0 ? m : 0;
        return number(s, kind == MOD ? r : (n - r) / m);
    }
    return add_node(s, (Node){kind, a, -1, -1, m});
}
static int choose(Sweep *s, int a, int b, int c) {
    if (b == c) return b;
    if (is_number(s, a)) return s->nodes[a].n ? b : c;
    if (s->nodes[a].kind == EQUAL && is_the_number(s, s->nodes[a].b, 0)) return choose(s, s->nodes[a].a, c, b);
    return add_node(s, (Node){SELECT, a, b, c, 0});
}

/* Is it the same on every pass? */
static bool is_same(const Sweep *s, int a) {
    if (a < 0) return true;
    const Node *n = &s->nodes[a];
    if (n->kind == LOAD) return false;
    if (n->kind == STATE) return s->states[n->n].class == SAME;
    return is_same(s, n->a) && is_same(s, n->b) && is_same(s, n->c);
}

/* Marks a and all that it needs. */
static void mark(Sweep *s, int a) {
    if (a < 0 || s->live[a]) return;
    s->live[a] = true;
    mark(s, s->nodes[a].a);
    mark(s, s->nodes[a].b);
    mark(s, s->nodes[a].c);
}

static int state_node(Sweep *s, int k) { return add_node(s, (Node){STATE, -1, -1, -1, k}); }

/* Does a depend on state k? */
static bool has_state(const Sweep *s, int a, int k) {
    if (a < 0) return false;
    const Node *n = &s->nodes[a];
    if (n->kind == STATE) return n->n == k;
    return has_state(s, n->a, k) || has_state(s, n->b, k) || has_state(s, n->c, k);
}

/* ------------------------------------------------------------------ */
/* Running a pass on expressions                                       */
/* ------------------------------------------------------------------ */

/* The place that a pass finds at a position. */
static int find_place(Sweep *s, int pos, uint32_t at) {
    for (int i = 0; i < s->nplaces; i++)
        if (s->places[i].pos == pos) return i;
    if (s->nplaces == MAX_PLACES) return fail(s);
    Place *place = &s->places[s->nplaces];
    *place = (Place){.pos = pos, .state = -1, .step = -1, .value = -1, .first_set = -1, .last_get = -1};
    if (is_same(s, pos)) {
        State *state = &s->states[s->nstates];
        *state = (State){.class = SAME, .place = s->nplaces, .end = -1, .part = (int)at};
        for (int i = 0; i < s->nmoved; i++)
            if (s->moved[i] == at) state->class = CARRIED;
        place->state = s->nstates++;
    }
    return s->nplaces++;
}

static int get(Sweep *s, Pass *pass, uint32_t at) {
    int i = find_place(s, pass->mp, at);
    if (s->failed) return 0;
    Place *place = &s->places[i];
    place->last_get = s->time;
    if (pass->value[i] < 0)
        pass->value[i] = place->state >= 0 ? state_node(s, place->state) : add_node(s, (Node){LOAD, -1, -1, -1, i});
    return pass->value[i];
}

static void run(Sweep *s, Pass *pass, uint32_t from, uint32_t to);

static void run_block(Sweep *s, Pass *pass, int block) {
    if (!is_number(s, block) || s->nodes[block].n < 1 || s->nodes[block].n > (int64_t)s->p->nblocks || s->depth == 8) {
        fail(s);
        return;
    }
    const Block *b = &s->p->blocks[s->nodes[block].n - 1];
    s->depth++;
    run(s, pass, b->open + 1, b->close);
    s->depth--;
}

/* Makes `pass` what it is if a is not 0, and what `other` is if a is 0. */
static void join(Sweep *s, Pass *pass, const Pass *other, int a) {
    if (pass->n != other->n) {
        fail(s);
        return;
    }
    for (int i = 0; i < pass->n; i++) pass->stack[i] = choose(s, a, pass->stack[i], other->stack[i]);
    pass->mp = choose(s, a, pass->mp, other->mp);
    for (int i = 0; i < s->nplaces; i++) {
        int one = pass->value[i], two = other->value[i];
        if (one < 0 && two < 0) continue;
        /* Where only one way has used the cell, the other leaves it. */
        const Place *place = &s->places[i];
        int before = place->state >= 0 ? state_node(s, place->state) : add_node(s, (Node){LOAD, -1, -1, -1, i});
        pass->value[i] = choose(s, a, one < 0 ? before : one, two < 0 ? before : two);
        pass->set[i] |= other->set[i];
    }
}

static void run(Sweep *s, Pass *pass, uint32_t from, uint32_t to) {
#define NEED(count) do { if (pass->n < (count)) { fail(s); return; } } while (0)
#define POP() (pass->stack[--pass->n])
#define PUSH(node)                                                     \
    do {                                                               \
        int node_ = (node);                                            \
        if (pass->n == MAX_STACK) fail(s);                             \
        else pass->stack[pass->n++] = node_;                           \
    } while (0)
    for (uint32_t i = from; i < to && !s->failed; i++) {
        const Op *op = &s->p->ops[i];
        int a, b, c;
        if (++s->time > MAX_OPS) fail(s);
        if (op->kind != OP_BLOCK) NEED(op_info[op->kind].pops);
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = s->p->lits[op->arg];
            PUSH(val_is_small(v) ? number(s, val_small(v)) : fail(s));
            break;
        }
        case OP_BLOCK:
            PUSH(number(s, op->arg));
            i = s->p->blocks[op->arg - 1].close;
            break;
        case OP_ADD: b = POP(), a = POP(); PUSH(add(s, a, b)); break;
        case OP_SUB: b = POP(), a = POP(); PUSH(sub(s, a, b)); break;
        case OP_MUL: b = POP(), a = POP(); PUSH(mul(s, a, b)); break;
        case OP_DIV: b = POP(), a = POP(); PUSH(by_number(s, DIV, a, b)); break;
        case OP_MOD: b = POP(), a = POP(); PUSH(by_number(s, MOD, a, b)); break;
        case OP_XOR:
            b = POP(), a = POP();
            PUSH(add_node(s, (Node){XOR, a < b ? a : b, a < b ? b : a, -1, 0}));
            break;
        case OP_LT: b = POP(), a = POP(); PUSH(less(s, a, b)); break;
        case OP_GT: b = POP(), a = POP(); PUSH(less(s, b, a)); break;
        case OP_EQ: b = POP(), a = POP(); PUSH(equal(s, a, b)); break;
        case OP_NOT: a = POP(); PUSH(equal(s, a, number(s, 0))); break;
        case OP_NEG: a = POP(); PUSH(sub(s, number(s, 0), a)); break;

        case OP_DUP: a = POP(); PUSH(a); PUSH(a); break;
        case OP_DROP: pass->n--; break;
        case OP_SWAP: b = POP(), a = POP(); PUSH(b); PUSH(a); break;
        case OP_OVER: b = POP(), a = POP(); PUSH(a); PUSH(b); PUSH(a); break;
        case OP_ROT: c = POP(), b = POP(), a = POP(); PUSH(b); PUSH(c); PUSH(a); break;

        case OP_GET: PUSH(get(s, pass, i)); break;
        case OP_SET: {
            int to_set = find_place(s, pass->mp, i);
            a = POP();
            if (s->failed) return;
            pass->value[to_set] = a;
            pass->set[to_set] = true;
            if (s->places[to_set].first_set < 0) s->places[to_set].first_set = s->time;
            break;
        }
        case OP_WHERE: PUSH(pass->mp); break;
        case OP_GOTO: pass->mp = POP(); break;
        case OP_UP: pass->mp = add(s, pass->mp, number(s, 1)); break;
        case OP_DOWN: pass->mp = add(s, pass->mp, number(s, -1)); break;
        case OP_MOVE: a = POP(); pass->mp = add(s, pass->mp, a); break;

        case OP_CALL: a = POP(); run_block(s, pass, a); break;
        case OP_IF:
        case OP_IF_ELSE: {
            c = op->kind == OP_IF_ELSE ? POP() : -1;
            b = POP();
            a = POP();
            /* A block only has to be one if it is called. */
            if (is_number(s, a)) {
                if (s->nodes[a].n) run_block(s, pass, b);
                else if (c >= 0) run_block(s, pass, c);
                break;
            }
            Pass other = *pass;
            run_block(s, pass, b);
            if (c >= 0) run_block(s, &other, c);
            if (!s->failed) join(s, pass, &other, a);
            break;
        }
        default: fail(s);
        }
    }
#undef NEED
#undef POP
#undef PUSH
}

/* ------------------------------------------------------------------ */
/* What the pass does                                                  */
/* ------------------------------------------------------------------ */

/* Runs one pass, first as if nothing changes from one to the next, and again
 * whenever something turns out to change. Returns the node that says whether the
 * loop goes on. */
static int look(Sweep *s, uint32_t at) {
    const Op *loop = &s->p->ops[at];
    for (int tries = 0; tries < MAX_PLACES + SWEEP_HELD; tries++) {
        s->nnodes = s->nplaces = s->nwraps = s->time = s->depth = 0;
        s->nstates = s->held + 1;
        number(s, 0);
        Pass pass = {.n = s->held};
        for (int i = 0; i < MAX_PLACES; i++) pass.value[i] = -1;
        for (int i = 0; i <= s->held; i++) {
            s->states[i] = (State){.class = s->held_changes[i] ? CARRIED : SAME, .place = -1, .end = -1, .part = -1};
            if (i < s->held) pass.stack[i] = state_node(s, i);
            else pass.mp = state_node(s, i);
        }
        run(s, &pass, at + 1, loop->arg);
        int goes_on = -1;
        if (s->failed) return -1;
        if (loop->kind == OP_MLOOP) goes_on = get(s, &pass, loop->arg);
        else if (pass.n) goes_on = pass.stack[--pass.n];
        if (s->failed || goes_on < 0 || pass.n != s->held) return -1;

        bool again = false;
        for (int i = 0; i < s->nstates; i++) {
            State *state = &s->states[i];
            int was = state_node(s, i);
            state->end = i < s->held ? pass.stack[i] : i == s->held ? pass.mp : pass.value[state->place];
            if (state->end == was || state->class != SAME) continue;
            again = true;
            if (i <= s->held) s->held_changes[i] = true;
            else if (s->nmoved < MAX_PLACES) s->moved[s->nmoved++] = (uint32_t)state->part;
            else return -1;
        }
        if (s->failed) return -1;
        if (again) continue;
        for (int i = 0; i < s->nplaces; i++)
            if (pass.set[i] && s->places[i].state < 0) s->places[i].value = pass.value[i];
        return goes_on;
    }
    return -1;
}

/* What is added to state k to make a, or -1. */
static int added(Sweep *s, int a, int k) {
    Node n = s->nodes[a];
    if (n.kind == STATE && n.n == k) return number(s, 0);
    bool in_a = has_state(s, n.a, k), in_b = has_state(s, n.b, k), in_c = has_state(s, n.c, k);
    int x, y;
    switch (n.kind) {
    case ADD:
        if (in_a && in_b) return -1;
        x = added(s, in_a ? n.a : n.b, k);
        return x < 0 ? -1 : add(s, x, in_a ? n.b : n.a);
    case SUB:
        if (in_b || !in_a) return -1;
        x = added(s, n.a, k);
        return x < 0 ? -1 : sub(s, x, n.b);
    case SELECT:
        if (in_a || !in_b || !in_c) return -1;
        x = added(s, n.b, k);
        y = added(s, n.c, k);
        return x < 0 || y < 0 ? -1 : choose(s, n.a, x, y);
    default: return -1;
    }
}

/* How much a grows from one pass to the next, as a node that is always the
 * same, or -1. i % m may count as growing until it starts again at 0. */
static int step_of(Sweep *s, int a, bool wraps) {
    if (is_same(s, a)) return number(s, 0);
    Node n = s->nodes[a];
    int x, y;
    switch (n.kind) {
    case STATE: return s->states[n.n].class == STEPS ? s->states[n.n].part : -1;
    case ADD:
    case SUB:
        x = step_of(s, n.a, wraps);
        y = step_of(s, n.b, wraps);
        return x < 0 || y < 0 ? -1 : n.kind == ADD ? add(s, x, y) : sub(s, x, y);
    case MUL:
        if (!is_same(s, n.b)) {
            int other = n.a;
            n.a = n.b;
            n.b = other;
        }
        if (!is_same(s, n.b)) return -1;
        x = step_of(s, n.a, wraps);
        return x < 0 ? -1 : mul(s, x, n.b);
    case MOD: {
        if (!wraps || n.n < 32) return -1;
        x = step_of(s, n.a, false);
        if (x < 0 || !is_number(s, x)) return -1;
        int64_t by = s->nodes[x].n;
        if (by == 0 || by >= n.n || by <= -n.n) return -1;
        for (int i = 0; i < s->nwraps; i++)
            if (s->wraps[i].of == n.a && s->wraps[i].m == n.n) return x;
        if (s->nwraps == MAX_WRAPS) return -1;
        s->wraps[s->nwraps++] = (Wrap){n.a, x, n.n};
        return x;
    }
    default: return -1;
    }
}

/* LOWEST or HIGHEST if state k becomes that of itself and something else,
 * which goes in state->part. */
static Class find_extreme(Sweep *s, int k) {
    State *state = &s->states[k];
    Node n = s->nodes[state->end];
    if (n.kind != SELECT || s->nodes[n.a].kind != LESS) return CARRIED;
    int low = s->nodes[n.a].a, high = s->nodes[n.a].b, me = state_node(s, k);
    if (low != me && high != me) return CARRIED;
    int other = low == me ? high : low;
    if (has_state(s, other, k)) return CARRIED;
    bool lowest = n.b == low && n.c == high, highest = n.b == high && n.c == low;
    if (!lowest && !highest) return CARRIED;
    state->part = other;
    return lowest ? LOWEST : HIGHEST;
}

/* When does the loop go on? Finds a number that is below 0 for as long as it
 * does, or that is not 0, or i % m. */
typedef struct {
    enum { BELOW, NOT_ZERO, NO_WRAP } test;
    int of, by;
    int64_t m;
} Until;

static bool find_until(Sweep *s, int goes_on, Until *until) {
    Node n = s->nodes[goes_on];
    bool turned = false;
    while (n.kind == EQUAL && is_the_number(s, n.b, 0)) {
        goes_on = n.a;
        n = s->nodes[goes_on];
        turned = !turned;
    }
    if (n.kind == LESS) {
        /* a < b, or if turned b < a + 1 */
        until->test = BELOW;
        until->of = turned ? add(s, sub(s, n.b, n.a), number(s, -1)) : sub(s, n.a, n.b);
    } else if (n.kind == EQUAL && turned) {
        until->test = NOT_ZERO;
        until->of = sub(s, n.a, n.b);
    } else if (turned) {
        return false;
    } else if (n.kind == MOD) {
        until->test = NO_WRAP;
        until->of = n.a;
        until->m = n.n;
    } else {
        until->test = NOT_ZERO;
        until->of = goes_on;
    }
    until->by = step_of(s, until->of, false);
    if (until->by < 0) return false;
    return until->test != NO_WRAP || is_the_number(s, until->by, 1);
}

/* Finds out what each state is, and marks what has to be computed. */
static bool sort_out(Sweep *s) {
    for (int i = 0; i < s->nstates; i++) {
        State *state = &s->states[i];
        state->part = -1;
        if (state->class == SAME) continue;
        int more = added(s, state->end, i);
        if (more >= 0 && is_same(s, more)) {
            state->class = STEPS;
            state->part = more;
        }
    }
    for (int i = 0; i < s->nstates; i++) {
        State *state = &s->states[i];
        if (state->class == SAME || state->class == STEPS) continue;
        int more = added(s, state->end, i);
        state->class = more >= 0 ? SUM : has_state(s, state->end, i) ? find_extreme(s, i) : LAST;
        if (more >= 0) state->part = more;
        if (state->class == LAST) state->part = step_of(s, state->end, false);
    }
    if (s->failed) return false;

    /* Those that something else depends on after all must go step by step. */
    for (bool again = true; again;) {
        again = false;
        memset(s->live, 0, sizeof s->live);
        for (int i = 0; i < s->nplaces; i++)
            if (s->places[i].value >= 0) mark(s, s->places[i].value);
        for (int i = 0; i < s->nstates; i++) {
            const State *state = &s->states[i];
            if (state->class == LAST && state->part < 0) mark(s, state->end);
            if (state->class == CARRIED) mark(s, state->end);
            if (state->class >= SUM && state->class <= HIGHEST) mark(s, state->part);
        }
        for (int i = 0; i < s->nstates; i++) {
            State *state = &s->states[i];
            if (state->class < SUM || state->class == CARRIED || !s->live[state_node(s, i)]) continue;
            state->class = CARRIED;
            again = true;
        }
    }
    bool cells = false, carried = false;
    for (int i = 0; i < s->nnodes; i++)
        if (s->live[i] && s->nodes[i].kind == LOAD) s->places[s->nodes[i].n].loaded = cells = true;
    for (int i = 0; i < s->nplaces; i++) {
        Place *place = &s->places[i];
        if (place->state >= 0) continue;
        cells |= place->value >= 0;
        place->step = step_of(s, place->pos, true);
        if (place->step < 0) return false;
    }
    for (int i = 0; i < s->nstates; i++) carried |= s->states[i].class == CARRIED;
    return !s->failed && (cells || !carried);
}

/* The largest that node a can be, below or above 0. */
static double largest(const Sweep *s, double *known, int a) {
    if (known[a] >= 0) return known[a];
    const Node *n = &s->nodes[a];
    double r = 0, x = n->a < 0 ? 0 : largest(s, known, n->a), y = n->b < 0 ? 0 : largest(s, known, n->b);
    switch (n->kind) {
    case CONST: r = (double)(n->n < 0 ? -n->n : n->n); break;
    case STATE: case LOAD: r = (double)(INT64_C(1) << s->bits); break;
    case ADD: case SUB: r = x + y; break;
    case MUL: r = x * y; break;
    case XOR:
        for (r = 1; r <= x || r <= y;) r *= 2;
        break;
    case DIV: r = x + 1; break;
    case MOD: r = (double)n->n; break;
    case LESS: case EQUAL: r = 1; break;
    case SELECT: r = largest(s, known, n->c); r = r > y ? r : y; break;
    }
    return known[a] = r;
}

/* How large may the values be that go in, if all results are to be small? */
static bool find_bits(Sweep *s, const Until *until) {
    for (s->bits = 60; s->bits >= 20; s->bits--) {
        double known[MAX_NODES];
        for (int i = 0; i < s->nnodes; i++) known[i] = -1;
        bool fits = largest(s, known, until->of) < LIMIT && largest(s, known, until->by) < LIMIT;
        for (int i = 0; i < s->nnodes; i++) fits &= !s->live[i] || largest(s, known, i) < LIMIT;
        for (int i = 0; i < s->nplaces; i++) {
            fits &= largest(s, known, s->places[i].pos) < LIMIT;
            if (s->places[i].step >= 0) fits &= largest(s, known, s->places[i].step) < LIMIT;
        }
        for (int i = 0; i < s->nwraps; i++) fits &= largest(s, known, s->wraps[i].of) < LIMIT;
        for (int i = 0; i < s->nstates; i++) {
            const State *state = &s->states[i];
            if (state->class == LAST) fits &= largest(s, known, state->end) < LIMIT;
            if (state->part < 0 || state->class == SAME) continue;
            double part = largest(s, known, state->part);
            fits &= part < (state->class == SUM ? (double)(INT64_C(1) << (SUM_BITS - 9)) : LIMIT);
        }
        /* What is in the middle of these counts too. */
        for (int i = 0; i < s->nnodes; i++) fits &= known[i] < LIMIT;
        if (fits) return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Writing it                                                          */
/* ------------------------------------------------------------------ */

__attribute__((format(printf, 3, 4)))
static void line(const Sweep *s, int depth, const char *fmt, ...) {
    va_list args;
    for (int i = 0; i < depth; i++) fputs("    ", s->out);
    va_start(args, fmt);
    vfprintf(s->out, fmt, args);
    va_end(args);
    fputc('\n', s->out);
}

typedef struct { char s[40]; } Name;

/* A node by its name, which starts with another letter in each part of the
 * function. Before the passes, in part `a`, states are what they were at first. */
static Name name_of(const Sweep *s, char part, int a) {
    const Node *n = &s->nodes[a];
    Name r;
    if (n->kind == CONST) {
        snprintf(r.s, sizeof r.s, "INT64_C(%lld)", (long long)(n->n * 2));
    } else if (n->kind == LOAD) {
        snprintf(r.s, sizeof r.s, "x%d", (int)n->n);
    } else if (n->kind == STATE) {
        Class class = s->states[n->n].class;
        snprintf(r.s, sizeof r.s, "%c%d", part == 'a' || class == SAME ? 's' : class == STEPS ? 'i' : 'u', (int)n->n);
    } else {
        snprintf(r.s, sizeof r.s, "%c%d", part, a);
    }
    return r;
}

/* Writes the lines that compute a, except for those that are there already. */
static Name compute(Sweep *s, int depth, char part, int a) {
    Node n = s->nodes[a];
    Name r = name_of(s, part, a);
    if (n.kind <= LOAD || s->printed[a]) return r;
    Name x = compute(s, depth, part, n.a), y = {""}, z = {""};
    if (n.b >= 0) y = compute(s, depth, part, n.b);
    if (n.c >= 0) z = compute(s, depth, part, n.c);
    s->printed[a] = true;
    switch (n.kind) {
    case ADD: line(s, depth, "const int64_t %s = w_add(%s, %s);", r.s, x.s, y.s); break;
    case SUB: line(s, depth, "const int64_t %s = w_sub(%s, %s);", r.s, x.s, y.s); break;
    case MUL: line(s, depth, "const int64_t %s = w_mul(%s, %s);", r.s, x.s, y.s); break;
    case XOR: line(s, depth, "const int64_t %s = %s ^ %s;", r.s, x.s, y.s); break;
    case DIV: line(s, depth, "const int64_t %s = (int64_t)f_div_by((Val)%s, INT64_C(%lld));", r.s, x.s, (long long)n.n); break;
    case MOD: line(s, depth, "const int64_t %s = (int64_t)f_mod_by((Val)%s, INT64_C(%lld));", r.s, x.s, (long long)n.n); break;
    case LESS: line(s, depth, "const int64_t %s = %s < %s ? 2 : 0;", r.s, x.s, y.s); break;
    case EQUAL: line(s, depth, "const int64_t %s = %s == %s ? 2 : 0;", r.s, x.s, y.s); break;
    case SELECT: line(s, depth, "const int64_t %s = %s != 0 ? %s : %s;", r.s, x.s, y.s, z.s); break;
    default: break;
    }
    return r;
}
static void new_part(Sweep *s) { memset(s->printed, 0, sizeof s->printed); }

/* Is it so without the cells that the pass reads? Then it needs no room
 * between the halves of a chunk. */
static bool is_free(const Sweep *s, int a) {
    if (a < 0) return true;
    const Node *n = &s->nodes[a];
    if (n->kind == LOAD) return false;
    if (n->kind == STATE) return s->states[n->n].class <= STEPS;
    return is_free(s, n->a) && is_free(s, n->b) && is_free(s, n->c);
}

/* The states in a node that go up in steps, as variables in the passes. */
static void write_steps(Sweep *s, int depth, bool *need) {
    for (int i = 0; i < s->nstates; i++)
        if (need[i]) {
            Name by = name_of(s, 'a', s->states[i].part);
            line(s, depth, "const int64_t i%d = w_add(s%d, (int64_t)((uint64_t)(at + k) * (uint64_t)%s));", i, i, by.s);
        }
}
static void find_steps(const Sweep *s, int a, bool *need) {
    if (a < 0) return;
    const Node *n = &s->nodes[a];
    if (n->kind == STATE && s->states[n->n].class == STEPS) need[n->n] = true;
    find_steps(s, n->a, need);
    find_steps(s, n->b, need);
    find_steps(s, n->c, need);
}

/* k steps on from the start of a chunk at place i. */
static Name cell_of(const Sweep *s, int i) {
    Name r;
    int step = s->places[i].step;
    if (is_the_number(s, step, 1)) snprintf(r.s, sizeof r.s, "q%d[k]", i);
    else if (is_number(s, step)) snprintf(r.s, sizeof r.s, "q%d[k * INT64_C(%lld)]", i, (long long)s->nodes[step].n);
    else snprintf(r.s, sizeof r.s, "q%d[k * d%d]", i, i);
    return r;
}

/* Everything up to the passes: whether there is anything to do, and how much. */
static void write_start(Sweep *s, const Until *until) {
    line(s, 1, "Val *const cell0 = R.tape.cell0;");
    line(s, 1, "const uint64_t half = UINT64_C(1) << %d, wide = ~(2 * half - 2);", s->bits + 1);
    line(s, 1, "uint64_t any = 0;");
    line(s, 1, "if ((uint64_t)s[%d] + (UINT64_C(1) << 60) >> 61) return w_none(wait);", s->held);
    for (int i = 0; i <= s->held; i++) line(s, 1, "const int64_t s%d = s[%d]%s;", i, i, i == s->held ? " * 2" : "");
    new_part(s);
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->place >= 0) {
            Name pos = compute(s, 1, 'a', s->places[state->place].pos);
            line(s, 1, "const int64_t p%d = %s >> 1;", state->place, pos.s);
            line(s, 1, "if (!tape_in_window(&R.tape, p%d)) return w_none(wait);", state->place);
            line(s, 1, "const int64_t s%d = (int64_t)cell0[p%d];", i, state->place);
        }
        if (state->class == LAST || (state->class >= SUM && state->class <= HIGHEST))
            line(s, 1, "any |= (uint64_t)s%d & 1;", i);
        else
            line(s, 1, "any |= (uint64_t)s%d + half;", i);
    }
    line(s, 1, "if (any & wide) return w_none(wait);");

    /* The number of passes. */
    Name of = compute(s, 1, 'a', until->of), by = compute(s, 1, 'a', until->by);
    if (until->test == NO_WRAP)
        line(s, 1, "int64_t n = f_mod_by((Val)%s, INT64_C(%lld)) ? w_no_wrap(%s >> 1, 1, INT64_C(%lld)) : 0;", of.s,
             (long long)until->m, of.s, (long long)until->m);
    else
        line(s, 1, "int64_t n = %s(%s, %s);", until->test == BELOW ? "w_below" : "w_not_zero", of.s, by.s);
    line(s, 1, "n = w_least(n, SWEEP_MOST);");
    for (int i = 0; i < s->nwraps; i++) {
        of = compute(s, 1, 'a', s->wraps[i].of);
        line(s, 1, "n = w_least(n, w_no_wrap(%s >> 1, INT64_C(%lld), INT64_C(%lld)));", of.s,
             (long long)s->nodes[s->wraps[i].by].n, (long long)s->wraps[i].m);
    }
    for (int i = 0; i < s->nstates; i++)
        if (s->states[i].class == STEPS) {
            by = compute(s, 1, 'a', s->states[i].part);
            line(s, 1, "n = w_least(n, w_within(s%d, %s, (int64_t)half));", i, by.s);
        }
    line(s, 1, "if (n < SWEEP_LEAST) return w_none(wait);");

    /* The cells: all in the window, and none of them another one that the
     * passes also use, unless that is fine. */
    for (int i = 0; i < s->nplaces; i++) {
        const Place *place = &s->places[i];
        if (place->state >= 0) continue;
        of = compute(s, 1, 'a', place->pos);
        by = compute(s, 1, 'a', place->step);
        line(s, 1, "const int64_t p%d = %s >> 1, d%d = %s >> 1;", i, of.s, i, by.s);
        line(s, 1, "n = w_inside(p%d, d%d, n);", i, i);
    }
    line(s, 1, "if (n < SWEEP_LEAST) return w_none(wait);");
    line(s, 1, "int64_t most = SWEEP_CHUNK;");
    for (int i = 0; i < s->nplaces; i++)
        for (int j = 0; j < s->nplaces; j++) {
            const Place *a = &s->places[i], *b = &s->places[j];
            bool a_set = a->state >= 0 ? s->states[a->state].class != SAME : a->value >= 0;
            bool b_set = b->state >= 0 ? s->states[b->state].class != SAME : b->value >= 0;
            if (i == j || (!a_set && !b_set)) continue;
            if (a->state >= 0 && b->state >= 0) {
                if (i < j) line(s, 1, "if (p%d == p%d) return w_none(wait);", i, j);
            } else if (a->state >= 0) {
                line(s, 1, "n = w_before(p%d, p%d, d%d, n);", i, j, j);
            } else if (b->state < 0 && a_set) {
                bool same = !b_set && b->last_get < a->first_set;
                line(s, 1, "most = w_apart(p%d, d%d, p%d, d%d, n, most, %s);", i, i, j, j, same ? "true" : "false");
            }
        }
    line(s, 1, "if (n < SWEEP_LEAST || most < SWEEP_LEAST) return w_none(wait);");
}

/* A chunk: first the half that computes, then the one that stores. */
static void write_chunk(Sweep *s) {
    bool need[MAX_STATES] = {false};
    bool first = false, temp[MAX_PLACES];
    for (int i = 0; i < s->nplaces; i++) {
        const Place *place = &s->places[i];
        temp[i] = place->value >= 0 && !is_free(s, place->value);
        first |= temp[i] || place->loaded;
        if (temp[i]) find_steps(s, place->value, need);
    }
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
        first = true;
        find_steps(s, state->class == CARRIED || state->class == LAST ? state->end : state->part, need);
        if (state->class == SUM) line(s, 2, "if ((uint64_t)c%d + (UINT64_C(1) << %d) >> %d) break;", i, SUM_BITS, SUM_BITS + 1);
        if (state->class == LAST) line(s, 2, "int64_t u%d[SWEEP_CHUNK];", i);
        else if (state->class == SUM) line(s, 2, "int64_t u%d = 0;", i);
        else line(s, 2, "int64_t u%d = c%d;", i, i);
    }
    for (int i = 0; i < s->nplaces; i++) {
        if (s->places[i].state < 0 && (s->places[i].loaded || s->places[i].value >= 0))
            line(s, 2, "Val *const q%d = cell0 + p%d + at * d%d;", i, i, i);
        if (temp[i]) line(s, 2, "int64_t t%d[SWEEP_CHUNK];", i);
    }

    if (first) {
        line(s, 2, "any = 0;");
        line(s, 2, "for (int64_t k = 0; k < m; k++) {");
        new_part(s);
        write_steps(s, 3, need);
        for (int i = 0; i < s->nplaces; i++)
            if (s->places[i].loaded) {
                line(s, 3, "const int64_t x%d = (int64_t)%s;", i, cell_of(s, i).s);
                line(s, 3, "any |= (uint64_t)x%d + half;", i);
            }
        for (int i = 0; i < s->nstates; i++)
            if (s->states[i].class == CARRIED) line(s, 3, "any |= (uint64_t)u%d + half;", i);
        for (int i = 0; i < s->nplaces; i++)
            if (temp[i]) line(s, 3, "t%d[k] = %s;", i, compute(s, 3, 'b', s->places[i].value).s);
        for (int i = 0; i < s->nstates; i++) {
            const State *state = &s->states[i];
            if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
            compute(s, 3, 'b', state->class == CARRIED || state->class == LAST ? state->end : state->part);
        }
        /* These come after all that uses what they were. */
        for (int i = 0; i < s->nstates; i++)
            if (s->states[i].class == CARRIED) line(s, 3, "const int64_t e%d = %s;", i, name_of(s, 'b', s->states[i].end).s);
        for (int i = 0; i < s->nstates; i++) {
            const State *state = &s->states[i];
            if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
            Name part = name_of(s, 'b', state->class == LAST ? state->end : state->part < 0 ? 0 : state->part);
            if (state->class == SUM) line(s, 3, "u%d = w_add(u%d, %s);", i, i, part.s);
            else if (state->class == LOWEST) line(s, 3, "u%d = u%d < %s ? u%d : %s;", i, i, part.s, i, part.s);
            else if (state->class == HIGHEST) line(s, 3, "u%d = u%d > %s ? u%d : %s;", i, i, part.s, i, part.s);
            else if (state->class == LAST) line(s, 3, "u%d[k] = %s;", i, part.s);
            else line(s, 3, "u%d = e%d;", i, i);
        }
        line(s, 2, "}");
        line(s, 2, "if (any & wide) break;");
    }
    for (int i = 0; i < s->nplaces; i++)
        if (s->places[i].value >= 0 && !s->places[i].loaded)
            line(s, 2, "if (!w_small(q%d, d%d, m)) break;", i, i);

    for (int i = 0; i < s->nplaces; i++) {
        const Place *place = &s->places[i];
        if (place->value < 0) continue;
        if (temp[i] && is_the_number(s, place->step, 1)) {
            line(s, 2, "memcpy(q%d, t%d, (size_t)m * sizeof(Val));", i, i);
            continue;
        }
        line(s, 2, "for (int64_t k = 0; k < m; k++) {");
        if (temp[i]) {
            line(s, 3, "%s = (Val)t%d[k];", cell_of(s, i).s, i);
        } else {
            memset(need, 0, sizeof need);
            find_steps(s, place->value, need);
            new_part(s);
            write_steps(s, 3, need);
            Name value = compute(s, 3, 'b', place->value);
            line(s, 3, "%s = (Val)%s;", cell_of(s, i).s, value.s);
        }
        line(s, 2, "}");
    }
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
        if (state->class == SUM) line(s, 2, "c%d += u%d;", i, i);
        else line(s, 2, "c%d = u%d%s;", i, i, state->class == LAST ? "[m - 1]" : "");
    }
}

static void write_function(Sweep *s, const char *name, const Until *until) {
    line(s, 0, "SWEEP %s(int64_t *s, int64_t *wait) {", name);
    write_start(s, until);

    /* The names of the first part are in reach in the passes too, and none of
     * those of the passes are the same. */
    bool passes = false;
    for (int i = 0; i < s->nplaces; i++) passes |= s->places[i].state < 0 && (s->places[i].loaded || s->places[i].value >= 0);
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
        line(s, 1, "int64_t c%d = s%d;", i, i);
        passes = true;
    }
    /* What the end needs is computed here, where only what was at the start
     * of the first pass goes by its name. */
    for (int i = 0; i < s->nstates; i++)
        if (s->states[i].class == LAST && s->states[i].part >= 0) {
            compute(s, 1, 'a', s->states[i].end);
            compute(s, 1, 'a', s->states[i].part);
        }
    Name last[MAX_STATES], by[MAX_STATES];
    for (int i = 0; i < s->nstates; i++) {
        if (s->states[i].class != STEPS && (s->states[i].class != LAST || s->states[i].part < 0)) continue;
        last[i] = name_of(s, 'a', s->states[i].class == LAST ? s->states[i].end : state_node(s, i));
        by[i] = name_of(s, 'a', s->states[i].part);
    }

    if (passes) {
        line(s, 1, "int64_t at = 0;");
        line(s, 1, "while (at < n) {");
        line(s, 2, "const int64_t m = w_least(n - at, most);");
        write_chunk(s);
        line(s, 2, "at += m;");
        line(s, 1, "}");
        line(s, 1, "if (!at) return w_none(wait);");
    } else {
        line(s, 1, "const int64_t at = n;");
    }

    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class == SAME) continue;
        char to[24];
        if (state->place >= 0) snprintf(to, sizeof to, "cell0[p%d]", state->place);
        else snprintf(to, sizeof to, "s[%d]", i);
        const char *half = i == s->held ? " >> 1" : "";
        const char *cast = state->place >= 0 ? "(Val)" : "";
        if (state->class == STEPS || (state->class == LAST && state->part >= 0))
            line(s, 1, "%s = %s(w_add(%s, (int64_t)((uint64_t)(at%s) * (uint64_t)%s))%s);", to, cast, last[i].s,
                 state->class == LAST ? " - 1" : "", by[i].s, half);
        else
            line(s, 1, "%s = %s(c%d%s);", to, cast, i, half);
    }
    line(s, 1, "*wait = 0;");
    line(s, 1, "return 0;");
    line(s, 0, "}\n");
}

/* Do two places always collide after a few passes, as in a running sum? */
static bool too_close(const Sweep *s) {
    for (int i = 0; i < s->nplaces; i++)
        for (int j = 0; j < s->nplaces; j++) {
            const Place *a = &s->places[i], *b = &s->places[j];
            if (i == j || a->value < 0 || b->state >= 0 || a->step != b->step || !is_number(s, a->step)) continue;
            const Node *na = &s->nodes[a->pos], *nb = &s->nodes[b->pos];
            int64_t pa = na->kind == ADD && is_number(s, na->b) ? s->nodes[na->b].n : 0;
            int64_t pb = nb->kind == ADD && is_number(s, nb->b) ? s->nodes[nb->b].n : 0;
            if ((pa ? na->a : a->pos) != (pb ? nb->a : b->pos)) continue;
            int64_t step = s->nodes[a->step].n;
            if (!step || (pa - pb) % step) continue;
            int64_t d = (pa - pb) / step;
            if (d > 0 && d < 16) return true;
        }
    return false;
}

bool sweep_write(FILE *out, const Program *p, uint32_t at, int held, const char *name, bool *changes) {
    if (held > SWEEP_HELD || p->ops[at].arg - at > MAX_OPS) return false;
    for (uint32_t i = at + 1; i < p->ops[at].arg; i++)
        if (p->ops[i].kind == OP_LOOP || p->ops[i].kind == OP_MLOOP) return false;
    static Sweep all; /* it is large, and only used in here */
    Sweep *s = &all;
    memset(s, 0, sizeof *s);
    s->p = p;
    s->held = held;
    s->out = out;
    int goes_on = look(s, at);
    Until until = {0};
    if (goes_on < 0 || !sort_out(s) || !find_until(s, goes_on, &until) || s->failed) return false;
    if (too_close(s) || !find_bits(s, &until)) return false;
    for (int i = 0; i <= held; i++) changes[i] = s->states[i].class != SAME;
    fprintf(out, "/* The loop at %u:%u, many passes at once. */\n", (unsigned)p->ops[at].line, (unsigned)p->ops[at].col);
    write_function(s, name, &until);
    return true;
}
