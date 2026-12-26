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
 * sum, or something else.
 *
 * Many loops do not allow that: a pass needs what the one before it has stored,
 * a position comes from what is in a cell, or the values decide when the loop
 * ends. Their sweep does the passes in order, one by one. It looks once at all
 * that can be known before, and in each pass only once at the values, before
 * the pass stores anything. Then the C compiler has no way out of the middle
 * of a pass to care about, and ifs become selections without a jump. */
#include "sweep.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

typedef enum {
    CONST,  /* the number n */
    STATE,  /* what state n is when a pass begins */
    LOAD,   /* what the cells at place n hold when a pass begins */
    ADD, SUB, MUL,
    AND, OR, XOR, /* of their bits */
    DIV, MOD, /* a by the number n, which is above 0 */
    READ,       /* what event n loads, in a sweep that goes in order */
    QUOT, REST, /* a by b, which a sweep in order makes sure is above 0. n is 1
                 * if a is known to be below 0 at times */
    LESS, EQUAL, /* 1 or 0 */
    SELECT  /* b if a is not 0, or else c */
} Kind;

typedef struct {
    Kind kind;
    int a, b, c; /* other nodes, or -1 */
    int64_t n;
    Nearness near; /* for MOD, see src/ranges.h */
} Node;

/* A division that takes one, and no shift. */
static bool divides(const Node *n) { return (n->kind == DIV || n->kind == MOD) && (n->n & (n->n - 1)) && !n->near; }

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
    uint32_t at; /* the first operation that uses it */
    bool checked; /* the pass has looked at a position that has no even steps */
    bool small;   /* and at what the cell held, which is not large */
    bool inside;  /* src/ranges.c has shown that all passes find it in the window */
    bool tested;  /* it may be a cell that the program counts on not to get to this way */
    bool main;    /* it is on the main tape, and a thread runs the loop */
} Place;

/* What a pass does to the tape, for a sweep that goes in order. */
typedef struct {
    enum { LOADS, STORES, POSITIVE } what; /* POSITIVE makes sure of a divisor */
    int place;
    int value; /* what is stored, or the divisor */
    int when;  /* it is stored only if this is not 0, or -1 */
    int kept;  /* what the pass before has stored there, or -1 */
    bool done;
} Event;

/* i % m, which goes up in even steps until it is m */
typedef struct {
    int of, by;
    int64_t m;
} Wrap;

#define MAX_NODES 1500
#define MAX_PLACES 48
#define MAX_STATES (SWEEP_HELD + 1 + MAX_PLACES)
#define MAX_STACK 40
#define MAX_OPS 1200 /* in one pass */
#define MAX_WRAPS 16
#define MAX_EVENTS 100
#define MAX_PATH 8
#define MOST_LEFT_OUT 24
#define NOWHERE (-PPMP_BELOW) /* a cell that is there, for what an if leaves out */
#define LIMIT 4.6e18 /* a little less than 2^62, where small numbers end */
#define SWEEP_CHUNK 256 /* passes in a chunk, with 64 bits */
#define SUM_BITS 60  /* sums stay below 2^60, and what a chunk adds to them too */

typedef struct {
    const Program *p;
    const Op *op; /* the loop */
    Node nodes[MAX_NODES];
    bool same[MAX_NODES]; /* on every pass */
    int64_t proven[MAX_NODES]; /* a LOAD is never larger, as src/ranges.c has shown. INT64_MAX if it has not */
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

    /* For a sweep in order. */
    bool ordered;
    const char *other; /* the sweep in order that is there for rows that overlap, or NULL */
    Event events[MAX_EVENTS];
    int read[MAX_EVENTS]; /* the node of an event that loads */
    int nevents;
    int known[MAX_PLACES]; /* what is in the cell now, or -1 */
    struct { int flag; bool yes; } path[MAX_PATH]; /* the ifs around */
    int npath;
    uint32_t loose[MAX_PLACES]; /* operations at positions without even steps */
    int nloose;
    bool again; /* there is a new one of these, so look again */
    int test; /* the loop goes on if this is not 0, or -1 if that is known before */

    int time, depth;
    unsigned seen[MAX_NODES], round; /* seen[a] == round: been there */
    int steps[2][MAX_NODES]; /* what step_of has found, or -2 */
    bool live[MAX_NODES];
    bool printed[MAX_NODES];
    int bits; /* all values that are read are from -2^bits to 2^bits */
    double range[MAX_NODES]; /* the largest that each can be then */
    uint8_t needs[MAX_NODES]; /* how many of its bits count, from the lowest, or 64 for all */
    uint8_t sign[MAX_NODES]; /* what not_negative() has found */

    /* With cells that are smaller than a Val, passes that go together compute
     * with numbers of `lane` bits if all of them fit, so that one instruction
     * does more passes. The states that values are made of have to be from
     * -2^slim_bits to 2^slim_bits for that. If one that never changes is not,
     * the function `wide` does it with 64 bits. */
    int lane, slim_bits;
    bool slim[MAX_STATES], never_slim;
    const char *wide;
    int chunk; /* passes in a chunk */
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

static bool is_same(const Sweep *s, int a) { return a < 0 || s->same[a]; }

static int add_node(Sweep *s, Node node) {
    for (int i = 0; i < s->nnodes; i++) {
        const Node *old = &s->nodes[i];
        if (old->kind == node.kind && old->a == node.a && old->b == node.b && old->c == node.c && old->n == node.n && old->near == node.near)
            return i;
    }
    if (s->nnodes == MAX_NODES) return fail(s);
    bool same = is_same(s, node.a) && is_same(s, node.b) && is_same(s, node.c);
    if (node.kind == LOAD || node.kind == READ) same = false;
    if (node.kind == STATE) same = s->states[node.n].class == SAME;
    s->same[s->nnodes] = same;
    s->steps[0][s->nnodes] = s->steps[1][s->nnodes] = -2;
    s->proven[s->nnodes] = 0;
    s->nodes[s->nnodes] = node;
    return s->nnodes++;
}
static int number(Sweep *s, int64_t n) {
    if (n > INT64_C(1) << 60 || n < -(INT64_C(1) << 60)) return fail(s);
    return add_node(s, (Node){CONST, -1, -1, -1, n, FAR});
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
        return add_node(s, (Node){ADD, a, b, -1, 0, FAR});
    }
    if (na->kind == ADD && is_number(s, na->b)) return add(s, add(s, na->a, b), na->b);
    if (nb->kind == ADD && is_number(s, nb->b)) return add(s, add(s, a, nb->a), nb->b);
    return add_node(s, (Node){ADD, a < b ? a : b, a < b ? b : a, -1, 0, FAR});
}
static int sub(Sweep *s, int a, int b) {
    if (a == b) return number(s, 0);
    if (is_number(s, b)) return add(s, a, number(s, -s->nodes[b].n));
    const Node *na = &s->nodes[a];
    if (na->kind == ADD && is_number(s, na->b)) return add(s, sub(s, na->a, b), na->b);
    return add_node(s, (Node){SUB, a, b, -1, 0, FAR});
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
        return add_node(s, (Node){MUL, a, b, -1, 0, FAR});
    }
    return add_node(s, (Node){MUL, a < b ? a : b, a < b ? b : a, -1, 0, FAR});
}
static int less(Sweep *s, int a, int b) {
    if (is_number(s, a) && is_number(s, b)) return number(s, s->nodes[a].n < s->nodes[b].n);
    return add_node(s, (Node){LESS, a, b, -1, 0, FAR});
}
static int equal(Sweep *s, int a, int b) {
    if (a == b) return number(s, 1);
    if (is_number(s, a) && is_number(s, b)) return number(s, 0);
    if (is_number(s, a) || (!is_number(s, b) && b < a)) return add_node(s, (Node){EQUAL, b, a, -1, 0, FAR});
    return add_node(s, (Node){EQUAL, a, b, -1, 0, FAR});
}
static int by_path(Sweep *s, int a, int other);

static int by_number(Sweep *s, Kind kind, int a, int b, bool below, Nearness near) {
    int64_t m = s->nodes[b].n;
    if (!is_number(s, b) && s->ordered) {
        if (s->nevents == MAX_EVENTS) return fail(s);
        s->events[s->nevents++] = (Event){.what = POSITIVE, .place = -1, .value = by_path(s, b, number(s, 1)), .when = -1, .kept = -1};
        return add_node(s, (Node){kind == DIV ? QUOT : REST, a, b, -1, below, FAR});
    }
    if (!is_number(s, b) || m < 1) return fail(s);
    if (is_number(s, a)) {
        int64_t n = s->nodes[a].n, r = n % m;
        r += r < 0 ? m : 0;
        return number(s, kind == MOD ? r : (n - r) / m);
    }
    if (near == NEAR && kind == MOD) return a;
    return add_node(s, (Node){kind, a, -1, -1, m, kind == MOD ? near : FAR});
}
static int choose(Sweep *s, int a, int b, int c) {
    if (b == c) return b;
    if (is_number(s, a)) return s->nodes[a].n ? b : c;
    if (s->nodes[a].kind == EQUAL && is_the_number(s, s->nodes[a].b, 0)) return choose(s, s->nodes[a].a, c, b);
    if ((s->nodes[a].kind == LESS || s->nodes[a].kind == EQUAL) && is_the_number(s, b, 1) && is_the_number(s, c, 0)) return a;
    return add_node(s, (Node){SELECT, a, b, c, 0, FAR});
}

/* Has this walk been at a? Nodes share others, so a walk without this can take
 * forever. It begins with a new round. */
static bool been(Sweep *s, int a) {
    if (s->seen[a] == s->round) return true;
    s->seen[a] = s->round;
    return false;
}

/* Marks a and all that it needs. */
static void mark(Sweep *s, int a) {
    if (a < 0 || s->live[a]) return;
    s->live[a] = true;
    mark(s, s->nodes[a].a);
    mark(s, s->nodes[a].b);
    mark(s, s->nodes[a].c);
}

static int state_node(Sweep *s, int k) { return add_node(s, (Node){STATE, -1, -1, -1, k, FAR}); }

/* Does a depend on state k? */
static bool find_state(Sweep *s, int a, int k) {
    if (a < 0 || been(s, a)) return false;
    const Node *n = &s->nodes[a];
    if (n->kind == STATE) return n->n == k;
    return find_state(s, n->a, k) || find_state(s, n->b, k) || find_state(s, n->c, k);
}
static bool has_state(Sweep *s, int a, int k) {
    s->round++;
    return find_state(s, a, k);
}

/* ------------------------------------------------------------------ */
/* Running a pass on expressions                                       */
/* ------------------------------------------------------------------ */

