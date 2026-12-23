/* What `ppmp build` can prove about the numbers in a program, so that the C
 * from src/emit.c can leave out tests.
 *
 * The program is run on sets of states instead of single ones. A state knows
 * MP, some cells at fixed positions and the top values of the stack, and for
 * any two of these how much the first is above the second at most. One of them
 * is the number 0, so that says how large and how small each is as well. (This
 * is called a zone, or a difference bound matrix.) An if refines the state on
 * both ways, a loop is run until what goes back to its start is nothing new,
 * and each block is run on all that any call gives it.
 *
 * What does not fit in a state is kept once for the whole program: for each
 * operation that stores, where it does and what, and the values that are on the
 * stack below the known ones. These have to agree with themselves, so all is
 * run again until nothing changes.
 *
 * A loop that divides a number until nothing is left of it, as for the digits of
 * a number, makes few passes, and all else that it computes stays as small. So a
 * loop is first run pass by pass, for as long as something in it gets smaller or
 * larger by a factor, and mostly that comes to an end.
 *
 * Time bounds numbers too. A counter without an end that grows by one on each
 * pass would need decades to get to 2^62. So the end of a range is k + m * M,
 * where M is a number that starts at 2^50 and grows by 1 each time the program
 * goes back in a loop, calls, returns or stores. It is taken to stay below 2^51,
 * which is weeks of doing nothing else. */
#include "ranges.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Ends of ranges                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    int64_t k;
    int64_t m; /* never below 0 */
} End; /* something is at most k + m * M */

#define M_LEAST (INT64_C(1) << 50)
#define M_MOST (INT64_C(1) << 51)
#define M_TIMES 1024 /* the most for m */
#define LARGE (INT64_C(1) << 62) /* the first number that is not small */

static const End none = {INT64_MAX, 0};
static bool is_none(End a) { return a.k == INT64_MAX; }

/* The most that it can mean. */
static int64_t most(End a) { return is_none(a) ? INT64_MAX : a.k + a.m * M_MOST; }

static End end_of(__int128 k, __int128 m) {
    if (m > M_TIMES || k + m * M_MOST > LARGE) return none;
    return (End){k < -LARGE ? -LARGE : (int64_t)k, (int64_t)m};
}
static End number(int64_t k) { return end_of(k, 0); }

static End plus(End a, End b) {
    if (is_none(a) || is_none(b)) return none;
    return end_of((__int128)a.k + b.k, a.m + b.m);
}
static End times(End a, int64_t n) { /* n is not below 0 */
    if (is_none(a)) return none;
    return end_of((__int128)a.k * n, (__int128)a.m * n);
}

/* Both hold, so either will do. */
static End least(End a, End b) { return most(b) < most(a) ? b : a; }

/* Is a never above b? With `later`, M has grown by one in between. */
static bool covers(End b, End a, bool later) {
    if (is_none(b)) return true;
    if (is_none(a)) return false;
    __int128 more = (__int128)a.k - b.k - (later ? b.m : 0);
    return more <= (__int128)(b.m - a.m) * (b.m >= a.m ? M_LEAST : M_MOST);
}
/* One that is not below either. */
static End larger(End a, End b) {
    if (covers(a, b, false)) return a;
    if (covers(b, a, false)) return b;
    return end_of(a.k > b.k ? a.k : b.k, a.m > b.m ? a.m : b.m);
}

/* A value from -neg to hi. */
typedef struct {
    End hi, neg;
    bool any; /* there is such a value */
    int turns; /* how often it got wider */
    int round; /* and when it last did */
} Range;

static const Range anything = {{INT64_MAX, 0}, {INT64_MAX, 0}, true, 0, 0};
static Range from_to(int64_t lo, int64_t hi) { return (Range){number(hi), number(-lo), true, 0, 0}; }
static bool is_small(Range r) { return most(r.hi) < LARGE && most(r.neg) <= LARGE; }
static bool above(Range r, int64_t n) { return !is_none(r.neg) && most(r.neg) < -n; }
static bool is_one(Range r) { return !is_none(r.hi) && !r.hi.m && !r.neg.m && r.hi.k == -r.neg.k; }
static End size(Range r) { return larger(r.hi, r.neg); } /* the most without its sign */

static Range both(Range a, Range b) {
    if (!a.any || !b.any) return a.any ? a : b;
    a.hi = larger(a.hi, b.hi);
    a.neg = larger(a.neg, b.neg);
    return a;
}

static Range range_mul(Range x, Range y) {
    bool natural = above(x, -1) && above(y, -1);
    Range r = anything;
    if (!is_none(x.hi) && !is_none(x.neg) && !is_none(y.hi) && !is_none(y.neg) &&
        !(x.hi.m | x.neg.m | y.hi.m | y.neg.m)) {
        __int128 lo = 0, hi = 0;
        for (int i = 0; i < 4; i++) {
            __int128 n = (__int128)(i & 1 ? x.hi.k : -x.neg.k) * (i & 2 ? y.hi.k : -y.neg.k);
            if (!i || n < lo) lo = n;
            if (!i || n > hi) hi = n;
        }
        r.hi = end_of(hi, 0);
        r.neg = end_of(-lo, 0);
        return r;
    }
    End a = size(x), b = size(y);
    if (!is_none(a) && !is_none(b) && !(a.m && b.m)) r.hi = r.neg = a.m ? times(a, b.k) : times(b, a.k);
    if (natural) r.neg = number(0);
    return r;
}

/* a / n rounded up, for an a that is not always below 0. */
static End end_div(End a, int64_t n, bool up) {
    if (is_none(a)) return a;
    if (a.k < 0) a.k = 0;
    if (!a.m) return number(a.k / n + (up && a.k % n));
    return end_of(a.k / n + 1, (a.m + n - 1) / n);
}
static Range range_div(Range x, Range y) {
    Range r = anything;
    if (!above(y, 0)) { /* no result is further from 0 than x */
        r.hi = r.neg = size(x);
        return r;
    }
    int64_t least_y = -y.neg.k;
    r.hi = most(x.hi) < 0 ? number(-1) : end_div(x.hi, least_y, false);
    if (!above(x, -1)) r.neg = end_div(x.neg, least_y, true);
    else r.neg = is_one(y) ? number(-(-x.neg.k / least_y)) : number(0);
    return r;
}
static Range range_mod(Range x, Range y) {
    Range r = anything;
    End one = number(-1);
    r.hi = above(y, 0) || most(y.hi) > 0 ? plus(y.hi, one) : number(0);
    r.neg = above(y, 0) || most(y.neg) <= 0 ? number(0) : plus(y.neg, one);
    if (above(x, -1) && above(y, 0)) r.hi = least(r.hi, x.hi);
    return r;
}
/* No more than either of them that is not negative. */
static Range range_and(Range x, Range y) {
    if (!above(x, -1) && !above(y, -1))
        return is_small(x) && is_small(y) ? from_to(-LARGE, LARGE - 1) : anything;
    Range r = {none, number(0), true, 0, 0};
    r.hi = !above(x, -1) ? y.hi : !above(y, -1) ? x.hi : least(x.hi, y.hi);
    return r;
}
/* For or and xor. */
static Range range_xor(Range x, Range y) {
    if (!above(x, -1) || !above(y, -1))
        return is_small(x) && is_small(y) ? from_to(-LARGE, LARGE - 1) : anything;
    End a = larger(x.hi, y.hi);
    Range r = {none, number(0), true, 0, 0};
    if (is_none(a)) return r;
    if (a.m) r.hi = plus(times(a, 2), number(1));
    else r.hi = number(a.k ? (int64_t)(~UINT64_C(0) >> __builtin_clzll((uint64_t)a.k)) : 0);
    return r;
}

/* The window can be made larger at the start, up to this many cells. */
#define WINDOW_WORTH ((int64_t)PPMP_WORTH)
/* It can be this large if the program stores in so many cells that they are not
 * far apart: at least one in SPREAD. */
#define WINDOW_MOST (INT64_C(1) << 25)
#define SPREAD 8
/* It is not if the program clears more cells than this at once, since that takes
 * longer for a large window. */
#define CLEAR_MOST (1 << 16)

/* ------------------------------------------------------------------ */
/* States                                                              */
/* ------------------------------------------------------------------ */

#define VARS 40
#define HELD_MOST 32 /* groups of cells that there are at the start */
#define MAX_CELLS 10
#define SLOTS 16 /* values of the stack that a state can have */
/* PEAK is the highest number that any cell has held so far, or 0. */
enum { ZERO, MP, CELLS, PEAK = CELLS + MAX_CELLS, OTHERS };

/* One side of a comparison: the variable `var` plus a number, or -1 if there is
 * no such variable any more, and its range at the time. */
typedef struct {
    int var;
    int64_t plus;
    End hi, neg;
} Side;

/* What it means that a variable is not 0. */
typedef struct {
    enum { NOTHING, LESS, SAME, BROKEN } kind; /* a < b, a == b, or a is no multiple of b */
    bool not;
    Side a, b;
} Flag;

typedef struct {
    bool dead; /* the program does not get here */
    int n;     /* known values on the stack */
    int turns, round; /* as in Range, for one that is kept */
    uint8_t slot[SLOTS + 1]; /* their variables, the top one last */
    uint64_t used; /* a bit for each variable in use */
    Flag flag[VARS];
    End d[VARS][VARS]; /* variable i minus variable j */
} State;

#define EACH(v, s) (int v = 0; v < VARS; v++) if ((s)->used >> v & 1)

typedef enum { WIDEN, COLLECT, VERIFY } Mode;

/* A store as one walk sees it: what it puts in a cell, how much that is above
 * PEAK at most, and how often that happens each time block `root` is called, or
 * INT64_MAX. Block 0 is the program. */
typedef struct {
    Range what;
    End grows;
    int64_t runs;
    uint32_t root, at; /* the operation */
} Put;
/* The same for a call of a block that is walked on its own. */
typedef struct {
    uint32_t from, to;
    int64_t runs;
} Jump;

