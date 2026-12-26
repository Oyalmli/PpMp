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
 * Blocks that call themselves are run level by level in the same way: first down,
 * with all that the calls on one level give to the next, until there are no more
 * calls, and then back up with what each level leaves. So that says how deep they
 * are nested too.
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

/* What it means that a variable is not 0. Or, from QUOTIENT on, what number it is: one from
 * a.plus on divided by b, which is above 0, or a + b, or (a + b - 1) / b with both b and
 * what is divided above 0. */
typedef struct {
    enum { NOTHING, LESS, SAME, BROKEN, QUOTIENT, SUM, ROUND_UP } kind; /* a < b, a == b, or a is no multiple of b */
    bool not;
    /* It can stand for several of them, where all hold or at least one does. The others
     * are extra[next - 1] and so on. With `flip` it is the opposite of all this. */
    enum { ALONE, ALL, ONE_OF } with;
    bool flip;
    uint8_t next;
    Side a, b;
} Flag;
#define EXTRAS 12

typedef struct {
    bool dead; /* the program does not get here */
    int n;     /* known values on the stack */
    int turns, round; /* as in Range, for one that is kept */
    uint8_t slot[SLOTS + 1]; /* their variables, the top one last */
    uint64_t used; /* a bit for each variable in use */
    Flag flag[VARS];
    Flag extra[EXTRAS];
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
/* The same for a call of a block that is walked on its own. For one that is walked
 * right there, `runs` is 0. */
typedef struct {
    uint32_t from, to;
    int64_t runs;
    uint32_t nested; /* calls around it that have not returned then, with this one */
    bool threads;    /* it is a T, and each thread begins with no calls around it */
} Jump;

/* What a round finds out. */
typedef struct {
    int64_t pos[4];
    int n; /* or more than that */
    int64_t low, high; /* of all */
} Exact;
typedef struct {
    uint8_t *seen, *bad;
    Exact *exact; /* the cells that it gets to for sure, such as in the first pass of a loop */
    int64_t *top; /* the highest position, or INT64_MAX */
    uint8_t *on;  /* and is that on the main tape, on those of threads or both? For a loop, who runs it */
    Range *uses;  /* the positions of the cells that it uses */
    Range *made;  /* what it leaves on top of the stack, for one that `makes` */
    Range *with;  /* and what is there before it, for one that takes two (but see by_constant), or what a : or an o copies */
    uint32_t *target;
    bool large; /* there is a large number on the stack at some time */
    bool clears; /* it may set many cells to 0 at once */
    Put *puts;
    Jump *jumps;
    uint32_t nputs, njumps;
    int *levels; /* of each block that was run level by level */
    int64_t *answers; /* bytes that calls to the system in each block give, see ranges_answers */
} Found;

#define CIRCLE_MOST 8  /* blocks that call each other, */
#define LEVELS_MOST 64 /* and how deep, for them to be run level by level */

struct Ranges {
    const Program *p;
    BlockEffect *effect;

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
    struct Reads *reads; /* what each block looked at in these, */
    bool *again;         /* and has that changed since it was run? */
    uint32_t *stores;             /* those operations */
    uint32_t nstores;
    uint8_t *sides;               /* do blocks run in the main program, in threads or both? */
    uint8_t *tapes;               /* and which tapes do stores change? */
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
    uint32_t nested; /* calls inside it that wait for another */
    bool *active;

    /* Blocks that call each other so that they get back to themselves are a circle.
     * Each has the lowest number of a block in it, or 0 for one that is in none. */
    uint8_t *calls;   /* 1 for each pair of blocks if the first calls the second */
    uint32_t *circle;
    uint8_t *place;   /* of a block in its circle */
    uint8_t *no_levels, *tries; /* for each circle */
    bool new_circles;
    int64_t level_work; /* what may be spent on them */
    uint32_t in_levels; /* the circle that is being run level by level, or 0 */
    bool down;          /* and that is on the way down, which only looks for calls */
    State **next, **left; /* what the next level gets and what it leaves */
    uint64_t ghosts; /* variables with what others were when a loop began */
    int64_t work, limit;
    int64_t spare; /* what may be spent on loops pass by pass */

    int64_t *ends; /* numbers the program compares with, sorted */
    int nends;

    /* The results. */
    Found f;
    int64_t *times; /* `runs` for each operation that stores */
    uint32_t window[2]; /* for the main program and for a thread */
    uint32_t room[2]; /* see ranges_room */
    Cells cells[2];
    int64_t own[OWN_MOST];
    uint8_t own_on[OWN_MOST]; /* the tapes */
    bool own_any[OWN_MOST]; /* see ranges_owned_any */
    bool words;             /* see ranges_words */
    int own_bits[OWN_MOST]; /* for one of these, 64 if it only gets such numbers, or -1 */
    int nown;
    /* Cells that are set apart: the program counts on it that only operations which always
     * use the same cell get to them. See ranges_find_apart. */
    int64_t apart[OWN_MOST];
    int napart;
    uint8_t *tested; /* for each operation, whether it has to look if it is at one of them */
    bool small_cells; /* all cells of the tape have small numbers */
    uint8_t *bits;  /* what bits_of says about the result of each operation, or 255 */
    uint8_t *owner; /* for each operation, the number of its cell in own + 1 */
    int64_t *depth; /* for each block, the most calls that wait when it begins */
};

/* Does what is seen here hold for the whole program? */
static bool counts(const Ranges *r) { return r->final && !r->down; }

static void *get(size_t n, size_t size_of) {
    void *p = calloc(n ? n : 1, size_of);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

static void copy_state(State *to, const State *from) {
    memcpy(to, from, offsetof(State, flag));
    int last = 64 - __builtin_clzll(from->used | 1);
    memcpy(to->flag, from->flag, (size_t)last * sizeof from->flag[0]);
    memcpy(to->extra, from->extra, sizeof from->extra);
    for EACH(i, from) memcpy(to->d[i], from->d[i], (size_t)last * sizeof from->d[0][0]);
}
static State *new_state(const State *from) {
    State *s = malloc(sizeof *s);
    if (!s) ppmp_fatal("out of memory");
    if (from) copy_state(s, from);
    else memset(s, 0, offsetof(State, flag)), memset(s->extra, 0, sizeof s->extra), s->dead = true;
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
static void forget_in(const State *s, Flag *f, int v) {
    for (int i = 0; i < 2 && f->kind; i++) {
        Side *side = i ? &f->b : &f->a;
        if (side->var != v) continue;
        Side other = side_of(s, v, 0);
        side->var = other.var;
        side->plus += other.plus;
        if (side->var < 0 || side->plus > LARGE || side->plus < -LARGE) side->var = -1, side->plus = 0;
    }
}
static void forget(State *s, int v) {
    s->flag[v].kind = NOTHING;
    for EACH(w, s) forget_in(s, &s->flag[w], v);
    for (int i = 0; i < EXTRAS; i++) forget_in(s, &s->extra[i], v);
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
/* What f says is true, or it is not. */
static void test_flag(State *s, Flag f, bool yes) {
    if (!f.kind || f.kind >= QUOTIENT || s->dead) return;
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

/* Variable v is not 0, or it is. */
static void test(State *s, int v, bool yes) {
    Flag f = s->flag[v];
    if (yes) differs(s, v, ZERO, 0);
    else refine(s, v, ZERO, number(0)), refine(s, ZERO, v, number(0));
    if (!f.kind) return;
    yes ^= f.flip;
    if (f.with == (yes ? ONE_OF : ALL)) return; /* which of them it is, is not known */
    for (;;) {
        test_flag(s, f, yes);
        if (!f.with || !f.next) return;
        f = s->extra[f.next - 1];
    }
}

static bool has_flag(const State *s, int v) { return s->flag[v].kind && s->flag[v].kind < QUOTIENT; }
static Flag flag_of(const State *s, int v) {
    if (has_flag(s, v)) return s->flag[v];
    return (Flag){.kind = SAME, .not = true, .a = side_of(s, v, 0), .b = {ZERO, 0, number(0), number(0)}};
}
/* Puts together what it means that x is not 0 and that y is not. */
static Flag combine(State *s, int x, int y, int with) {
    Flag all[EXTRAS + 1];
    int n = 0;
    if (!has_flag(s, x) && !has_flag(s, y)) return (Flag){0};
    for (int i = 0; i < 2; i++) {
        Flag f = flag_of(s, i ? y : x);
        const bool flip = f.flip;
        /* Some of one kind in the other are left out. What is left is still true. */
        if (f.with && ((f.with == ALL) == flip) != (with == ONE_OF)) continue;
        for (; n < 5; f = s->extra[f.next - 1]) {
            all[n] = f;
            all[n].not ^= flip;
            all[n].flip = false;
            all[n++].with = with;
            if (!f.with || !f.next) break;
        }
    }
    if (!n) return (Flag){0};
    uint32_t used = 0; /* the extra ones that some variable has */
    for EACH(v, s)
        for (const Flag *f = &s->flag[v]; f->kind && f->with && f->next; f = &s->extra[f->next - 1]) used |= UINT32_C(1) << (f->next - 1);
    all[0].next = 0;
    for (int i = 1; i < n; i++) {
        int at = 0;
        while (at < EXTRAS && used >> at & 1) at++;
        if (at < EXTRAS) used |= UINT32_C(1) << at, s->extra[at] = all[i - 1];
        all[i].next = at < EXTRAS ? (uint8_t)(at + 1) : 0;
    }
    return all[n - 1];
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

/* For a variable of b, the one of a that stands for the same, or -1. */
static void map_vars(int (*pair)[2], int n, int *to_a) {
    for (int v = 0; v < VARS; v++) to_a[v] = -1;
    for (int i = 0; i < n; i++) to_a[pair[i][1]] = pair[i][0];
}
/* Do flag f of a and flag g of b say the same? */
static bool same_flag(const State *a, const Flag *f, const State *b, const Flag *g, const int *to_a) {
    for (;;) {
        if (f->kind != g->kind || f->not != g->not || f->with != g->with || f->flip != g->flip) return false;
        for (int i = 0; i < 2; i++) {
            const Side *x = i ? &f->b : &f->a, *y = i ? &g->b : &g->a;
            if (x->var < 0 || y->var < 0 || to_a[y->var] != x->var || x->plus != y->plus) return false;
        }
        if (!f->with || (!f->next && !g->next)) return true;
        if (!f->next || !g->next) return false;
        f = &a->extra[f->next - 1], g = &b->extra[g->next - 1];
    }
}

/* Is all of b in a? */
static bool state_covers(const State *a, const State *b, bool later) {
    if (b->dead) return true;
    if (a->dead || a->n != b->n) return false;
    int pair[VARS][2], n = pairs(a, b, pair), to_a[VARS];
    map_vars(pair, n, to_a);
    /* What a condition says can change although all ranges stay the same. */
    for (int i = 0; i < n; i++)
        if (a->flag[pair[i][0]].kind && !same_flag(a, &a->flag[pair[i][0]], b, &b->flag[pair[i][1]], to_a)) return false;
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
    map_vars(pair, n, to_a);
    for (int i = 0; i < n; i++) {
        int v = pair[i][0], w = pair[i][1];
        for (int j = 0; j < n; j++) {
            End *e = &a->d[v][pair[j][0]], other = apart(b, w, pair[j][1]);
            *e = widen ? widen_end(r, *e, other, turn, i == 0 || j == 0) : larger(*e, other);
        }
        Flag *f = &a->flag[v];
        if (!f->kind) continue;
        if (!same_flag(a, f, b, &b->flag[w], to_a)) f->kind = NOTHING;
        for (;; f = &a->extra[f->next - 1]) {
            f->a.hi = f->a.neg = f->b.hi = f->b.neg = none;
            if (!f->with || !f->next) break;
        }
    }
    if (widen && turn <= SMALL_TURNS) close_state(a); /* later on this could go on for ever */
}

/* The cells that a block reads without knowing them, and does it take values from below
 * the known ones? If something else changes, there is no need to run it again. */
#define READS_MOST 12
typedef struct Reads {
    int n;
    Range at[READS_MOST];
    bool below;
} Reads;
static bool touch(Range a, Range b);
static bool meet(const Ranges *r, Range a, Range b);
static void reads(const Ranges *r, Range at) {
    Reads *all = &r->reads[r->root];
    int i = 0;
    while (i < all->n && (!touch(all->at[i], at) || (r->napart && is_one(all->at[i]) != is_one(at)))) i++;
    if (i == all->n && i < READS_MOST) all->at[all->n++] = at;
    else all->at[i % READS_MOST] = both(all->at[i % READS_MOST], at);
}
static void run_readers(Ranges *r, const Range *at) {
    for (uint32_t n = 0; n <= r->p->nblocks; n++) {
        const Reads *all = &r->reads[n];
        if (!at) r->again[n] |= all->below;
        for (int i = 0; at && i < all->n && !r->again[n]; i++) r->again[n] = meet(r, all->at[i], *at);
    }
}
static void run_callers(Ranges *r, uint32_t block) {
    const uint32_t n = r->p->nblocks + 1;
    for (uint32_t i = 0; i < n; i++) r->again[i] |= r->calls[(size_t)i * n + block];
}

/* The main program and threads have tapes of their own, and may use the same cells for
 * other things. */
enum { MAIN = 1, THREAD = 2 };
static void runs_in(Ranges *r, uint32_t block, uint8_t sides) {
    if (!(sides & ~r->sides[block])) return;
    r->sides[block] |= sides;
    r->changed = r->again[block] = true;
}
static void stores_on(Ranges *r, uint32_t i, uint8_t tapes) {
    if (!counts(r) || !(tapes & ~r->tapes[i])) return;
    r->tapes[i] |= tapes;
    r->changed = true;
    if (r->where[0][i].any) run_readers(r, &r->where[0][i]);
}

/* Adds to a range that is kept for the whole program. */
static void keep_range(Ranges *r, Range *pair[2], uint32_t i, Range new) {
    if (!counts(r)) return;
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
    } else {
        if (old->round != r->round) old->turns++, old->round = r->round;
        old->hi = widen_end(r, old->hi, new.hi, old->turns, true);
        old->neg = widen_end(r, old->neg, new.neg, old->turns, true);
    }
    if (pair[0] != r->where[0] && pair[0] != r->what[0]) run_readers(r, NULL);
    else if (r->where[0][i].any) run_readers(r, &r->where[0][i]);
}

/* The same for a state, which may get changed. */
static void keep_state(Ranges *r, State **pair[2], uint32_t n, State *new) {
    if (!counts(r) || new->dead) return;
    State **old = &pair[r->mode == COLLECT][n];
    if (*old) keep_top(r, new, (*old)->n);
    if (r->mode != COLLECT && *old && state_covers(*old, new, true)) return;
    if (r->mode != COLLECT) r->changed = true;
    if (r->mode == VERIFY) return;
    if (pair[0] == r->entry[0]) r->again[n] = true;
    else run_callers(r, n);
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
    if (counts(r) && !is_small(range_of(s, v))) r->f.large = true;
}
static void push_range(Ranges *r, State *s, Range range) {
    int v = new_var(r, s);
    set_range(s, v, range);
    push(r, s, v);
}
/* Makes sure that n values are known. */
static void want(Ranges *r, State *s, int n) {
    while (s->n < n && !s->dead) {
        r->reads[r->root].below = true;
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
    if (!counts(r)) return;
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

static bool is_apart(const Ranges *r, int64_t cell) {
    for (int i = 0; i < r->napart; i++)
        if (r->apart[i] == cell) return true;
    return false;
}
/* The same for two operations, if cells are set apart. */
static bool meet(const Ranges *r, Range a, Range b) {
    if (!touch(a, b)) return false;
    return !r->napart || is_one(a) == is_one(b) || !is_apart(r, is_one(a) ? a.hi.k : b.hi.k);
}

/* What there can be in these cells on such a tape. */
static Range load_from(const Ranges *r, Range at, uint8_t tapes) {
    Range all = from_to(0, 0);
    reads(r, at);
    for (uint32_t i = 0; i < r->nstores + r->nheld; i++)
        if (r->tapes[i] & tapes && r->where[0][i].any && (i < r->nstores ? meet(r, r->where[0][i], at) : touch(r->where[0][i], at)))
            all = both(all, r->what[0][i]);
    return all;
}
static Range load(const Ranges *r, const State *s) {
    int c = cell_here(r, s);
    return c >= 0 ? range_of(s, c) : load_from(r, range_of(s, MP), r->sides[r->root]);
}

/* The operation uses the cell at MP. */
static void note_cell(Ranges *r, const State *s, uint32_t at) {
    if (!s->dead && is_one(range_of(s, MP))) {
        Exact *e = &r->f.exact[at];
        const int64_t pos = range_of(s, MP).hi.k;
        int i = 0;
        while (i < e->n && i < 4 && e->pos[i] != pos) i++;
        if (i == e->n && i < 4) e->pos[e->n++] = pos;
        else if (i == 4) e->n = 5;
        e->low = e->n == 1 || pos < e->low ? pos : e->low;
        e->high = e->n == 1 || pos > e->high ? pos : e->high;
    }
    if (!counts(r)) return;
    note(r, at, FACT_CELL, is_small(load(r, s)));
    Range mp = range_of(s, MP);
    r->f.uses[at] = both(r->f.uses[at], mp);
    bool near = !is_none(mp.hi) && !mp.hi.m && !is_none(mp.neg) && !mp.neg.m && mp.neg.k <= PPMP_BELOW;
    int64_t high = near ? mp.hi.k : INT64_MAX;
    if (high > r->f.top[at]) r->f.top[at] = high;
    r->f.on[at] |= r->sides[r->root];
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
    stores_on(r, i, r->sides[r->root]);
    if (counts(r)) {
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
        if (!meet(r, mp, from_to(pos, pos))) continue;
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

static void note_jump(Ranges *r, uint32_t to, int64_t runs, uint32_t nested) {
    Found *f = &r->f;
    f->jumps = more(f->jumps, f->njumps, sizeof *f->jumps);
    f->jumps[f->njumps++] = (Jump){r->root, to, runs, nested, false};
}

/* Block n of the circle gets `begin` one level further down. */
static void next_level(Ranges *r, uint32_t n, State *begin) {
    State **next = &r->next[r->place[n]];
    if (!r->down) { /* the way down has seen that already */
        if (!*next || !state_covers(*next, begin, false)) r->changed = r->again[n] = true;
        return;
    }
    if (!*next) *next = new_state(NULL);
    join(r, *next, begin, false, 0);
}

static void call(Ranges *r, State *s, uint32_t at, uint32_t n) {
    const BlockEffect *e = &r->effect[n];
    const Block *b = &r->p->blocks[n - 1];
    if (e->known) want(r, s, e->takes);
    /* With too few values the block ends in an error. Before it gets there it may
     * still use cells. */
    const bool ends = s->dead, tail = r->root && at + 1 == r->to;
    if (ends) make_up(r, s, e->takes);
    note(r, b->open, FACT_LEFT, e->known && top_small(s, e->takes));

    if (b->open >= r->from && b->open < r->to && !r->active[n] && r->nest < 8) {
        /* It stands right here. */
        uint32_t from = r->from, to = r->to;
        r->from = b->open + 1, r->to = b->close;
        r->active[n] = true;
        r->nest++;
        r->nested += !tail;
        if (counts(r)) note_jump(r, n, 0, r->nested); /* it may become a C function too */
        walk(r, s, r->from, r->to);
        r->nested -= !tail;
        r->nest--;
        r->active[n] = false;
        r->from = from, r->to = to;
    } else {
        const bool inner = r->in_levels && r->circle[n] == r->in_levels;
        if (inner ? r->final : counts(r)) {
            runs_in(r, n, r->sides[r->root]);
            State *begin = new_state(s);
            begin->used &= ~r->ghosts;
            for EACH(v, begin) begin->flag[v].kind = NOTHING;
            if (e->known) {
                int less = begin->n - e->takes;
                for (int i = 0; i < less; i++) drop(begin, begin->slot[i]);
                memmove(begin->slot, begin->slot + less, (size_t)e->takes);
                begin->n = e->takes;
            }
            if (inner) next_level(r, n, begin);
            else keep_state(r, r->entry, n, begin);
            free(begin);
        }
        if (counts(r)) {
            note_jump(r, n, r->limited, r->nested + !tail);
            uint8_t *known = &r->calls[(size_t)r->root * (r->p->nblocks + 1) + n];
            if (!*known) *known = 1, r->new_circles = true;
        }
        if (e->known) for (int i = 0; i < e->takes; i++) pop(s);
        else keep_top(r, s, 0);
        const State *left = inner && !r->down ? r->left[r->place[n]] : r->leave[0][n];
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
    if (counts(r) && r->f.target[at] != target) r->f.target[at] = r->f.target[at] ? UINT32_MAX : target;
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

static int64_t times_or_max(int64_t a, int64_t b);

/* R K and D: `at` is the range of the cell they use on the main tape. That tape can be
 * the one of the state s, or the state is that of a thread. So its cells may change here,
 * and nothing says that they do. And what the other threads store counts at any time, which
 * is why R does not look at what s knows. */
static Range load_main(const Ranges *r, Range at) { return load_from(r, at, MAIN); }
static void main_tape(Ranges *r, State *s, uint32_t at, int kind) {
    const Range pos = range_of(s, top(s, 0));
    if (counts(r)) {
        const bool near = !is_none(pos.hi) && !pos.hi.m && !is_none(pos.neg) && !pos.neg.m && pos.neg.k <= PPMP_BELOW;
        const int64_t high = near ? pos.hi.k : INT64_MAX;
        note(r, at, FACT_CELL, is_small(load_main(r, pos)));
        r->f.uses[at] = both(r->f.uses[at], pos);
        if (high > r->f.top[at]) r->f.top[at] = high;
        r->f.on[at] = MAIN;
    }
    pop(s);
    if (kind == OP_MAIN_GET) {
        const int v = new_var(r, s);
        set_range(s, v, load_main(r, pos));
        refine(s, v, PEAK, number(0));
        push(r, s, v);
        return;
    }
    const int v = top(s, 0);
    const Range is = range_of(s, v);
    /* What D stores is what was there and this. As it was stored by another one, or by
     * a D too, that has no end if this goes up, and else it is not above the others. */
    const End up = most(is.hi) > 0 ? is.hi : number(0), down = most(is.neg) > 0 ? is.neg : number(0);
    const Range sum = {most(up) > 0 ? none : number(0), most(down) > 0 ? none : number(0), true, 0, 0};
    const Range what = kind == OP_MAIN_SET ? is : sum;
    uint32_t i = 0;
    while (r->stores[i] != at) i++;
    keep_range(r, r->what, i, what);
    keep_range(r, r->where, i, pos);
    stores_on(r, i, MAIN);
    if (counts(r)) {
        if (r->runs > r->times[i]) r->times[i] = r->runs;
        Found *f = &r->f;
        f->puts = more(f->puts, f->nputs, sizeof *f->puts);
        f->puts[f->nputs++] = (Put){what, kind == OP_MAIN_SET ? s->d[v][PEAK] : up, r->limited, r->root, at};
    }
    for (int c = CELLS; c < CELLS + r->ncells && r->sides[r->root] & MAIN; c++) {
        const int64_t cell = r->cell[c - CELLS];
        if (!touch(pos, from_to(cell, cell))) continue;
        const Range was = range_of(s, c);
        forget(s, c);
        set_range(s, c, both(was, kind == OP_MAIN_SET ? is : (Range){plus(was.hi, up), plus(was.neg, down), true, 0, 0}));
    }
    pop(s);
}

/* T: all threads begin with 0 in every cell, at cell 0, and with their number on a stack
 * of their own. */
static void threads(Ranges *r, State *s, uint32_t n) {
    const BlockEffect *e = &r->effect[n];
    const Range count = range_of(s, top(s, 1));
    pop(s);
    pop(s);
    if (most(count.hi) <= 0) return;
    if (counts(r)) {
        State *begin = new_state(NULL);
        runs_in(r, n, THREAD);
        memset(begin, 0, offsetof(State, d));
        begin->used = 1;
        begin->d[ZERO][ZERO] = number(0);
        for (int v = MP; v < CELLS + r->ncells; v++) set_range(begin, v, from_to(0, 0));
        set_range(begin, PEAK, (Range){none, number(0), true, 0, 0});
        const Range number_of = {is_none(count.hi) || most(count.hi) > VAL_SMALL_MAX ? number(VAL_SMALL_MAX - 1) : plus(count.hi, number(-1)),
                                 number(0), true, 0, 0};
        if (!e->known || e->takes) push_range(r, begin, number_of);
        if (e->known) make_up(r, begin, e->takes);
        note(r, r->p->blocks[n - 1].open, FACT_LEFT, e->known && top_small(begin, e->takes));
        keep_state(r, r->entry, n, begin);
        free(begin);
        note_jump(r, n, is_none(count.hi) ? INT64_MAX : times_or_max(r->limited, most(count.hi)), 1);
        r->f.jumps[r->f.njumps - 1].threads = true;
    }
    /* They may have stored in the cells of the program. */
    for (int c = CELLS; c < CELLS + r->ncells; c++) {
        const int64_t cell = r->cell[c - CELLS];
        Range is = range_of(s, c);
        bool any = false;
        reads(r, from_to(cell, cell));
        for (uint32_t i = 0; i < r->nstores; i++) {
            const uint8_t kind = r->p->ops[r->stores[i]].kind;
            if ((kind != OP_MAIN_SET && kind != OP_MAIN_ADD) || !r->where[0][i].any || !touch(r->where[0][i], from_to(cell, cell))) continue;
            is = both(is, r->what[0][i]);
            any = true;
        }
        if (!any) continue;
        forget(s, c);
        set_range(s, c, is);
    }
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

static int64_t plus_or_max(int64_t a, int64_t b) {
    int64_t n;
    return __builtin_add_overflow(a, b, &n) ? INT64_MAX : n;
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
    if (counts(r)) r->f.on[at] |= r->sides[r->root];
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

/* The least that n / b + b can be, for a b above 0. It falls until b is the root of n
 * and then grows. This is what keeps Newton's method for roots above 0. */
static int64_t least_with_quotient(int64_t n) {
    int64_t b = 1;
    if (n > 1000000) n = 1000000; /* it is no less for a larger one */
    while (n / (b + 1) + b + 1 <= n / b + b) b++;
    return n / b + b;
}

/* z is x + y, or x - y. Which two variables and a number is it the sum of? */
static Flag sum_of(const State *s, int x, int y, int z, bool minus) {
    int64_t n;
    for (int turn = 0; turn < 1 + !minus; turn++) { /* one of them is a number */
        const int other = turn ? y : x;
        Flag f = s->flag[other];
        if (!is_plus(s, turn ? x : y, ZERO, &n)) continue;
        if (f.kind != SUM || n > LARGE || n < -LARGE) return (Flag){0};
        f.a.plus += minus ? -n : n;
        return f.a.plus > LARGE || f.a.plus < -LARGE ? (Flag){0} : f;
    }
    const uint64_t gone = UINT64_C(1) << x | UINT64_C(1) << y | UINT64_C(1) << z;
    Flag f = {.kind = SUM, .a = side_of(s, x, gone), .b = side_of(s, y, gone)};
    return minus || f.a.var < 0 || f.b.var < 0 ? (Flag){0} : f;
}
/* x / y, with both above 0. If x is a + y - 1, the result times y is a multiple of y from a on. */
static Flag quotient(const State *s, int x, int y) {
    const Side by = side_of(s, y, 0);
    const Flag *f = &s->flag[x];
    int64_t n;
    for (int i = 0; i < 2 && f->kind == SUM; i++) {
        const Side *one = i ? &f->a : &f->b;
        Side rest = i ? f->b : f->a;
        if (one->var < 0 || rest.var < 0 || !is_plus(s, y, one->var, &n)) continue;
        const __int128 plus = (__int128)rest.plus + one->plus - n + 1;
        if (plus > LARGE || plus < -LARGE || by.var < 0) continue;
        rest.plus = (int64_t)plus;
        return (Flag){.kind = ROUND_UP, .a = rest, .b = by};
    }
    return by.var < 0 ? (Flag){0} : (Flag){.kind = QUOTIENT, .a = {-1, -most(s->d[ZERO][x]), none, none}, .b = by};
}
/* v is x * y. */
static void times_quotient(State *s, int v, int x, int y) {
    for (int turn = 0; turn < 2; turn++) {
        const Flag f = s->flag[turn ? y : x];
        const int by = turn ? x : y;
        int64_t n;
        if (f.kind != ROUND_UP || f.a.var < 0 || f.b.var < 0 || !is_plus(s, by, f.b.var, &n) || n != f.b.plus) continue;
        refine(s, f.a.var, v, number(-f.a.plus));
        refine(s, v, f.a.var, plus(s->d[by][ZERO], number(f.a.plus - 1)));
    }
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
    for (int turn = 0; turn < 2 && !minus; turn++) { /* n / b + b */
        const Flag *f = &s->flag[turn ? y : x];
        int64_t apart_by;
        if (f->kind == QUOTIENT && f->b.var >= 0 && is_plus(s, turn ? x : y, f->b.var, &apart_by) && apart_by == f->b.plus)
            down[ZERO] = least(down[ZERO], number(-least_with_quotient(f->a.plus)));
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
    if (!minus && above(a, -1) && above(b, -1)) s->flag[z] = combine(s, x, y, ONE_OF);
    if (!s->flag[z].kind) s->flag[z] = sum_of(s, x, y, z, minus);
    note(r, at, FACT_RESULT, is_small(range_of(s, z)));
    replace(r, s, 2, z);
}

static void compare(Ranges *r, State *s, int kind) {
    int z = new_var(r, s); /* first, since that can let go of others */
    int x = top(s, 1), y = top(s, 0);
    if (kind == OP_GT) x = y, y = top(s, 1);
    uint64_t gone = UINT64_C(1) << x | UINT64_C(1) << y;
    Flag f = {.kind = kind == OP_EQ ? SAME : LESS, .a = side_of(s, x, gone), .b = side_of(s, y, gone)};
    int64_t up = most(s->d[x][y]), down = most(s->d[y][x]);
    int yes = -1;
    if (kind == OP_EQ) yes = up < 0 || down < 0 ? 0 : up == 0 && down == 0 ? 1 : -1;
    else yes = up < 0 ? 1 : down <= 0 ? 0 : -1;
    set_range(s, z, yes < 0 ? from_to(0, 1) : from_to(yes, yes));
    s->flag[z] = f;
    replace(r, s, 2, z);
}

static bool is_two_power(Val v) {
    uint8_t bytes[16];
    if (val_is_neg(v) || val_bit_len(v) > 127) return false;
    val_text_copy(v, bytes, 0, sizeof bytes);
    int ones = 0;
    for (int i = 0; i < 16; i++) ones += __builtin_popcount(bytes[i]);
    return ones == 1;
}

/* A * or % with a constant that stands right before it. What is noted about it is the range
 * of the other one. */
static bool by_constant(const Program *p, uint32_t at) {
    return at && (p->ops[at].kind == OP_MUL || p->ops[at].kind == OP_MOD) && p->ops[at - 1].kind == OP_PUSH;
}

/* For numbers from 0 up. */
static int bits_in(Range r) { return most(r.hi) ? 64 - __builtin_clzll((uint64_t)most(r.hi)) : 0; }

/* The program from its start or the last jump up to operation `at` leaves a number on the
 * stack, below `depth` others. If that is not negative for sure, how many bits has it at
 * most? Otherwise this is -1. A cell that is a C variable is taken to have own_bits. */
static int bits_of(const Ranges *r, uint32_t at, int depth, int *work) {
    const Program *p = r->p;
    while (at && --*work > 0) {
        if (r->start && at == r->start->at) return -1; /* the cells may have had other values before */
        at--;
        const uint8_t kind = p->ops[at].kind;
        switch ((OpKind)kind) {
        case OP_PUSH:
            if (depth--) continue;
            const Val v = p->lits[p->ops[at].arg];
            return val_is_neg(v) || val_bit_len(v) > 127 ? -1 : (int)val_bit_len(v);
        case OP_DUP: case OP_OVER: {
            /* It may come from a pass of a loop before, and what is known of it then is here. */
            const int from = kind == OP_DUP ? 1 : 2;
            const Range copied = r->f.with[at];
            if ((depth == 0 || depth == from) && copied.any && is_small(copied) && above(copied, -1)) return bits_in(copied);
            depth = kind == OP_DUP ? depth - (depth > 0) : depth ? depth - 1 : 1;
            continue;
        }
        case OP_SWAP: depth = depth < 2 ? 1 - depth : depth; continue;
        case OP_ROT: depth = depth == 0 ? 2 : depth < 3 ? depth - 1 : depth; continue;
        case OP_DROP: case OP_SET: case OP_GOTO: case OP_MOVE: depth++; continue;
        case OP_UP: case OP_DOWN: continue;
        case OP_WHERE:
            if (depth--) continue;
            return -1;
        case OP_GET: {
            if (depth--) continue;
            if (r->owner[at] && r->own_any[r->owner[at] - 1]) return r->own_bits[r->owner[at] - 1];
            break;
        }
        case OP_NEG: case OP_NOT:
            if (depth) continue;
            break;
        case OP_CALL: { /* the number of the block is on top before it */
            const uint32_t to = r->f.target[at];
            if (!to || to > p->nblocks || !r->effect[to].known) return -1;
            const BlockEffect *e = &r->effect[to];
            if (depth < e->leaves) return bits_of(r, p->blocks[to - 1].close, depth, work);
            depth += e->takes - e->leaves + 1;
            continue;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_AND: case OP_OR: case OP_XOR:
        case OP_EQ: case OP_LT: case OP_GT:
            if (depth) {
                depth++;
                continue;
            }
            break;
        default: return -1;
        }

        /* It is the result of this one. */
        const Range made = r->f.made[at];
        if (made.any && is_small(made) && above(made, -1)) return bits_in(made);
        if (kind == OP_NOT || kind == OP_EQ || kind == OP_LT || kind == OP_GT) return 1;
        if (kind == OP_GET) return r->words && !r->owner[at] ? 64 : -1;
        if (kind == OP_NEG || kind == OP_SUB) return -1;
        const bool constant = at && p->ops[at - 1].kind == OP_PUSH && val_bit_len(p->lits[p->ops[at - 1].arg]) <= 127;
        const int y = bits_of(r, at, 0, work);
        if (kind == OP_MOD) return constant && y > 0 ? y - is_two_power(p->lits[p->ops[at - 1].arg]) : -1;
        const int x = bits_of(r, at, 1, work);
        if (kind == OP_AND) return x < 0 ? y : y < 0 || x < y ? x : y;
        if (x < 0 || y < 0) return -1;
        int bits = x > y ? x : y;
        if (kind == OP_ADD) bits++;
        if (kind == OP_MUL) bits = x + y;
        if (kind == OP_DIV) bits = !constant || !y ? -1 : x > y ? x - y + 1 : 1;
        return bits > 127 ? -1 : bits;
    }
    return -1;
}

/* Does it leave one number that follows from what it takes, or from a cell? */
static bool makes(uint8_t kind) {
    return (kind >= OP_ADD && kind <= OP_NEG) || (kind >= OP_AND && kind <= OP_XOR) || (kind >= OP_EQ && kind <= OP_NOT) ||
           kind == OP_GET || kind == OP_WHERE || kind == OP_MAIN_GET || kind == OP_RAND;
}

/* An `I`. The texts it gives are as long as the program says, but those that the system
 * has are not known. They are short, such as what getenv gives. */
static void answers(Ranges *r, const State *s, uint32_t at) {
    const PpmpSystem f = program_system(r->p, at);
    int64_t bytes = 1000, *all = &r->f.answers[r->root];
    for (int k = 0; k < f.count; k++) /* the last one is right below the text */
        if (f.takes[k] == 'b') bytes = plus_or_max(bytes, k < f.count - s->n + 1 ? INT64_MAX : most(range_of(s, top(s, f.count - k)).hi));
    *all = plus_or_max(*all, times_or_max(bytes, r->limited));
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
        if (counts(r) && makes(op->kind) && op_info[op->kind].pops == 2) r->f.with[i] = both(r->f.with[i], by_constant(p, i) ? x : y);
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
            Flag f = {0};
            if (op->kind != OP_DIV && op->kind != OP_XOR) f = combine(s, top(s, 1), top(s, 0), op->kind == OP_OR ? ONE_OF : ALL);
            set_range(s, v, z);
            s->flag[v] = f;
            if (op->kind == OP_DIV && above(y, 0) && above(x, 0)) s->flag[v] = quotient(s, top(s, 1), top(s, 0));
            if (op->kind == OP_MUL) times_quotient(s, v, top(s, 1), top(s, 0));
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
                Flag f = {.kind = BROKEN, .a = side_of(s, was, UINT64_C(1) << top(s, 0)), .b = {ZERO, 0, number(0), number(0)}};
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
            if (f.kind && f.kind < QUOTIENT) f.flip = !f.flip;
            else f = (Flag){.kind = SAME, .a = side_of(s, was, 0), .b = {ZERO, 0, number(0), number(0)}};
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
            note(r, i, FACT_ABOVE, above(y, 0) && is_small(y));
            pop(s);
            push_range(r, s, (Range){plus(y.hi, number(-1)), number(0), true, 0, 0});
            break;

        case OP_DUP:
        case OP_OVER: {
            if (counts(r)) r->f.with[i] = both(r->f.with[i], op->kind == OP_OVER ? x : y);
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
            r->f.clears |= counts(r) && most(size(y)) > CLEAR_MOST;
            if (counts(r)) r->f.uses[i] = both(r->f.uses[i], to_end);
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
            if (counts(r)) answers(r, s, i);
            for (unsigned k = 0; k < op_pops(op); k++) pop(s);
            for (unsigned k = 0; k < op_pushes(op); k++) push_range(r, s, anything);
            break;
        case OP_MAIN_GET:
        case OP_MAIN_SET:
        case OP_MAIN_ADD: main_tape(r, s, i, op->kind); break;
        case OP_THREADS: threads(r, s, op->arg); break;
        case OP_WRITE:
        case OP_PRINT: pop(s); break;
        case OP_RETURN: case OP_LOOP_END: case OP_MLOOP_END: case OP_KINDS: break;
        }
        if (makes(op->kind) && !s->dead && r->bits[i] <= 62) {
            const End hi = number((INT64_C(1) << r->bits[i]) - 1);
            End *of = s->d[top(s, 0)], *below = &s->d[ZERO][top(s, 0)];
            of[ZERO] = least(of[ZERO], hi), *below = least(*below, number(0));
        }
        if (counts(r) && makes(op->kind) && !s->dead) r->f.made[i] = both(r->f.made[i], range_of(s, top(s, 0)));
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

/* Runs block n from s, and then s is what it leaves. */
static void run_block(Ranges *r, State *s, uint32_t n) {
    const Program *p = r->p;
    r->from = n ? p->blocks[n - 1].open + 1 : 0;
    r->to = n ? p->blocks[n - 1].close : p->nops;
    r->runs = r->limited = 1;
    r->root = n;
    r->active[n] = true;
    walk(r, s, n || !r->start ? r->from : r->start->at, r->to);
    r->active[n] = false;
    if (!n || s->dead) return;
    const BlockEffect *e = &r->effect[n];
    if (e->known) {
        want(r, s, e->leaves);
        if (s->n > e->leaves) r->failed = true; /* does not happen */
    }
    for EACH(v, s) s->flag[v].kind = NOTHING;
}

/* Runs the blocks of a circle level by level. Returns false if that takes too long
 * or does not come to an end, and then nothing was kept. */
static bool run_levels(Ranges *r, uint32_t circle) {
    uint32_t block[CIRCLE_MOST];
    int n = 0, levels = 0;
    for (uint32_t b = circle; b <= r->p->nblocks; b++)
        if (r->circle[b] == circle) block[n++] = b;
    State *(*in)[CIRCLE_MOST] = get(LEVELS_MOST + 2, sizeof *in), *(*out)[CIRCLE_MOST] = get(LEVELS_MOST + 2, sizeof *out);
    bool any = false;
    for (int i = 0; i < n; i++)
        if (r->entry[0][block[i]]) in[0][i] = new_state(r->entry[0][block[i]]), any = true;
    const int64_t work = r->work, limit = r->limit;
    State *s = new_state(NULL);
    r->in_levels = circle;
    r->limit = work + r->level_work;
    r->down = true;
    for (; any && levels <= LEVELS_MOST && !r->failed; levels++) {
        r->next = in[levels + 1];
        any = false;
        bool same = true; /* a level that gets all that the one above it got goes on for ever */
        for (int i = 0; i < n; i++) {
            if (!in[levels][i]) continue;
            copy_state(s, in[levels][i]);
            run_block(r, s, block[i]);
        }
        for (int i = 0; i < n; i++) {
            any |= r->next[i] != NULL;
            same &= !in[levels][i] || (r->next[i] && state_covers(r->next[i], in[levels][i], false));
        }
        if (same) break;
    }
    r->down = false;
    bool good = !any && !r->failed;
    for (int k = levels; good && k-- > 0;) {
        r->next = in[k + 1], r->left = out[k + 1];
        for (int i = 0; i < n; i++) {
            if (!in[k][i]) continue;
            copy_state(s, in[k][i]);
            run_block(r, s, block[i]);
            if (r->failed) break;
            if (!s->dead) out[k][i] = new_state(s);
            keep_state(r, r->leave, block[i], s);
        }
        good = !r->failed;
    }
    for (int i = 0; i < n; i++) r->f.levels[block[i]] = levels;
    r->failed = false;
    r->in_levels = 0;
    r->level_work -= r->work - work;
    r->work = work, r->limit = limit;
    free(s);
    for (int k = 0; k <= LEVELS_MOST + 1; k++)
        for (int i = 0; i < n; i++) free(in[k][i]), free(out[k][i]);
    free(in);
    free(out);
    return good;
}

/* Finds the circles, from all calls that were seen so far. */
static void find_circles(Ranges *r) {
    const uint32_t n = r->p->nblocks + 1;
    uint32_t *way = get(n, sizeof *way);
    uint8_t *seen = get(n, 1), *there = get(n, 1);
    memset(r->circle, 0, n * sizeof *r->circle);
    for (uint32_t b = 1; b < n; b++) {
        if (r->circle[b]) continue;
        /* All that b gets to, and then all of those that get to b. */
        for (int back = 0; back < 2; back++) {
            uint8_t *set = back ? there : seen;
            uint32_t count = 0;
            memset(set, 0, n);
            way[count++] = b;
            for (uint32_t i = 0; i < count; i++)
                for (uint32_t c = 1; c < n; c++)
                    if (!set[c] && r->calls[back ? (size_t)c * n + way[i] : (size_t)way[i] * n + c]) set[c] = 1, way[count++] = c;
        }
        uint32_t in = 0;
        for (uint32_t c = b; c < n; c++)
            if (seen[c] && there[c]) r->circle[c] = b, r->place[c] = (uint8_t)in++;
        if (in > CIRCLE_MOST) r->no_levels[b] = true;
    }
    free(way);
    free(seen);
    free(there);
}

/* Runs every block that is called on all it can get. Without `all`, only those that can
 * come to something else than the last time. Then r->f is not for the whole program, unless
 * that is all of them. Returns if it is. */
static bool run_all(Ranges *r, bool all) {
    bool left_out = false;
    const Program *p = r->p;
    r->round++;
    r->changed = r->f.large = r->f.clears = false;
    r->f.nputs = r->f.njumps = 0;
    memset(r->f.seen, 0, p->nops);
    memset(r->f.bad, 0, p->nops);
    memset(r->f.exact, 0, p->nops * sizeof *r->f.exact);
    memset(r->f.target, 0, p->nops * sizeof *r->f.target);
    memset(r->f.uses, 0, p->nops * sizeof *r->f.uses);
    memset(r->f.made, 0, p->nops * sizeof *r->f.made);
    memset(r->f.with, 0, p->nops * sizeof *r->f.with);
    memset(r->f.levels, 0, (p->nblocks + 1) * sizeof *r->f.levels);
    for (uint32_t i = 0; i < p->nops; i++) r->f.top[i] = INT64_MIN;
    memset(r->f.on, 0, p->nops);
    memset(r->f.answers, 0, (p->nblocks + 1) * sizeof *r->f.answers);
    r->final = true;
    State *s = new_state(NULL);
    for (uint32_t n = 0; n <= p->nblocks && !r->failed; n++) {
        const uint32_t circle = r->circle[n];
        if (circle && !r->no_levels[circle]) {
            bool again = all;
            if (n > circle) continue;
            for (uint32_t b = n; b <= p->nblocks; b++)
                if (r->circle[b] == circle) again |= r->again[b], r->again[b] = false;
            left_out |= !again;
            if (!again) continue;
            const bool same = !r->changed;
            if (run_levels(r, circle)) {
                /* It should not find other calls on the way up for long. */
                if (same && r->changed && r->mode == WIDEN && ++r->tries[circle] > 20) r->no_levels[circle] = true;
                continue;
            }
            r->no_levels[circle] = r->changed = true;
            if (r->mode != WIDEN) r->failed = true;
            continue;
        }
        if (n && !r->entry[0][n]) continue;
        left_out |= !all && !r->again[n];
        if (!all && !r->again[n]) continue;
        r->again[n] = false;
        if (n) copy_state(s, r->entry[0][n]);
        else first_state(r, s);
        run_block(r, s, n);
        if (n && !s->dead) keep_state(r, r->leave, n, s);
    }
    free(s);
    return !left_out;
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
    if (!which) memset(r->again, true, ((size_t)r->p->nblocks + 1) * sizeof *r->again);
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
        if (kind != OP_GOTO || !i) continue;
        const bool below = i > 1 && p->ops[i - 1].kind == OP_NEG;
        if (p->ops[i - 1 - below].kind != OP_PUSH) continue;
        Val v = p->lits[p->ops[i - 1 - below].arg];
        if (!val_is_small(v) || val_small(v) == VAL_SMALL_MIN) continue;
        const int64_t pos = below ? -val_small(v) : val_small(v);
        int k = 0;
        while (k < r->nwanted && r->wanted[k].pos != pos) k++;
        if (k == 64) continue;
        if (k == r->nwanted) r->wanted[r->nwanted++].pos = pos, r->wanted[k].times = 0;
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

/* The window for operations that get to cells nobody knows. No cell above the last store
 * has anything in it. A thread clears all cells that it may have stored in when it ends. */
static uint32_t find_room(const Ranges *r, bool thread) {
    if (r->f.clears) return 0;
    if (r->failed) {
        for (uint32_t i = 0; i < r->p->nops; i++)
            if (r->p->ops[i].kind == OP_CLEAR || r->p->ops[i].kind == OP_THREADS) return 0;
        return PPMP_ROOM;
    }
    int64_t last = 0;
    for (uint32_t i = 0; i < r->nstores; i++) {
        const Range at = r->where[0][i];
        if (r->owner[r->stores[i]] || !(r->tapes[i] & (thread ? THREAD : MAIN)) || !at.any) continue;
        if (thread && (most(at.hi) >= WINDOW_WORTH || most(at.neg) > PPMP_BELOW)) return 0;
        if (most(at.hi) > last) last = most(at.hi);
    }
    const uint32_t room = last < WINDOW_WORTH ? (uint32_t)last + 1 : PPMP_ROOM;
    return room > r->window[thread] ? room : r->window[thread];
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
    return (Found){.seen = get(p->nops, 1), .bad = get(p->nops, 1), .exact = get(p->nops, sizeof(Exact)), .top = get(p->nops, sizeof(int64_t)), .on = get(p->nops, 1),
                   .target = get(p->nops, sizeof(uint32_t)), .uses = get(p->nops, sizeof(Range)),
                   .made = get(p->nops, sizeof(Range)), .with = get(p->nops, sizeof(Range)),
                   .levels = get((size_t)p->nblocks + 1, sizeof(int)), .answers = get((size_t)p->nblocks + 1, sizeof(int64_t))};
}
static void free_found(Found *f) {
    free(f->seen), free(f->bad), free(f->exact), free(f->top), free(f->on), free(f->target), free(f->uses), free(f->made), free(f->with), free(f->puts), free(f->jumps);
    free(f->levels), free(f->answers);
}

/* How often is each block called in all? Those that call themselves, also by way
 * of others, get INT64_MAX. */
static int64_t *count_calls(const Ranges *r, bool thread) {
    uint32_t n = r->p->nblocks;
    int64_t *calls = get((size_t)n + 1, sizeof *calls), *next = get((size_t)n + 1, sizeof *next);
    /* Without such a circle, no way from the program to a block is longer than n. */
    for (uint32_t round = 0;; round++) {
        memset(next, 0, ((size_t)n + 1) * sizeof *next);
        next[0] = !thread;
        for (uint32_t i = 0; i < r->f.njumps; i++) {
            const Jump *j = &r->f.jumps[i];
            if (thread && j->threads) next[j->to] = 1;
        }
        for (uint32_t i = 0; i < r->f.njumps; i++) {
            const Jump *j = &r->f.jumps[i];
            if (thread && j->threads) continue;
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

/* How many calls can be waiting when a block begins? */
static void find_depths(Ranges *r) {
    const uint32_t n = r->p->nblocks;
    int64_t *longest = get((size_t)n + 1, sizeof *longest); /* a call inside each circle, */
    int64_t *inside = get((size_t)n + 1, sizeof *inside); /* and all of them that can wait */
    if (r->failed) memset(r->f.levels, 0, ((size_t)n + 1) * sizeof *r->f.levels), r->f.njumps = 0;
    for (uint32_t i = 0; i < r->f.njumps; i++) {
        const Jump *j = &r->f.jumps[i];
        const uint32_t circle = r->circle[j->to];
        if (j->runs && !j->threads && circle && r->circle[j->from] == circle && j->nested > longest[circle]) longest[circle] = j->nested;
    }
    for (uint32_t b = 1; b <= n; b++)
        if (r->circle[b] == b) inside[b] = !longest[b] ? 0 : r->f.levels[b] ? times_or_max(longest[b], r->f.levels[b]) : INT64_MAX;
    /* A way that goes through no circle twice is no longer than n. */
    for (uint32_t b = 0; b <= n; b++) r->depth[b] = r->failed && b ? INT64_MAX : inside[r->circle[b]];
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < r->f.njumps; i++) {
            const Jump *j = &r->f.jumps[i];
            const uint32_t to = r->circle[j->to];
            int64_t depth;
            if (!j->runs) continue;
            if (j->threads) depth = plus_or_max(1, inside[to]);
            else if ((to && to == r->circle[j->from]) || r->depth[j->from] == INT64_MAX) depth = r->depth[j->from];
            else depth = plus_or_max(r->depth[j->from], plus_or_max(j->nested, inside[to]));
            if (depth > r->depth[j->to]) r->depth[j->to] = depth, again = true;
        }
    }
    /* What a block calls that was walked right where it stands counted for the block
     * around it, so its own depth goes no further. */
    int64_t *own = get((size_t)n + 1, sizeof *own);
    memcpy(own, r->depth, ((size_t)n + 1) * sizeof *own);
    for (uint32_t i = 0; i < r->f.njumps; i++) {
        const Jump *j = &r->f.jumps[i];
        const int64_t depth = plus_or_max(own[j->from], j->nested);
        if (!j->runs && depth > r->depth[j->to]) r->depth[j->to] = depth;
    }
    free(own);
    free(longest);
    free(inside);
}

/* Finds the cells that can be C variables. */
static bool uses_a_cell(uint8_t kind) {
    return kind == OP_GET || kind == OP_SET || kind == OP_CLEAR || kind == OP_MOVE_CELL || kind == OP_MLOOP_END ||
           kind == OP_WRITE_CELL || kind == OP_PRINT_CELL || kind == OP_LINE_CELL || kind == OP_NUMBER_CELL ||
           (kind >= OP_MAIN_GET && kind <= OP_MAIN_ADD);
}
/* On which tapes an operation uses its cell. */
static uint8_t tapes_of(const Ranges *r, uint32_t at) { return r->f.on[at] ? r->f.on[at] : MAIN | THREAD; }
static bool uses_one_of(const Ranges *r, uint32_t at, Range cells, uint8_t tapes) {
    return uses_a_cell(r->p->ops[at].kind) && r->f.uses[at].any && tapes_of(r, at) & tapes && meet(r, r->f.uses[at], cells);
}
/* Finds those among the cells that can get any value, as far as the ranges tell, that only
 * get numbers from 0 on with up to 64 bits. If all fit in a small number, the cell is as
 * good as the others. It begins with the best for all of them, and what does not hold then
 * is no longer counted on. */
static void find_own_bits(Ranges *r) {
    const Program *p = r->p;
    for (int n = 0; n < r->nown; n++) r->own_bits[n] = 62;
    for (size_t i = 0; r->start && i < r->start->ncells; i++)
        for (int n = 0; n < r->nown; n++) {
            const Val v = r->start->cells[i].v;
            if (r->own[n] == r->start->cells[i].pos && !(val_is_small(v) && val_small(v) >= 0)) r->own_bits[n] = -1;
        }
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < p->nops; i++) {
            const int n = (int)r->owner[i] - 1;
            if (p->ops[i].kind != OP_SET || n < 0 || !r->own_any[n] || r->own_bits[n] < 0) continue;
            int work = 1000;
            const int bits = bits_of(r, i, 0, &work);
            if (bits >= 0 && bits <= r->own_bits[n]) continue;
            r->own_bits[n] = bits < 0 || bits > 64 ? -1 : 64;
            again = true;
        }
    }
}
/* Do all cells of the tape only get numbers from 0 on with up to 64 bits, and some of them
 * more than a small one? As above, that is counted on until something is against it. */
static bool are_words(const Ranges *r) {
    const Program *p = r->p;
    if (r->cells[0].bits < 64) return false;
    for (uint32_t i = 0; i < p->nops; i++)
        if (p->ops[i].kind == OP_THREADS || (p->ops[i].kind >= OP_MAIN_GET && p->ops[i].kind <= OP_MAIN_ADD)) return false;
    for (size_t i = 0; r->start && i < r->start->ncells; i++)
        if (val_is_neg(r->start->cells[i].v) || val_bit_len(r->start->cells[i].v) > 64) return false;
    bool some = false;
    for (uint32_t i = 0; i < r->f.nputs; i++) {
        const Put *put = &r->f.puts[i];
        if (r->owner[put->at] || (is_small(put->what) && above(put->what, -1))) continue;
        int work = 1000;
        const int bits = p->ops[put->at].kind == OP_SET ? bits_of(r, put->at, 0, &work) : -1;
        if (bits < 0 || bits > 64) return false;
        some = true;
    }
    return some;
}
static void find_words(Ranges *r) {
    if (r->failed) return;
    r->words = true;
    find_own_bits(r);
    r->words = are_words(r);
    if (!r->words) find_own_bits(r);
    for (int n = 0; n < r->nown; n++) r->own_any[n] &= r->own_bits[n] != 62;
}

/* That a thread has something in a cell of its tape does not matter for the main one, and
 * the other way around. */
static void find_own(Ranges *r) {
    const Program *p = r->p;
    if (r->failed) return;
    for (uint32_t i = 0; i < p->nops && r->nown < OWN_MOST; i++) {
        Range at = r->f.uses[i];
        if (p->ops[i].kind != OP_GET && p->ops[i].kind != OP_SET) continue;
        if (r->owner[i] || !at.any || !is_one(at)) continue;
        uint8_t tapes = tapes_of(r, i);
        for (uint32_t k = 0; k < p->nops && tapes != (MAIN | THREAD); k++)
            if (uses_one_of(r, k, at, tapes)) tapes |= tapes_of(r, k);
        bool good = true;
        for (uint32_t k = 0; k < p->nops && good; k++) {
            const uint8_t kind = p->ops[k].kind;
            if (uses_one_of(r, k, at, tapes)) good = is_one(r->f.uses[k]) && (kind == OP_GET || kind == OP_SET || kind == OP_MLOOP_END);
        }
        if (!good) continue;
        bool any = false;
        for (uint32_t k = 0; k < r->nstores + r->nheld && !any; k++)
            if (r->tapes[k] & tapes && r->where[0][k].any && (k < r->nstores ? meet(r, r->where[0][k], at) : touch(r->where[0][k], at)))
                any = !is_small(r->what[0][k]);
        int own = 0;
        while (own < r->nown && r->own[own] != at.hi.k) own++; /* the other tape may have it already */
        r->own[own] = at.hi.k;
        r->own_on[own] |= tapes;
        r->own_any[own] |= any;
        if (own == r->nown) r->nown++;
        for (uint32_t k = 0; k < p->nops; k++) /* the end of a loop can come before the first g or s */
            if (uses_one_of(r, k, at, tapes)) r->owner[k] = (uint8_t)(own + 1);
    }
}

/* Does an operation that stores in a cell do that on the main tape, or on that of a thread? */
static bool puts_on(const Ranges *r, uint32_t at, bool thread) {
    const uint8_t kind = r->p->ops[at].kind;
    return kind == OP_MAIN_SET || kind == OP_MAIN_ADD ? !thread : tapes_of(r, at) & (thread ? THREAD : MAIN);
}
/* Is it a store that adds a number to what the same cell had, such as g1+s or a D? Then *by
 * is how much that is at most. */
static bool adds_there(const Ranges *r, const Put *put, int64_t *by) {
    const Program *p = r->p;
    uint32_t at = put->at;
    if (p->ops[at].kind == OP_MAIN_ADD) {
        *by = most(put->grows);
        return true;
    }
    if (p->ops[at].kind != OP_SET) return false;
    __int128 sum = 0;
    for (; at && p->ops[at - 1].kind != OP_GET; at--) {
        const uint8_t kind = p->ops[at - 1].kind;
        if (kind == OP_DUP) continue;
        if ((kind != OP_ADD && kind != OP_SUB) || at < 2 || p->ops[at - 2].kind != OP_PUSH) return false;
        const Val n = p->lits[p->ops[at - 2].arg];
        if (!val_is_small(n)) return false;
        sum += kind == OP_ADD ? val_small(n) : -val_small(n);
        at--;
    }
    if (!at || (r->start && r->start->at >= at && r->start->at <= put->at) || sum > INT64_MAX) return false;
    *by = sum > 0 ? (int64_t)sum : 0;
    return true;
}
/* A cell that is a C variable, for the main program. */
static bool starts_as_own(const Ranges *r, int64_t pos) {
    for (int k = 0; k < r->nown; k++)
        if (r->own[k] == pos && r->own_on[k] & MAIN) return true;
    return false;
}
/* What a store may add to the highest cell, all in all. */
static __int128 grows_by(const Put *put, int64_t by, const int64_t *calls) {
    return by > 0 ? (__int128)by * times_or_max(put->runs, calls[put->root]) : 0;
}
/* Does every number that the program stores on a tape fit in cells of this
 * many bits? A cell has the low bits of a Val, which is twice the number. A
 * store may put in more than that at first sight, such as one that adds 1 to a
 * cell. Then no cell can get higher than the other stores do, and that much for
 * each time it runs. If it only adds to the cell where it stores, these are the others
 * on the same tape, and a thread begins with a new one. If not, they are all
 * others anywhere, those in cells that are C variables too. */
static bool cells_fit(Ranges *r, int64_t *const calls[2], bool thread, int bits) {
    const size_t nstart = r->start ? r->start->ncells : 0;
    bool sign = false, anywhere = false;
    for (uint32_t i = 0; i < r->f.nputs; i++) {
        const Put *put = &r->f.puts[i];
        sign |= puts_on(r, put->at, thread) && !r->owner[put->at] && most(put->what.neg) > 0;
    }
    for (size_t i = 0; i < nstart && !thread; i++) sign |= val_is_neg(r->start->cells[i].v) && !starts_as_own(r, r->start->cells[i].pos);
    const int64_t end = INT64_C(1) << (bits - 1 - sign);
    int64_t low = 0, high = 0, by;
    __int128 grown = 0;
    for (size_t i = 0; i < nstart && !thread; i++) {
        const Cell *c = &r->start->cells[i];
        if (starts_as_own(r, c->pos)) continue;
        if (!val_is_small(c->v)) return false;
        low = val_small(c->v) < low ? val_small(c->v) : low;
        high = val_small(c->v) > high ? val_small(c->v) : high;
    }
    for (uint32_t i = 0; i < r->f.nputs; i++) {
        const Put *put = &r->f.puts[i];
        if (!puts_on(r, put->at, thread) || r->owner[put->at]) continue;
        const int64_t hi = most(put->what.hi), neg = most(put->what.neg);
        if (neg > end) return false;
        if (-neg < low) low = -neg;
        if (hi < end) high = hi > high ? hi : high;
        else if (adds_there(r, put, &by)) grown += grows_by(put, by, calls[thread]);
        else anywhere = true;
        if (grown >= end) return false;
    }
    for (size_t i = 0; i < nstart && anywhere; i++) {
        const Val v = r->start->cells[i].v;
        if (!val_is_small(v) && !val_is_neg(v)) return false;
        if (val_is_small(v) && val_small(v) > high) high = val_small(v);
    }
    if (anywhere) grown = 0;
    for (uint32_t i = 0; i < r->f.nputs && anywhere; i++) {
        const Put *put = &r->f.puts[i];
        const int64_t hi = most(put->what.hi);
        if (hi < end) high = hi > high ? hi : high;
        else grown += grows_by(put, most(put->grows), calls[0]);
        if (grown >= end) return false;
    }
    if (-low > end || high + grown >= end) return false;
    r->cells[thread] = (Cells){bits, low, high + (int64_t)grown};
    return true;
}
static void find_sizes(Ranges *r) {
    r->cells[0] = r->cells[1] = (Cells){.bits = 64};
    if (r->failed) return;
    int64_t *const calls[2] = {count_calls(r, false), count_calls(r, true)};
    for (int thread = 0; thread < 2; thread++)
        for (int bits = 32; bits >= 8 && cells_fit(r, calls, thread, bits);) bits /= 2;
    free(calls[0]), free(calls[1]);

    /* Code that runs on both kinds of tape finds the same cells on both. */
    bool shared = false;
    for (uint32_t i = 0; i < r->p->nops; i++) {
        const uint8_t kind = r->p->ops[i].kind;
        shared |= r->f.on[i] == (MAIN | THREAD) && uses_a_cell(kind) && !(kind >= OP_MAIN_GET && kind <= OP_MAIN_ADD);
    }
    if (!shared) return;
    const Cells a = r->cells[0], b = r->cells[1];
    Cells c = {a.bits > b.bits ? a.bits : b.bits, a.low < b.low ? a.low : b.low, a.high > b.high ? a.high : b.high};
    while (c.bits < 64 && (-c.low > INT64_C(1) << (c.bits - 1 - (c.low < 0)) || c.high >= INT64_C(1) << (c.bits - 1 - (c.low < 0)))) c.bits *= 2;
    r->cells[0] = r->cells[1] = c;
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

static Ranges *find(const Program *p, const BlockEffect *effect, const Start *start, const int64_t *apart, int napart) {
    Ranges *r = get(1, sizeof *r);
    if (napart) memcpy(r->apart, apart, (size_t)napart * sizeof *apart);
    r->napart = napart;
    r->tested = get((size_t)p->nops + 1, 1);
    r->p = p;
    r->start = start;
    r->effect = get((size_t)p->nblocks + 1, sizeof *effect);
    memcpy(r->effect, effect, ((size_t)p->nblocks + 1) * sizeof *effect);
    r->f = new_found(p);
    r->sides = get((size_t)p->nblocks + 1, 1);
    r->tapes = get((size_t)p->nops + 1 + HELD_MOST, 1);
    r->sides[0] = MAIN;
    r->reads = get((size_t)p->nblocks + 1, sizeof *r->reads);
    r->again = get((size_t)p->nblocks + 1, sizeof *r->again);
    r->times = get((size_t)p->nops + 1 + HELD_MOST, sizeof *r->times);
    r->owner = get((size_t)p->nops + 1, sizeof *r->owner);
    r->bits = get((size_t)p->nops + 1, sizeof *r->bits);
    for (uint32_t i = 0; i < p->nops; i++) {
        int work = 200;
        r->bits[i] = makes(p->ops[i].kind) ? (uint8_t)bits_of(r, i + 1, 0, &work) : 255;
    }
    r->active = get((size_t)p->nblocks + 1, 1);
    r->depth = get((size_t)p->nblocks + 1, sizeof *r->depth);
    r->circle = get((size_t)p->nblocks + 1, sizeof *r->circle);
    r->place = get((size_t)p->nblocks + 1, 1);
    r->no_levels = get((size_t)p->nblocks + 1, 1);
    r->tries = get((size_t)p->nblocks + 1, 1);
    r->stores = get((size_t)p->nops + 1, sizeof *r->stores);
    for (uint32_t i = 0; i < p->nops; i++) {
        uint8_t kind = p->ops[i].kind;
        if (kind == OP_SET || kind == OP_LINE_CELL || kind == OP_NUMBER_CELL || kind == OP_MAIN_SET || kind == OP_MAIN_ADD)
            r->stores[r->nstores++] = i;
    }
    memset(r->tapes + r->nstores, MAIN, HELD_MOST);
    for (int k = 0; k < 2; k++) {
        r->entry[k] = get((size_t)p->nblocks + 1, sizeof(State *));
        r->leave[k] = get((size_t)p->nblocks + 1, sizeof(State *));
        r->where[k] = get((size_t)r->nstores + 1 + HELD_MOST, sizeof(Range));
        r->what[k] = get((size_t)r->nstores + 1 + HELD_MOST, sizeof(Range));
        keep_start(r, k);
    }
    r->limit = napart ? 8000000 : 3000000;
    r->spare = 150000;
    r->level_work = 60000;
    r->failed = p->nblocks > 400 || p->nops > 20000;
    r->calls = get(r->failed ? 1 : ((size_t)p->nblocks + 1) * (p->nblocks + 1), 1);
    find_ends(r);
    find_cells(r);

    bool again = true, all = true;
    for (int round = 0; again && !r->failed; round++) {
        if (round > 200) r->failed = true; /* most are about a few blocks, and r->limit is for the work */
        all = run_all(r, all);
        again = r->changed || !all; /* the last one is about the whole program */
        all = true;
        for (uint32_t n = 0; n <= p->nblocks; n++) all &= !r->again[n] || (n && !r->entry[0][n]);
        if (r->new_circles) {
            /* What a circle gets from outside of it is kept apart from the calls in it. */
            uint32_t *was = r->circle;
            r->new_circles = false;
            r->circle = get((size_t)p->nblocks + 1, sizeof *r->circle);
            find_circles(r);
            if (memcmp(was, r->circle, ((size_t)p->nblocks + 1) * sizeof *was)) start_over(r, 0), again = true;
            free(was);
        }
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
        run_all(r, true);
        exchange(r);
        r->mode = VERIFY;
        if (!r->failed) run_all(r, true);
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
    find_sizes(r);
    find_words(r);
    find_depths(r);

    const int64_t limit = window_limit(r);
    for (int thread = 0; thread < 2 && !r->failed && !r->f.clears; thread++) {
        int64_t most_used = -PPMP_BELOW;
        for (uint32_t i = 0; i < p->nops; i++)
            if ((r->f.seen[i] & FACT_CELL) && !r->owner[i] && r->f.on[i] & (thread ? THREAD : MAIN) && r->f.top[i] >= most_used && r->f.top[i] < limit)
                most_used = r->f.top[i] > 0 ? r->f.top[i] : 0;
        r->window[thread] = most_used < 0 ? 0 : (uint32_t)most_used + 1;
    }
    for (int thread = 0; thread < 2; thread++) r->room[thread] = find_room(r, thread);
    r->small_cells = r->cells[0].bits < 64 && r->cells[1].bits < 64;
    return r;
}

Ranges *ranges_find(const Program *p, const BlockEffect *effect, const Start *start) { return find(p, effect, start, NULL, 0); }

/* Does it look like this operation, which computes where it goes, gets to the cell? */
static bool will_get_to(const Ranges *r, uint32_t at, int64_t cell) {
    const Range where = r->f.uses[at];
    if (!is_none(where.hi) && !is_none(where.neg) && most(where.hi) - -(__int128)most(where.neg) < 64) return true; /* a small table */
    /* A loop most likely goes on upwards from where it begins. */
    const Exact *e = &r->f.exact[at];
    if (e->n > 4) return cell >= e->low && cell < e->high + 64;
    for (int i = 0; i < e->n; i++)
        if (cell >= e->pos[i] && cell < e->pos[i] + 64) return true;
    return false;
}

/* A cell that a program gives a name, as in 5tg, could be a C variable, but often there is
 * also an operation that computes where it goes, and nobody can say that it never gets to
 * that cell. The program can count on it, and look each time. As far as that holds, what
 * the others store has nothing to do with these cells, so more is known about all numbers
 * too. */
Ranges *ranges_find_apart(const Ranges *plain, bool *tests) {
    const Program *p = plain->p;
    int64_t cells[OWN_MOST];
    int n = 0;
    if (plain->failed) return NULL;
    for (uint32_t i = 0; i < p->nops; i++) {
        const uint8_t kind = p->ops[i].kind;
        if (kind == OP_THREADS || (kind >= OP_MAIN_GET && kind <= OP_MAIN_ADD)) return NULL;
    }
    for (uint32_t i = 0; i < p->nops && n + plain->nown < OWN_MOST; i++) {
        const Range at = plain->f.uses[i];
        if ((p->ops[i].kind != OP_GET && p->ops[i].kind != OP_SET) || plain->owner[i] || !at.any || !is_one(at)) continue;
        const int64_t cell = at.hi.k;
        bool good = true, read = false, written = plain->start;
        for (int k = 0; k < n; k++) good &= cells[k] != cell;
        for (uint32_t k = 0; k < p->nops && good; k++) {
            const uint8_t kind = p->ops[k].kind;
            if (!uses_a_cell(kind) || !plain->f.uses[k].any || !touch(plain->f.uses[k], at)) continue;
            good = (kind == OP_GET || kind == OP_SET || kind == OP_MLOOP_END) && (is_one(plain->f.uses[k]) || !will_get_to(plain, k, cell));
            if (is_one(plain->f.uses[k])) *(kind == OP_SET ? &written : &read) = true;
        }
        /* One that it only reads is most likely written by an operation that computes where. */
        if (good && read && written) cells[n++] = cell;
    }
    if (!n) return NULL;

    Ranges *r = find(p, plain->effect, plain->start, cells, n);
    bool good = !r->failed;
    *tests = false;
    for (uint32_t i = 0; i < p->nops && good; i++) {
        const uint8_t kind = p->ops[i].kind;
        const Range at = r->f.uses[i];
        if ((!uses_a_cell(kind) && kind != OP_MLOOP) || !at.any || is_one(at)) continue;
        for (int k = 0; k < n && !r->tested[i]; k++) r->tested[i] = touch(at, from_to(cells[k], cells[k]));
        *tests |= r->tested[i];
        if (r->tested[i]) good = kind == OP_GET || kind == OP_SET || kind == OP_MLOOP_END || kind == OP_MLOOP;
    }
    /* What was collected about a store has to agree with where it was found to go. */
    for (uint32_t i = 0; i < r->nstores && good; i++) {
        const Range at = r->f.uses[r->stores[i]], where = r->where[0][i];
        if (at.any) good = where.any && is_one(where) == is_one(at);
    }
    /* All that is off the tape for the other one has to be so here, since that says what
     * the cells of the tape have. */
    for (int k = 0; k < plain->nown && good; k++) {
        good = false;
        for (int j = 0; j < r->nown; j++) good |= r->own[j] == plain->own[k];
    }
    if (!good || r->nown == plain->nown) {
        ranges_free(r);
        return NULL;
    }
    return r;
}

void ranges_share(Ranges *a, Ranges *b) {
    b->words = a->words;
    for (int thread = 0; thread < 2; thread++) {
        b->cells[thread] = a->cells[thread];
        a->window[thread] = b->window[thread] = a->window[thread] > b->window[thread] ? a->window[thread] : b->window[thread];
        a->room[thread] = b->room[thread] = a->room[thread] > b->room[thread] ? a->room[thread] : b->room[thread];
    }
}

bool ranges_tested(const Ranges *r, uint32_t at) { return r && r->tested[at]; }
int ranges_set_apart(const Ranges *r) { return r ? r->napart : 0; }
int64_t ranges_apart_cell(const Ranges *r, int n) { return r->apart[n]; }

void ranges_free(Ranges *r) {
    for (int k = 0; k < 2; k++) {
        start_over(r, k);
        free(r->entry[k]), free(r->leave[k]), free(r->where[k]), free(r->what[k]);
    }
    free_found(&r->f);
    free(r->reads), free(r->again), free(r->sides), free(r->tapes), free(r->calls), free(r->circle), free(r->place), free(r->no_levels), free(r->tries);
    free(r->effect), free(r->tested), free(r->active), free(r->depth), free(r->owner), free(r->bits), free(r->times), free(r->stores), free(r->ends);
    free(r);
}

bool ranges_fact(const Ranges *r, uint32_t at, Fact fact) {
    if (fact == FACT_CELL && (r->small_cells || ranges_cells_at(r, at)->bits < 64)) return true;
    return !r->failed && (r->f.seen[at] & fact) && !(r->f.bad[at] & fact);
}
bool ranges_no_sum(const Ranges *r, uint32_t at) {
    for (uint32_t i = 0; i < r->nstores; i++)
        if (r->p->ops[r->stores[i]].kind == OP_MAIN_ADD && (r->failed || (r->where[0][i].any && touch(r->where[0][i], r->f.uses[at])))) return false;
    return true;
}
static bool always(const Ranges *r, Range x, int64_t *n) {
    if (r->failed || !x.any || !is_one(x) || !is_small(x)) return false;
    *n = x.hi.k;
    return true;
}
bool ranges_always(const Ranges *r, uint32_t at, int64_t *n) { return always(r, r->f.made[at], n); }
int64_t ranges_largest(const Ranges *r, uint32_t at) {
    const Range all = r->f.made[at];
    if (r->failed || !all.any || !is_small(all)) return INT64_MAX;
    return most(all.hi) > most(all.neg) ? most(all.hi) : most(all.neg);
}
bool ranges_always_with(const Ranges *r, uint32_t at, int64_t *n) { return !by_constant(r->p, at) && always(r, r->f.with[at], n); }
Nearness ranges_near(const Ranges *r, uint32_t at) {
    if (!r || r->failed || !by_constant(r->p, at) || r->p->ops[at].kind != OP_MOD) return FAR;
    const Range x = r->f.with[at];
    const Val by = r->p->lits[r->p->ops[at - 1].arg];
    if (!x.any || !is_small(x) || !val_is_small(by) || val_small(by) < 1) return FAR;
    const int64_t n = val_small(by), high = most(x.hi), low = most(x.neg);
    if ((n & (n - 1)) == 0 || low > n || high - n >= n) return FAR;
    return low <= 0 ? high < n ? NEAR : NEAR_ABOVE : high < n ? NEAR_BELOW : NEAR_BOTH;
}
bool ranges_too_long(const Ranges *r, uint32_t at) {
    if (r->failed || !by_constant(r->p, at) || r->p->ops[at].kind != OP_MUL) return false;
    const Range x = r->f.with[at];
    const Val by = r->p->lits[r->p->ops[at - 1].arg];
    if (!x.any || !is_small(x) || !above(x, -1) || val_is_neg(by)) return false;
    return !val_is_small(by) || (__int128)most(x.hi) * val_small(by) >> 63;
}
bool ranges_in_window(const Ranges *r, uint32_t at) {
    if (r->failed || !(r->f.seen[at] & FACT_CELL)) return false;
    for (int thread = 0; thread < 2; thread++)
        if (r->f.on[at] & (thread ? THREAD : MAIN) && (!r->window[thread] || r->f.top[at] >= (int64_t)r->window[thread])) return false;
    return true;
}
bool ranges_window_is_there(const Ranges *r, uint32_t at) {
    return !(r->f.on[at] & MAIN && r->window[0] > PPMP_SURE) && !(r->f.on[at] & THREAD && r->window[1] > PPMP_SURE);
}
uint32_t ranges_window(const Ranges *r, bool thread) { return r->window[thread]; }

uint32_t ranges_room(const Ranges *r, uint32_t at) {
    if (r->failed) return r->room[0];
    uint32_t room = UINT32_MAX;
    for (int thread = 0; thread < 2; thread++)
        if (r->f.on[at] & (thread ? THREAD : MAIN) && r->room[thread] < room) room = r->room[thread];
    /* It is no use for a row that goes on far beyond. */
    const Range mp = r->f.uses[at];
    const int64_t hi = most(mp.hi), neg = most(mp.neg), far = INT64_C(1) << 48;
    if (!mp.any || -neg >= (int64_t)room || hi < -PPMP_BELOW) return 0;
    return (hi >= (int64_t)room && hi < far) || (neg > PPMP_BELOW && neg < far) ? 0 : room;
}
int64_t ranges_answers(const Ranges *r) {
    if (r->failed) return INT64_MAX;
    int64_t all = 0, *calls = count_calls(r, false);
    for (uint32_t b = 0; b <= r->p->nblocks; b++)
        if (r->f.answers[b]) all = plus_or_max(all, times_or_max(calls[b], r->f.answers[b]));
    free(calls);
    return all;
}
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
bool ranges_owned_any(const Ranges *r, int n) { return r->own_any[n]; }
bool ranges_owned_word(const Ranges *r, int n) { return r->own_any[n] && r->own_bits[n] == 64; }
int ranges_owner(const Ranges *r, uint32_t at) { return r ? (int)r->owner[at] - 1 : -1; }
bool ranges_owned_by(const Ranges *r, int n, bool thread) { return r->own_on[n] & (thread ? THREAD : MAIN); }
uint8_t ranges_run_by(const Ranges *r, uint32_t at) { return r->failed ? MAIN | THREAD : tapes_of(r, at); }
bool ranges_owned_at(const Ranges *r, int n, uint32_t at) { return r->own_on[n] & ranges_run_by(r, at); }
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
void ranges_stored_by(const Ranges *r, uint32_t block, int64_t *low, int64_t *high) {
    *low = INT64_MIN, *high = INT64_MAX;
    if (!r || r->failed) return;
    const Program *p = r->p;
    uint8_t *reached = get((size_t)p->nblocks + 1, 1);
    reached[block] = 1;
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < r->f.njumps; i++) {
            const Jump *j = &r->f.jumps[i];
            if (reached[j->from] && !reached[j->to]) reached[j->to] = 1, again = true;
        }
    }
    Range all = {0};
    uint32_t next = 0;
    int64_t own;
    uint32_t *around = get((size_t)p->nblocks + 1, sizeof *around); /* the blocks that operation i stands in */
    int n = 0;
    for (uint32_t i = 0; i < p->nops && next < r->nstores; i++) {
        const Op *op = &p->ops[i];
        if (op->kind == OP_BLOCK) around[n++] = op->arg;
        if (op->kind == OP_RETURN) n--;
        if (r->stores[next] != i) continue;
        const Range where = r->where[0][next++];
        if (n && reached[around[n - 1]] && where.any && op->kind != OP_MAIN_SET && op->kind != OP_MAIN_ADD && !ranges_own(r, i, &own)) all = both(all, where);
    }
    free(around);
    free(reached);
    if (!all.any) *low = 0, *high = -1;
    else {
        if (!is_none(all.neg)) *low = -most(all.neg);
        if (!is_none(all.hi)) *high = most(all.hi);
    }
}
int64_t ranges_depth(const Ranges *r, uint32_t block) { return r->depth[block]; }
bool ranges_words(const Ranges *r) { return r && r->words; }
const Cells *ranges_cells(const Ranges *r, bool thread) { return &r->cells[thread]; }
const Cells *ranges_cells_at(const Ranges *r, uint32_t at) {
    const uint8_t kind = r->p->ops[at].kind;
    return &r->cells[r->f.on[at] == THREAD && !(kind >= OP_MAIN_GET && kind <= OP_MAIN_ADD)];
}
bool ranges_widen(Ranges *r) {
    if (r->cells[1].bits != 16 || r->cells[0].bits == 16) return false;
    for (uint32_t i = 0; i < r->p->nops; i++)
        if (r->f.on[i] & THREAD && !r->owner[i] && r->f.top[i] >= 4096) return false;
    r->cells[1].bits = 32;
    return true;
}
int64_t ranges_span(const Ranges *r, uint32_t at) {
    const Range uses = r->f.uses[at];
    const int64_t hi = most(uses.hi), neg = most(uses.neg);
    int64_t span;
    return r->failed || !uses.any || __builtin_add_overflow(hi, neg, &span) || span == INT64_MAX ? INT64_MAX : span + 1;
}