/* What a is on the way through the ifs that the pass is on, or else `other`. */
static int by_path(Sweep *s, int a, int other) {
    for (int i = s->npath; i-- > 0;)
        a = s->path[i].yes ? choose(s, s->path[i].flag, a, other) : choose(s, s->path[i].flag, other, a);
    return a;
}
/* The same the other way round: a without the choices that are made already. */
static int on_path(const Sweep *s, int a) {
    for (int i = 0; i < s->npath && s->nodes[a].kind == SELECT; i++)
        if (s->path[i].flag == s->nodes[a].a) {
            a = s->path[i].yes ? s->nodes[a].b : s->nodes[a].c;
            i = -1;
        }
    return a;
}
static void go_on_path(Sweep *s, int flag, bool yes) {
    while (s->nodes[flag].kind == EQUAL && is_the_number(s, s->nodes[flag].b, 0)) {
        flag = s->nodes[flag].a;
        yes = !yes;
    }
    if (s->npath == MAX_PATH) {
        fail(s);
        return;
    }
    s->path[s->npath].flag = flag;
    s->path[s->npath++].yes = yes;
}

static bool is_loose(const Sweep *s, uint32_t at) {
    for (int i = 0; i < s->nloose; i++)
        if (s->loose[i] == at) return true;
    return false;
}

/* Splits a position into a node and a number that is added to it. */
static int64_t offset(const Sweep *s, int *pos) {
    const Node *n = &s->nodes[*pos];
    /* Where an if leaves out what is done here, nothing changes. */
    while (n->kind == SELECT && (is_the_number(s, n->c, NOWHERE) || is_the_number(s, n->b, NOWHERE))) {
        *pos = is_the_number(s, n->c, NOWHERE) ? n->b : n->c;
        n = &s->nodes[*pos];
    }
    if (n->kind == CONST) {
        *pos = -1;
        return n->n;
    }
    if (n->kind != ADD || !is_number(s, n->b)) return 0;
    *pos = n->a;
    return s->nodes[n->b].n;
}
/* Are the cells at these places never the same one in a pass? */
static bool apart(const Sweep *s, int i, int j) {
    if (s->places[i].main != s->places[j].main) return true;
    int a = s->places[i].pos, b = s->places[j].pos;
    int64_t x = offset(s, &a), y = offset(s, &b);
    return a == b && x != y;
}

static const Ranges *known_ranges;
static uint32_t known_loop; /* the one that sweep_write is for */

/* Is it known of the division at `at` that what it divides is below 0 at times? */
static bool below_at_times(uint32_t at) {
    return known_ranges && ranges_fact(known_ranges, at, FACT_ABOVE) && !ranges_fact(known_ranges, at, FACT_NATURAL);
}

/* R and K. For the main program that is the same tape as for g and s. */
static bool on_main(uint32_t at, const Program *p) { return p->ops[at].kind == OP_MAIN_GET || p->ops[at].kind == OP_MAIN_SET; }

/* The place that a pass finds at a position. A cell that is a C variable has to
 * be known by its number here, or it would be looked for on the tape. */
static int find_place(Sweep *s, int pos, uint32_t at) {
    const uint8_t by = on_main(at, s->p) && known_ranges ? ranges_run_by(known_ranges, known_loop) : on_main(at, s->p) ? 3 : 1;
    const bool main = by == 2;
    if (by == 3) return fail(s);
    int64_t own;
    if (ranges_own(known_ranges, at, &own)) pos = number(s, own);
    else if (s->ordered && s->npath && is_loose(s, at)) pos = by_path(s, pos, number(s, NOWHERE));
    /* An if may not get there, so what is shown for `at` says nothing about the
     * other passes then. */
    const uint8_t kind = s->p->ops[at].kind;
    const bool inside = !s->npath && (kind == OP_GET || kind == OP_SET || on_main(at, s->p)) && known_ranges && ranges_in_window(known_ranges, at);
    for (int i = 0; i < s->nplaces; i++)
        if (s->places[i].pos == pos && s->places[i].main == main) {
            s->places[i].inside |= inside;
            s->places[i].tested |= ranges_tested(known_ranges, at);
            return i;
        }
    if (s->nplaces == MAX_PLACES) return fail(s);
    Place *place = &s->places[s->nplaces];
    *place = (Place){.pos = pos, .state = -1, .step = -1, .value = -1, .first_set = -1, .last_get = -1, .at = at, .inside = inside, .tested = ranges_tested(known_ranges, at), .main = main};
    s->known[s->nplaces] = -1;
    if (is_same(s, pos)) {
        State *state = &s->states[s->nstates];
        *state = (State){.class = SAME, .place = s->nplaces, .end = -1, .part = (int)at};
        for (int i = 0; i < s->nmoved; i++)
            if (s->moved[i] == at) state->class = CARRIED;
        place->state = s->nstates++;
    }
    return s->nplaces++;
}

/* What is in the cell at place i now. */
static int look_at(Sweep *s, int i) {
    if (s->known[i] >= 0) return s->known[i];
    if (s->places[i].state >= 0) return s->known[i] = state_node(s, s->places[i].state);
    if (s->nevents == MAX_EVENTS) return fail(s);
    s->events[s->nevents] = (Event){.what = LOADS, .place = i, .value = -1, .when = -1, .kept = -1};
    s->read[s->nevents] = add_node(s, (Node){READ, -1, -1, -1, s->nevents, FAR});
    return s->known[i] = s->read[s->nevents++];
}
/* A sweep in order goes all ways through the ifs of a pass. What is stored on a
 * way that is not taken is what is there already, or it goes to a variable
 * instead of a cell. The second is better where the old value is not known, or
 * where the next pass may use the same cell and would wait for it. It is the only
 * one for the main tape in a thread: another thread may just have changed a cell
 * that this one leaves alone, and must not find the old value there. */
static void store(Sweep *s, int i, int value) {
    int when = -1;
    const Place *place = &s->places[i];
    if (place->main && place->state >= 0 && s->npath) fail(s);
    if (place->state >= 0 || (s->known[i] >= 0 && !place->main && !is_loose(s, place->at))) value = by_path(s, value, look_at(s, i));
    else if (s->npath) when = by_path(s, number(s, 1), number(s, 0));
    if (s->failed || value == s->known[i]) return;
    s->known[i] = when < 0 ? value : -1;
    if (s->places[i].state >= 0) return;
    if (s->nevents == MAX_EVENTS) {
        fail(s);
        return;
    }
    s->events[s->nevents++] = (Event){.what = STORES, .place = i, .value = value, .when = when, .kept = -1};
    s->places[i].value = value;
    for (int j = 0; j < s->nplaces; j++)
        if (j != i && s->places[j].state < 0 && !apart(s, i, j)) s->known[j] = -1;
}

/* What was in the cells of place i, for the operation at `at`. An if may not get there,
 * and then nothing is known about it. */
static int load(Sweep *s, int i, uint32_t at) {
    const int a = add_node(s, (Node){LOAD, -1, -1, -1, i, FAR});
    const int64_t n = known_ranges && at && !s->npath ? ranges_largest(known_ranges, at) : INT64_MAX;
    if (n > s->proven[a]) s->proven[a] = n;
    return a;
}
static int get_from(Sweep *s, Pass *pass, int pos, uint32_t at) {
    int64_t n;
    const bool always = known_ranges && ranges_always(known_ranges, at, &n);
    if (always && !ranges_tested(known_ranges, at)) return number(s, n);
    int i = find_place(s, pos, at);
    if (s->failed) return 0;
    if (always) {
        /* That is only so if this is none of the cells that are set apart, which has to
         * be tested where the place is. */
        if (s->ordered) look_at(s, i);
        return number(s, n);
    }
    if (s->ordered) return on_path(s, look_at(s, i));
    Place *place = &s->places[i];
    place->last_get = s->time;
    if (pass->value[i] < 0)
        pass->value[i] = place->state >= 0 ? state_node(s, place->state) : load(s, i, at);
    return pass->value[i];
}

static int get(Sweep *s, Pass *pass, uint32_t at) { return get_from(s, pass, pass->mp, at); }

static SweepName *known_names;
static uint32_t nknown_names;
static const uint32_t *known_held;

/* The cells that the operation at `at` uses, if it is known that none holds more than fits
 * in fewer bits than a Val has, or NULL. */
static const Cells *small_cells(uint32_t at) {
    const Cells *cells = known_ranges ? ranges_cells_at(known_ranges, at) : NULL;
    return cells && cells->bits < 64 ? cells : NULL;
}
static const Cells *small_place(const Sweep *s, int i) { return small_cells(s->places[i].at); }
/* The place that a node of the kind LOAD or READ is about. */
static int place_of(const Sweep *s, const Node *n) { return n->kind == READ ? s->events[n->n].place : (int)n->n; }
/* And what is the largest number in one then, below or above 0? */
static double largest_cell(const Cells *cells) {
    return (double)(-cells->low > cells->high ? -cells->low : cells->high > 0 ? cells->high : 1);
}
void sweep_know(SweepName *names, uint32_t count, const uint32_t *held, const Ranges *ranges) {
    known_ranges = ranges;
    known_names = names;
    nknown_names = count;
    known_held = held;
}

/* Reads a cell. If it holds a block that is known, this is its number. It is
 * still a place that the pass uses, so no pass may store there. */
static int get_known(Sweep *s, Pass *pass, uint32_t at) {
    int value = get(s, pass, at);
    if (s->failed || !is_number(s, pass->mp) || s->nodes[value].kind != STATE) return value;
    if (s->states[s->nodes[value].n].class != SAME) return value;
    for (uint32_t i = 0; i < nknown_names; i++)
        if (known_names[i].cell == s->nodes[pass->mp].n && known_names[i].block) {
            known_names[i].used = true;
            return number(s, known_names[i].block);
        }
    return value;
}

static void set(Sweep *s, Pass *pass, int pos, int value, uint32_t at) {
    int i = find_place(s, pos, at);
    if (s->failed) return;
    if (s->ordered) {
        store(s, i, value);
        return;
    }
    pass->value[i] = value;
    pass->set[i] = true;
    if (s->places[i].first_set < 0) s->places[i].first_set = s->time;
}

static void run(Sweep *s, Pass *pass, uint32_t from, uint32_t to);