/* What a round finds out. */
typedef struct {
    uint8_t *seen, *bad;
    int64_t *top; /* the highest position, or INT64_MAX */
    Range *uses;  /* the positions of the cells that it uses */
    Range *made;  /* what it leaves on top of the stack, for one that `makes` */
    Range *with;  /* and what is there before it, for one that takes two */
    uint32_t *target;
    bool large; /* there is a large number on the stack at some time */
    bool clears; /* it may set many cells to 0 at once */
    Put *puts;
    Jump *jumps;
    uint32_t nputs, njumps;
} Found;

struct Ranges {
    const Program *p;
    const BlockEffect *effect;

    /* Cells at fixed positions that states know. */
    int ncells;
    int64_t cell[MAX_CELLS];
    struct { int64_t pos; int64_t times; } wanted[64];
    int nwanted;

    /* What holds for the whole program. What a round collects for the next one
     * is in the second of each pair. */
    State **entry[2], **leave[2]; /* of the blocks */
    Range *where[2], *what[2];    /* of the operations that store */
    Range below[2];               /* values below the known ones */
    uint32_t *stores;             /* those operations */
    uint32_t nstores;
    /* What there is at the start, if the program was run up to some place when
     * it was built. The cells are in `where` and `what` after the stores. */
    const Start *start;
    uint32_t nheld;
    Mode mode;
    int round;
    bool changed, failed;

    /* The walk. */
    bool final; /* this pass counts, no loop around it will be run again */
    int64_t runs; /* how often it gets here at most, as far as loops have an end */
    int64_t limited; /* the same, or INT64_MAX if one of them has none */
    uint32_t from, to; /* the block it is in */
    uint32_t root;     /* and the one that this walk began with */
    int nest;
    bool *active;
    uint64_t ghosts; /* variables with what others were when a loop began */
    int64_t work, limit;
    int64_t spare; /* what may be spent on loops pass by pass */

    int64_t *ends; /* numbers the program compares with, sorted */
    int nends;

    /* The results. */
    Found f;
    int64_t *times; /* `runs` for each operation that stores */
    uint32_t window;
    int cell_bits;
    int64_t cell_low, cell_high;
    int64_t own[OWN_MOST];
    int nown;
    uint8_t *owner; /* for each operation, the number of its cell in own + 1 */
};

static void *get(size_t n, size_t size_of) {
    void *p = calloc(n ? n : 1, size_of);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

static void copy_state(State *to, const State *from) {
    memcpy(to, from, offsetof(State, flag));
    int last = 64 - __builtin_clzll(from->used | 1);
    memcpy(to->flag, from->flag, (size_t)last * sizeof from->flag[0]);
    for EACH(i, from) memcpy(to->d[i], from->d[i], (size_t)last * sizeof from->d[0][0]);
}
static State *new_state(const State *from) {
    State *s = malloc(sizeof *s);
    if (!s) ppmp_fatal("out of memory");
    if (from) copy_state(s, from);
    else memset(s, 0, offsetof(State, flag)), s->dead = true;
    return s;
}

static Range range_of(const State *s, int v) { return (Range){s->d[v][ZERO], s->d[ZERO][v], true, 0, 0}; }

/* Is variable v exactly u plus some number? */
static bool is_plus(const State *s, int v, int u, int64_t *n) {
    End a = s->d[v][u], b = s->d[u][v];
    *n = a.k;
    return !is_none(a) && !is_none(b) && !a.m && !b.m && a.k == -b.k;
}
static Side side_of(const State *s, int v, uint64_t without) {
    Side side = {-1, 0, s->d[v][ZERO], s->d[ZERO][v]};
    without |= UINT64_C(1) << v;
    for (int u = VARS; u-- > 0;)
        if ((s->used & ~without) >> u & 1 && is_plus(s, v, u, &side.plus)) {
            side.var = u;
            return side;
        }
    side.plus = 0;
    return side;
}

/* Variable v is about to be something else. */
static void forget(State *s, int v) {
    s->flag[v].kind = NOTHING;
    for EACH(w, s) {
        Flag *f = &s->flag[w];
        if (!f->kind) continue;
        for (int i = 0; i < 2; i++) {
            Side *side = i ? &f->b : &f->a;
            if (side->var != v) continue;
            Side other = side_of(s, v, 0);
            side->var = other.var;
            side->plus += other.plus;
            if (side->var < 0 || side->plus > LARGE || side->plus < -LARGE) side->var = -1, side->plus = 0;
        }
    }
}
static void drop(State *s, int v) {
    forget(s, v);
    s->used &= ~(UINT64_C(1) << v);
}

static void set_range(State *s, int v, Range r) {
    s->used |= UINT64_C(1) << v;
    s->flag[v].kind = NOTHING;
    for EACH(u, s) {
        s->d[v][u] = plus(r.hi, s->d[ZERO][u]);
        s->d[u][v] = plus(s->d[u][ZERO], r.neg);
    }
    s->d[v][ZERO] = r.hi;
    s->d[ZERO][v] = r.neg;
    s->d[v][v] = number(0);
}
/* v = u + n */
static void set_plus(State *s, int v, int u, int64_t n) {
    s->used |= UINT64_C(1) << v;
    End up = number(n), down = number(-n);
    for EACH(w, s) {
        if (w == v) continue;
        s->d[v][w] = plus(s->d[u][w], up);
        s->d[w][v] = plus(s->d[w][u], down);
    }
    s->d[v][v] = number(0);
    s->flag[v] = n ? (Flag){0} : s->flag[u];
}

/* It turns out that i - j is at most c. */
static void refine(State *s, int i, int j, End c) {
    if (s->dead || most(c) >= most(s->d[i][j])) return;
    if (i == j || (!is_none(s->d[j][i]) && most(c) + (__int128)most(s->d[j][i]) < 0)) {
        s->dead = true;
        return;
    }
    End to_i[VARS], from_j[VARS];
    for EACH(u, s) to_i[u] = plus(s->d[u][i], c), from_j[u] = s->d[j][u];
    for EACH(u, s) {
        if (is_none(to_i[u])) continue;
        for EACH(w, s) s->d[u][w] = least(s->d[u][w], plus(to_i[u], from_j[w]));
    }
    s->d[i][j] = least(s->d[i][j], c);
}
/* x is not y + n */
static void differs(State *s, int x, int y, __int128 n) {
    for (int turn = 0; turn < 2; turn++) {
        End e = s->d[x][y];
        if (!is_none(e) && !e.m && e.k == n) refine(s, x, y, number(e.k - 1));
        int z = x;
        x = y, y = z, n = -n;
    }
}
/* x is at most y + n */
static void at_most(State *s, const Side *x, const Side *y, int n) {
    if (x->var >= 0 && y->var >= 0) refine(s, x->var, y->var, end_of((__int128)n - x->plus + y->plus, 0));
    else if (x->var >= 0 && !is_none(y->hi)) refine(s, x->var, ZERO, end_of((__int128)y->hi.k + n - x->plus, y->hi.m));
    else if (y->var >= 0 && !is_none(x->neg)) refine(s, ZERO, y->var, end_of((__int128)x->neg.k + n + y->plus, x->neg.m));
}
/* Variable v is not 0, or it is. */
static void test(State *s, int v, bool yes) {
    Flag f = s->flag[v];
    if (yes) differs(s, v, ZERO, 0);
    else refine(s, v, ZERO, number(0)), refine(s, ZERO, v, number(0));
    if (!f.kind || s->dead) return;
    yes ^= f.not;
    if (f.kind == BROKEN) {
        if (f.a.var < 0) return;
        for (int i = 0; i < 2; i++) { /* the end above, and the one below */
            int to = i ? ZERO : f.a.var, from = i ? f.a.var : ZERO;
            End e = s->d[to][from];
            int64_t plus = i ? -f.a.plus : f.a.plus;
            if (is_none(e) || e.m || s->dead) continue;
            int64_t over = (e.k + plus) % f.b.plus;
            over += over < 0 ? f.b.plus : 0;
            if (!yes || !over) refine(s, to, from, number(e.k - (yes ? 1 : over)));
        }
    } else if (f.kind == LESS) {
        if (yes) at_most(s, &f.a, &f.b, -1);
        else at_most(s, &f.b, &f.a, 0);
    } else if (yes) {
        at_most(s, &f.a, &f.b, 0);
        at_most(s, &f.b, &f.a, 0);
    } else if (f.a.var >= 0 && f.b.var >= 0) {
        differs(s, f.a.var, f.b.var, (__int128)f.b.plus - f.a.plus);
    }
}

/* All that follows from what is known, after ends were taken from two states. */
static void close_state(State *s) {
    for EACH(k, s)
        for EACH(i, s) {
            End a = s->d[i][k];
            if (is_none(a) || i == k) continue;
            for EACH(j, s) s->d[i][j] = least(s->d[i][j], plus(a, s->d[k][j]));
        }
}

/* ------------------------------------------------------------------ */
/* What holds for the whole program                                    */
/* ------------------------------------------------------------------ */

#define PLAIN_TURNS 2 /* a range just grows at first, */
#define LAST_TURNS 5  /* then to numbers that the program compares with, */
#define END_TURNS 8   /* the last few of which are 1, 0 and -1 on the way down, */
#define TIME_TURNS 14 /* then to multiples of M, */
#define SMALL_TURNS 15 /* then to all small numbers, and then to all. */

/* An end that grew from a to b and may go on growing. */
static End widen_end(const Ranges *r, End a, End b, int turn, bool against_zero) {
    if (covers(a, b, true)) return a;
    if (is_none(b)) return none;
    if (turn < PLAIN_TURNS) return larger(a, b);
    if (!against_zero) return turn < END_TURNS && most(b) <= 0 ? number(0) : none;
    if (turn < END_TURNS && !b.m) {
        /* A loop that counts down to 0 has to stop at 1 exactly, however many
         * numbers there are on the way. */
        if (turn >= LAST_TURNS && b.k < -1) return number(-1);
        for (int i = 0; i < r->nends; i++)
            if (r->ends[i] >= b.k) return number(r->ends[i]);
    }
    if (turn < TIME_TURNS) {
        __int128 by = (__int128)b.k - a.k;
        int64_t m = b.m > a.m ? b.m : a.m;
        if (!m) m = 1;
        while (m < by && m <= M_TIMES) m *= 2;
        return end_of(b.k > M_LEAST ? b.k : 0, m);
    }
    return turn < SMALL_TURNS ? number(LARGE - 1) : none;
}

/* The variables of two states that stand for the same. */
static int pairs(const State *a, const State *b, int (*pair)[2]) {
    int n = 0;
    uint64_t slots_a = 0;
    for (int i = 0; i < a->n; i++) slots_a |= UINT64_C(1) << a->slot[i];
    for (int v = 0; v < VARS; v++)
        if ((a->used & ~slots_a) >> v & 1) pair[n][0] = pair[n][1] = v, n++;
    for (int i = 1; i <= a->n && i <= b->n; i++)
        pair[n][0] = a->slot[a->n - i], pair[n][1] = b->slot[b->n - i], n++;
    return n;
}

/* i - j, or what the ranges of the two say about it. */
static End apart(const State *s, int i, int j) { return least(s->d[i][j], plus(s->d[i][ZERO], s->d[ZERO][j])); }

/* Is all of b in a? */
static bool state_covers(const State *a, const State *b, bool later) {
    if (b->dead) return true;
    if (a->dead || a->n != b->n) return false;
    int pair[VARS][2], n = pairs(a, b, pair);
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++)
            if (!covers(a->d[pair[i][0]][pair[j][0]], apart(b, pair[i][1], pair[j][1]), later)) return false;
    return true;
}