/* A loop inside the loop, if it is known how many passes it makes. */
static void run_loop(Sweep *s, Pass *pass, uint32_t at) {
    const Op *op = &s->p->ops[at];
    for (bool goes_on = true; goes_on && !s->failed;) {
        run(s, pass, at + 1, op->arg);
        if (s->failed || (op->kind == OP_LOOP && !pass->n)) {
            fail(s);
            return;
        }
        int flag = op->kind == OP_LOOP ? pass->stack[--pass->n] : get(s, pass, op->arg);
        if (!is_number(s, flag)) fail(s);
        goes_on = s->nodes[flag].n != 0;
    }
}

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
    if (s->ordered) return;
    for (int i = 0; i < s->nplaces; i++) {
        int one = pass->value[i], two = other->value[i];
        if (one < 0 && two < 0) continue;
        /* Where only one way has used the cell, the other leaves it. */
        const Place *place = &s->places[i];
        int before = place->state >= 0 ? state_node(s, place->state) : load(s, i, 0);
        pass->value[i] = choose(s, a, one < 0 ? before : one, two < 0 ? before : two);
        if (place->main && pass->set[i] != other->set[i]) fail(s); /* see store() */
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
        case OP_DIV: b = POP(), a = POP(); PUSH(by_number(s, DIV, a, b, below_at_times(i), FAR)); break;
        case OP_MOD: b = POP(), a = POP(); PUSH(by_number(s, MOD, a, b, below_at_times(i), ranges_near(known_ranges, i))); break;
        case OP_AND:
        case OP_OR:
        case OP_XOR:
            b = POP(), a = POP();
            PUSH(add_node(s, (Node){op->kind == OP_AND ? AND : op->kind == OP_OR ? OR : XOR, a < b ? a : b, a < b ? b : a, -1, 0, FAR}));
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

        case OP_GET: PUSH(get_known(s, pass, i)); break;
        case OP_SET: a = POP(); set(s, pass, pass->mp, a, i); break;
        case OP_MAIN_GET: a = POP(); PUSH(get_from(s, pass, a, i)); break;
        case OP_MAIN_SET: b = POP(), a = POP(); set(s, pass, b, a, i); break;
        case OP_WHERE: PUSH(pass->mp); break;
        case OP_GOTO: pass->mp = POP(); break;
        case OP_UP: pass->mp = add(s, pass->mp, number(s, 1)); break;
        case OP_DOWN: pass->mp = add(s, pass->mp, number(s, -1)); break;
        case OP_MOVE: a = POP(); pass->mp = add(s, pass->mp, a); break;
        case OP_MOVE_CELL: pass->mp = add(s, pass->mp, get(s, pass, i)); break;
        case OP_CLEAR: {
            a = POP();
            int64_t n = s->nodes[a].n;
            if (!is_number(s, a) || n < 0 || n > 8) fail(s);
            for (int64_t k = 0; k < n && !s->failed; k++) set(s, pass, add(s, pass->mp, number(s, k)), number(s, 0), i);
            break;
        }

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
            int npath = s->npath;
            go_on_path(s, a, true);
            run_block(s, pass, b);
            s->npath = npath;
            go_on_path(s, a, false);
            if (c >= 0) run_block(s, &other, c);
            s->npath = npath;
            if (!s->failed) join(s, pass, &other, a);
            break;
        }
        case OP_LOOP:
        case OP_MLOOP:
            run_loop(s, pass, i);
            i = op->arg;
            break;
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

/* What the pass before is known to have found, since the loop went on: these
 * nodes are not 0, or are 0. */
typedef struct {
    int flag[MAX_PATH];
    bool yes[MAX_PATH];
    int n;
    int now[MAX_NODES]; /* what simplify has made of a node, or -1 */
} Facts;

static void add_facts(Sweep *s, Facts *f, int a, bool yes) {
    const Node *n = &s->nodes[a];
    if (n->kind == EQUAL && is_the_number(s, n->b, 0)) {
        add_facts(s, f, n->a, !yes);
        return;
    }
    if (n->kind == SELECT && yes && is_the_number(s, n->c, 0)) {
        add_facts(s, f, n->a, true);
        add_facts(s, f, s->nodes[a].b, true);
        return;
    }
    if (n->kind == SELECT && yes && is_the_number(s, n->b, 0)) {
        add_facts(s, f, n->a, false);
        add_facts(s, f, s->nodes[a].c, true);
        return;
    }
    if (f->n == MAX_PATH || is_number(s, a)) return;
    f->flag[f->n] = a;
    f->yes[f->n++] = yes;
}
/* What a is, given the facts. */
static int simplify(Sweep *s, Facts *f, int a) {
    if (a < 0) return a;
    if (f->now[a] >= 0) return f->now[a];
    Node n = s->nodes[a];
    int r = a;
    for (int i = 0; i < f->n; i++)
        if (f->flag[i] == a && (!f->yes[i] || n.kind == LESS || n.kind == EQUAL)) return f->now[a] = number(s, f->yes[i]);
    if (n.kind == SELECT) {
        for (int i = 0; i < f->n; i++)
            if (f->flag[i] == n.a) return f->now[a] = simplify(s, f, f->yes[i] ? n.b : n.c);
    }
    int x = simplify(s, f, n.a), y = simplify(s, f, n.b), z = simplify(s, f, n.c);
    if (x != n.a || y != n.b || z != n.c) {
        switch (n.kind) {
        case ADD: r = add(s, x, y); break;
        case SUB: r = sub(s, x, y); break;
        case MUL: r = mul(s, x, y); break;
        case LESS: r = less(s, x, y); break;
        case EQUAL: r = equal(s, x, y); break;
        case SELECT: r = choose(s, x, y, z); break;
        case DIV: case MOD: r = by_number(s, n.kind, x, number(s, n.n), false, n.near); break;
        default: r = add_node(s, (Node){n.kind, x, y, z, n.n, FAR}); break;
        }
    }
    if (a < MAX_NODES) f->now[a] = r;
    return r;
}

/* Runs one pass, first as if nothing changes from one to the next, and again
 * whenever something turns out to change. Returns the node that says whether the
 * loop goes on. */
static int look(Sweep *s, uint32_t at) {
    const Op *loop = &s->p->ops[at];
    for (int tries = 0; tries < MAX_PLACES + SWEEP_HELD; tries++) {
        s->nnodes = s->nplaces = s->nwraps = s->time = s->depth = s->nevents = s->npath = 0;
        s->nstates = s->held + 1;
        number(s, 0);
        Pass pass = {.n = s->held};
        for (int i = 0; i < MAX_PLACES; i++) pass.value[i] = -1;
        for (int i = 0; i <= s->held; i++) {
            s->states[i] = (State){.class = s->held_changes[i] ? CARRIED : SAME, .place = -1, .end = -1, .part = -1};
            if (i < s->held && known_held && known_held[i]) pass.stack[i] = number(s, known_held[i]);
            else if (i < s->held) pass.stack[i] = state_node(s, i);
            else pass.mp = state_node(s, i);
        }
        run(s, &pass, at + 1, loop->arg);
        int goes_on = -1;
        if (s->failed) return -1;
        if (loop->kind == OP_MLOOP) goes_on = get(s, &pass, loop->arg);
        else if (pass.n) goes_on = pass.stack[--pass.n];
        if (s->failed || goes_on < 0 || pass.n != s->held) return -1;

        /* The sweep never does the last pass, so in all that it does the loop
         * goes on. That may be all there is to know, as when only a pass that
         * goes on adds 1 to the counter. */
        Facts facts = {0};
        memset(facts.now, -1, sizeof facts.now);
        add_facts(s, &facts, goes_on, true);
        for (int i = 0; i < s->nevents; i++) {
            Event *e = &s->events[i];
            if (e->what != STORES) continue;
            e->value = simplify(s, &facts, e->value);
            e->when = simplify(s, &facts, e->when);
            if (e->when >= 0 && is_number(s, e->when)) {
                if (s->nodes[e->when].n) e->when = -1;
                else *e = (Event){.what = POSITIVE, .place = -1, .value = number(s, 1), .when = -1, .kept = -1}; /* nothing */
            }
        }

        for (int i = 0; i < s->nplaces && s->ordered; i++)
            if (s->places[i].state < 0) s->known[i] = simplify(s, &facts, s->known[i]);

        bool again = false;
        for (int i = 0; i < s->nstates; i++) {
            State *state = &s->states[i];
            int was = state_node(s, i);
            if (i < s->held && known_held && known_held[i]) {
                if (pass.stack[i] != number(s, known_held[i])) return -1;
                pass.stack[i] = was;
            }
            state->end = i < s->held ? pass.stack[i] : i == s->held ? pass.mp : s->ordered ? s->known[state->place] : pass.value[state->place];
            state->end = state->end < 0 ? was : simplify(s, &facts, state->end);
            if (state->end == was || state->class != SAME) continue;
            again = true;
            if (i <= s->held) s->held_changes[i] = true;
            else if (s->nmoved < MAX_PLACES) s->moved[s->nmoved++] = (uint32_t)state->part;
            else return -1;
        }
        if (s->failed) return -1;
        if (again) continue;
        for (int i = 0; i < s->nplaces; i++)
            if (pass.set[i] && s->places[i].state < 0) s->places[i].value = simplify(s, &facts, pass.value[i]);
        return goes_on;
    }
    return -1;
}

static int find_added(Sweep *s, int a, int k) {
    if (++s->time > MAX_OPS) return -1; /* it goes both ways at every if */
    Node n = s->nodes[a];
    if (n.kind == STATE && n.n == k) return number(s, 0);
    bool in_a = has_state(s, n.a, k), in_b = has_state(s, n.b, k), in_c = has_state(s, n.c, k);
    int x, y;
    switch (n.kind) {
    case ADD:
        if (in_a && in_b) return -1;
        x = find_added(s, in_a ? n.a : n.b, k);
        return x < 0 ? -1 : add(s, x, in_a ? n.b : n.a);
    case SUB:
        if (in_b || !in_a) return -1;
        x = find_added(s, n.a, k);
        return x < 0 ? -1 : sub(s, x, n.b);
    case SELECT:
        if (in_a || !in_b || !in_c) return -1;
        x = find_added(s, n.b, k);
        y = find_added(s, n.c, k);
        return x < 0 || y < 0 ? -1 : choose(s, n.a, x, y);
    default: return -1;
    }
}

/* What is added to state k to make a, or -1. */
static int added(Sweep *s, int a, int k) {
    s->time = 0;
    return find_added(s, a, k);
}

/* How much a grows from one pass to the next, as a node that is always the
 * same, or -1. i % m may count as growing until it starts again at 0. */
static int step_of(Sweep *s, int a, bool wraps);
static int find_step(Sweep *s, int a, bool wraps) {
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

static int step_of(Sweep *s, int a, bool wraps) {
    if (is_same(s, a)) return number(s, 0);
    if (s->steps[wraps][a] == -2) {
        int step = find_step(s, a, wraps);
        s->steps[wraps][a] = step;
    }
    return s->steps[wraps][a];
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

/* Marks all that a sweep in order has to compute. */
static void mark_events(Sweep *s) {
    if (s->test >= 0) mark(s, s->test);
    for (int i = 0; i < s->nevents; i++) {
        const Event *e = &s->events[i];
        if (e->what != LOADS) mark(s, e->value);
        mark(s, e->when);
        if (e->place >= 0 && s->places[e->place].step < 0) mark(s, s->places[e->place].pos);
    }
}

/* Finds out what each state is, and marks what has to be computed. */
static bool sort_out(Sweep *s, int goes_on, Until *until) {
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
        state->class = more >= 0 ? SUM : !has_state(s, state->end, i) ? LAST : s->ordered ? CARRIED : find_extreme(s, i);
        if (more >= 0) state->part = more;
        if (state->class == LAST) state->part = step_of(s, state->end, false);
    }
    if (s->failed) return false;

    s->test = -1;
    if (!find_until(s, goes_on, until)) {
        if (!s->ordered || s->failed) return false;
        s->test = goes_on;
        until->of = until->by = number(s, 0);
    }
    for (int i = 0; i < s->nplaces; i++) {
        Place *place = &s->places[i];
        if (place->state >= 0) continue;
        place->step = step_of(s, place->pos, true);
        if (place->step < 0 && !s->ordered) return false;
        if (place->step >= 0 || is_loose(s, place->at)) continue;
        if (s->nloose == MAX_PLACES) return false;
        s->loose[s->nloose++] = place->at;
        s->again = true;
    }
    if (s->again) return true;

    /* Those that something else depends on after all must go step by step. */
    for (bool again = true; again;) {
        again = false;
        memset(s->live, 0, sizeof s->live);
        if (s->ordered) mark_events(s);
        for (int i = 0; i < s->nplaces; i++)
            if (s->places[i].value >= 0 && !s->ordered) mark(s, s->places[i].value);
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
    }
    if (s->ordered) return !s->failed;
    for (int i = 0; i < s->nstates; i++) carried |= s->states[i].class == CARRIED;
    return !s->failed && (cells || !carried);
}

/* Goes to all that a needs whichever way the ifs go. */
static void mark_always(Sweep *s, int a) {
    if (a < 0 || been(s, a)) return;
    const Node *n = &s->nodes[a];
    if (n->kind == READ && s->places[s->events[n->n].place].step < 0) mark_always(s, s->places[s->events[n->n].place].pos);
    mark_always(s, n->a);
    if (n->kind == SELECT) return;
    mark_always(s, n->b);
    mark_always(s, n->c);
}
/* Does a come from state k? This also goes through the positions of what is loaded. */
static bool find_carried(Sweep *s, int a, int k) {
    if (a < 0 || been(s, a)) return false;
    const Node *n = &s->nodes[a];
    if (n->kind == STATE) return n->n == k;
    if (n->kind == READ && s->places[s->events[n->n].place].step < 0) return find_carried(s, s->places[s->events[n->n].place].pos, k);
    return find_carried(s, n->a, k) || find_carried(s, n->b, k) || find_carried(s, n->c, k);
}
/* Does a have one of these loads in it? */
static bool find_load(Sweep *s, int a, const bool *loads) {
    if (a < 0 || been(s, a)) return false;
    const Node *n = &s->nodes[a];
    if (n->kind == READ) return loads[n->n];
    return find_load(s, n->a, loads) || find_load(s, n->b, loads) || find_load(s, n->c, loads);
}
/* Marks the selections that a has. */
static void find_selects(Sweep *s, int a, bool *selects) {
    if (a < 0 || been(s, a)) return;
    const Node *n = &s->nodes[a];
    if (n->kind == SELECT) selects[a] = true;
    find_selects(s, n->a, selects);
    find_selects(s, n->b, selects);
    find_selects(s, n->c, selects);
}
/* Is there an if whose flag is loaded from a position that the same if of the
 * pass before has chosen? That is so in a binary search, and for the next
 * instruction of a machine. A selection has to wait for each load then, while a
 * processor that guesses which way a jump goes is ahead of them. */
static bool searches(Sweep *s, bool *waits) {
    for (int k = 0; k < s->nstates; k++) {
        if (s->states[k].class != CARRIED) continue;
        bool loads[MAX_EVENTS] = {false}, selects[MAX_NODES] = {false};
        for (int i = 0; i < s->nevents; i++) {
            const Event *e = &s->events[i];
            if (e->what != LOADS || s->places[e->place].step >= 0) continue;
            s->round++;
            loads[i] = find_carried(s, s->places[e->place].pos, k);
        }
        s->round++;
        find_selects(s, s->states[k].end, selects);
        for (int i = 0; i < s->nnodes; i++) {
            if (!selects[i]) continue;
            s->round++;
            if (find_load(s, s->nodes[i].a, loads)) return true;
            s->round++;
            *waits |= find_carried(s, s->nodes[i].a, k);
        }
    }
    return false;
}

/* A sweep in order computes what an if leaves out too. Is that too much? Even
 * less of it is fine if the next pass has to wait for the choice. */
static bool wastes(Sweep *s) {
    int count = 0;
    bool waits = false;
    if (searches(s, &waits)) return true;
    s->round++;
    if (s->test >= 0) mark_always(s, s->test);
    for (int i = 0; i < s->nevents; i++) {
        const Event *e = &s->events[i];
        if (e->what != STORES) continue;
        mark_always(s, e->when);
        if (e->when < 0) mark_always(s, e->value);
        else count += 4; /* it also has to load what it may have to put back */
    }
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class >= SUM && !(state->class == LAST && state->part >= 0))
            mark_always(s, state->class == SUM ? state->part : state->end);
    }
    for (int i = 0; i < s->nnodes; i++)
        if (s->live[i] && s->nodes[i].kind != CONST && s->nodes[i].kind != STATE && s->seen[i] != s->round)
            count += s->nodes[i].kind == READ ? 2 : s->nodes[i].kind >= DIV && s->nodes[i].kind <= REST && s->nodes[i].kind != READ ? 4 : 1;
    return count > (waits ? MOST_LEFT_OUT / 3 : MOST_LEFT_OUT);
}

/* Is node a sure to be 0 or more? */
static bool not_negative(Sweep *s, int a) {
    enum { NOT_YET, YES, NO };
    if (s->sign[a]) return s->sign[a] == YES;
    const Node *n = &s->nodes[a];
    const Cells *cells;
    bool r = false;
    switch (n->kind) {
    case CONST: r = n->n >= 0; break;
    case LOAD: case READ: r = (cells = small_place(s, place_of(s, n))) && cells->low >= 0; break;
    case MOD: case REST: case LESS: case EQUAL: r = true; break;
    case AND: r = not_negative(s, n->a) || not_negative(s, n->b); break;
    case ADD: case MUL: case OR: case XOR: r = not_negative(s, n->a) && not_negative(s, n->b); break;
    case DIV: case QUOT: r = not_negative(s, n->a); break;
    case SELECT: r = not_negative(s, n->b) && not_negative(s, n->c); break;
    case STATE: case SUB: break;
    }
    s->sign[a] = r ? YES : NO;
    return r;
}

/* Nodes of which only the low bits matter, as in a * b % 2^32, may lose the
 * others. Every node comes after those that it is made of. */
static void find_needs(Sweep *s, const Until *until) {
    uint8_t *needs = s->needs;
    memset(needs, 0, sizeof s->needs);
#define ALL_OF(a) do { if ((a) >= 0) needs[a] = 64; } while (0)
    for (int i = 0; i < s->nplaces; i++) {
        const Place *p = &s->places[i];
        ALL_OF(p->pos);
        ALL_OF(p->step);
        ALL_OF(p->value);
    }
    for (int i = 0; i < s->nstates; i++) {
        ALL_OF(s->states[i].end);
        ALL_OF(s->states[i].part);
    }
    for (int i = 0; i < s->nwraps; i++) {
        ALL_OF(s->wraps[i].of);
        ALL_OF(s->wraps[i].by);
    }
    for (int i = 0; i < s->nevents; i++) {
        ALL_OF(s->events[i].value);
        ALL_OF(s->events[i].when);
        ALL_OF(s->events[i].kept);
    }
    ALL_OF(s->test);
    ALL_OF(until->of);
    ALL_OF(until->by);
    for (int i = s->nnodes; i-- > 0;) {
        const Node *n = &s->nodes[i];
        const bool used = needs[i] || s->live[i];
        if (!needs[i]) needs[i] = 64;
        if (!used) continue;
        const int all = needs[i];
        int a = 64, b = 64, c = 64;
        switch (n->kind) {
        case ADD: case SUB: case MUL: case OR: case XOR: a = b = all; break;
        case AND:
            a = b = all;
            for (int k = 0; k < 2; k++) {
                const Node *by = &s->nodes[k ? n->a : n->b];
                if (by->kind != CONST || by->n < 0) continue;
                int length = by->n ? 64 - __builtin_clzll((uint64_t)by->n) : 1;
                if (length < all) *(k ? &b : &a) = length;
            }
            break;
        case MOD:
            if ((n->n & (n->n - 1)) == 0) a = n->n > 1 ? __builtin_ctzll((uint64_t)n->n) : 1;
            break;
        case DIV:
            if ((n->n & (n->n - 1)) == 0) a = all + __builtin_ctzll((uint64_t)n->n);
            break;
        case SELECT: b = c = all; break;
        default: break;
        }
        if (n->a >= 0 && needs[n->a] < a) needs[n->a] = (uint8_t)(a < 64 ? a : 64);
        if (n->b >= 0 && needs[n->b] < b) needs[n->b] = (uint8_t)(b < 64 ? b : 64);
        if (n->c >= 0 && needs[n->c] < c) needs[n->c] = (uint8_t)(c < 64 ? c : 64);
    }
#undef ALL_OF
}
#define LOST_BITS 4.5e18 /* below LIMIT, but not by much */

/* The largest that node a can be, below or above 0. */
static double largest(Sweep *s, double *known, int a) {
    if (known[a] >= 0) return known[a];
    const Node *n = &s->nodes[a];
    double r = 0, x = n->a < 0 ? 0 : largest(s, known, n->a), y = n->b < 0 ? 0 : largest(s, known, n->b);
    switch (n->kind) {
    case CONST: r = (double)(n->n < 0 ? -n->n : n->n); break;
    case STATE: r = (double)(INT64_C(1) << (s->slim[n->n] ? s->slim_bits : s->bits)); break;
    case LOAD: case READ: {
        const Cells *cells = small_place(s, place_of(s, n));
        r = cells ? largest_cell(cells) : (double)(INT64_C(1) << s->bits);
        if (n->kind == LOAD && (double)s->proven[a] < r) r = (double)s->proven[a];
        break;
    }
    case ADD: case SUB: r = x + y; break;
    case MUL: r = x * y; break;
    case AND: case OR: case XOR: {
        const bool up = not_negative(s, n->a), up_too = not_negative(s, n->b);
        for (r = 1; r <= x || r <= y;) r *= 2;
        if (up && up_too) r--;
        if (n->kind == AND && up) r = r < x ? r : x;
        if (n->kind == AND && up_too) r = r < y ? r : y;
        break;
    }
    case DIV: case QUOT: r = x + 1; break;
    case REST: r = y; break;
    case MOD: r = (double)(n->n - 1); break;
    case LESS: case EQUAL: r = 1; break;
    case SELECT: r = largest(s, known, n->c); r = r > y ? r : y; break;
    }
    if (r > LOST_BITS && s->needs[a] <= 62) r = LOST_BITS;
    return known[a] = r;
}

/* SIMD can multiply numbers of 32 bits, but not those of 64. */
static bool can_be_short(const Sweep *s) {
    bool multiplies = false;
    for (int i = 0; i < s->nnodes; i++) {
        const Node *n = &s->nodes[i];
        if (!s->live[i]) continue;
        if (divides(n)) return false; /* no SIMD anyway */
        multiplies |= n->kind == MUL && !is_same(s, i);
    }
    return multiplies && !s->ordered;
}

/* How large may the values be that go in, if all results are to be small? */
static bool find_bits(Sweep *s, const Until *until) {
    find_needs(s, until);
    for (s->bits = can_be_short(s) ? 29 : 60; s->bits >= 20; s->bits--) {
        double *known = s->range;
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
            fits &= part < (state->class == SUM ? (double)(INT64_C(1) << (SUM_BITS - 12)) : LIMIT);
        }
        /* What is in the middle of these counts too. */
        for (int i = 0; i < s->nnodes; i++) fits &= known[i] < LIMIT;
        if (fits) return true;
    }
    return false;
}