static void spill(Ranges *r, State *s, int v);

/* The lowest values of a state go to the ones that are not known apart. */
static void keep_top(Ranges *r, State *s, int n) {
    int less = s->n - n;
    if (less <= 0) return;
    for (int i = 0; i < less; i++) spill(r, s, s->slot[i]);
    memmove(s->slot, s->slot + less, (size_t)n);
    s->n = n;
}

/* Puts b in a too. b may lose its lowest values. */
static void join(Ranges *r, State *a, State *b, bool widen, int turn) {
    if (b->dead) return;
    if (a->dead) {
        copy_state(a, b);
        return;
    }
    keep_top(r, a, b->n);
    keep_top(r, b, a->n);
    int pair[VARS][2], n = pairs(a, b, pair);
    int to_a[VARS];
    memset(to_a, -1, sizeof to_a);
    for (int i = 0; i < n; i++) to_a[pair[i][1]] = pair[i][0];
    for (int i = 0; i < n; i++) {
        int v = pair[i][0], w = pair[i][1];
        for (int j = 0; j < n; j++) {
            End *e = &a->d[v][pair[j][0]], other = apart(b, w, pair[j][1]);
            *e = widen ? widen_end(r, *e, other, turn, i == 0 || j == 0) : larger(*e, other);
        }
        Flag *f = &a->flag[v];
        const Flag *g = &b->flag[w];
        if (!f->kind) continue;
        bool same = f->kind == g->kind && f->not == g->not && f->a.var >= 0 && f->b.var >= 0 && g->a.var >= 0 &&
                    g->b.var >= 0 && to_a[g->a.var] == f->a.var && to_a[g->b.var] == f->b.var &&
                    f->a.plus == g->a.plus && f->b.plus == g->b.plus;
        if (!same) f->kind = NOTHING;
        f->a.hi = f->a.neg = f->b.hi = f->b.neg = none;
    }
    if (widen && turn <= SMALL_TURNS) close_state(a); /* later on this could go on for ever */
}

/* Adds to a range that is kept for the whole program. */
static void keep_range(Ranges *r, Range *pair[2], uint32_t i, Range new) {
    if (!r->final) return;
    Range *old = &pair[r->mode == COLLECT][i];
    if (r->mode == COLLECT) {
        *old = both(*old, new);
        return;
    }
    if (old->any && covers(old->hi, new.hi, true) && covers(old->neg, new.neg, true)) return;
    r->changed = true;
    if (r->mode == VERIFY) return;
    if (!old->any) {
        *old = new;
        return;
    }
    if (old->round != r->round) old->turns++, old->round = r->round;
    old->hi = widen_end(r, old->hi, new.hi, old->turns, true);
    old->neg = widen_end(r, old->neg, new.neg, old->turns, true);
}

/* The same for a state, which may get changed. */
static void keep_state(Ranges *r, State **pair[2], uint32_t n, State *new) {
    if (!r->final || new->dead) return;
    State **old = &pair[r->mode == COLLECT][n];
    if (*old) keep_top(r, new, (*old)->n);
    if (r->mode != COLLECT && *old && state_covers(*old, new, true)) return;
    if (r->mode != COLLECT) r->changed = true;
    if (r->mode == VERIFY) return;
    if (!*old) {
        *old = new_state(new);
        (*old)->turns = 0;
        (*old)->round = r->round;
        return;
    }
    if ((*old)->round != r->round) (*old)->turns++, (*old)->round = r->round;
    join(r, *old, new, r->mode == WIDEN, (*old)->turns);
}

static void spill(Ranges *r, State *s, int v) {
    Range *below[2] = {&r->below[0], &r->below[1]};
    keep_range(r, below, 0, range_of(s, v));
    drop(s, v);
}

/* ------------------------------------------------------------------ */
/* The stack                                                           */
/* ------------------------------------------------------------------ */

static int new_var(Ranges *r, State *s) {
    if (s->n == SLOTS) keep_top(r, s, SLOTS - 1);
    for (;;) {
        uint64_t free_vars = ~s->used & ((UINT64_C(1) << VARS) - 1) & ~((UINT64_C(1) << OTHERS) - 1);
        if (free_vars) return __builtin_ctzll(free_vars);
        keep_top(r, s, s->n - 1);
    }
}
static void push(Ranges *r, State *s, int v) {
    s->slot[s->n++] = (uint8_t)v;
    if (r->final && !is_small(range_of(s, v))) r->f.large = true;
}
static void push_range(Ranges *r, State *s, Range range) {
    int v = new_var(r, s);
    set_range(s, v, range);
    push(r, s, v);
}
/* Makes sure that n values are known. */
static void want(Ranges *r, State *s, int n) {
    while (s->n < n && !s->dead) {
        if (!r->below[0].any) {
            s->dead = true; /* there are none, which is an error */
            return;
        }
        int v = new_var(r, s);
        set_range(s, v, r->below[0]);
        memmove(s->slot + 1, s->slot, (size_t)s->n++);
        s->slot[0] = (uint8_t)v;
    }
}
/* Makes up values so that there are n. */
static void make_up(Ranges *r, State *s, int n) {
    s->dead = false;
    while (s->n < n) {
        int v = new_var(r, s);
        set_range(s, v, anything);
        memmove(s->slot + 1, s->slot, (size_t)s->n++);
        s->slot[0] = (uint8_t)v;
    }
}
static int top(const State *s, int i) { return s->slot[s->n - 1 - i]; }
static void pop(State *s) { drop(s, s->slot[--s->n]); }

/* ------------------------------------------------------------------ */
/* Results                                                             */
/* ------------------------------------------------------------------ */

static void note(Ranges *r, uint32_t at, Fact fact, bool yes) {
    if (!r->final) return;
    r->f.seen[at] |= (uint8_t)fact;
    if (!yes) r->f.bad[at] |= (uint8_t)fact;
}

/* ------------------------------------------------------------------ */
/* Cells                                                               */
/* ------------------------------------------------------------------ */

/* The variable for the cell at MP, or -1 */
static int cell_here(const Ranges *r, const State *s) {
    Range mp = range_of(s, MP);
    if (!is_one(mp)) return -1;
    for (int i = 0; i < r->ncells; i++)
        if (r->cell[i] == mp.hi.k) return CELLS + i;
    return -1;
}

/* Can they be at the same place? */
static bool touch(Range a, Range b) {
    __int128 low = -(__int128)most(a.neg), low_b = -(__int128)most(b.neg);
    return (is_none(a.neg) || is_none(b.hi) || low <= most(b.hi)) && (is_none(b.neg) || is_none(a.hi) || low_b <= most(a.hi));
}

static Range load(const Ranges *r, const State *s) {
    int c = cell_here(r, s);
    if (c >= 0) return range_of(s, c);
    Range mp = range_of(s, MP), all = from_to(0, 0);
    for (uint32_t i = 0; i < r->nstores + r->nheld; i++)
        if (r->where[0][i].any && touch(r->where[0][i], mp)) all = both(all, r->what[0][i]);
    return all;
}

/* The operation uses the cell at MP. */
static void note_cell(Ranges *r, const State *s, uint32_t at) {
    if (!r->final) return;
    note(r, at, FACT_CELL, is_small(load(r, s)));
    Range mp = range_of(s, MP);
    r->f.uses[at] = both(r->f.uses[at], mp);
    bool near = !is_none(mp.hi) && !mp.hi.m && !is_none(mp.neg) && !mp.neg.m && mp.neg.k <= PPMP_BELOW;
    int64_t high = near ? mp.hi.k : INT64_MAX;
    if (high > r->f.top[at]) r->f.top[at] = high;
    if (!is_one(mp) || cell_here(r, s) >= 0) return;
    int i = 0;
    while (i < r->nwanted && r->wanted[i].pos != mp.hi.k) i++;
    if (i == 64) return;
    if (i == r->nwanted) r->wanted[r->nwanted++].pos = mp.hi.k, r->wanted[i].times = 0;
    r->wanted[i].times++;
}