/* Marks the states in a, and says whether all of it can be done with fewer bits. */
static bool find_slim(Sweep *s, int a) {
    if (a < 0 || been(s, a)) return true;
    const Node *n = &s->nodes[a];
    if (n->kind == STATE) s->slim[n->n] = true;
    if (n->kind == QUOT || n->kind == REST) return false;
    if (divides(n)) return false;
    return find_slim(s, n->a) && find_slim(s, n->b) && find_slim(s, n->c);
}

/* A state of which every pass leaves another value, though it is known what. */
static bool is_result(const State *state) { return state->class >= SUM && !(state->class == LAST && state->part >= 0); }

/* The smallest lanes that all fits in which the passes compute. */
static void find_lane(Sweep *s) {
    s->lane = 64;
    s->chunk = SWEEP_CHUNK;
    const Cells *cells = small_cells(known_loop);
    double most_held = cells ? largest_cell(cells) : 0;
    for (int i = 0; i < s->nplaces; i++)
        if ((cells = small_place(s, i)) && largest_cell(cells) > most_held) most_held = largest_cell(cells);
    if (s->ordered || s->never_slim || most_held == 0) return;
    bool can = true, steps = false, held = false;
    s->round++;
    for (int i = 0; i < s->nplaces; i++)
        if (s->places[i].value >= 0) can &= find_slim(s, s->places[i].value);
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        can &= state->class != CARRIED;
        if (is_result(state)) can &= find_slim(s, state->class == LAST ? state->end : state->part);
    }
    bool computed[MAX_NODES];
    for (int i = 0; i < s->nnodes; i++) computed[i] = s->seen[i] == s->round;
    for (int i = 0; i < s->nstates; i++) {
        steps |= s->slim[i] && s->states[i].class == STEPS;
        held |= s->slim[i] && s->states[i].class == SAME;
    }
    for (int lane = steps ? 32 : 8; can && lane <= 32; lane *= 2) {
        /* What does not change is mostly like what cells hold, and what goes up
         * in steps has to have some room for that. */
        for (s->slim_bits = lane - 2; s->slim_bits > 0; s->slim_bits--) {
            if ((held && (double)(INT64_C(1) << s->slim_bits) <= most_held) || (steps && s->slim_bits < 24)) break;
            for (int i = 0; i < s->nnodes; i++) s->range[i] = -1;
            bool fits = true;
            for (int i = 0; i < s->nnodes; i++) fits &= !computed[i] || largest(s, s->range, i) * 2 < (double)(INT64_C(1) << (lane - 1));
            for (int i = 0; i < s->nnodes; i++) largest(s, s->range, i);
            if (!fits) continue;
            s->lane = lane;
            s->chunk = SWEEP_CHUNK * 64 / lane;
            return;
        }
    }
    /* No, so all is as it was. */
    memset(s->slim, 0, sizeof s->slim);
    for (int i = 0; i < s->nnodes; i++) s->range[i] = -1;
    for (int i = 0; i < s->nnodes; i++) largest(s, s->range, i);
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
    if (n->kind == CONST && part == 'b' && s->lane < 64) {
        snprintf(r.s, sizeof r.s, n->n < 0 ? "(%lld)" : "%lld", (long long)(n->n * 2));
    } else if (n->kind == STATE && part == 'b' && s->lane < 64 && s->states[n->n].class == SAME) {
        snprintf(r.s, sizeof r.s, "z%d", (int)n->n);
    } else if (n->kind == CONST) {
        snprintf(r.s, sizeof r.s, "INT64_C(%lld)", (long long)(n->n * 2));
    } else if (n->kind == LOAD || n->kind == READ) {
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
    if (n.kind <= LOAD || n.kind == READ || s->printed[a]) return r;
    Name x = compute(s, depth, part, n.a), y = {""}, z = {""};
    if (n.b >= 0) y = compute(s, depth, part, n.b);
    if (n.c >= 0) z = compute(s, depth, part, n.c);
    s->printed[a] = true;
    if (part == 'b' && s->lane < 64) {
        /* C computes with at least 32 bits, and what is cut off here is nothing. */
        char value[160];
        switch (n.kind) {
        case ADD: snprintf(value, sizeof value, "(WLane)%s + %s", x.s, y.s); break;
        case SUB: snprintf(value, sizeof value, "(WLane)%s - %s", x.s, y.s); break;
        case MUL: snprintf(value, sizeof value, "(WLane)%s * (%s >> 1)", x.s, y.s); break;
        case AND: snprintf(value, sizeof value, "%s & %s", x.s, y.s); break;
        case OR: snprintf(value, sizeof value, "%s | %s", x.s, y.s); break;
        case XOR: snprintf(value, sizeof value, "%s ^ %s", x.s, y.s); break;
        case DIV: snprintf(value, sizeof value, "%s >> %d & ~1", x.s, __builtin_ctzll((uint64_t)n.n)); break;
        case MOD:
            if (n.near == NEAR_BELOW) snprintf(value, sizeof value, "%s < 0 ? (WLane)%s + %lld : %s", x.s, x.s, (long long)(2 * n.n), x.s);
            else if (n.near == NEAR_ABOVE) snprintf(value, sizeof value, "%s >= %lld ? (WLane)%s - %lld : %s", x.s, (long long)(2 * n.n), x.s, (long long)(2 * n.n), x.s);
            else if (n.near) snprintf(value, sizeof value, "(WLane)%s + (%s < 0 ? %lld : %s >= %lld ? -%lld : 0)", x.s, x.s, (long long)(2 * n.n), x.s, (long long)(2 * n.n), (long long)(2 * n.n));
            else snprintf(value, sizeof value, "%s & %lld", x.s, (long long)(2 * n.n - 1));
            break;
        case LESS: snprintf(value, sizeof value, "%s < %s ? 2 : 0", x.s, y.s); break;
        case EQUAL: snprintf(value, sizeof value, "%s == %s ? 2 : 0", x.s, y.s); break;
        default: snprintf(value, sizeof value, "%s != 0 ? %s : %s", x.s, y.s, z.s); break;
        }
        line(s, depth, "const int%d_t %s = W_LANE(%d, %s);", s->lane, r.s, s->lane, value);
        return r;
    }
    switch (n.kind) {
    case ADD: line(s, depth, "const int64_t %s = w_add(%s, %s);", r.s, x.s, y.s); break;
    case SUB: line(s, depth, "const int64_t %s = w_sub(%s, %s);", r.s, x.s, y.s); break;
    case MUL: {
        const double most = INT64_C(1) << 30; /* that a word of 32 bits can have */
        bool is_short = part == 'b' && s->range[n.a] >= 0 && s->range[n.a] < most && s->range[n.b] >= 0 && s->range[n.b] < most;
        line(s, depth, "const int64_t %s = %s(%s, %s);", r.s, is_short ? "w_mul_short" : "w_mul", x.s, y.s);
        break;
    }
    case AND: line(s, depth, "const int64_t %s = %s & %s;", r.s, x.s, y.s); break;
    case OR: line(s, depth, "const int64_t %s = %s | %s;", r.s, x.s, y.s); break;
    case XOR: line(s, depth, "const int64_t %s = %s ^ %s;", r.s, x.s, y.s); break;
    case QUOT: line(s, depth, "const int64_t %s = w_div%s(%s, %s);", r.s, n.n ? "_signed" : "", x.s, y.s); break;
    case REST: line(s, depth, "const int64_t %s = w_mod%s(%s, %s);", r.s, n.n ? "_signed" : "", x.s, y.s); break;
    case DIV: line(s, depth, "const int64_t %s = w_div_by(%s, INT64_C(%lld));", r.s, x.s, (long long)n.n); break;
    case MOD:
        if (n.near) line(s, depth, "const int64_t %s = w_mod_%s(%s, INT64_C(%lld));", r.s, n.near == NEAR_BELOW ? "below" : n.near == NEAR_ABOVE ? "above" : "both", x.s, (long long)n.n);
        else line(s, depth, "const int64_t %s = w_mod_by(%s, INT64_C(%lld));", r.s, x.s, (long long)n.n);
        break;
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
static bool find_free(Sweep *s, int a) {
    if (a < 0 || been(s, a)) return true;
    const Node *n = &s->nodes[a];
    if (n->kind == LOAD) return false;
    if (n->kind == STATE) return s->states[n->n].class <= STEPS;
    return find_free(s, n->a) && find_free(s, n->b) && find_free(s, n->c);
}
static bool is_free(Sweep *s, int a) {
    s->round++;
    return find_free(s, a);
}

/* Where they are at the start of a chunk. In a short lane they are counted in short
 * numbers from there on: else the C compiler counts in long ones first. */
static void write_step_starts(Sweep *s, int depth) {
    for (int i = 0; i < s->nstates && s->lane < 64; i++)
        if (s->states[i].class == STEPS) {
            Name by = name_of(s, 'a', s->states[i].part);
            line(s, depth, "const WLane j%d = (WLane)w_add(s%d, (int64_t)((uint64_t)at * (uint64_t)%s)), h%d = (WLane)%s;", i, i, by.s, i, by.s);
        }
}
/* The states in a node that go up in steps, as variables in the passes. */
static void write_steps(Sweep *s, int depth, bool *need) {
    for (int i = 0; i < s->nstates; i++)
        if (need[i] && s->lane < 64) {
            line(s, depth, "const int%d_t i%d = W_LANE(%d, j%d + (WLane)k * h%d);", s->lane, i, s->lane, i, i);
        } else if (need[i]) {
            Name by = name_of(s, 'a', s->states[i].part);
            line(s, depth, "const int%d_t i%d = W_LANE(%d, w_add(s%d, (int64_t)((uint64_t)(at + k) * (uint64_t)%s)));", s->lane, i, s->lane, i, by.s);
        }
}
static void walk_steps(Sweep *s, int a, bool *need) {
    if (a < 0 || been(s, a)) return;
    const Node *n = &s->nodes[a];
    if (n->kind == STATE && s->states[n->n].class == STEPS) need[n->n] = true;
    walk_steps(s, n->a, need);
    walk_steps(s, n->b, need);
    walk_steps(s, n->c, need);
}
static void find_steps(Sweep *s, int a, bool *need) {
    s->round++;
    walk_steps(s, a, need);
}

/* The type of a cell there. */
static const char *type_of(const Sweep *s, int i) { return s->places[i].main ? "NearMain" : "Near"; }

/* k steps on from the start of a chunk at place i. */
static Name cell_of(const Sweep *s, int i) {
    Name r;
    int step = s->places[i].step;
    if (is_the_number(s, step, 1)) snprintf(r.s, sizeof r.s, "q%d[k]", i);
    else if (is_number(s, step)) snprintf(r.s, sizeof r.s, "q%d[k * INT64_C(%lld)]", i, (long long)s->nodes[step].n);
    else snprintf(r.s, sizeof r.s, "q%d[k * d%d]", i, i);
    return r;
}

/* The C variable that is used instead of the cell at place i, if there is one.
 * That is never the same cell as one of a row. */
static OwnName own_cell(const Sweep *s, int i) {
    const int pos = s->places[i].pos;
    for (int k = 0; k < ranges_owned(known_ranges) && is_number(s, pos) && !s->places[i].main; k++)
        if (ranges_owned_cell(known_ranges, k) == s->nodes[pos].n && ranges_owned_at(known_ranges, k, known_loop)) return ranges_cell_name(s->nodes[pos].n);
    return (OwnName){""};
}

static bool needs_window, is_long;
bool sweep_needs_window(void) { return needs_window; }
bool sweep_is_long(void) { return is_long; }

/* Everything up to the passes: whether there is anything to do, and how much. */
static void write_start(Sweep *s, const Until *until) {
    const char *least = s->ordered ? "SWEEP_FEW" : "SWEEP_LEAST";
    line(s, 1, "Near *const cell0 = R.tape.cell0;");
    bool main = false, sums = false;
    for (int i = 0; i < s->nplaces; i++) main |= s->places[i].main;
    for (uint32_t i = known_loop; i < s->op->arg; i++) sums |= on_main(i, s->p) && !ranges_no_sum(known_ranges, i);
    if (main) line(s, 1, "NearMain *const main0 = u_main->cell0;");
    if (sums) line(s, 1, "ppmp_adds_end_all();");
    line(s, 1, "const uint64_t half = UINT64_C(1) << %d, wide = ~(2 * half - 2);", s->bits + 1);
    line(s, 1, "uint64_t any = 0;");
    if (s->lane < 64) line(s, 1, "const uint64_t slim = UINT64_C(1) << %d;", s->slim_bits + 1);
    line(s, 1, "if ((uint64_t)s[%d] + (UINT64_C(1) << 60) >> 61) return w_none(wait);", s->held);
    for (int i = 0; i <= s->held; i++) line(s, 1, "const int64_t s%d = s[%d]%s;", i, i, i == s->held ? " * 2" : "");
    new_part(s);
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->place >= 0) {
            const OwnName own = own_cell(s, state->place);
            Name pos = compute(s, 1, 'a', s->places[state->place].pos);
            line(s, 1, "const int64_t p%d = %s >> 1;", state->place, pos.s);
            if (s->places[state->place].tested) line(s, 1, "if (on_own(p%d)) return w_none(wait);", state->place);
            if (own.s[0]) line(s, 1, "const int64_t s%d = (int64_t)%s;", i, own.s);
            else if (s->places[state->place].main) line(s, 1, "if (!tape_in_window(u_main, p%d)) return w_none(wait);\n    const int64_t s%d = (int64_t)near_val(main0[p%d]);", state->place, i, state->place);
            else line(s, 1, "const int64_t s%d = (int64_t)tape_look(&R.tape, p%d);", i, state->place);
        }
        if (state->class == LAST || (state->class >= SUM && state->class <= HIGHEST))
            line(s, 1, "any |= (uint64_t)s%d & 1;", i);
        else
            line(s, 1, "any |= (uint64_t)s%d + half;", i);
    }
    line(s, 1, "if (any & wide) return w_none(wait);");
    for (int i = 0; i < s->nstates; i++) {
        if (!s->slim[i] || s->lane == 64 || s->states[i].class != SAME) continue;
        line(s, 1, "if ((uint64_t)s%d + slim >= 2 * slim) return %s(s, wait);", i, s->wide);
        line(s, 1, "const int%d_t z%d = (int%d_t)s%d;", s->lane, i, s->lane, i);
    }

    /* The number of passes. */
    Name of = compute(s, 1, 'a', until->of), by = compute(s, 1, 'a', until->by);
    if (s->test >= 0)
        line(s, 1, "int64_t n = SWEEP_MOST;");
    else if (until->test == NO_WRAP)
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
            line(s, 1, "n = w_least(n, w_within(s%d, %s, (int64_t)%s));", i, by.s, s->slim[i] && s->lane < 64 ? "slim" : "half");
        }
    line(s, 1, "if (n < %s) return w_none(wait);", least);

    /* The cells: all in the window, and none of them another one that the
     * passes also use, unless that is fine. */
    for (int i = 0; i < s->nplaces; i++) {
        const Place *place = &s->places[i];
        if (place->state >= 0 || place->step < 0) continue;
        of = compute(s, 1, 'a', place->pos);
        by = compute(s, 1, 'a', place->step);
        line(s, 1, "const int64_t p%d = %s >> 1, d%d = %s >> 1;", i, of.s, i, by.s);
        /* All of the n passes are ones that the loop does. */
        if (place->inside && !s->ordered && s->test < 0) {
            /* One that stands still is no place for a sweep. */
            if (!is_number(s, place->step) || is_the_number(s, place->step, 0)) line(s, 1, "if (d%d == 0) return w_none(wait);", i);
            line(s, 1, "SURE(w_inside%s(p%d, d%d, n) == n);", place->main ? "_main" : "", i, i);
            needs_window = true;
        } else {
            line(s, 1, "n = w_inside%s(p%d, d%d, n);", place->main ? "_main" : "", i, i);
        }
        if (place->tested) line(s, 1, "n = w_no_own(p%d, d%d, n);", i, i);
    }
    line(s, 1, "if (n < %s) return w_none(wait);", least);
    line(s, 1, "int64_t most = %d;", s->chunk);
    for (int i = 0; i < s->nplaces; i++)
        for (int j = 0; j < s->nplaces; j++) {
            const Place *a = &s->places[i], *b = &s->places[j];
            bool a_set = a->state >= 0 ? s->states[a->state].class != SAME : a->value >= 0;
            bool b_set = b->state >= 0 ? s->states[b->state].class != SAME : b->value >= 0;
            if (i == j || (!a_set && !b_set) || a->main != b->main) continue;
            if ((a->state < 0 && a->step < 0) || (b->state < 0 && b->step < 0)) continue; /* each pass looks */
            if (a->state >= 0 && b->state >= 0) {
                if (i < j) line(s, 1, "if (p%d == p%d) return w_none(wait);", i, j);
            } else if (a->state >= 0) {
                if (!own_cell(s, i).s[0]) line(s, 1, "n = w_before(p%d, p%d, d%d, n);", i, j, j);
            } else if (b->state < 0 && a_set && !s->ordered) {
                bool same = !b_set && b->last_get < a->first_set;
                line(s, 1, "most = w_apart(p%d, d%d, p%d, d%d, n, most, %s);", i, i, j, j, same ? "true" : "false");
            }
        }
    line(s, 1, "if (n < %s) return w_none(wait);", least);
    if (s->other) line(s, 1, "if (most < SWEEP_LEAST) return %s(s, wait);", s->other);
    else if (!s->ordered) line(s, 1, "if (most < SWEEP_LEAST) return w_none(wait);");
}

/* Is it known without a look that what the cells of place i hold is not too large? */
static bool is_proven(const Sweep *s, int i) {
    if (small_place(s, i)) return true;
    for (int a = 0; a < s->nnodes; a++)
        if (s->nodes[a].kind == LOAD && s->nodes[a].n == i) return s->proven[a] <= INT64_C(1) << s->bits;
    return false;
}

/* The bits for what a chunk adds up. */
static int sum_bits(const Sweep *s, int part) {
    if (s->lane == 64) return 64;
    int bits = s->lane;
    while (bits < 64 && s->range[part] * 2 * s->chunk >= (double)(UINT64_C(1) << (bits - 1))) bits *= 2;
    return bits;
}

/* A chunk: first the half that computes, then the one that stores. If nothing in
 * the first can make it stop, it stores right away: the passes of a chunk do not
 * need what others of them store, and the C compiler is told so. */
static void write_chunk(Sweep *s) {
    bool need[MAX_STATES] = {false};
    bool first = false, temp[MAX_PLACES];
    write_step_starts(s, 2);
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
        if (state->class == LAST) line(s, 2, "int%d_t u%d[%d];", s->lane, i, s->chunk);
        else if (state->class == SUM) line(s, 2, "int%d_t u%d = 0;", sum_bits(s, state->part), i);
        else if (s->lane == 64) line(s, 2, "int64_t u%d = c%d;", i, i);
        else line(s, 2, "int%d_t u%d = (int%d_t)(c%d > INT%d_MAX ? INT%d_MAX : c%d < INT%d_MIN ? INT%d_MIN : c%d);", s->lane, i, s->lane, i, s->lane, s->lane, i, s->lane, s->lane, i);
    }
    for (int i = 0; i < s->nplaces; i++) {
        if (s->places[i].state < 0 && (s->places[i].loaded || s->places[i].value >= 0))
            line(s, 2, "%s *const q%d = %s0 + p%d + at * d%d;", type_of(s, i), i, s->places[i].main ? "main" : "cell", i, i);
    }
    bool look = false, direct = true;
    for (int i = 0; i < s->nplaces; i++) look |= s->places[i].loaded && !is_proven(s, i);
    for (int i = 0; i < s->nstates; i++) look |= s->states[i].class == CARRIED;
    for (int i = 0; i < s->nplaces; i++) direct &= !temp[i] || is_the_number(s, s->places[i].step, 1);
    direct &= !look;
    for (int i = 0; i < s->nplaces && !direct; i++)
        if (temp[i]) line(s, 2, "%s t%d[%d];", type_of(s, i), i, s->chunk);

    if (first) {
        if (look) line(s, 2, "any = 0;");
        for (int i = 0; i < s->nplaces && direct; i++)
            if (temp[i] && !s->places[i].loaded && !small_place(s, i)) line(s, 2, "if (!w_small%s(q%d, d%d, m)) break;", s->places[i].main ? "_main" : "", i, i);
        if (direct) line(s, 0, "SWEEP_APART");
        line(s, 2, "for (int64_t k = 0; k < m; k++) {");
        new_part(s);
        write_steps(s, 3, need);
        for (int i = 0; i < s->nplaces; i++)
            if (s->places[i].loaded) {
                if (s->lane < 64) {
                    line(s, 3, "const int%d_t x%d = W_LANE(%d, %s);", s->lane, i, s->lane, cell_of(s, i).s);
                    continue;
                }
                line(s, 3, "const int64_t x%d = (int64_t)near_val(%s);", i, cell_of(s, i).s);
                if (!is_proven(s, i)) line(s, 3, "any |= (uint64_t)x%d + half;", i);
            }
        for (int i = 0; i < s->nstates; i++)
            if (s->states[i].class == CARRIED) line(s, 3, "any |= (uint64_t)u%d + half;", i);
        for (int i = 0; i < s->nplaces; i++)
            if (temp[i] && direct) compute(s, 3, 'b', s->places[i].value);
            else if (temp[i]) line(s, 3, "t%d[k] = W_NEAR%s(%s);", i, s->places[i].main ? "_MAIN" : "", compute(s, 3, 'b', s->places[i].value).s);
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
            if (state->class == SUM && sum_bits(s, state->part) < 64) line(s, 3, "u%d = W_LANE(%d, (WLane)u%d + %s);", i, sum_bits(s, state->part), i, part.s);
            else if (state->class == SUM) line(s, 3, "u%d = w_add(u%d, %s);", i, i, part.s);
            else if (state->class == LOWEST) line(s, 3, "u%d = u%d < %s ? u%d : %s;", i, i, part.s, i, part.s);
            else if (state->class == HIGHEST) line(s, 3, "u%d = u%d > %s ? u%d : %s;", i, i, part.s, i, part.s);
            else if (state->class == LAST) line(s, 3, "u%d[k] = %s;", i, part.s);
            else line(s, 3, "u%d = e%d;", i, i);
        }
        for (int i = 0; i < s->nplaces; i++)
            if (temp[i] && direct) line(s, 3, "q%d[k] = W_NEAR%s(%s);", i, s->places[i].main ? "_MAIN" : "", name_of(s, 'b', s->places[i].value).s);
        line(s, 2, "}");
        if (look) line(s, 2, "if (any & wide) break;");
    }
    for (int i = 0; i < s->nplaces; i++)
        if (s->places[i].value >= 0 && !s->places[i].loaded && !(temp[i] && direct))
            line(s, 2, "if (!w_small%s(q%d, d%d, m)) break;", s->places[i].main ? "_main" : "", i, i);

    for (int i = 0; i < s->nplaces; i++) {
        const Place *place = &s->places[i];
        if (place->value < 0 || (temp[i] && direct)) continue;
        if (temp[i] && is_the_number(s, place->step, 1)) {
            line(s, 2, "memcpy(q%d, t%d, (size_t)m * sizeof *t%d);", i, i, i);
            continue;
        }
        line(s, 2, "for (int64_t k = 0; k < m; k++) {");
        if (temp[i]) {
            line(s, 3, "%s = t%d[k];", cell_of(s, i).s, i);
        } else {
            memset(need, 0, sizeof need);
            find_steps(s, place->value, need);
            new_part(s);
            write_steps(s, 3, need);
            Name value = compute(s, 3, 'b', place->value);
            line(s, 3, "%s = W_NEAR%s(%s);", cell_of(s, i).s, place->main ? "_MAIN" : "", value.s);
        }
        line(s, 2, "}");
    }
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
        if (state->class == SUM) line(s, 2, "c%d += u%d;", i, i);
        else if (state->class == LOWEST || state->class == HIGHEST) line(s, 2, "c%d = u%d %c c%d ? u%d : c%d;", i, i, state->class == LOWEST ? '<' : '>', i, i, i);
        else line(s, 2, "c%d = u%d%s;", i, i, state->class == LAST ? "[m - 1]" : "");
    }
}