/* Room for one more after n of them. */
static void *more(void *p, uint32_t n, size_t size_of) {
    if (n & (n - 1)) return p; /* there is, up to the next power of two */
    p = realloc(p, (n ? (size_t)n * 2 : 1) * size_of);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

/* Stores variable v at MP, or something in `range` if v is -1. */
static void store(Ranges *r, State *s, uint32_t at, int v, Range range) {
    if (v >= 0) range = range_of(s, v);
    Range mp = range_of(s, MP);
    uint32_t i = 0;
    while (r->stores[i] != at) i++;
    keep_range(r, r->what, i, range);
    keep_range(r, r->where, i, mp);
    if (r->final) {
        if (r->runs > r->times[i]) r->times[i] = r->runs;
        Found *f = &r->f;
        f->puts = more(f->puts, f->nputs, sizeof *f->puts);
        f->puts[f->nputs++] = (Put){range, v < 0 ? none : s->d[v][PEAK], r->limited, r->root, at};
    }
    int c = cell_here(r, s);
    if (c >= 0) {
        if (v == c) return;
        forget(s, c);
        if (v >= 0) set_plus(s, c, v, 0);
        else set_range(s, c, range);
        return;
    }
    for (c = CELLS; c < CELLS + r->ncells; c++) {
        int64_t pos = r->cell[c - CELLS];
        if (!touch(mp, from_to(pos, pos))) continue;
        forget(s, c);
        Range old = both(range_of(s, c), range);
        for EACH(u, s) {
            if (u == c) continue;
            End up = v < 0 ? plus(range.hi, s->d[ZERO][u]) : s->d[v][u];
            End down = v < 0 ? plus(s->d[u][ZERO], range.neg) : s->d[u][v];
            s->d[c][u] = larger(s->d[c][u], up);
            s->d[u][c] = larger(s->d[u][c], down);
        }
        s->d[c][ZERO] = old.hi;
        s->d[ZERO][c] = old.neg;
    }
}

/* ------------------------------------------------------------------ */
/* Calls                                                               */
/* ------------------------------------------------------------------ */

static void walk(Ranges *r, State *s, uint32_t from, uint32_t to);

static bool top_small(const State *s, int n) {
    for (int i = 0; i < n; i++)
        if (i >= s->n || !is_small(range_of(s, top(s, i)))) return false;
    return true;
}

/* A block has returned and left what is in e. */
static void came_back(Ranges *r, State *s, const State *e, bool moves, bool tape) {
    int map[VARS];
    memset(map, -1, sizeof map);
    for (int v = MP; v < CELLS + r->ncells; v++) {
        if (!(v == MP ? moves : tape)) continue;
        forget(s, v);
        set_range(s, v, range_of(e, v));
        map[v] = v;
    }
    map[PEAK] = PEAK;
    for (int i = 0; i < e->n; i++) {
        push_range(r, s, range_of(e, e->slot[i]));
        map[e->slot[i]] = top(s, 0);
    }
    for EACH(i, e)
        for EACH(j, e)
            if (map[i] >= 0 && map[j] >= 0) s->d[map[i]][map[j]] = least(s->d[map[i]][map[j]], e->d[i][j]);
}

static void call(Ranges *r, State *s, uint32_t at, uint32_t n) {
    const BlockEffect *e = &r->effect[n];
    const Block *b = &r->p->blocks[n - 1];
    if (e->known) want(r, s, e->takes);
    /* With too few values the block ends in an error. Before it gets there it may
     * still use cells. */
    const bool ends = s->dead;
    if (ends) make_up(r, s, e->takes);
    note(r, b->open, FACT_LEFT, e->known && top_small(s, e->takes));

    if (b->open >= r->from && b->open < r->to && !r->active[n] && r->nest < 8) {
        /* It stands right here. */
        uint32_t from = r->from, to = r->to;
        r->from = b->open + 1, r->to = b->close;
        r->active[n] = true;
        r->nest++;
        walk(r, s, r->from, r->to);
        r->nest--;
        r->active[n] = false;
        r->from = from, r->to = to;
    } else {
        if (r->final) {
            State *begin = new_state(s);
            begin->used &= ~r->ghosts;
            for EACH(v, begin) begin->flag[v].kind = NOTHING;
            if (e->known) {
                int less = begin->n - e->takes;
                for (int i = 0; i < less; i++) drop(begin, begin->slot[i]);
                memmove(begin->slot, begin->slot + less, (size_t)e->takes);
                begin->n = e->takes;
            }
            keep_state(r, r->entry, n, begin);
            free(begin);
            Found *f = &r->f;
            f->jumps = more(f->jumps, f->njumps, sizeof *f->jumps);
            f->jumps[f->njumps++] = (Jump){r->root, n, r->limited};
        }
        if (e->known) for (int i = 0; i < e->takes; i++) pop(s);
        else keep_top(r, s, 0);
        const State *left = r->leave[0][n];
        if (!left) {
            s->dead = true;
            return;
        }
        came_back(r, s, left, !e->known || e->moves, !e->known || e->tape);
    }
    if (!s->dead) note(r, at, FACT_LEFT, e->known && top_small(s, e->leaves));
    if (ends) s->dead = true;
}

/* Calls a block with a number in this range. */
static void call_any(Ranges *r, State *s, uint32_t at, Range which) {
    int64_t first = above(which, 0) ? -which.neg.k : 1, last = r->p->nblocks;
    if (!is_none(which.hi) && !which.hi.m && which.hi.k < last) last = which.hi.k;
    /* A number that is no block is an error, so that has to stay a call as usual. */
    uint32_t target = first == last && is_one(which) ? (uint32_t)first : UINT32_MAX;
    if (r->final && r->f.target[at] != target) r->f.target[at] = r->f.target[at] ? UINT32_MAX : target;
    if (first == last) {
        call(r, s, at, (uint32_t)first);
        return;
    }
    State *all = new_state(s), *one = new_state(NULL);
    all->dead = true;
    for (int64_t n = first; n <= last; n++) {
        copy_state(one, s);
        call(r, one, at, (uint32_t)n);
        join(r, all, one, false, 0);
    }
    copy_state(s, all);
    free(all);
    free(one);
}

static void branches(Ranges *r, State *s, uint32_t at) {
    bool two = r->p->ops[at].kind == OP_IF_ELSE;
    want(r, s, two ? 3 : 2);
    if (s->dead) return;
    note_cell(r, s, at);
    Range no = range_of(s, top(s, 0));
    if (two) pop(s);
    Range yes = range_of(s, top(s, 0));
    pop(s);
    State *a = new_state(s);
    test(a, top(a, 0), true);
    pop(a);
    if (!a->dead) call_any(r, a, at, yes);
    test(s, top(s, 0), false);
    pop(s);
    if (two && !s->dead) call_any(r, s, at, no);
    join(r, s, a, false, 0);
    free(a);
}

/* ------------------------------------------------------------------ */
/* Loops                                                               */
/* ------------------------------------------------------------------ */

/* One pass from s. It goes back to the start with what is then in s, or leaves
 * the loop with `out`. */
static void pass(Ranges *r, State *s, uint32_t at, State *out) {
    uint32_t end = r->p->ops[at].arg;
    note_cell(r, s, at);
    walk(r, s, at + 1, end);
    bool stack = r->p->ops[at].kind == OP_LOOP;
    if (stack && !s->dead) want(r, s, 1);
    if (s->dead) {
        out->dead = true;
        return;
    }
    note_cell(r, s, end);
    copy_state(out, s);
    if (stack) {
        test(s, top(s, 0), true);
        test(out, top(out, 0), false);
        pop(s);
        pop(out);
        return;
    }
    int c = cell_here(r, s);
    if (c >= 0) test(s, c, true), test(out, c, false);
}

/* The loop makes a limited number of passes if something in it goes up or down
 * all the time and has an end. Then all else can only change so often as well.
 * Makes `head`, the state at the start of any pass, smaller by that. Returns the
 * number of passes, or 0 if it is not known. */
static int64_t count_passes(Ranges *r, const State *in, State *head, uint32_t at, State *s, State *out) {
    int var[VARS], ghost[VARS], n = 0;
    uint64_t ghosts = r->ghosts;
    copy_state(s, head);
    for (int i = 0; i < head->n + 1 + r->ncells && n < 12; i++) {
        /* i counts the slots, then MP and the cells */
        int v = i < head->n ? head->slot[i] : MP + i - head->n;
        int was = i < head->n ? in->slot[in->n - head->n + i] : v;
        if (covers(in->d[was][ZERO], head->d[v][ZERO], false) && covers(in->d[ZERO][was], head->d[ZERO][v], false)) continue;
        uint64_t free_vars = ~s->used & ((UINT64_C(1) << VARS) - 1) & ~((UINT64_C(1) << OTHERS) - 1);
        if (__builtin_popcountll(free_vars) < 8) break;
        var[n] = i;
        ghost[n] = 63 - __builtin_clzll(free_vars);
        set_plus(s, ghost[n], v, 0);
        s->flag[ghost[n]].kind = NOTHING;
        r->ghosts |= UINT64_C(1) << ghost[n];
        n++;
    }
    if (!n) return 0;
    pass(r, s, at, out);
    r->ghosts = ghosts;
    if (s->dead) return 1;
    if (s->n != head->n) return 0;

    End up[VARS], down[VARS]; /* how much each changes in a pass, at most */
    int64_t passes = INT64_MAX;
    for (int i = 0; i < n; i++) {
        int v = var[i] < head->n ? s->slot[var[i]] : MP + var[i] - head->n;
        int h = var[i] < head->n ? head->slot[var[i]] : v;
        up[i] = s->d[v][ghost[i]];
        down[i] = s->d[ghost[i]][v];
        End hi = head->d[h][ZERO], neg = head->d[ZERO][h];
        int64_t step = most(up[i]) < 0 ? -most(up[i]) : most(down[i]) < 0 ? -most(down[i]) : 0;
        if (!step || is_none(hi) || is_none(neg) || hi.m || neg.m) continue;
        __int128 most_passes = ((__int128)hi.k + neg.k) / step;
        if (most_passes < passes) passes = (int64_t)most_passes;
    }
    if (passes == INT64_MAX) return 0;
    for (int i = 0; i < n; i++) {
        int v = var[i] < head->n ? head->slot[var[i]] : MP + var[i] - head->n;
        int was = var[i] < head->n ? in->slot[in->n - head->n + var[i]] : v;
        /* Against another of them, against 0 and against what was before the
         * loops around this one, which do not change. */
        for (int j = -1; j < VARS; j++) {
            int u = j < 0 ? ZERO : j, u_was = u;
            End u_up = number(0), u_down = number(0);
            if (j >= 0 && !(ghosts >> j & 1)) {
                int k = 0;
                while (k < n && (var[k] < head->n ? head->slot[var[k]] : MP + var[k] - head->n) != j) k++;
                if (k == n || k == i) continue;
                u_was = var[k] < head->n ? in->slot[in->n - head->n + var[k]] : j;
                u_up = up[k], u_down = down[k];
            }
            End more = plus(up[i], u_down), less = plus(down[i], u_up);
            if (most(more) < 0) more = number(0);
            if (most(less) < 0) less = number(0);
            head->d[v][u] = least(head->d[v][u], plus(in->d[was][u_was], times(more, passes)));
            head->d[u][v] = least(head->d[u][v], plus(in->d[u_was][was], times(less, passes)));
        }
    }
    close_state(head);
    return passes + 1;
}

static int64_t times_or_max(int64_t a, int64_t b) {
    int64_t n;
    return __builtin_mul_overflow(a, b, &n) ? INT64_MAX : n;
}

#define PASSES_MOST 64 /* enough to halve any small number until it is 0 */

/* The variable of slot i counted from the top, or then of MP and the cells. */
static int nth_var(const State *s, int i) { return i < s->n ? top(s, i) : MP + i - s->n; }

/* Has something gone half of the way to 0 since then, or twice as far from it? */
static bool by_a_factor(const Ranges *r, const State *was, const State *is) {
    if (was->n != is->n) return false;
    for (int i = 0; i < is->n + 1 + r->ncells; i++) {
        Range a = range_of(was, nth_var(was, i)), b = range_of(is, nth_var(is, i));
        if (a.hi.m || a.neg.m || b.hi.m || b.neg.m) continue;
        if (!is_none(a.hi) && !is_none(b.hi) && above(a, -1) && above(b, -1) && a.hi.k && b.hi.k <= a.hi.k / 2) return true;
        if (above(a, 0) && above(b, 0) && -b.neg.k / 2 >= -a.neg.k) return true;
    }
    return false;
}

/* Is there something that is not known to be far from the largest numbers? */
static bool may_be_large(const Ranges *r, const State *s) {
    for (int i = 0; i < s->n + 1 + r->ncells; i++) {
        Range a = range_of(s, nth_var(s, i));
        if (is_none(a.hi) || is_none(a.neg) || a.hi.m || a.neg.m) return true;
    }
    return false;
}

/* Runs the loop pass by pass from `in` until it cannot go on. Then `head` is all
 * that a pass can begin with and `out` all that the loop can leave, and it returns
 * the number of passes. If `few` is not set they have to be seen to end. Returns 0
 * if they do not end or if it takes too long. */
static int64_t each_pass(Ranges *r, const State *in, State *head, uint32_t at, State *out, bool few) {
    if (r->spare <= 0 || r->failed || in->dead) return 0;
    const int64_t work = r->work, limit = r->limit;
    State *was = new_state(in), *is = new_state(in), *left = new_state(NULL);
    int64_t passes = 0;
    int idle = 0;
    r->limit = work + r->spare;
    copy_state(head, in);
    copy_state(out, left);
    for (;;) {
        pass(r, is, at, left);
        passes++;
        if (r->failed || (!left->dead && !out->dead && left->n != out->n)) break;
        join(r, out, left, false, 0);
        if (is->dead) break;
        if (passes >= PASSES_MOST || (!few && !by_a_factor(r, was, is) && ++idle > 1)) break;
        keep_top(r, is, head->n);
        copy_state(was, is);
        join(r, head, is, false, 0);
        copy_state(is, was);
    }
    if (r->failed || !is->dead) passes = 0;
    r->failed = false;
    r->spare -= r->work - work;
    r->work = work, r->limit = limit;
    free(was);
    free(is);
    free(left);
    return passes;
}

static void loop(Ranges *r, State *s, uint32_t at) {
    bool final = r->final;
    State *in = new_state(s), *head = new_state(s), *next = new_state(NULL), *out = new_state(NULL);
    State *left = new_state(NULL);
    r->final = false;
    int64_t passes = each_pass(r, in, head, at, left, false);
    const bool all = passes;
    if (!all) copy_state(head, in), left->dead = true; /* it has only seen the first passes */
    for (int turn = 0; !all; turn++) {
        copy_state(s, head);
        pass(r, s, at, out);
        keep_top(r, s, head->n);
        if (state_covers(head, s, true)) break;
        if (turn > SMALL_TURNS + 5) { /* does not happen, but if so, nothing is known */
            for EACH(i, head) for EACH(j, head) if (i != j) head->d[i][j] = none;
        } else {
            join(r, head, s, true, turn);
        }
    }
    /* That went too far where the test at the end of a pass sets a limit. */
    for (int turn = 0; !all && turn < 3 && !s->dead; turn++) {
        copy_state(next, in);
        join(r, next, s, false, 0);
        if (next->n != head->n || state_covers(next, head, false)) break;
        copy_state(s, next);
        pass(r, s, at, out);
        keep_top(r, s, next->n);
        if (!state_covers(next, s, true)) break;
        copy_state(head, next);
    }
    if (!all) passes = s->dead ? 1 : count_passes(r, in, head, at, s, out);
    if (!all && passes > 1 && passes <= PASSES_MOST && may_be_large(r, head)) {
        const int64_t same = each_pass(r, in, next, at, left, true);
        if (same) copy_state(head, next), passes = same;
        else left->dead = true;
    }
    const int64_t runs = r->runs, limited = r->limited;

    r->final = final;
    r->runs = times_or_max(runs, passes ? passes : 1);
    r->limited = passes ? times_or_max(limited, passes) : INT64_MAX;
    copy_state(s, head);
    pass(r, s, at, out);
    r->runs = runs;
    r->limited = limited;
    if (final) { /* so that values below the known ones are kept */
        join(r, head, in, false, 0);
        join(r, head, s, false, 0);
    }
    /* What left it pass by pass is known better than what leaves it from any state. */
    copy_state(s, !left->dead && left->n == out->n ? left : out);
    free(in);
    free(head);
    free(next);
    free(left);
    free(out);
}

/* ------------------------------------------------------------------ */
/* All operations                                                      */
/* ------------------------------------------------------------------ */

/* The top n values are taken, and the result is variable v. */
static void replace(Ranges *r, State *s, int n, int v) {
    for (int i = 0; i < n; i++) pop(s);
    push(r, s, v);
}

static void add(Ranges *r, State *s, uint32_t at, bool minus) {
    int x = top(s, 1), y = top(s, 0), z = new_var(r, s);
    Range b = range_of(s, y), a = range_of(s, x);
    if (minus) b = (Range){b.neg, b.hi, true, 0, 0};
    End up[VARS], down[VARS]; /* from z to each, and back */
    for EACH(u, s) {
        up[u] = plus(s->d[x][u], b.hi);
        down[u] = plus(s->d[u][x], b.neg);
        if (minus) continue;
        up[u] = least(up[u], plus(s->d[y][u], a.hi));
        down[u] = least(down[u], plus(s->d[u][y], a.neg));
    }
    if (minus) {
        up[ZERO] = least(up[ZERO], s->d[x][y]);
        down[ZERO] = least(down[ZERO], s->d[y][x]);
    }
    s->used |= UINT64_C(1) << z;
    s->flag[z].kind = NOTHING;
    for EACH(u, s) {
        if (u == z) continue;
        s->d[z][u] = up[u];
        s->d[u][z] = down[u];
    }
    s->d[z][z] = number(0);
    note(r, at, FACT_RESULT, is_small(range_of(s, z)));
    replace(r, s, 2, z);
}

static void compare(Ranges *r, State *s, int kind) {
    int z = new_var(r, s); /* first, since that can let go of others */
    int x = top(s, 1), y = top(s, 0);
    if (kind == OP_GT) x = y, y = top(s, 1);
    uint64_t gone = UINT64_C(1) << x | UINT64_C(1) << y;
    Flag f = {kind == OP_EQ ? SAME : LESS, false, side_of(s, x, gone), side_of(s, y, gone)};
    int64_t up = most(s->d[x][y]), down = most(s->d[y][x]);
    int yes = -1;
    if (kind == OP_EQ) yes = up < 0 || down < 0 ? 0 : up == 0 && down == 0 ? 1 : -1;
    else yes = up < 0 ? 1 : down <= 0 ? 0 : -1;
    set_range(s, z, yes < 0 ? from_to(0, 1) : from_to(yes, yes));
    s->flag[z] = f;
    replace(r, s, 2, z);
}

/* Does it leave one number that follows from what it takes, or from a cell? */
static bool makes(uint8_t kind) {
    return (kind >= OP_ADD && kind <= OP_NEG) || (kind >= OP_AND && kind <= OP_XOR) || (kind >= OP_EQ && kind <= OP_NOT) ||
           kind == OP_GET || kind == OP_WHERE;
}

static void walk(Ranges *r, State *s, uint32_t from, uint32_t to) {
    const Program *p = r->p;
    for (uint32_t i = from; i < to && !s->dead; i++) {
        const Op *op = &p->ops[i];
        if (r->work++ > r->limit) {
            r->failed = s->dead = true;
            return;
        }
        want(r, s, op_pops(op) + (op->kind == OP_DUP) + 2 * (op->kind == OP_OVER));
        if (s->dead) return;
        Range x = {0}, y = {0};
        if (s->n > 0) y = range_of(s, top(s, 0));
        if (s->n > 1) x = range_of(s, top(s, 1));
        if (r->final && makes(op->kind) && op_info[op->kind].pops == 2) r->f.with[i] = both(r->f.with[i], y);
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = p->lits[op->arg];
            if (val_is_small(v)) push_range(r, s, from_to(val_small(v), val_small(v)));
            else push_range(r, s, (Range){none, val_is_neg(v) ? none : number(0), true, 0, 0});
            break;
        }
        case OP_BLOCK:
            push_range(r, s, from_to(op->arg, op->arg));
            i = p->blocks[op->arg - 1].close;
            break;

        case OP_ADD: add(r, s, i, false); break;
        case OP_SUB: add(r, s, i, true); break;
        case OP_MUL:
        case OP_DIV:
        case OP_AND:
        case OP_OR:
        case OP_XOR: {
            Range z = op->kind == OP_MUL ? range_mul(x, y) : op->kind == OP_DIV ? range_div(x, y)
                      : op->kind == OP_AND ? range_and(x, y) : range_xor(x, y);
            note(r, i, FACT_RESULT, is_small(z));
            if (op->kind == OP_DIV) note(r, i, FACT_ABOVE, above(y, 0)), note(r, i, FACT_NATURAL, above(x, -1));
            int v = new_var(r, s);
            set_range(s, v, z);
            replace(r, s, 2, v);
            break;
        }
        case OP_MOD: {
            note(r, i, FACT_ABOVE, above(y, 0));
            note(r, i, FACT_NATURAL, above(x, -1));
            int v = new_var(r, s);
            if (above(x, -1) && !is_none(x.hi) && above(y, 0) && most(x.hi) < -y.neg.k) set_plus(s, v, top(s, 1), 0);
            else {
                int was = top(s, 1);
                Flag f = {BROKEN, false, side_of(s, was, UINT64_C(1) << top(s, 0)), {ZERO, 0, number(0), number(0)}};
                set_range(s, v, range_mod(x, y));
                f.b.plus = is_one(y) ? y.hi.k : 0;
                if (f.b.plus > 0 && f.b.plus < M_LEAST) s->flag[v] = f;
            }
            replace(r, s, 2, v);
            break;
        }
        case OP_NEG: {
            Range z = {y.neg, y.hi, true, 0, 0};
            note(r, i, FACT_RESULT, is_small(z));
            int v = new_var(r, s);
            set_range(s, v, z);
            replace(r, s, 1, v);
            break;
        }
        case OP_EQ: case OP_LT: case OP_GT: compare(r, s, op->kind); break;
        case OP_NOT: {
            new_var(r, s); /* makes room, before f names variables */
            int was = top(s, 0);
            Flag f = s->flag[was];
            if (f.kind) f.not = !f.not;
            else f = (Flag){SAME, false, side_of(s, was, 0), {ZERO, 0, number(0), number(0)}};
            bool is_0 = most(y.hi) == 0 && most(y.neg) == 0, never = above(y, 0) || most(y.hi) < 0;
            pop(s);
            for (int j = 0; j < 2; j++) { /* that may have been one side */
                Side *side = j ? &f.b : &f.a;
                if (side->var == was) side->var = -1;
            }
            push_range(r, s, is_0 ? from_to(1, 1) : never ? from_to(0, 0) : from_to(0, 1));
            s->flag[top(s, 0)] = f;
            break;
        }
        case OP_RAND:
            pop(s);
            push_range(r, s, (Range){plus(y.hi, number(-1)), number(0), true, 0, 0});
            break;

        case OP_DUP:
        case OP_OVER: {
            int v = new_var(r, s);
            set_plus(s, v, top(s, op->kind == OP_OVER), 0);
            push(r, s, v);
            break;
        }
        case OP_DROP: pop(s); break;
        case OP_SWAP: {
            uint8_t *t = &s->slot[s->n - 2], v = t[0];
            t[0] = t[1], t[1] = v;
            break;
        }
        case OP_ROT: {
            uint8_t *t = &s->slot[s->n - 3], v = t[0];
            t[0] = t[1], t[1] = t[2], t[2] = v;
            break;
        }

        case OP_GET: {
            note_cell(r, s, i);
            int c = cell_here(r, s);
            Range z = load(r, s);
            int v = new_var(r, s);
            if (c >= 0) set_plus(s, v, c, 0);
            else set_range(s, v, z);
            refine(s, v, PEAK, number(0));
            push(r, s, v);
            break;
        }
        case OP_SET:
            note_cell(r, s, i);
            store(r, s, i, top(s, 0), y);
            pop(s);
            break;
        case OP_LINE_CELL:
        case OP_NUMBER_CELL:
            note_cell(r, s, i);
            store(r, s, i, -1, (Range){none, op->kind == OP_LINE_CELL ? number(0) : none, true, 0, 0});
            break;
        case OP_CLEAR: {
            /* Up from MP, or down if the number is below 0. */
            Range mp = range_of(s, MP), to_end = mp;
            if (most(y.hi) > 0) to_end.hi = plus(mp.hi, y.hi);
            if (most(y.neg) > 0) to_end.neg = plus(mp.neg, y.neg);
            r->f.clears |= r->final && most(size(y)) > CLEAR_MOST;
            if (r->final) r->f.uses[i] = both(r->f.uses[i], to_end);
            pop(s);
            for (int c = CELLS; c < CELLS + r->ncells; c++) {
                int64_t pos = r->cell[c - CELLS];
                if (!touch(to_end, from_to(pos, pos))) continue;
                forget(s, c);
                set_range(s, c, both(range_of(s, c), from_to(0, 0)));
            }
            break;
        }
        case OP_WHERE: {
            note(r, i, FACT_RESULT, is_small(range_of(s, MP)));
            int v = new_var(r, s);
            set_plus(s, v, MP, 0);
            push(r, s, v);
            break;
        }
        case OP_GOTO: {
            forget(s, MP);
            set_plus(s, MP, top(s, 0), 0);
            s->flag[MP].kind = NOTHING;
            pop(s);
            break;
        }
        case OP_UP: case OP_DOWN: case OP_MOVE: case OP_MOVE_CELL: {
            Range by = op->kind == OP_MOVE ? y : from_to(op->kind == OP_UP ? 1 : -1, op->kind == OP_UP ? 1 : -1);
            if (op->kind == OP_MOVE_CELL) {
                note_cell(r, s, i);
                by = load(r, s);
            }
            if (op->kind == OP_MOVE) pop(s);
            forget(s, MP);
            for EACH(u, s) {
                if (u == MP) continue;
                s->d[MP][u] = plus(s->d[MP][u], by.hi);
                s->d[u][MP] = plus(s->d[u][MP], by.neg);
            }
            note(r, i, FACT_RESULT, is_small(range_of(s, MP)));
            break;
        }

        case OP_CALL:
            pop(s);
            call_any(r, s, i, y);
            break;
        case OP_IF:
        case OP_IF_ELSE: branches(r, s, i); break;
        case OP_LOOP:
        case OP_MLOOP:
            loop(r, s, i);
            i = op->arg;
            break;

        case OP_LENGTH:
            pop(s);
            push_range(r, s, from_to(0, INT64_C(1) << 48));
            break;
        case OP_JOIN:
            pop(s);
            pop(s);
            push_range(r, s, (Range){none, number(0), true, 0, 0});
            break;
        case OP_TO_INT:
            pop(s);
            push_range(r, s, anything);
            push_range(r, s, from_to(0, 1));
            break;
        case OP_SPLIT:
        case OP_CUT: /* no part of a text is a larger number than all of it */
            pop(s);
            pop(s);
            for (int j = 0; j < 2; j++) push_range(r, s, (Range){most(x.hi) < 0 ? number(0) : x.hi, number(0), true, 0, 0});
            break;
        case OP_FIRST:
            pop(s);
            push_range(r, s, (Range){most(y.hi) < 0 ? number(0) : end_div(y.hi, 256, false), number(0), true, 0, 0});
            push_range(r, s, from_to(0, 255));
            break;
        case OP_PREPEND:
            pop(s);
            pop(s);
            push_range(r, s, (Range){most(x.hi) < 0 ? number(255) : plus(times(x.hi, 256), number(255)), number(0), true, 0, 0});
            break;

        /* What the map has is not followed. */
        case OP_MAP_GET: pop(s); push_range(r, s, anything); break;
        case OP_MAP_SET: pop(s); pop(s); break;
        case OP_MAP_ADD: pop(s); pop(s); push_range(r, s, anything); break;

        case OP_LINE: push_range(r, s, (Range){none, number(0), true, 0, 0}); break;
        case OP_NUMBER: push_range(r, s, anything); break;
        case OP_WRITE_CELL:
        case OP_PRINT_CELL: note_cell(r, s, i); break;
        case OP_FIXED: pop(s); pop(s); break;
        case OP_SYSTEM:
            for (unsigned k = 0; k < op_pops(op); k++) pop(s);
            for (unsigned k = 0; k < op_pushes(op); k++) push_range(r, s, anything);
            break;
        case OP_WRITE:
        case OP_PRINT: pop(s); break;
        case OP_RETURN: case OP_LOOP_END: case OP_MLOOP_END: case OP_KINDS: break;
        }
        if (r->final && makes(op->kind) && !s->dead) r->f.made[i] = both(r->f.made[i], range_of(s, top(s, 0)));
    }
}