/* What the end needs is computed before the passes, where only what was at the
 * start of the first pass goes by its name. */
static void write_before(Sweep *s, Name *last, Name *by) {
    for (int i = 0; i < s->nstates; i++)
        if (s->states[i].class == LAST && s->states[i].part >= 0) {
            compute(s, 1, 'a', s->states[i].end);
            compute(s, 1, 'a', s->states[i].part);
        }
    for (int i = 0; i < s->nstates; i++) {
        if (s->states[i].class != STEPS && (s->states[i].class != LAST || s->states[i].part < 0)) continue;
        last[i] = name_of(s, 'a', s->states[i].class == LAST ? s->states[i].end : state_node(s, i));
        by[i] = name_of(s, 'a', s->states[i].part);
    }
}

/* Leaves the states as they are after `at` passes. */
static void write_end(Sweep *s, const Name *last, const Name *by) {
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class == SAME) continue;
        /* The cell may be outside the window, unlike those of the rows. */
        char set[64];
        const OwnName own = state->place >= 0 ? own_cell(s, state->place) : (OwnName){""};
        if (own.s[0]) snprintf(set, sizeof set, "%s = ((Val)", own.s);
        else if (state->place >= 0 && s->places[state->place].main) snprintf(set, sizeof set, "main0[p%d] = W_NEAR_MAIN(", state->place);
        else if (state->place >= 0) snprintf(set, sizeof set, "tape_put(&R.tape, p%d, (Val)", state->place);
        else snprintf(set, sizeof set, "s[%d] = (", i);
        const char *half = i == s->held ? " >> 1" : "";
        if (state->class == STEPS || (state->class == LAST && state->part >= 0))
            line(s, 1, "%sw_add(%s, (int64_t)((uint64_t)(at%s) * (uint64_t)%s))%s);", set, last[i].s,
                 state->class == LAST ? " - 1" : "", by[i].s, half);
        else
            line(s, 1, "%sc%d%s);", set, i, half);
    }
    line(s, 1, "SWEPT(%d, at);", s->ordered);
    line(s, 1, "return w_done(wait, at, %s);", s->ordered && s->test < 0 ? "SWEEP_FEW" : "SWEEP_LEAST");
    line(s, 0, "}\n");
}

static void write_function(Sweep *s, const char *name, const Until *until) {
    fprintf(s->out, "/* The loop at %u:%u, many passes at once. */\n", (unsigned)s->op->line, (unsigned)s->op->col);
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
    Name last[MAX_STATES], by[MAX_STATES];
    write_before(s, last, by);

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

    write_end(s, last, by);
}

/* Do two places always collide after a few passes, as in a running sum? */
static bool too_close(const Sweep *s) {
    for (int i = 0; i < s->nplaces; i++)
        for (int j = 0; j < s->nplaces; j++) {
            const Place *a = &s->places[i], *b = &s->places[j];
            if (i == j || a->value < 0 || b->state >= 0 || a->step != b->step || !is_number(s, a->step) || a->main != b->main) continue;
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

/* ------------------------------------------------------------------ */
/* Passes in order                                                     */
/* ------------------------------------------------------------------ */

/* Has all that a needs been loaded? */
static bool find_ready(Sweep *s, int a) {
    if (a < 0 || been(s, a)) return true;
    const Node *n = &s->nodes[a];
    if (n->kind == READ) return s->events[n->n].done;
    return find_ready(s, n->a) && find_ready(s, n->b) && find_ready(s, n->c);
}
static bool is_ready(Sweep *s, int a) {
    s->round++;
    return find_ready(s, a);
}

/* Can event i, which does not store, go now? */
static bool can_go(Sweep *s, int i) {
    const Event *e = &s->events[i];
    if (e->what == POSITIVE) return is_ready(s, e->value);
    for (int j = 0; j < i; j++)
        if (s->events[j].what == STORES && !s->events[j].done &&
            (s->events[j].place == e->place || !apart(s, s->events[j].place, e->place)))
            return false;
    return s->places[e->place].step >= 0 || is_ready(s, s->places[e->place].pos);
}

/* Finds the loads of what the pass before has stored, or loaded. Keeping that
 * in a variable is faster than going over the tape. */
static void find_kept(Sweep *s) {
    for (int i = 0; i < s->nevents; i++) {
        Event *e = &s->events[i];
        if (e->what != LOADS || s->places[e->place].step < 0 || !is_number(s, s->places[e->place].step)) continue;
        bool first = true;
        for (int j = 0; j < i; j++) {
            if (s->events[j].what == LOADS) first &= s->events[j].place != e->place;
            if (s->events[j].what == STORES) first &= s->events[j].place != e->place && apart(s, s->events[j].place, e->place);
        }
        if (!first) continue;
        int pos = s->places[e->place].pos;
        int64_t off = offset(s, &pos) + s->nodes[s->places[e->place].step].n;
        for (int j = 0; j < s->nplaces; j++) {
            const Place *place = &s->places[j];
            int other = place->pos;
            if (place->state >= 0 || place->step != s->places[e->place].step || place->value < 0 || s->known[j] < 0 ||
                place->main != s->places[e->place].main) continue;
            if (offset(s, &other) == off && other == pos && (s->live[s->known[j]] || is_number(s, s->known[j]))) e->kept = s->known[j];
        }
    }
}

/* The cell of place i, in a pass. */
static Name cell_at(const Sweep *s, int i) {
    if (s->places[i].step >= 0) return cell_of(s, i);
    Name r;
    snprintf(r.s, sizeof r.s, s->places[i].main ? "*W_CELL_MAIN(w%d)" : "*W_CELL(w%d)", i);
    return r;
}

/* Is event i the load of a position, or of one plus a number? Then it need not
 * look at the value, since what is not small is no position in the window. */
static bool is_position(const Sweep *s, int i) {
    for (int j = 0; j < s->nevents; j++) {
        const Event *e = &s->events[j];
        if (e->place < 0 || s->places[e->place].step >= 0 || (e->what == LOADS && !s->live[s->read[j]])) continue;
        int pos = s->places[e->place].pos;
        if (s->nodes[pos].kind == SELECT) continue;
        int64_t off = offset(s, &pos);
        if (pos >= 0 && s->nodes[pos].kind == READ && s->nodes[pos].n == i && off < 1 << 30 && off > -(1 << 30)) return s->bits > 32;
    }
    return false;
}

/* Leaves the pass if `cond` is so, with the tape as it was before the pass. */
static void write_break(Sweep *s, const char *cond, const int *stores, int nstores) {
    line(s, 3, "if (RARELY(%s)) {", cond);
    for (int i = nstores; i-- > 0;) line(s, 4, "*a%d = o%d;", stores[i], stores[i]);
    line(s, 4, "break;");
    line(s, 3, "}");
}

/* Makes sure that the place of event i is one that the pass can use. */
static void write_look(Sweep *s, int i, const int *stores, int nstores) {
    Place *place = &s->places[s->events[i].place];
    int at = s->events[i].place;
    if (place->step >= 0 || place->checked) return;
    place->checked = true;
    line(s, 3, "const int64_t w%d = %s;", at, compute(s, 3, 'b', place->pos).s);
    char cond[MAX_PLACES * 24 + 80];
    int len = snprintf(cond, sizeof cond, "w_outside(w%d, %scells)", at, place->main ? "main_" : "");
    if (place->tested) len += snprintf(cond + len, sizeof cond - (size_t)len, " || on_own(w%d >> 1)", at);
    for (int j = 0; j < s->nplaces; j++)
        if (s->places[j].state >= 0 && s->places[j].main == place->main && !own_cell(s, j).s[0] && (place->value >= 0 || s->states[s->places[j].state].class != SAME))
            len += snprintf(cond + len, sizeof cond - (size_t)len, " || w%d == p%d * 2", at, j);
    write_break(s, cond, stores, nstores);
}

static void write_pass(Sweep *s) {
    int stores[MAX_EVENTS], nstores = 0;
    bool looked = true, tested = s->test < 0;
    char cond[120];
#define TEST()                                                                              \
    do {                                                                                    \
        bool now = !tested && is_ready(s, s->test);                                         \
        if (looked && !now) snprintf(cond, sizeof cond, "any & wide");                      \
        else if (now) snprintf(cond, sizeof cond, "(any & wide) || !%s", compute(s, 3, 'b', s->test).s); \
        if (looked || now) write_break(s, cond, stores, nstores);                           \
        looked = false;                                                                     \
        tested |= now;                                                                      \
    } while (0)

    line(s, 3, "uint64_t any = 0;");
    for (int i = 0; i < s->nstates; i++)
        if (s->states[i].class == CARRIED) {
            line(s, 3, "const int64_t u%d = c%d;", i, i);
            line(s, 3, "any |= (uint64_t)u%d + half;", i);
        }
    for (int left = s->nevents; left > 0;) {
        int next = -1;
        for (int i = 0; i < s->nevents && next < 0; i++)
            if (!s->events[i].done && s->events[i].what != STORES && can_go(s, i)) next = i;
        for (int i = 0; i < s->nevents && next < 0; i++)
            if (!s->events[i].done && s->events[i].what == STORES) next = i;
        Event *e = &s->events[next];
        e->done = true;
        left--;
        if (e->what == POSITIVE) {
            if (is_number(s, e->value) && s->nodes[e->value].n > 0) continue;
            line(s, 3, "any |= %s <= 0;", compute(s, 3, 'b', e->value).s);
            looked = true;
        } else if (e->what == LOADS) {
            const bool live = s->live[s->read[next]];
            if (live || s->places[e->place].tested) write_look(s, next, stores, nstores);
            if (!live) continue;
            if (e->kept >= 0) line(s, 3, "const int64_t x%d = f%d;", next, next);
            else line(s, 3, "const int64_t x%d = (int64_t)near_val(%s);", next, cell_at(s, e->place).s);
            s->places[e->place].small = true;
            if (is_position(s, next) || small_place(s, e->place)) continue;
            line(s, 3, "any |= (uint64_t)x%d + half;", next);
            looked = true;
        } else {
            Name value = compute(s, 3, 'b', e->value);
            write_look(s, next, stores, nstores);
            const char *type = type_of(s, e->place);
            if (e->when < 0) line(s, 3, "%s *const a%d = &%s;", type, next, cell_at(s, e->place).s);
            else line(s, 3, "%s *const a%d = %s != 0 ? &%s : skip;", type, next, compute(s, 3, 'b', e->when).s, cell_at(s, e->place).s);
            line(s, 3, "const %s o%d = *a%d;", type, next, next);
            if (s->places[e->place].step < 0 && !s->places[e->place].small) {
                line(s, 3, "any |= o%d & 1;", next); /* a large one has to be freed */
                looked = true;
            }
            TEST();
            line(s, 3, "*a%d = W_NEAR%s(%s);", next, s->places[e->place].main ? "_MAIN" : "", value.s);
            stores[nstores++] = next;
        }
    }
    TEST();
#undef TEST

    /* All of these come before the first change. */
    for (int i = 0; i < s->nevents; i++)
        if (s->events[i].what == LOADS && s->events[i].kept >= 0) compute(s, 3, 'b', s->events[i].kept);
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class >= SUM && !(state->class == LAST && state->part >= 0))
            compute(s, 3, 'b', state->class == SUM ? state->part : state->end);
    }
    for (int i = 0; i < s->nevents; i++)
        if (s->events[i].what == LOADS && s->events[i].kept >= 0)
            line(s, 3, "f%d = %s;", i, name_of(s, 'b', s->events[i].kept).s);
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class < SUM || (state->class == LAST && state->part >= 0)) continue;
        if (state->class == SUM) line(s, 3, "c%d = w_add(c%d, %s);", i, i, name_of(s, 'b', state->part).s);
        else line(s, 3, "c%d = %s;", i, name_of(s, 'b', state->end).s);
    }
}

static void write_ordered(Sweep *s, const char *name, const Until *until) {
    fprintf(s->out, "/* The loop at %u:%u, in order. */\n", (unsigned)s->op->line, (unsigned)s->op->col);
    line(s, 0, "SWEEP %s(int64_t *s, int64_t *wait) {", name);
    find_kept(s);
    write_start(s, until);
    line(s, 1, "const uint64_t cells = R.tape.nnear;");
    for (int i = 0; i < s->nplaces; i++)
        if (s->places[i].main) {
            line(s, 1, "const uint64_t main_cells = u_main->nnear;");
            break;
        }
    for (int i = 0; i < s->nevents; i++)
        if (s->events[i].when >= 0) {
            line(s, 1, "uint64_t skipped = 0;\n    void *const skip = w_hide(&skipped);"); /* a cell of any kind */
            break;
        }
    for (int i = 0; i < s->nstates; i++) {
        const State *state = &s->states[i];
        if (state->class >= SUM && !(state->class == LAST && state->part >= 0)) line(s, 1, "int64_t c%d = s%d;", i, i);
    }
    for (int i = 0; i < s->nevents; i++)
        if (s->events[i].what == LOADS && s->events[i].kept >= 0)
            line(s, 1, "int64_t f%d = (int64_t)near_val(%s0[p%d]);", i, s->places[s->events[i].place].main ? "main" : "cell", s->events[i].place);
    Name last[MAX_STATES], by[MAX_STATES];
    write_before(s, last, by);

    line(s, 1, "int64_t at = 0;");
    line(s, 1, "while (at < n) {");
    line(s, 2, "const int64_t m = w_least(n - at, SWEEP_CHUNK);");
    for (int i = 0; i < s->nstates; i++)
        if (s->states[i].class == SUM)
            line(s, 2, "if ((uint64_t)c%d + (UINT64_C(1) << %d) >> %d) break;", i, SUM_BITS, SUM_BITS + 1);
    for (int i = 0; i < s->nplaces; i++) {
        const Place *place = &s->places[i];
        if (place->state >= 0 || place->step < 0) continue;
        line(s, 2, "%s *const q%d = %s0 + p%d + at * d%d;", type_of(s, i), i, place->main ? "main" : "cell", i, i);
        if (place->value >= 0) line(s, 2, "if (!w_small%s(q%d, d%d, m)) break;", place->main ? "_main" : "", i, i);
    }
    line(s, 2, "int64_t k = 0;");
    line(s, 2, "for (; k < m; k++) {");
    new_part(s);
    bool need[MAX_STATES];
    for (int i = 0; i < s->nstates; i++) need[i] = s->states[i].class == STEPS && s->live[state_node(s, i)];
    write_steps(s, 3, need);
    write_pass(s);
    line(s, 2, "}");
    line(s, 2, "at += k;");
    line(s, 2, "if (k < m) break;");
    line(s, 1, "}");
    line(s, 1, "if (!at) return w_none(wait);");
    write_end(s, last, by);
}

/* May it depend on numbers that are only known later whether passes can go
 * together? */
static bool may_overlap(const Sweep *s) {
    for (int i = 0; i < s->nplaces; i++)
        for (int j = 0; j < s->nplaces; j++) {
            const Place *a = &s->places[i], *b = &s->places[j];
            if (i == j || a->value < 0 || a->state >= 0 || b->state >= 0 || a->main != b->main) continue;
            int x = a->pos, y = b->pos;
            offset(s, &x);
            offset(s, &y);
            if (a->step != b->step || x != y) return true;
        }
    return false;
}

static Sweep all; /* it is large, and only used below */

/* Looks at the loop at operation `at`, for a sweep in order or one that computes
 * first and then stores. */
static Sweep *examine(FILE *out, const Program *p, uint32_t at, int held, bool ordered, bool slim, Until *until) {
    Sweep *s = &all;
    memset(s, 0, sizeof *s);
    s->p = p;
    s->op = &p->ops[at];
    s->held = held;
    s->out = out;
    s->ordered = ordered;
    s->never_slim = !slim;
    do {
        s->again = false;
        int goes_on = look(s, at);
        if (goes_on < 0 || !sort_out(s, goes_on, until)) return NULL;
    } while (s->again);
    if (s->failed || s->nnodes > MAX_NODES - MAX_STATES - 10 || (!ordered && too_close(s)) || !find_bits(s, until)) return NULL;
    if (ordered && wastes(s)) return NULL;
    find_lane(s);
    return s;
}

/* Are there no tests in the ordinary loop, since src/ranges.c has shown that it
 * needs none? Then a sweep in order has more of them. It is still better if some
 * passes store and others do not, since it does that without a jump. */
static bool is_plain(const Program *p, uint32_t from, uint32_t to, int depth, int nested) {
    const Ranges *r = known_ranges;
    for (uint32_t i = from; r && i < to; i++)
        switch ((OpKind)p->ops[i].kind) {
        case OP_BLOCK: nested++; break;
        case OP_RETURN: nested--; break;
        case OP_GET: case OP_SET: case OP_MAIN_GET: case OP_MAIN_SET:
            if (nested && (p->ops[i].kind == OP_SET || p->ops[i].kind == OP_MAIN_SET)) return false;
            if (!ranges_in_window(r, i) || !ranges_fact(r, i, FACT_CELL)) return false;
            break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_NEG: case OP_UP: case OP_DOWN: case OP_MOVE:
            if (!ranges_fact(r, i, FACT_RESULT)) return false;
            break;
        case OP_DIV: case OP_MOD:
            if (!ranges_fact(r, i, FACT_ABOVE)) return false;
            break;
        case OP_CALL: {
            const uint32_t block = ranges_target(r, i);
            if (!block || depth == 4 || !is_plain(p, p->blocks[block - 1].open + 1, p->blocks[block - 1].close, depth + 1, nested)) return false;
            break;
        }
        default: break;
        }
    return r;
}

bool sweep_write(FILE *out, const Program *p, uint32_t at, int held, const char *name, bool *changes) {
    needs_window = is_long = false;
    if (held > SWEEP_HELD || p->ops[at].arg - at > MAX_OPS) return false;
    known_loop = at;
    Until until = {0};
    /* tests/sweep_fuzz.py sets this, to test the harder kind with all loops. */
    const char *only = getenv("PPMP_SWEEP");
    bool together = !(only && !strcmp(only, "in-order")) && examine(out, p, at, held, false, true, &until);
    bool overlap = together && may_overlap(&all);
    /* Passes that need the one before are better done in order. */
    bool carried = false;
    for (int i = 0; together && i < all.nstates; i++) carried |= all.states[i].class == CARRIED;

    char other[64] = "";
    if (!together || overlap || carried) {
        bool plain = !only && is_plain(p, at + 1, p->ops[at].arg, 0, 0);
        Sweep *s = plain ? NULL : examine(out, p, at, held, true, false, &until);
        if ((plain && carried) || (!s && !together)) return false;
        together &= !s || !carried;
        if (s) {
            snprintf(other, sizeof other, "%s%s", name, together ? "_in_order" : "");
            write_ordered(s, other, &until);
            if (s->failed) ppmp_fatal("a sweep got too large");
            for (int i = 0; i <= held; i++) changes[i] = s->states[i].class != SAME;
        }
    }
    if (together) {
        Sweep *s = examine(out, p, at, held, false, true, &until);
        char wide[64] = "";
        for (int i = 0; i < s->nstates && !*wide; i++)
            if (s->lane < 64 && s->slim[i] && s->states[i].class == SAME) snprintf(wide, sizeof wide, "%s_wide", name);
        if (*wide) {
            s = examine(out, p, at, held, false, false, &until);
            if (*other) s->other = other;
            write_function(s, wide, &until);
            s = examine(out, p, at, held, false, true, &until);
            s->wide = wide;
        }
        if (*other) s->other = other;
        write_function(s, name, &until);
        for (int i = 0; i < s->nplaces && known_ranges; i++)
            is_long |= ranges_cells_at(known_ranges, s->places[i].at) == ranges_cells(known_ranges, true) && ranges_span(known_ranges, s->places[i].at) >= 256;
        for (int i = 0; i <= held; i++) changes[i] = s->states[i].class != SAME;
    }
    return true;
}