/* ------------------------------------------------------------------ */
/* All of the program                                                  */
/* ------------------------------------------------------------------ */

/* ---- the start ---- */

static Range range_of_val(Val v) {
    if (val_is_small(v)) return from_to(val_small(v), val_small(v));
    return (Range){val_is_neg(v) ? number(-1) : none, val_is_neg(v) ? none : number(0), true, 0, 0};
}
/* The cells that it has then, in groups that lie close together. */
static uint32_t held_groups(const Start *start, int64_t gap, Range *where, Range *what, int64_t *times) {
    uint32_t n = 0;
    for (size_t i = 0; i < start->ncells; i++) {
        const Cell *c = &start->cells[i];
        if (!i || c->pos - start->cells[i - 1].pos > gap) {
            if (++n > HELD_MOST) return n;
            where[n - 1] = from_to(c->pos, c->pos);
            what[n - 1] = range_of_val(c->v);
            times[n - 1] = 0;
        }
        where[n - 1].hi = number(c->pos);
        what[n - 1] = both(what[n - 1], range_of_val(c->v));
        times[n - 1]++;
    }
    return n;
}
static void keep_start(Ranges *r, int which) {
    if (!r->start) return;
    const Rt *rt = &r->start->in.rt;
    for (int64_t gap = 1; (r->nheld = held_groups(r->start, gap, r->where[which] + r->nstores, r->what[which] + r->nstores,
                                                  r->times + r->nstores)) > HELD_MOST;)
        gap *= 4;
    for (size_t i = 0; i + SLOTS < rt->sp; i++) r->below[which] = both(r->below[which], range_of_val(rt->stack[i]));
}
static void first_state(Ranges *r, State *s) {
    memset(s, 0, offsetof(State, d));
    s->used = 1;
    s->d[ZERO][ZERO] = number(0);
    for (int v = MP; v < CELLS + r->ncells; v++) set_range(s, v, from_to(0, 0));
    set_range(s, PEAK, (Range){none, number(0), true, 0, 0});
    if (!r->start) return;
    const Rt *rt = &r->start->in.rt;
    set_range(s, MP, from_to(rt->mp, rt->mp));
    for (int i = 0; i < r->ncells; i++) set_range(s, CELLS + i, range_of_val(start_cell(r->start, r->cell[i])));
    for (size_t i = rt->sp > SLOTS ? rt->sp - SLOTS : 0; i < rt->sp; i++) push_range(r, s, range_of_val(rt->stack[i]));
}

/* Runs every block that is called on all it can get. */
static void run_all(Ranges *r) {
    const Program *p = r->p;
    r->round++;
    r->changed = r->f.large = r->f.clears = false;
    r->f.nputs = r->f.njumps = 0;
    memset(r->f.seen, 0, p->nops);
    memset(r->f.bad, 0, p->nops);
    memset(r->f.target, 0, p->nops * sizeof *r->f.target);
    memset(r->f.uses, 0, p->nops * sizeof *r->f.uses);
    memset(r->f.made, 0, p->nops * sizeof *r->f.made);
    memset(r->f.with, 0, p->nops * sizeof *r->f.with);
    for (uint32_t i = 0; i < p->nops; i++) r->f.top[i] = INT64_MIN;
    r->final = true;
    State *s = new_state(NULL);
    for (uint32_t n = 0; n <= p->nblocks && !r->failed; n++) {
        r->from = 0, r->to = p->nops;
        r->runs = r->limited = 1;
        r->root = n;
        if (n) {
            if (!r->entry[0][n]) continue;
            copy_state(s, r->entry[0][n]);
            r->from = p->blocks[n - 1].open + 1;
            r->to = p->blocks[n - 1].close;
        } else {
            first_state(r, s);
        }
        r->active[n] = true;
        walk(r, s, n || !r->start ? r->from : r->start->at, r->to);
        r->active[n] = false;
        if (!n || s->dead) continue;
        const BlockEffect *e = &r->effect[n];
        if (e->known) {
            want(r, s, e->leaves);
            if (s->n > e->leaves) r->failed = true; /* does not happen */
        }
        for EACH(v, s) s->flag[v].kind = NOTHING;
        keep_state(r, r->leave, n, s);
    }
    free(s);
}

static void start_over(Ranges *r, int which) {
    for (uint32_t n = 0; n <= r->p->nblocks; n++) {
        free(r->entry[which][n]);
        free(r->leave[which][n]);
        r->entry[which][n] = r->leave[which][n] = NULL;
    }
    memset(r->where[which], 0, (r->nstores + 1) * sizeof(Range));
    memset(r->what[which], 0, (r->nstores + 1) * sizeof(Range));
    r->below[which] = (Range){0};
    keep_start(r, which);
}

/* Picks the cells that states know: those that the program goes to most. */
static void pick_cells(Ranges *r) {
    while (r->ncells < MAX_CELLS && r->nwanted) {
        int best = 0;
        for (int i = 1; i < r->nwanted; i++)
            if (r->wanted[i].times > r->wanted[best].times) best = i;
        r->cell[r->ncells++] = r->wanted[best].pos;
        r->wanted[best] = r->wanted[--r->nwanted];
    }
    r->nwanted = 0;
}
static void find_cells(Ranges *r) {
    const Program *p = r->p;
    int depth = 0;
    for (uint32_t i = 0; i < p->nops; i++) {
        uint8_t kind = p->ops[i].kind;
        if (kind == OP_LOOP || kind == OP_MLOOP) depth += 2;
        if (kind == OP_LOOP_END || kind == OP_MLOOP_END) depth -= 2;
        if (kind != OP_GOTO || !i || p->ops[i - 1].kind != OP_PUSH) continue;
        Val v = p->lits[p->ops[i - 1].arg];
        if (!val_is_small(v)) continue;
        int k = 0;
        while (k < r->nwanted && r->wanted[k].pos != val_small(v)) k++;
        if (k == 64) continue;
        if (k == r->nwanted) r->wanted[r->nwanted++].pos = val_small(v), r->wanted[k].times = 0;
        r->wanted[k].times += INT64_C(1) << (depth < 40 ? depth : 40);
    }
    pick_cells(r);
}

static int by_size(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}
/* Ranges often end near a number that the program compares with. */
static void find_ends(Ranges *r) {
    const Program *p = r->p;
    r->ends = get((size_t)p->nops * 6 + 8, sizeof *r->ends);
    int n = 0;
    for (int64_t k = -1; k <= 1; k++) r->ends[n++] = k;
    for (uint32_t i = 0; i + 1 < p->nops; i++) {
        uint8_t next = p->ops[i + 1].kind;
        if (p->ops[i].kind != OP_PUSH || (next != OP_EQ && next != OP_LT && next != OP_GT)) continue;
        Val v = p->lits[p->ops[i].arg];
        if (!val_is_small(v) || val_small(v) > M_LEAST || val_small(v) < -M_LEAST) continue;
        for (int64_t k = -1; k <= 1; k++) r->ends[n++] = val_small(v) + k, r->ends[n++] = -val_small(v) + k;
    }
    qsort(r->ends, (size_t)n, sizeof *r->ends, by_size);
    int kept = 0;
    for (int i = 0; i < n; i++)
        if (!kept || r->ends[i] != r->ends[kept - 1]) r->ends[kept++] = r->ends[i];
    r->nends = kept;
}


/* How far the window may go: stores in a range that is longer than usual must be
 * close together, or in cells where others are. */
static int64_t window_limit(const Ranges *r) {
    for (uint32_t i = 0; i < r->nstores; i++) {
        Range at = r->where[0][i];
        int64_t lo = -most(at.neg), hi = most(at.hi);
        if (!at.any || is_none(at.neg) || hi < WINDOW_WORTH || hi >= WINDOW_MOST || lo < -PPMP_BELOW || hi - lo < 100) continue;
        bool fine = false;
        for (uint32_t j = 0; j < r->nstores + r->nheld && !fine; j++) {
            Range by = r->where[0][j];
            if (!by.any || is_none(by.hi) || is_none(by.neg)) continue;
            int64_t from = -most(by.neg), to = most(by.hi);
            fine = r->times[j] >= (to - from) / SPREAD && from <= lo + WINDOW_WORTH && to >= hi - WINDOW_WORTH;
        }
        if (!fine) return WINDOW_WORTH;
    }
    return WINDOW_MOST;
}

static Found new_found(const Program *p) {
    return (Found){.seen = get(p->nops, 1), .bad = get(p->nops, 1), .top = get(p->nops, sizeof(int64_t)),
                   .target = get(p->nops, sizeof(uint32_t)), .uses = get(p->nops, sizeof(Range)),
                   .made = get(p->nops, sizeof(Range)), .with = get(p->nops, sizeof(Range))};
}
static void free_found(Found *f) {
    free(f->seen), free(f->bad), free(f->top), free(f->target), free(f->uses), free(f->made), free(f->with), free(f->puts), free(f->jumps);
}

/* How often is each block called in all? Those that call themselves, also by way
 * of others, get INT64_MAX. */
static int64_t *count_calls(const Ranges *r) {
    uint32_t n = r->p->nblocks;
    int64_t *calls = get((size_t)n + 1, sizeof *calls), *next = get((size_t)n + 1, sizeof *next);
    /* Without such a circle, no way from the program to a block is longer than n. */
    for (uint32_t round = 0;; round++) {
        memset(next, 0, ((size_t)n + 1) * sizeof *next);
        next[0] = 1;
        for (uint32_t i = 0; i < r->f.njumps; i++) {
            const Jump *j = &r->f.jumps[i];
            int64_t by = calls[j->from] ? times_or_max(calls[j->from], j->runs) : 0;
            if (__builtin_add_overflow(next[j->to], by, &next[j->to])) next[j->to] = INT64_MAX;
        }
        bool same = true;
        for (uint32_t i = 0; i <= n; i++) {
            if (next[i] == calls[i]) continue;
            same = false;
            calls[i] = round > n ? INT64_MAX : next[i];
        }
        if (same) break;
    }
    free(next);
    return calls;
}

/* Finds the cells that can be C variables. */
static bool uses_a_cell(uint8_t kind) {
    return kind == OP_GET || kind == OP_SET || kind == OP_CLEAR || kind == OP_MOVE_CELL || kind == OP_MLOOP_END ||
           kind == OP_WRITE_CELL || kind == OP_PRINT_CELL || kind == OP_LINE_CELL || kind == OP_NUMBER_CELL;
}
static void find_own(Ranges *r) {
    const Program *p = r->p;
    if (r->failed) return;
    for (uint32_t i = 0; i < p->nops && r->nown < OWN_MOST; i++) {
        Range at = r->f.uses[i];
        if (p->ops[i].kind != OP_GET && p->ops[i].kind != OP_SET) continue;
        if (r->owner[i] || !at.any || !is_one(at)) continue;
        bool good = true;
        for (uint32_t k = 0; k < p->nops && good; k++) {
            uint8_t kind = p->ops[k].kind;
            Range by = r->f.uses[k];
            if (!uses_a_cell(kind) || !by.any || !touch(by, at)) continue;
            good = is_one(by) && (kind == OP_GET || kind == OP_SET || kind == OP_MLOOP_END);
        }
        for (uint32_t k = 0; k < r->nstores + r->nheld && good; k++)
            if (r->where[0][k].any && touch(r->where[0][k], at)) good = is_small(r->what[0][k]);
        if (!good) continue;
        r->own[r->nown++] = at.hi.k;
        for (uint32_t k = i; k < p->nops; k++)
            if (uses_a_cell(p->ops[k].kind) && r->f.uses[k].any && touch(r->f.uses[k], at)) r->owner[k] = (uint8_t)r->nown;
    }
}

/* Does every number that the program stores on the tape fit in cells of this
 * many bits? A cell has the low bits of a Val, which is twice the number. A
 * store may put in more than that at first sight, such as one that adds 1 to a
 * cell. Then no cell can get higher than the other stores do, and that much for
 * each time it runs. This is about all cells, so with `all` those that are C
 * variables count as well, and without it no store may need this. */
static bool cells_fit(Ranges *r, const int64_t *calls, int bits, bool all) {
    bool sign = false;
    for (uint32_t i = 0; i < r->f.nputs; i++)
        sign |= (all || !r->owner[r->f.puts[i].at]) && most(r->f.puts[i].what.neg) > 0;
    for (size_t i = 0; r->start && i < r->start->ncells; i++) sign |= val_is_neg(r->start->cells[i].v);
    const int64_t end = INT64_C(1) << (bits - 1 - sign);
    int64_t low = 0, high = 0;
    __int128 grown = 0;
    for (size_t i = 0; r->start && i < r->start->ncells; i++) {
        const Cell *c = &r->start->cells[i];
        bool own = false;
        for (int k = 0; k < r->nown && !all; k++) own |= r->own[k] == c->pos;
        if (own) continue;
        if (!val_is_small(c->v)) return false;
        low = val_small(c->v) < low ? val_small(c->v) : low;
        high = val_small(c->v) > high ? val_small(c->v) : high;
    }
    if (-low > end || high >= end) return false;
    for (uint32_t i = 0; i < r->f.nputs; i++) {
        const Put *put = &r->f.puts[i];
        if (!all && r->owner[put->at]) continue;
        int64_t hi = most(put->what.hi), neg = most(put->what.neg);
        if (neg > end) return false;
        if (-neg < low) low = -neg;
        if (hi < end) {
            high = hi > high ? hi : high;
            continue;
        }
        if (!all) return false;
        int64_t by = most(put->grows);
        if (by > 0) grown += (__int128)by * times_or_max(put->runs, calls[put->root]);
        if (grown >= end) return false;
    }
    if (high + grown >= end) return false;
    r->cell_bits = bits;
    r->cell_low = low;
    r->cell_high = high + (int64_t)grown;
    return true;
}
static void find_cell_bits(Ranges *r) {
    r->cell_bits = 64;
    if (r->failed) return;
    int64_t *calls = count_calls(r);
    int bits = 32;
    while (bits >= 8 && (cells_fit(r, calls, bits, false) || cells_fit(r, calls, bits, true))) bits /= 2;
    free(calls);
}

/* What is collected anew takes the place of what there was, or the other way round. */
static void exchange(Ranges *r) {
    State **entry = r->entry[0], **leave = r->leave[0];
    Range *where = r->where[0], *what = r->what[0], below = r->below[0];
    r->entry[0] = r->entry[1], r->entry[1] = entry;
    r->leave[0] = r->leave[1], r->leave[1] = leave;
    r->where[0] = r->where[1], r->where[1] = where;
    r->what[0] = r->what[1], r->what[1] = what;
    r->below[0] = r->below[1], r->below[1] = below;
}

Ranges *ranges_find(const Program *p, const BlockEffect *effect, const Start *start) {
    Ranges *r = get(1, sizeof *r);
    r->p = p;
    r->start = start;
    r->effect = effect;
    r->f = new_found(p);
    r->times = get((size_t)p->nops + 1 + HELD_MOST, sizeof *r->times);
    r->owner = get((size_t)p->nops + 1, sizeof *r->owner);
    r->active = get((size_t)p->nblocks + 1, 1);
    r->stores = get((size_t)p->nops + 1, sizeof *r->stores);
    for (uint32_t i = 0; i < p->nops; i++) {
        uint8_t kind = p->ops[i].kind;
        if (kind == OP_SET || kind == OP_LINE_CELL || kind == OP_NUMBER_CELL) r->stores[r->nstores++] = i;
    }
    for (int k = 0; k < 2; k++) {
        r->entry[k] = get((size_t)p->nblocks + 1, sizeof(State *));
        r->leave[k] = get((size_t)p->nblocks + 1, sizeof(State *));
        r->where[k] = get((size_t)r->nstores + 1 + HELD_MOST, sizeof(Range));
        r->what[k] = get((size_t)r->nstores + 1 + HELD_MOST, sizeof(Range));
        keep_start(r, k);
    }
    r->limit = 300000;
    r->spare = 150000;
    r->failed = p->nblocks > 400 || p->nops > 20000;
    find_ends(r);
    find_cells(r);

    bool again = true;
    for (int round = 0; again && !r->failed; round++) {
        if (round > 60) r->failed = true;
        run_all(r);
        again = r->changed;
        if (round == 0 && r->nwanted && r->ncells < MAX_CELLS) {
            /* It gets to more fixed cells than one can see from its text. */
            pick_cells(r);
            start_over(r, 0);
            again = true;
        }
    }

    /* Ranges that grew too far may shrink when all is collected anew. If that
     * does not agree with itself, what there was before stands. */
    for (int turn = 0; turn < 2 && !r->failed; turn++) {
        Found before = r->f;
        r->f = new_found(p);
        r->mode = COLLECT;
        run_all(r);
        exchange(r);
        r->mode = VERIFY;
        if (!r->failed) run_all(r);
        if (r->failed || r->changed) {
            free_found(&r->f);
            r->f = before;
            exchange(r); /* find_own needs all stores, and this may have stopped before the last */
            r->failed = false;
            break;
        }
        start_over(r, 1);
        free_found(&before);
    }
    if (r->failed) memset(r->f.seen, 0, p->nops);
    find_own(r);
    find_cell_bits(r);

    int64_t most_used = -PPMP_BELOW, limit = window_limit(r);
    for (uint32_t i = 0; i < p->nops; i++)
        if ((r->f.seen[i] & FACT_CELL) && r->f.top[i] >= most_used && r->f.top[i] < limit)
            most_used = r->f.top[i] > 0 ? r->f.top[i] : 0;
    if (!r->failed && !r->f.clears) r->window = most_used < 0 ? 0 : (uint32_t)most_used + 1;
    return r;
}

void ranges_free(Ranges *r) {
    for (int k = 0; k < 2; k++) {
        start_over(r, k);
        free(r->entry[k]), free(r->leave[k]), free(r->where[k]), free(r->what[k]);
    }
    free_found(&r->f);
    free(r->active), free(r->owner), free(r->times), free(r->stores), free(r->ends);
    free(r);
}

bool ranges_fact(const Ranges *r, uint32_t at, Fact fact) {
    if (fact == FACT_CELL && r->cell_bits < 64) return true;
    return !r->failed && (r->f.seen[at] & fact) && !(r->f.bad[at] & fact);
}
static bool always(const Ranges *r, Range x, int64_t *n) {
    if (r->failed || !x.any || !is_one(x) || !is_small(x)) return false;
    *n = x.hi.k;
    return true;
}
bool ranges_always(const Ranges *r, uint32_t at, int64_t *n) { return always(r, r->f.made[at], n); }
bool ranges_always_with(const Ranges *r, uint32_t at, int64_t *n) { return always(r, r->f.with[at], n); }
bool ranges_in_window(const Ranges *r, uint32_t at) {
    return !r->failed && (r->f.seen[at] & FACT_CELL) && r->f.top[at] < (int64_t)r->window;
}
uint32_t ranges_window(const Ranges *r) { return r->window; }
bool ranges_all_small(const Ranges *r) { return !r->failed && !r->f.large; }
uint32_t ranges_target(const Ranges *r, uint32_t at) {
    return r->failed || r->f.target[at] == UINT32_MAX ? 0 : r->f.target[at];
}
bool ranges_own(const Ranges *r, uint32_t at, int64_t *cell) {
    if (!r || !r->owner[at]) return false;
    *cell = r->own[r->owner[at] - 1];
    return true;
}
int ranges_owned(const Ranges *r) { return r ? r->nown : 0; }
int64_t ranges_owned_cell(const Ranges *r, int n) { return r->own[n]; }
OwnName ranges_cell_name(int64_t cell) {
    OwnName name;
    unsigned long long n = cell < 0 ? 0 - (unsigned long long)cell : (unsigned long long)cell;
    snprintf(name.s, sizeof name.s, cell < 0 ? "cell_m%llu" : "cell_%llu", n);
    return name;
}
OwnName ranges_name(const Ranges *r, uint32_t at) {
    int64_t cell;
    return ranges_own(r, at, &cell) ? ranges_cell_name(cell) : (OwnName){""};
}
int ranges_cell_bits(const Ranges *r) { return r->cell_bits; }
void ranges_cells(const Ranges *r, int64_t *low, int64_t *high) { *low = r->cell_low, *high = r->cell_high; }
