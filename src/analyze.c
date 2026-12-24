/* The memory analysis.
 *
 * The program is run once on abstract values. A value is either a known
 * small number or a node that records how it was made. The state holds the
 * top of the stack, the position of MP and the cells whose contents are
 * known, each as far as they can be known. Stack height and MP are kept as
 * a base and an offset: two heights can be compared when they have the same
 * base, and a new base is made whenever a height stops being known.
 *
 * Calls to a known block are followed into the block. A loop is first run
 * pass by pass for as long as its test comes out as a known number, which
 * gives the number of passes when it ends. Otherwise the state at the start
 * of a pass is widened until it covers every later pass, and one pass from
 * that state shows what a pass does: how far it moves the stack height and
 * MP, whether it stores into new cells, and how each value that changes was
 * made from its old self.
 *
 * Anything the analysis cannot follow ends as the answer "unknown", never
 * as a warning. */
#include "analyze.h"

#include <stdlib.h>
#include <string.h>

enum {
    WIN_MAX = 1024,       /* stack values followed, counted from the top */
    FACTS_MAX = 128,      /* cells followed */
    ITER_MAX = 16,        /* rounds before a loop or block must have settled */
    DEPTH_MAX = 200,      /* loops and calls inside each other */
    NODE_DEPTH_MAX = 400, /* operations a value is followed through */
    EXTEND_MAX = 64,      /* how deep a loop's start state reaches down */
    UNROLL_PASSES = 10000 /* passes of one loop run one by one */
};
#define STEP_BUDGET 4000000u
#define UNROLL_BUDGET 1000000u

enum { MEM_BOUNDED, MEM_UNKNOWN, MEM_GROWS };

/* ------------------------------------------------------------------ */
/* Values                                                              */
/* ------------------------------------------------------------------ */

typedef struct Node Node;

/* The number k if n is NULL, else the value n stands for. */
typedef struct AV {
    Node *n;
    int64_t k;
} AV;

enum {
    N_SYM,   /* nothing is known about it */
    N_OP,    /* a result of the operation `op` on a and b */
    N_NZ,    /* the value a, known not to be 0 */
    N_MERGE, /* a or b, depending on the path taken */
    N_PHI,   /* a value at the start of a pass: a before, b after a pass */
    N_MP     /* the position a.k cells past the base b.k */
};

struct Node {
    uint8_t kind;
    uint8_t op;      /* N_OP: the OpKind */
    uint8_t out;     /* N_OP: which of its results. N_PHI: 1 for a cell */
    bool nonzero;
    uint16_t depth;
    uint8_t g_deg;   /* what grow() found, valid while mark is the epoch */
    bool g_slow;
    uint32_t mark;
    AV a, b;
};

enum { CHUNK = 2048 };
typedef struct Chunk {
    struct Chunk *next;
    uint32_t n;
    Node nodes[CHUNK];
} Chunk;

/* Why a stack height or a position of MP is not known. */
enum {
    W_START, W_ALONE, W_CALL, W_MOVE, W_GOTO, W_MOVE_CELL, W_IF, W_IF_ELSE,
    W_LOOP, W_ROUNDS, W_RECURSION, W_DEEP, W_BUDGET, W_TANGLED
};
typedef struct Why {
    uint8_t kind;
    uint32_t op;
} Why;

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

typedef struct Fact {
    uint32_t base;
    int64_t off;
    AV v;
} Fact;

typedef struct State {
    bool dead; /* nothing gets here */

    /* The stack: its height as a base and an offset, the lowest height
     * touched, and the values known at the top. */
    uint32_t hbase;
    int64_t hoff, hmin;
    bool floor; /* the window is the whole stack */
    AV *win;
    uint32_t n, cap;

    /* The tape: where MP is, and the cells whose value is known. With
     * rest_zero, every cell without a fact on base 0 holds 0. */
    uint32_t mbase;
    int64_t moff;
    Fact *facts;
    uint32_t nfacts, facts_cap, evict;
    bool rest_zero;

    uint32_t fills;  /* stores into cells the pass had not looked at */
    uint32_t maybe;  /* stores into cells that may or may not be in use */
    uint32_t maps;   /* stores in the map under keys that may be new, or by a thread on the main tape */
    uint32_t writes; /* stores of any kind */
} State;

/* What a loop or block was found to do. */
enum {
    R_NONE,
    R_SAME,       /* bounded: height and MP end where they started */
    R_RUNS,       /* bounded: runs a times */
    R_RUNS_MOST,  /* bounded: runs at most a times */
    R_RUNS_KNOWN, /* bounded: the count is known, and differs between visits */
    R_STUCK,      /* bounded: a pass never reaches the end */
    R_VARIES,     /* bounded on every visit, in ways that differ */
    R_TAKES,      /* bounded: takes a values off the stack, moves MP by b */
    R_MOVES,      /* bounded: moves MP by b without filling cells */
    R_TALLER,     /* grows: leaves a more values on the stack */
    R_FILLS,      /* grows: stores a value and moves MP by b */
    R_SQUARE,     /* grows: a value (a: 1 in a cell) times itself (b: 1 joined) */
    R_HEIGHT,     /* unknown: the height after a pass, see why */
    R_MP,         /* unknown: MP after a pass, see why */
    R_MAYBE,      /* unknown: moves MP by b, storing in cells it read first */
    R_MAP,        /* unknown: stores in the map under keys that may be new */
    R_TANGLED,    /* unknown: it did not settle */
    R_BUDGET,     /* unknown: out of steps */
    R_CALL,       /* block, bounded: changes the height by a and MP by b */
    R_NO_RETURN,  /* block, bounded: a call never returns */
    R_TAIL_BACK,  /* block, bounded: ends by calling block a, which is running */
    R_RECURSES    /* block, grows: calls itself (through block a) with work left */
};

typedef struct Finding {
    bool seen;
    bool alone;     /* found without a path from the start of the program */
    bool loops;     /* a block that calls itself as its last step */
    uint8_t answer; /* MEM_* */
    uint8_t code;   /* R_* */
    uint8_t slow;   /* 1: a stack value grows slowly, 2: a cell does */
    uint8_t why;    /* W_*, for R_HEIGHT and R_MP */
    uint32_t why_op;
    int64_t a, b;
    int64_t from; /* the pass from which it holds, if not from the first */
} Finding;

typedef struct Rec {
    uint32_t op;
    Finding f;
} Rec;

/* What a call of a block does, for the calls it makes to itself. */
enum { SUM_NEVER, SUM_KNOWN, SUM_ANY };
typedef struct Summary {
    uint8_t kind;
    int64_t dh, depth, dm;
    bool dm_known, writes, fills, maybe, maps;
} Summary;

typedef struct Frame {
    struct Frame *up;
    uint32_t block;
    bool tail;      /* the call that started it was its caller's last step */
    State re;       /* the states it calls itself from */
    bool has_re;
    bool rec;       /* one of those calls had work left to do after it */
    uint32_t via;   /* the block that made that call, or 0 for itself */
    uint32_t jumps; /* a running block that its last step called again */
    /* Where the round being run started, and whether a round that ended by
     * calling the block again left the stack height or MP somewhere else. */
    uint32_t h0base, m0base;
    int64_t h0off, m0off;
    bool tail_h, tail_m;
    Summary assumed;
} Frame;

typedef struct PhiRef {
    bool cell;
    uint32_t base;
    int64_t off;
    Node *n;
} PhiRef;

/* One visit to a loop, or to a block that calls itself. */
typedef struct Visit {
    uint32_t op;
    uint32_t hbase, mbase; /* the height and MP at the start of a pass */
    PhiRef *phis;
    uint32_t n, cap;
} Visit;

typedef struct An {
    const Program *p;
    Rt rt; /* a runtime to work out operations on known numbers with */
    Chunk *chunk;
    Node **lit; /* the node of each literal too large to be a known number */
    Why *whys;
    uint32_t nwhys, whys_cap;

    uint32_t *slot; /* for each { [ ( the index of its finding */
    Finding *find;
    uint32_t nfind;
    Rec *log; /* findings made inside a block visit that may be redone */
    uint32_t nlog, log_cap, log_mark;
    uint32_t *log_at;
    uint32_t tentative;
    bool alone;
    bool in_thread;  /* the state is that of a thread */
    bool keeps;      /* there are K or D in the program */

    Frame *frame;
    uint32_t depth;
    uint64_t steps, budget, unrolled;
    bool gave_up;

    uint32_t epoch, grow_depth;
    uint8_t grow_join;
} An;

static void *xalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t size) {
    p = realloc(p, size ? size : 1);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

static AV K(int64_t k) {
    AV v = {NULL, k};
    return v;
}
static AV V(Node *n) {
    AV v = {n, 0};
    return v;
}
static bool is_const(AV v) { return !v.n; }
static bool is_zero(AV v) { return !v.n && v.k == 0; }
static bool nz(AV v) { return v.n ? v.n->nonzero : v.k != 0; }
static bool same(AV a, AV b) { return a.n == b.n && (a.n || a.k == b.k); }
static bool is_small(int64_t k) { return k >= VAL_SMALL_MIN && k <= VAL_SMALL_MAX; }

static Node *node(An *an, uint8_t kind, AV a, AV b) {
    unsigned da = a.n ? a.n->depth : 0, db = b.n ? b.n->depth : 0;
    unsigned d = 1 + (da > db ? da : db);
    if (!an->chunk || an->chunk->n == CHUNK) {
        Chunk *c = xalloc(sizeof *c);
        c->next = an->chunk;
        c->n = 0;
        an->chunk = c;
    }
    Node *n = &an->chunk->nodes[an->chunk->n++];
    memset(n, 0, sizeof *n);
    if (d > NODE_DEPTH_MAX) {
        /* Too long a chain to follow: start again from an unknown value. */
        kind = N_SYM;
        a = b = K(0);
        d = 1;
    }
    n->kind = kind;
    n->a = a;
    n->b = b;
    n->depth = (uint16_t)d;
    return n;
}

static AV sym(An *an, bool nonzero) {
    Node *n = node(an, N_SYM, K(0), K(0));
    n->nonzero = nonzero;
    return V(n);
}

static AV merge(An *an, AV a, AV b) {
    Node *n = node(an, N_MERGE, a, b);
    n->nonzero = nz(a) && nz(b);
    return V(n);
}

static uint32_t base_new(An *an, uint8_t kind, uint32_t op) {
    if (an->nwhys == an->whys_cap) {
        an->whys_cap = an->whys_cap ? an->whys_cap * 2 : 64;
        an->whys = xrealloc(an->whys, an->whys_cap * sizeof *an->whys);
    }
    an->whys[an->nwhys].kind = kind;
    an->whys[an->nwhys].op = op;
    return an->nwhys++;
}

/* ------------------------------------------------------------------ */
/* States                                                              */
/* ------------------------------------------------------------------ */

static void st_dead(State *S) {
    memset(S, 0, sizeof *S);
    S->dead = true;
}

static void st_free(State *S) {
    free(S->win);
    free(S->facts);
    st_dead(S);
}

/* Moves src into dst, which holds nothing. */
static void st_move(State *dst, State *src) {
    *dst = *src;
    st_dead(src);
}

static void st_copy(State *dst, const State *src) {
    *dst = *src;
    dst->win = NULL;
    dst->facts = NULL;
    dst->cap = dst->facts_cap = 0;
    if (src->dead) return;
    if (src->n) {
        dst->cap = src->n + 8;
        dst->win = xalloc(dst->cap * sizeof(AV));
        memcpy(dst->win, src->win, src->n * sizeof(AV));
    }
    if (src->nfacts) {
        dst->facts_cap = src->nfacts + 4;
        dst->facts = xalloc(dst->facts_cap * sizeof(Fact));
        memcpy(dst->facts, src->facts, src->nfacts * sizeof(Fact));
    }
}

/* A state in which nothing is known. */
static void st_unknown(An *an, State *S, uint8_t kind, uint32_t op) {
    st_free(S);
    S->dead = false;
    S->hbase = base_new(an, kind, op);
    S->mbase = base_new(an, kind, op);
}

static void win_room(State *S, uint32_t n) {
    if (n <= S->cap) return;
    S->cap = n + 16 + S->cap;
    S->win = xrealloc(S->win, S->cap * sizeof(AV));
}

/* Makes sure the top k values are in the window. False if the stack is
 * known to hold fewer, which is a runtime error: nothing gets past it. */
static bool ensure(An *an, State *S, uint32_t k) {
    if (S->dead) return false;
    if (S->hoff - (int64_t)k < S->hmin) S->hmin = S->hoff - (int64_t)k;
    if (S->n >= k) return true;
    if (S->floor) {
        st_free(S);
        return false;
    }
    uint32_t add = k - S->n;
    win_room(S, k);
    memmove(S->win + add, S->win, S->n * sizeof(AV));
    for (uint32_t i = 0; i < add; i++) S->win[i] = sym(an, false);
    S->n = k;
    return true;
}

static void push(State *S, AV v) {
    if (S->dead) return;
    if (S->n == WIN_MAX) {
        uint32_t half = WIN_MAX / 2;
        memmove(S->win, S->win + half, (WIN_MAX - half) * sizeof(AV));
        S->n -= half;
        S->floor = false;
    }
    win_room(S, S->n + 1);
    S->win[S->n++] = v;
    S->hoff++;
}

static AV pop(An *an, State *S) {
    if (!ensure(an, S, 1)) return K(0);
    S->hoff--;
    return S->win[--S->n];
}

static void new_hbase(An *an, State *S, uint8_t kind, uint32_t op) {
    S->hbase = base_new(an, kind, op);
    S->hoff = S->hmin = 0;
    S->n = 0;
    S->floor = false;
}

static void new_mbase(An *an, State *S, uint8_t kind, uint32_t op) {
    S->mbase = base_new(an, kind, op);
    S->moff = 0;
}

static Fact *fact_find(const State *S, uint32_t base, int64_t off) {
    for (uint32_t i = 0; i < S->nfacts; i++)
        if (S->facts[i].base == base && S->facts[i].off == off) return &S->facts[i];
    return NULL;
}

/* The same for a fact that the other of two paths has at i. They mostly had the
 * same facts before they parted, so that is where to look first. */
static Fact *fact_like(const State *S, uint32_t i, uint32_t base, int64_t off) {
    if (i < S->nfacts && S->facts[i].off == off && S->facts[i].base == base) return &S->facts[i];
    return fact_find(S, base, off);
}

static void fact_remove(State *S, Fact *f) { *f = S->facts[--S->nfacts]; }

static void fact_set(State *S, uint32_t base, int64_t off, AV v) {
    Fact *f = fact_find(S, base, off);
    if (!f) {
        if (S->nfacts == FACTS_MAX) {
            /* Forget a cell to make room. It can no longer count as 0. */
            f = &S->facts[S->evict++ % FACTS_MAX];
            if (f->base == 0) S->rest_zero = false;
        } else {
            if (S->nfacts == S->facts_cap) {
                S->facts_cap = S->facts_cap ? S->facts_cap * 2 : 8;
                S->facts = xrealloc(S->facts, S->facts_cap * sizeof(Fact));
            }
            f = &S->facts[S->nfacts++];
        }
        f->base = base;
        f->off = off;
    }
    f->v = v;
}

/* A store through `base` may have hit any cell known through another. */
static void kill_others(An *an, State *S, uint32_t base) {
    for (uint32_t i = S->nfacts; i-- > 0;) {
        Fact *f = &S->facts[i];
        if (f->base == base) continue;
        if (f->base == 0 && S->rest_zero) f->v = sym(an, false);
        else fact_remove(S, f);
    }
}

static AV cell_read(An *an, State *S) {
    if (S->dead) return K(0);
    Fact *f = fact_find(S, S->mbase, S->moff);
    if (f) return f->v;
    if (S->rest_zero && (S->mbase == 0 || S->nfacts == 0)) return K(0);
    AV v = sym(an, false);
    fact_set(S, S->mbase, S->moff, v);
    return v;
}

static void cell_write(An *an, State *S, AV v) {
    if (S->dead) return;
    Fact *f = fact_find(S, S->mbase, S->moff);
    S->writes++;
    if (!is_zero(v) && !(f && nz(f->v))) {
        /* A cell whose value was read first is being updated, and may well
         * be in use already. A cell stored into unseen is being filled. */
        if (f && !is_zero(f->v)) S->maybe++;
        else S->fills++;
    }
    kill_others(an, S, S->mbase);
    if (S->mbase != 0 && !is_zero(v)) S->rest_zero = false;
    if (S->mbase == 0 && S->rest_zero && is_zero(v)) {
        f = fact_find(S, 0, S->moff);
        if (f) fact_remove(S, f);
        return;
    }
    fact_set(S, S->mbase, S->moff, v);
}

/* x: clears n cells from MP, upwards or for a negative n downwards. */
static void cell_clear(An *an, State *S, AV n) {
    if (S->dead || is_zero(n)) return;
    S->writes++;
    if (!is_const(n)) {
        /* Any cell may be 0 now, and none has become anything else. */
        for (uint32_t i = 0; i < S->nfacts; i++)
            if (!is_zero(S->facts[i].v)) S->facts[i].v = sym(an, false);
        return;
    }
    int64_t lo = S->moff, hi = S->moff;
    if (n.k > 0) {
        if (__builtin_add_overflow(S->moff, n.k - 1, &hi)) hi = INT64_MAX;
    } else {
        if (__builtin_add_overflow(S->moff, n.k + 1, &lo)) lo = INT64_MIN;
    }
    for (uint32_t i = S->nfacts; i-- > 0;) {
        Fact *f = &S->facts[i];
        if (f->base == S->mbase) {
            if (f->off >= lo && f->off <= hi) f->v = K(0);
        } else if (!is_zero(f->v)) {
            f->v = sym(an, false);
        }
    }
    if (!S->rest_zero && (uint64_t)hi - (uint64_t)lo < 16)
        for (int64_t at = lo;; at++) {
            fact_set(S, S->mbase, at, K(0));
            if (at == hi) break;
        }
}

static void mp_add(State *S, int64_t k) {
    if (S->dead) return;
    if (__builtin_add_overflow(S->moff, k, &S->moff)) st_free(S);
}

/* The position of MP as a value. */
static AV mp_value(An *an, const State *S) {
    if (S->mbase == 0 && is_small(S->moff)) return K(S->moff);
    Node *n = node(an, N_MP, K(S->moff), K((int64_t)S->mbase));
    return V(n);
}

/* Everything may have changed. */
static void havoc(An *an, State *S, uint8_t kind, uint32_t op) {
    if (S->dead) return;
    uint32_t fills = S->fills + 1, maybe = S->maybe, maps = S->maps, writes = S->writes + 1;
    st_unknown(an, S, kind, op);
    S->fills = fills;
    S->maybe = maybe;
    S->maps = maps;
    S->writes = writes;
}

/* Replaces the value n everywhere by one known not to be 0, or by 0. */
static void refine(An *an, State *S, Node *n, bool nonzero) {
    if (S->dead || !n) return;
    AV to = K(0);
    if (nonzero) {
        if (n->nonzero) return;
        Node *r = node(an, N_NZ, V(n), K(0));
        r->nonzero = true;
        to = V(r);
    }
    for (uint32_t i = 0; i < S->n; i++)
        if (S->win[i].n == n) S->win[i] = to;
    for (uint32_t i = 0; i < S->nfacts; i++)
        if (S->facts[i].v.n == n) S->facts[i].v = to;
}

/* Joins B into A, for two paths that meet. B is used up. */
static void join(An *an, State *A, State *B, uint8_t kind, uint32_t op) {
    if (B->dead) {
        st_free(B);
        return;
    }
    if (A->dead) {
        st_free(A);
        st_move(A, B);
        return;
    }
    if (A->hbase == B->hbase && A->hoff == B->hoff) {
        uint32_t m = A->n < B->n ? A->n : B->n;
        A->floor = A->floor && B->floor && A->n == B->n;
        if (A->n > m) {
            memmove(A->win, A->win + (A->n - m), m * sizeof(AV));
            A->n = m;
        }
        for (uint32_t i = 0; i < m; i++) {
            AV *a = &A->win[m - 1 - i], b = B->win[B->n - 1 - i];
            if (!same(*a, b)) *a = merge(an, *a, b);
        }
        if (B->hmin < A->hmin) A->hmin = B->hmin;
    } else {
        new_hbase(an, A, kind, op);
    }
    if (A->mbase != B->mbase || A->moff != B->moff) new_mbase(an, A, kind, op);

    bool az = A->rest_zero, bz = B->rest_zero;
    bool b_all_zero = bz && B->nfacts == 0;
    for (uint32_t i = A->nfacts; i-- > 0;) {
        Fact *f = &A->facts[i];
        Fact *g = fact_like(B, i, f->base, f->off);
        if (g) {
            if (!same(f->v, g->v)) f->v = merge(an, f->v, g->v);
        } else if (bz && (f->base == 0 || b_all_zero)) {
            if (!is_zero(f->v)) f->v = merge(an, f->v, K(0));
        } else if (f->base == 0 && az) {
            f->v = sym(an, false);
        } else {
            fact_remove(A, f);
        }
    }
    if (az)
        for (uint32_t i = 0; i < B->nfacts; i++) {
            Fact *g = &B->facts[i];
            if (g->base == 0 && !is_zero(g->v) && !fact_like(A, i, 0, g->off))
                fact_set(A, 0, g->off, merge(an, K(0), g->v));
        }
    A->rest_zero = az && bz;
    if (B->fills > A->fills) A->fills = B->fills;
    if (B->maybe > A->maybe) A->maybe = B->maybe;
    if (B->maps > A->maps) A->maps = B->maps;
    if (B->writes > A->writes) A->writes = B->writes;
    st_free(B);
}

/* ------------------------------------------------------------------ */
/* Findings                                                            */
/* ------------------------------------------------------------------ */

static unsigned rank(const Finding *f) {
    if (f->answer == MEM_GROWS) return f->code == R_RECURSES ? 2 : 3;
    return f->answer == MEM_UNKNOWN ? 1 : 0;
}

/* Adds what one visit found to what earlier visits found: the worst
 * answer of them stands. */
static void finding_add(Finding *to, const Finding *f) {
    uint8_t slow = to->slow ? to->slow : f->slow;
    if (!to->seen) {
        *to = *f;
    } else if (rank(f) > rank(to)) {
        bool alone = to->alone;
        *to = *f;
        to->alone = alone;
    } else if (rank(f) == 0 && rank(to) == 0 &&
               (to->code != f->code || to->a != f->a || to->b != f->b ||
                to->from != f->from)) {
        /* Bounded both times, in different ways. */
        bool counts = (to->code == R_RUNS || to->code == R_RUNS_KNOWN) &&
                      (f->code == R_RUNS || f->code == R_RUNS_KNOWN);
        to->code = counts ? R_RUNS_KNOWN : R_VARIES;
        to->from = 0;
        to->loops = to->loops && f->loops;
    }
    to->seen = true;
    to->slow = slow;
}

static void record(An *an, uint32_t op, Finding *f) {
    f->seen = true;
    f->alone = an->alone;
    uint32_t s = an->slot[op];
    if (!an->tentative) {
        finding_add(&an->find[s], f);
        return;
    }
    /* Inside a block visit, which may be run again: keep it aside. One
     * entry for each loop or block is enough. */
    uint32_t at = an->log_at[s];
    if (at >= an->log_mark && at < an->nlog && an->log[at].op == op) {
        finding_add(&an->log[at].f, f);
        return;
    }
    if (an->nlog == an->log_cap) {
        an->log_cap = an->log_cap ? an->log_cap * 2 : 64;
        an->log = xrealloc(an->log, an->log_cap * sizeof *an->log);
    }
    an->log_at[s] = an->nlog;
    an->log[an->nlog].op = op;
    an->log[an->nlog].f = *f;
    an->nlog++;
}

static void record_code(An *an, uint32_t op, uint8_t answer, uint8_t code) {
    Finding f = {0};
    f.answer = answer;
    f.code = code;
    record(an, op, &f);
}

/* ------------------------------------------------------------------ */
/* Operations on values                                                */
/* ------------------------------------------------------------------ */

typedef int (*PureFn)(Rt *);
static const PureFn pure_fn[OP_KINDS] = {
    [OP_ADD] = ppmp_add, [OP_SUB] = ppmp_sub, [OP_MUL] = ppmp_mul,
    [OP_DIV] = ppmp_div, [OP_MOD] = ppmp_mod, [OP_NEG] = ppmp_negate,
    [OP_AND] = ppmp_and, [OP_OR] = ppmp_or, [OP_XOR] = ppmp_xor, [OP_EQ] = ppmp_equal, [OP_LT] = ppmp_less,
    [OP_GT] = ppmp_greater, [OP_NOT] = ppmp_not,
    [OP_JOIN] = ppmp_join, [OP_LENGTH] = ppmp_length, [OP_TO_INT] = ppmp_to_int,
    [OP_SPLIT] = ppmp_split, [OP_CUT] = ppmp_cut, [OP_FIRST] = ppmp_first,
    [OP_PREPEND] = ppmp_prepend,
};

/* Works out an operation on known numbers with the runtime itself, so the
 * result is what the program will get. False if it is a runtime error. */
static bool fold(An *an, uint8_t kind, const AV *in, unsigned nin, AV *out,
                 unsigned nout) {
    Rt *rt = &an->rt;
    for (unsigned i = 0; i < nin; i++) ppmp_push(rt, val_of_small(in[i].k));
    bool ok = pure_fn[kind](rt) == PPMP_OK;
    if (ok)
        for (unsigned j = 0; j < nout; j++) {
            Val v = rt->stack[rt->sp - nout + j];
            out[j] = val_is_small(v) ? K(val_small(v)) : sym(an, true);
        }
    while (rt->sp) val_drop(rt->stack[--rt->sp]);
    return ok;
}

static bool is_mp(AV v) { return v.n && v.n->kind == N_MP; }

/* A position moved by k cells. */
static AV mp_shift(An *an, AV pos, int64_t k) {
    int64_t off;
    if (__builtin_add_overflow(pos.n->a.k, k, &off)) return sym(an, false);
    return V(node(an, N_MP, K(off), pos.n->b));
}

/* A math, comparison or text operation. */
static void pure(An *an, State *S, uint8_t kind) {
    unsigned nin = op_info[kind].pops, nout = op_info[kind].pushes;
    if (!ensure(an, S, nin)) return;
    AV in[2] = {K(0), K(0)}, out[2] = {K(0), K(0)};
    bool known = true;
    for (unsigned i = 0; i < nin; i++) {
        in[i] = S->win[S->n - nin + i];
        known = known && is_const(in[i]);
    }
    S->n -= nin;
    S->hoff -= (int64_t)nin;

    if (known) {
        if (!fold(an, kind, in, nin, out, nout)) {
            st_free(S);
            return;
        }
    } else if ((kind == OP_DIV || kind == OP_MOD) && is_zero(in[1])) {
        st_free(S);
        return;
    } else if (kind == OP_ADD && is_mp(in[0]) && is_const(in[1])) {
        out[0] = mp_shift(an, in[0], in[1].k);
    } else if (kind == OP_ADD && is_mp(in[1]) && is_const(in[0])) {
        out[0] = mp_shift(an, in[1], in[0].k);
    } else if (kind == OP_SUB && is_mp(in[0]) && is_const(in[1]) && in[1].k != INT64_MIN) {
        out[0] = mp_shift(an, in[0], -in[1].k);
    } else if (kind == OP_NOT && nz(in[0])) {
        out[0] = K(0);
    } else if (kind == OP_MUL && (is_zero(in[0]) || is_zero(in[1]))) {
        out[0] = K(0);
    } else {
        for (unsigned j = 0; j < nout; j++) {
            Node *n = node(an, N_OP, in[0], in[1]);
            n->op = kind;
            n->out = (uint8_t)j;
            if (kind == OP_NEG) n->nonzero = nz(in[0]);
            else if (kind == OP_MUL) n->nonzero = nz(in[0]) && nz(in[1]);
            else if (kind == OP_JOIN || kind == OP_PREPEND) n->nonzero = nz(in[0]) || nz(in[1]);
            out[j] = V(n);
        }
    }
    for (unsigned j = 0; j < nout; j++) push(S, out[j]);
}

/* ------------------------------------------------------------------ */
/* How a value grows                                                   */
/* ------------------------------------------------------------------ */

/* How the length of a value depends on the length of `target`: deg 0 not at
 * all, 1 as long as it, 2 at least twice as long. `slow` says that something
 * was added on along the way. */
typedef struct G {
    uint8_t deg;
    bool slow;
} G;

static G grow(An *an, AV v, const Node *target) {
    G r = {0, false};
    Node *n = v.n;
    if (!n) return r;
    if (n == target) {
        r.deg = 1;
        return r;
    }
    if (n->mark == an->epoch) {
        r.deg = n->g_deg;
        r.slow = n->g_slow;
        return r;
    }
    if (an->grow_depth > 20000) return r;
    an->grow_depth++;
    n->mark = an->epoch;
    n->g_deg = 0;
    n->g_slow = false;

    G a = {0, false}, b = {0, false};
    bool ca = is_const(n->a), cb = is_const(n->b);
    switch (n->kind) {
    case N_SYM:
    case N_MP:
        break;
    case N_NZ:
        r = grow(an, n->a, target);
        break;
    case N_MERGE:
        a = grow(an, n->a, target);
        b = grow(an, n->b, target);
        r.deg = a.deg < b.deg ? a.deg : b.deg;
        if (r.deg < 2 && (a.deg || b.deg)) r.deg = 1;
        r.slow = a.slow || b.slow;
        break;
    case N_PHI:
        /* The value another loop starts a pass with: what it had before
         * that loop, changed by any number of its passes. */
        a = grow(an, n->a, target);
        n->g_deg = a.deg;
        n->g_slow = a.slow;
        b = grow(an, n->b, target);
        r.deg = a.deg ? a.deg : (uint8_t)(b.deg ? 1 : 0);
        r.slow = a.slow || b.slow || b.deg > a.deg;
        break;
    case N_OP:
        a = grow(an, n->a, target);
        if (op_info[n->op].pops > 1) b = grow(an, n->b, target);
        switch (n->op) {
        case OP_ADD:
        case OP_SUB:
            r.deg = a.deg > b.deg ? a.deg : b.deg;
            if (n->op == OP_SUB && a.deg && b.deg) r.deg = 1; /* may cancel */
            r.slow = a.slow || b.slow || (a.deg && b.deg) ||
                     (a.deg && !cb) || (b.deg && !ca);
            break;
        case OP_MUL:
        case OP_JOIN:
            r.deg = (uint8_t)(a.deg + b.deg > 2 ? 2 : a.deg + b.deg);
            r.slow = a.slow || b.slow;
            if (a.deg + b.deg >= 2 && a.deg && b.deg) an->grow_join = n->op == OP_JOIN;
            if (r.deg == 1) {
                AV other = a.deg ? n->b : n->a;
                bool nothing = is_const(other) &&
                               (n->op == OP_JOIN ? other.k == 0
                                                 : other.k >= -1 && other.k <= 1);
                if (!nothing) r.slow = true;
            }
            break;
        case OP_NEG:
            r = a;
            break;
        case OP_DIV:
            if (!b.deg) {
                r.deg = a.deg ? 1 : 0;
                r.slow = a.slow;
            }
            break;
        case OP_MOD:
            r.deg = b.deg ? 1 : 0;
            r.slow = b.slow;
            break;
        case OP_AND: /* with a negative number it can be as long as the other */
        case OP_OR:
        case OP_XOR:
            r.deg = a.deg || b.deg ? 1 : 0;
            r.slow = a.slow || b.slow;
            break;
        case OP_RAND:
        case OP_SPLIT:
            r.deg = a.deg ? 1 : 0;
            r.slow = a.slow;
            break;
        case OP_TO_INT:
            if (n->out == 0) {
                r.deg = a.deg ? 1 : 0;
                r.slow = a.slow;
            }
            break;
        case OP_CUT:
            if (n->out == 0) r.deg = a.deg ? 1 : 0;
            else r.deg = cb ? 0 : (uint8_t)(a.deg ? 1 : 0);
            r.slow = a.slow;
            break;
        case OP_FIRST:
            if (n->out == 0) r = a;
            break;
        case OP_PREPEND:
            r.deg = a.deg;
            r.slow = a.deg != 0;
            break;
        default:
            break;
        }
        break;
    }
    if (!r.deg) r.slow = false;
    n->g_deg = r.deg;
    n->g_slow = r.slow;
    an->grow_depth--;
    return r;
}

/* ------------------------------------------------------------------ */
/* Widening                                                            */
/* ------------------------------------------------------------------ */

static Node *phi_find(const Visit *vs, bool cell, uint32_t base, int64_t off) {
    for (uint32_t i = 0; i < vs->n; i++) {
        const PhiRef *r = &vs->phis[i];
        if (r->cell == cell && r->base == base && r->off == off) return r->n;
    }
    return NULL;
}

/* Makes the value in `slot` of the start state cover `bv` too, the value a
 * pass left there. True if the start state changed. */
static bool phi_put(An *an, Visit *vs, bool cell, uint32_t base, int64_t off,
                    AV *slot, AV bv) {
    Node *ph = phi_find(vs, cell, base, off);
    if (same(*slot, bv)) {
        if (ph && slot->n == ph) ph->b = bv;
        return false;
    }
    bool changed = false;
    if (!ph) {
        ph = node(an, N_PHI, *slot, bv);
        ph->out = cell;
        ph->nonzero = nz(*slot) && nz(bv);
        if (vs->n == vs->cap) {
            vs->cap = vs->cap ? vs->cap * 2 : 8;
            vs->phis = xrealloc(vs->phis, vs->cap * sizeof *vs->phis);
        }
        PhiRef *r = &vs->phis[vs->n++];
        r->cell = cell;
        r->base = base;
        r->off = off;
        r->n = ph;
    }
    if (slot->n != ph) {
        if (ph->nonzero && !nz(*slot)) ph->nonzero = false;
        *slot = V(ph);
        changed = true;
    }
    if (ph->nonzero && !nz(bv)) {
        ph->nonzero = false;
        changed = true;
    }
    ph->b = bv;
    return changed;
}

/* Rewrites S so that MP is at offset 0 of the base pm, and the cells known
 * through MP's old base are known through pm instead. */
static void rebase_mp(State *S, uint32_t pm) {
    if (S->mbase == pm && S->moff == 0) return;
    bool had_facts = S->nfacts != 0;
    for (uint32_t i = S->nfacts; i-- > 0;) {
        Fact *f = &S->facts[i];
        if (f->base == S->mbase) {
            f->base = pm;
            if (__builtin_sub_overflow(f->off, S->moff, &f->off)) fact_remove(S, f);
        } else if (f->base == pm) {
            fact_remove(S, f); /* about where MP was a pass ago */
        }
    }
    if (had_facts) S->rest_zero = false;
    S->mbase = pm;
    S->moff = 0;
}

/* Widens J, the state a pass starts from, to cover B, the state a pass
 * ended in. Values that differ become the visit's phi values. B is changed
 * along the way. True if J changed, so that another pass is needed. */
static bool widen(An *an, Visit *vs, State *J, State *B) {
    bool changed = false;
    bool level = J->hbase == B->hbase && J->hoff == B->hoff;

    if (!level) {
        if (J->hbase != vs->hbase || J->hoff != 0) {
            J->hbase = vs->hbase;
            J->hoff = J->hmin = 0;
            changed = true;
        }
        B->hbase = vs->hbase;
        B->hoff = 0;
    } else if (B->hmin < J->hmin) {
        J->hmin = B->hmin;
    }
    if (J->floor && !(level && B->floor && J->n == B->n)) {
        J->floor = false;
        changed = true;
    }
    uint32_t m = J->n < B->n ? J->n : B->n;
    if (J->n > m) {
        memmove(J->win, J->win + (J->n - m), m * sizeof(AV));
        J->n = m;
        changed = true;
    }
    for (uint32_t i = 0; i < m; i++)
        if (phi_put(an, vs, false, 0, i, &J->win[J->n - 1 - i], B->win[B->n - 1 - i]))
            changed = true;
    if (level && !J->floor && B->n > J->n && J->n < EXTEND_MAX) {
        /* The pass reached further down than J knows: follow those values
         * too, so that a change to them shows. */
        uint32_t to = B->n < EXTEND_MAX ? B->n : EXTEND_MAX, add = to - J->n;
        win_room(J, to);
        memmove(J->win + add, J->win, J->n * sizeof(AV));
        for (uint32_t i = J->n; i < to; i++) {
            AV *slot = &J->win[to - 1 - i];
            *slot = sym(an, false);
            phi_put(an, vs, false, 0, i, slot, B->win[B->n - 1 - i]);
        }
        J->n = to;
        changed = true;
    }

    if (J->mbase != B->mbase || J->moff != B->moff) {
        if (J->mbase != vs->mbase || J->moff != 0) {
            rebase_mp(J, vs->mbase);
            changed = true;
        }
        rebase_mp(B, vs->mbase);
    }

    bool jz = J->rest_zero, bz = B->rest_zero;
    bool b_all_zero = bz && B->nfacts == 0;
    for (uint32_t i = J->nfacts; i-- > 0;) {
        Fact *f = &J->facts[i];
        Fact *g = fact_like(B, i, f->base, f->off);
        if (g) {
            if (phi_put(an, vs, true, f->base, f->off, &f->v, g->v)) changed = true;
        } else if (bz && (f->base == 0 || b_all_zero)) {
            if (phi_put(an, vs, true, f->base, f->off, &f->v, K(0))) changed = true;
        } else if (f->base == 0 && jz) {
            if (f->v.n && f->v.n->kind == N_SYM && !f->v.n->nonzero) continue;
            f->v = sym(an, false);
            changed = true;
        } else {
            fact_remove(J, f);
            changed = true;
        }
    }
    if (jz)
        for (uint32_t i = 0; i < B->nfacts; i++) {
            Fact *g = &B->facts[i];
            if (g->base != 0 || is_zero(g->v) || fact_like(J, i, 0, g->off)) continue;
            AV v = K(0);
            phi_put(an, vs, true, 0, g->off, &v, g->v);
            fact_set(J, 0, g->off, v);
            changed = true;
        }
    if (jz && !bz) {
        J->rest_zero = false;
        changed = true;
    }
    return changed;
}

/* Where a pass started and ended, kept from before the states are widened. */
typedef struct Ends {
    uint32_t hbase0, mbase0, hbase1, mbase1;
    int64_t hoff0, moff0, hoff1, moff1;
    uint32_t fills, maybe, maps;
} Ends;

static void ends_start(Ends *e, const State *J) {
    e->hbase0 = J->hbase;
    e->hoff0 = J->hoff;
    e->mbase0 = J->mbase;
    e->moff0 = J->moff;
    e->fills = J->fills;
    e->maybe = J->maybe;
    e->maps = J->maps;
}

static void ends_end(Ends *e, const State *B) {
    e->hbase1 = B->hbase;
    e->hoff1 = B->hoff;
    e->mbase1 = B->mbase;
    e->moff1 = B->moff;
    e->fills = B->fills - e->fills;
    e->maybe = B->maybe - e->maybe;
    e->maps = B->maps - e->maps;
}

/* Says what one pass does, from where it started and ended and from how
 * the values that change were made. */
static void classify(An *an, const Visit *vs, const Ends *e, Finding *f) {
    bool hk = e->hbase0 == e->hbase1, mk = e->mbase0 == e->mbase1;
    int64_t d = hk ? e->hoff1 - e->hoff0 : 0, dm = mk ? e->moff1 - e->moff0 : 0;

    memset(f, 0, sizeof *f);
    if (hk && d > 0) {
        f->answer = MEM_GROWS;
        f->code = R_TALLER;
        f->a = d;
        return;
    }
    if (mk && dm && e->fills) {
        f->answer = MEM_GROWS;
        f->code = R_FILLS;
        f->b = dm;
        return;
    }
    for (uint32_t i = 0; i < vs->n; i++) {
        const PhiRef *r = &vs->phis[i];
        /* A value only compares with its old self if it is in the same
         * place on the next pass. */
        if (r->cell ? !(mk && dm == 0) : !(hk && d == 0)) continue;
        if (r->n->kind != N_PHI) continue;
        an->epoch++;
        an->grow_depth = 0;
        an->grow_join = 0;
        G g = grow(an, r->n->b, r->n);
        if (g.deg >= 2) {
            f->answer = MEM_GROWS;
            f->code = R_SQUARE;
            f->a = r->cell;
            f->b = an->grow_join;
            return;
        }
        if (g.deg == 1 && g.slow && !f->slow) f->slow = r->cell ? 2 : 1;
    }
    if (!hk) {
        f->answer = MEM_UNKNOWN;
        f->code = R_HEIGHT;
        f->why = an->whys[e->hbase1].kind;
        f->why_op = an->whys[e->hbase1].op;
    } else if (!mk) {
        f->answer = MEM_UNKNOWN;
        f->code = R_MP;
        f->why = an->whys[e->mbase1].kind;
        f->why_op = an->whys[e->mbase1].op;
    } else if (dm && e->maybe) {
        f->answer = MEM_UNKNOWN;
        f->code = R_MAYBE;
        f->b = dm;
    } else if (e->maps) {
        f->answer = MEM_UNKNOWN;
        f->code = R_MAP;
    } else {
        f->answer = MEM_BOUNDED;
        f->code = d < 0 ? R_TAKES : dm ? R_MOVES : R_SAME;
        f->a = -d;
        f->b = dm;
    }
}

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

static void run(An *an, State *S, uint32_t from, uint32_t to);
static void block_visit(An *an, State *S, uint32_t k, bool tail);

static bool is_tail(const Program *p, uint32_t pc) {
    return pc + 1 < p->nops && p->ops[pc + 1].kind == OP_RETURN;
}

/* What a call of a block did, from where it started to the state E. */
static Summary summarize(const Ends *start, const State *E) {
    Summary s = {0};
    if (E->dead) {
        s.kind = SUM_NEVER;
        return s;
    }
    if (E->hbase != start->hbase0) {
        s.kind = SUM_ANY;
        return s;
    }
    s.kind = SUM_KNOWN;
    s.dh = E->hoff - start->hoff0;
    s.depth = start->hoff0 - E->hmin;
    if (s.depth > EXTEND_MAX || s.depth + s.dh > EXTEND_MAX) s.kind = SUM_ANY;
    s.dm_known = E->mbase == start->mbase0;
    s.dm = s.dm_known ? E->moff - start->moff0 : 0;
    return s;
}

static bool sum_eq(const Summary *a, const Summary *b) {
    if (a->kind != b->kind) return false;
    if (a->kind != SUM_KNOWN) return true;
    return a->dh == b->dh && a->depth == b->depth && a->dm_known == b->dm_known &&
           a->dm == b->dm && a->writes == b->writes && a->fills == b->fills &&
           a->maybe == b->maybe && a->maps == b->maps;
}

/* A block calling itself with work left to do: goes on from what one call
 * of it is taken to do. */
static void apply_summary(An *an, State *S, const Summary *s, uint32_t pc) {
    if (s->kind == SUM_NEVER) {
        st_free(S);
        return;
    }
    if (s->kind == SUM_ANY) {
        havoc(an, S, W_RECURSION, pc);
        return;
    }
    if (!ensure(an, S, (uint32_t)s->depth)) return;
    S->n -= (uint32_t)s->depth;
    S->hoff -= s->depth;
    for (int64_t i = 0; i < s->depth + s->dh; i++) push(S, sym(an, false));
    if (s->dm_known) mp_add(S, s->dm);
    else new_mbase(an, S, W_RECURSION, pc);
    if (S->dead) return;
    if (s->writes) {
        S->nfacts = 0;
        S->rest_zero = false;
        S->writes++;
    }
    if (s->fills) S->fills++;
    if (s->maybe) S->maybe++;
    if (s->maps) S->maps++;
}

static void call(An *an, State *S, AV target, uint32_t pc) {
    const Program *p = an->p;
    if (S->dead) return;
    bool tail = is_tail(p, pc);
    if (!is_const(target)) {
        havoc(an, S, W_CALL, pc);
        return;
    }
    if (target.k < 1 || target.k > (int64_t)p->nblocks) {
        st_free(S); /* not a block: a runtime error */
        return;
    }
    uint32_t k = (uint32_t)target.k;
    Frame *F = NULL;
    bool all_tail = tail;
    for (Frame *f = an->frame; f; f = f->up) {
        if (f->block == k) {
            F = f;
            break;
        }
        all_tail = all_tail && f->tail;
    }
    if (F) {
        /* The block is calling itself. Its visit starts again from a state
         * that covers this one. */
        State C;
        st_copy(&C, S);
        join(an, &F->re, &C, W_ROUNDS, p->blocks[k - 1].open);
        F->has_re = true;
        if (all_tail) {
            if (S->hbase != F->h0base || S->hoff != F->h0off) F->tail_h = true;
            if (S->mbase != F->m0base || S->moff != F->m0off) F->tail_m = true;
            for (Frame *f = an->frame; f != F; f = f->up) f->jumps = k;
            st_free(S); /* nothing is left to do here afterwards */
        } else {
            F->rec = true;
            F->via = an->frame != F ? an->frame->block : 0;
            apply_summary(an, S, &F->assumed, pc);
        }
        return;
    }
    if (an->depth >= DEPTH_MAX) {
        havoc(an, S, W_DEEP, pc);
        return;
    }
    block_visit(an, S, k, tail);
}

/* Takes the log of findings back to `mark`, keeping them if `keep`. */
static void log_close(An *an, uint32_t mark, bool keep) {
    if (keep && an->tentative) return; /* an outer block visit decides */
    if (keep)
        for (uint32_t i = mark; i < an->nlog; i++)
            finding_add(&an->find[an->slot[an->log[i].op]], &an->log[i].f);
    an->nlog = mark;
}

/* The state after a call of a block that calls itself. Its visit ran from
 * J, which covers every call; `start` is where J began, E where it ended and
 * S0 the state this call was made in. */
static void translate(An *an, State *S, const State *S0, const State *J,
                      const Ends *start, State *E, uint32_t op, bool tail_h,
                      bool tail_m) {
    st_free(S);
    if (E->dead) return;
    if (E->hbase != start->hbase0 || tail_h) {
        /* The height is not known from where the call started. E gives it
         * from where the last round started, which is as good as unknown. */
        st_move(S, E);
        S->floor = false;
        return;
    }
    int64_t dh = E->hoff - start->hoff0, depth = start->hoff0 - E->hmin;
    if (depth > WIN_MAX / 2 || depth + dh > WIN_MAX / 2) {
        uint32_t fills = S0->fills + 1, writes = S0->writes + 1, maps = S0->maps + (E->maps - J->maps);
        st_unknown(an, S, W_RECURSION, op);
        S->fills = fills;
        S->writes = writes;
        S->maps = maps;
        return;
    }
    st_copy(S, S0);
    if (!ensure(an, S, (uint32_t)depth)) return;
    S->n -= (uint32_t)depth;
    S->hoff -= depth;
    for (int64_t i = depth + dh; i > 0; i--)
        push(S, (uint64_t)i <= E->n ? E->win[E->n - (uint32_t)i] : sym(an, false));

    bool moved_known = E->mbase == start->mbase0 && !tail_m;
    int64_t dm = E->moff - start->moff0;
    if (E->writes != J->writes) {
        /* The block stored something: what it knows of the tape stands. */
        free(S->facts);
        S->facts = NULL;
        S->nfacts = S->facts_cap = 0;
        S->rest_zero = E->rest_zero;
        for (uint32_t i = 0; i < E->nfacts; i++) {
            Fact g = E->facts[i];
            if (moved_known && g.base == start->mbase0 && start->mbase0 != S0->mbase) {
                g.base = S0->mbase;
                if (__builtin_add_overflow(g.off, S0->moff, &g.off)) continue;
            }
            fact_set(S, g.base, g.off, g.v);
        }
    }
    if (moved_known) {
        mp_add(S, dm);
    } else {
        S->mbase = E->mbase;
        S->moff = E->moff;
    }
    if (S->dead) return;
    S->fills = S0->fills + (E->fills - J->fills);
    S->maybe = S0->maybe + (E->maybe - J->maybe);
    S->maps = S0->maps + (E->maps - J->maps);
    S->writes = S0->writes + (E->writes - J->writes);
}

/* Follows a call into block k. */
static void block_visit(An *an, State *S, uint32_t k, bool tail) {
    const Block *bl = &an->p->blocks[k - 1];
    Frame fr = {0};
    Visit vs = {0};
    State S0, J, E;
    Ends ends = {0};
    Summary assumed = {0};
    bool widened = false, settled = false;
    int revised = 0;
    int64_t outer_hmin = S->hmin;
    uint32_t mark = an->nlog, outer_mark = an->log_mark;

    fr.up = an->frame;
    fr.block = k;
    fr.tail = tail;
    st_dead(&fr.re);
    vs.op = bl->open;
    vs.hbase = base_new(an, W_ROUNDS, bl->open);
    vs.mbase = base_new(an, W_ROUNDS, bl->open);
    st_copy(&S0, S);
    st_dead(&J);
    st_dead(&E);
    assumed.kind = SUM_NEVER;
    an->frame = &fr;
    an->depth++;
    an->tentative++;

    for (int round = 0; round < ITER_MAX && !an->gave_up; round++) {
        State T;
        if (round == 0) st_move(&T, S);
        else st_copy(&T, &J);
        T.hmin = T.hoff;
        ends_start(&ends, &T);
        uint32_t writes0 = T.writes;
        st_free(&fr.re);
        fr.has_re = fr.rec = false;
        fr.via = fr.jumps = 0;
        fr.assumed = assumed;
        fr.h0base = T.hbase;
        fr.h0off = T.hoff;
        fr.m0base = T.mbase;
        fr.m0off = T.moff;
        fr.tail_h = fr.tail_m = false;
        an->nlog = mark; /* what an earlier round found does not count */
        an->log_mark = mark;
        run(an, &T, bl->open + 1, bl->close);
        st_free(&E);
        st_move(&E, &T);
        if (an->gave_up) break;
        if (!fr.has_re) {
            settled = true;
            break;
        }
        if (!widened) {
            st_copy(&J, &S0);
            widened = true;
        }
        Summary got = summarize(&ends, &E);
        if (got.kind == SUM_KNOWN) {
            got.writes = E.writes != writes0;
            got.fills = E.fills != ends.fills;
            got.maybe = E.maybe != ends.maybe;
            got.maps = E.maps != ends.maps;
            /* After rounds that move the height or MP, where a call ends
             * depends on how many rounds it took. */
            if (fr.tail_h) got.kind = SUM_ANY;
            if (fr.tail_m) got.dm_known = false, got.dm = 0;
        }
        Ends pass = ends;
        ends_end(&pass, &fr.re);
        bool changed = widen(an, &vs, &J, &fr.re);
        if (!changed && (assumed.kind == SUM_ANY || sum_eq(&got, &assumed))) {
            ends = pass;
            settled = true;
            break;
        }
        if (assumed.kind != SUM_ANY && !sum_eq(&got, &assumed)) {
            if (++revised > 3) assumed.kind = SUM_ANY;
            else assumed = got;
        }
    }
    an->tentative--;
    an->log_mark = outer_mark;
    an->frame = fr.up;
    an->depth--;
    log_close(an, mark, settled);

    Finding f = {0};
    if (!settled) {
        f.answer = MEM_UNKNOWN;
        f.code = an->gave_up ? R_BUDGET : R_TANGLED;
        uint32_t fills = S0.fills + 1, writes = S0.writes + 1, maps = S0.maps + 1;
        st_unknown(an, S, an->gave_up ? W_BUDGET : W_TANGLED, bl->open);
        S->fills = fills;
        S->writes = writes;
        S->maps = maps;
    } else if (!widened) {
        /* The usual case: the block does not call itself. */
        if (E.dead) {
            f.code = fr.jumps ? R_TAIL_BACK : R_NO_RETURN;
            f.a = fr.jumps;
        } else if (E.hbase != S0.hbase) {
            f.answer = MEM_UNKNOWN;
            f.code = R_HEIGHT;
            f.why = an->whys[E.hbase].kind;
            f.why_op = an->whys[E.hbase].op;
        } else if (E.mbase != S0.mbase) {
            f.answer = MEM_UNKNOWN;
            f.code = R_MP;
            f.why = an->whys[E.mbase].kind;
            f.why_op = an->whys[E.mbase].op;
        } else {
            f.code = R_CALL;
            f.a = E.hoff - S0.hoff;
            f.b = E.moff - S0.moff;
        }
        st_free(S);
        st_move(S, &E);
        if (!S->dead && S->hbase == S0.hbase && outer_hmin < S->hmin) S->hmin = outer_hmin;
    } else {
        if (fr.rec) {
            f.answer = MEM_GROWS;
            f.code = R_RECURSES;
            f.a = fr.via;
        } else {
            classify(an, &vs, &ends, &f);
            f.loops = true;
        }
        Ends start = ends;
        translate(an, S, &S0, &J, &start, &E, bl->open, fr.tail_h, fr.tail_m);
    }
    record(an, bl->open, &f);
    st_free(&S0);
    st_free(&J);
    st_free(&E);
    st_free(&fr.re);
    free(vs.phis);
}

static AV strip(AV v) {
    while (v.n && v.n->kind == N_NZ) v = v.n->a;
    return v;
}

/* For a loop that counts: the number of passes still to come, given that a
 * pass from the widened start state tests the value t. 0 if the loop is not
 * seen to count. It counts when t compares a value with a known number, and
 * that value starts each pass at a known number and changes by a fixed step,
 * as in 1-:] or 1+:101<]. */
static int64_t counted(const Visit *vs, AV t) {
    int cmp = 0; /* the loop goes on while x < c (-1), x > c (1) or x != c (0) */
    int64_t c = 0;
    AV x;

    t = strip(t);
    if (!t.n || t.n->kind == N_PHI) return 0;
    x = t;
    if (t.n->kind == N_OP && (t.n->op == OP_LT || t.n->op == OP_GT)) {
        bool lt = t.n->op == OP_LT;
        if (is_const(t.n->b)) {
            x = t.n->a;
            c = t.n->b.k;
            cmp = lt ? -1 : 1;
        } else if (is_const(t.n->a)) {
            x = t.n->b;
            c = t.n->a.k;
            cmp = lt ? 1 : -1;
        } else {
            return 0;
        }
    } else if (t.n->kind == N_OP && t.n->op == OP_NOT) {
        AV e = strip(t.n->a);
        if (!e.n || e.n->kind != N_OP || e.n->op != OP_EQ) return 0;
        if (is_const(e.n->b)) {
            x = e.n->a;
            c = e.n->b.k;
        } else if (is_const(e.n->a)) {
            x = e.n->b;
            c = e.n->a.k;
        } else {
            return 0;
        }
    }
    x = strip(x);
    if (!x.n) return 0;

    /* x is the value a phi has before the pass (lag 1) or after it. */
    for (uint32_t i = 0; i < vs->n; i++) {
        Node *ph = vs->phis[i].n;
        if (ph->kind != N_PHI || !is_const(ph->a)) continue;
        AV nb = strip(ph->b);
        int lag;
        if (x.n == ph) lag = 1;
        else if (x.n == nb.n) lag = 0;
        else continue;
        if (!nb.n || nb.n->kind != N_OP) return 0;
        __int128 step;
        if (nb.n->op == OP_ADD && nb.n->a.n == ph && is_const(nb.n->b)) step = nb.n->b.k;
        else if (nb.n->op == OP_ADD && nb.n->b.n == ph && is_const(nb.n->a)) step = nb.n->a.k;
        else if (nb.n->op == OP_SUB && nb.n->a.n == ph && is_const(nb.n->b)) step = -(__int128)nb.n->b.k;
        else return 0;

        /* In the pass numbered i from 1, x is k + (i - lag) * step. */
        __int128 k = ph->a.k, first = k + (1 - lag) * step, need;
        if (cmp == 0) {
            if (step == 0 || (c - k) % step != 0) return 0;
            need = (c - k) / step + lag;
        } else if (cmp < 0) {
            if (first >= c) need = 1;
            else if (step <= 0) return 0;
            else need = (c - k + step - 1) / step + lag;
        } else {
            if (first <= c) need = 1;
            else if (step >= 0) return 0;
            else need = (k - c - step - 1) / -step + lag;
        }
        return need >= 1 && need < INT64_MAX / 2 ? (int64_t)need : 0;
    }
    return 0;
}

/* True for a loop like 1[ ... 1], whose test is a number written in the
 * source: it never ends, so there is no point in counting its passes. */
static bool literal_test(const Program *p, uint32_t open) {
    const Op *o = &p->ops[open];
    if (o->kind != OP_LOOP || o->arg <= open + 1) return false;
    const Op *last = &p->ops[o->arg - 1];
    return last->kind == OP_PUSH && !val_is_zero(p->lits[last->arg]);
}

/* One pass of the loop at `open`, starting in S. Leaves in B the state
 * that goes round again and in E the state that leaves the loop. */
static void loop_pass(An *an, State *S, uint32_t open, State *B, State *E,
                      bool *known, AV *test) {
    const Op *o = &an->p->ops[open];
    bool mem = o->kind == OP_MLOOP;
    st_dead(B);
    st_dead(E);
    *known = false;
    run(an, S, open + 1, o->arg);
    if (S->dead) return;
    AV t = mem ? cell_read(an, S) : pop(an, S);
    if (S->dead) return;
    *test = t;
    if (is_const(t)) {
        *known = true;
        st_move(t.k ? B : E, S);
    } else if (nz(t)) {
        st_move(B, S);
    } else {
        st_copy(E, S);
        st_move(B, S);
        refine(an, B, t.n, true);
        refine(an, E, t.n, false);
    }
}

static void loop_visit(An *an, State *S, uint32_t open) {
    if (S->dead) return;
    if (an->depth >= DEPTH_MAX) {
        havoc(an, S, W_DEEP, open);
        record_code(an, open, MEM_UNKNOWN, R_TANGLED);
        return;
    }
    Visit vs = {0};
    State B, E, X, J;
    Finding f = {0};
    uint64_t passes = 0;
    bool endless = literal_test(an->p, open), known = false;
    AV test = K(0);

    vs.op = open;
    vs.hbase = base_new(an, W_LOOP, open);
    vs.mbase = base_new(an, W_LOOP, open);
    st_dead(&X);
    st_dead(&J);
    an->depth++;

    /* Pass by pass, for as long as the test is a known number. The latest
     * of these passes moved the stack height by last_d and MP by last_dm,
     * and so did every pass from number `since` on. */
    bool last_hk = false, last_mk = false;
    int64_t last_d = 0, last_dm = 0, since_h = 1, since_m = 1;
    for (;;) {
        uint64_t before = an->steps;
        Ends e;
        ends_start(&e, S);
        loop_pass(an, S, open, &B, &E, &known, &test);
        if (!B.dead) {
            ends_end(&e, &B);
            int64_t d = e.hoff1 - e.hoff0, dm = e.moff1 - e.moff0;
            bool hk = e.hbase0 == e.hbase1, mk = e.mbase0 == e.mbase1;
            if (!hk || !last_hk || d != last_d) since_h = (int64_t)passes + 1;
            if (!mk || !last_mk || dm != last_dm) since_m = (int64_t)passes + 1;
            last_hk = hk;
            last_mk = mk;
            last_d = d;
            last_dm = dm;
        }
        st_free(S);
        passes++;
        if (an->gave_up) goto lost;
        bool left = !E.dead;
        join(an, &X, &E, W_LOOP, open);
        if (B.dead) {
            /* It ended, or the pass ran into a runtime error. */
            f.code = !X.dead ? R_RUNS : passes == 1 ? R_STUCK : R_RUNS_MOST;
            f.a = (int64_t)passes;
            goto done;
        }
        if (left || !known || endless || passes >= UNROLL_PASSES ||
            an->unrolled >= UNROLL_BUDGET)
            break;
        an->unrolled += an->steps - before;
        st_move(S, &B);
    }

    /* J is the state a later pass starts from. It is widened until a pass
     * from it ends in a state it already covers. */
    st_move(&J, &B);
    for (int i = 0; i < ITER_MAX; i++) {
        State T;
        Ends ends;
        st_copy(&T, &J);
        ends_start(&ends, &J);
        loop_pass(an, &T, open, &B, &E, &known, &test);
        st_free(&T);
        if (an->gave_up) goto lost;
        if (B.dead) {
            join(an, &X, &E, W_LOOP, open);
            f.code = R_RUNS_MOST;
            f.a = (int64_t)passes + 1;
            goto done;
        }
        ends_end(&ends, &B);
        if (!widen(an, &vs, &J, &B)) {
            join(an, &X, &E, W_LOOP, open);
            classify(an, &vs, &ends, &f);
            /* The passes before this one may have done something else. */
            bool hk = ends.hbase0 == ends.hbase1, mk = ends.mbase0 == ends.mbase1;
            int64_t next = (int64_t)passes + 1;
            int64_t from_h = hk && last_hk && last_d == ends.hoff1 - ends.hoff0 ? since_h : next;
            int64_t from_m = mk && last_mk && last_dm == ends.moff1 - ends.moff0 ? since_m : next;
            if (f.code == R_TALLER) f.from = from_h;
            else if (f.code == R_FILLS || f.code == R_MAYBE) f.from = from_m;
            else if (f.code == R_SAME || f.code == R_TAKES || f.code == R_MOVES)
                f.from = from_h > from_m ? from_h : from_m;
            int64_t more = counted(&vs, test);
            if (more) {
                /* The number of passes is known after all. */
                memset(&f, 0, sizeof f);
                f.code = R_RUNS;
                f.a = (int64_t)passes + more;
            }
            goto done;
        }
        st_free(&B);
        st_free(&E);
    }
    f.answer = MEM_UNKNOWN;
    f.code = R_TANGLED;
    st_unknown(an, &X, W_TANGLED, open);
    goto done;

lost:
    f.answer = MEM_UNKNOWN;
    f.code = R_BUDGET;
    st_unknown(an, &X, W_BUDGET, open);

done:
    an->depth--;
    record(an, open, &f);
    st_free(S);
    st_move(S, &X);
    st_free(&B);
    st_free(&E);
    st_free(&J);
    free(vs.phis);
}

/* ? and ;  The flag f decides between calling p and calling q, where q is
 * the number 0 for ?, meaning no call. */
static void branch(An *an, State *S, AV f, AV p, bool has_q, AV q, uint32_t pc) {
    if (S->dead) return;
    if (is_const(f) || nz(f)) {
        if (nz(f)) call(an, S, p, pc);
        else if (has_q) call(an, S, q, pc);
        return;
    }
    State T;
    st_copy(&T, S);
    refine(an, S, f.n, true);
    refine(an, &T, f.n, false);
    call(an, S, p, pc);
    if (has_q) call(an, &T, q, pc);
    join(an, S, &T, has_q ? W_IF_ELSE : W_IF, pc);
}

/* R K and D, as g and s at another place. For a thread that is a tape of which nothing
 * is known, and the state S has its own. */
static void main_tape(An *an, State *S, uint8_t kind, uint32_t pc) {
    if (!ensure(an, S, op_info[kind].pops)) return;
    const AV at = pop(an, S), v = kind == OP_MAIN_GET ? K(0) : pop(an, S);
    if (an->in_thread) {
        if (kind == OP_MAIN_GET) push(S, sym(an, false));
        else if (!is_zero(v) && !is_const(at)) S->maps++;
        return;
    }
    const uint32_t mbase = S->mbase;
    const int64_t moff = S->moff;
    if (is_const(at)) S->mbase = 0, S->moff = at.k;
    else new_mbase(an, S, W_GOTO, pc);
    if (kind == OP_MAIN_GET) push(S, cell_read(an, S));
    else cell_write(an, S, kind == OP_MAIN_SET ? v : sym(an, false));
    S->mbase = mbase;
    S->moff = moff;
}

/* T: all threads start in the same way, from nothing but a number. */
static void threads(An *an, State *S, uint32_t block) {
    if (!ensure(an, S, 2)) return;
    pop(an, S);
    const AV n = pop(an, S);
    if (an->in_thread) {
        st_free(S); /* that is an error */
        return;
    }
    if (is_const(n) && n.k <= 0) return;
    State T;
    st_dead(&T);
    T.dead = false;
    T.floor = T.rest_zero = true;
    push(&T, is_const(n) && n.k == 1 ? K(0) : sym(an, false));
    Frame *frame = an->frame;
    an->frame = NULL;
    an->in_thread = true;
    block_visit(an, &T, block, false);
    st_free(&T);
    an->in_thread = false;
    an->frame = frame;
    if (!an->keeps) return;
    S->nfacts = 0;
    S->rest_zero = false;
    S->writes++;
}

static void run(An *an, State *S, uint32_t from, uint32_t to) {
    const Program *p = an->p;
    for (uint32_t pc = from; pc < to && !S->dead; pc++) {
        const Op *op = &p->ops[pc];
        if (++an->steps > an->budget) an->gave_up = true;
        if (an->gave_up) {
            havoc(an, S, W_BUDGET, pc);
            return;
        }
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = p->lits[op->arg];
            if (val_is_small(v)) {
                push(S, K(val_small(v)));
            } else {
                if (!an->lit[op->arg]) an->lit[op->arg] = sym(an, true).n;
                push(S, V(an->lit[op->arg]));
            }
            break;
        }

        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        case OP_NEG: case OP_AND: case OP_OR: case OP_XOR: case OP_EQ: case OP_LT: case OP_GT:
        case OP_NOT: case OP_JOIN: case OP_LENGTH: case OP_TO_INT:
        case OP_SPLIT: case OP_CUT: case OP_FIRST: case OP_PREPEND:
            pure(an, S, op->kind);
            break;

        case OP_RAND: {
            AV n = pop(an, S);
            if (S->dead) break;
            if (is_const(n) && n.k < 1) {
                st_free(S);
            } else if (is_const(n) && n.k == 1) {
                push(S, K(0));
            } else {
                Node *r = node(an, N_OP, n, K(0));
                r->op = OP_RAND;
                push(S, V(r));
            }
            break;
        }

        case OP_DUP:
            if (ensure(an, S, 1)) push(S, S->win[S->n - 1]);
            break;
        case OP_DROP:
            pop(an, S);
            break;
        case OP_SWAP:
            if (ensure(an, S, 2)) {
                AV t = S->win[S->n - 1];
                S->win[S->n - 1] = S->win[S->n - 2];
                S->win[S->n - 2] = t;
            }
            break;
        case OP_OVER:
            if (ensure(an, S, 2)) push(S, S->win[S->n - 2]);
            break;
        case OP_ROT:
            if (ensure(an, S, 3)) {
                AV t = S->win[S->n - 3];
                S->win[S->n - 3] = S->win[S->n - 2];
                S->win[S->n - 2] = S->win[S->n - 1];
                S->win[S->n - 1] = t;
            }
            break;

        case OP_GET:
            push(S, cell_read(an, S));
            break;
        case OP_SET: {
            AV v = pop(an, S);
            cell_write(an, S, v);
            break;
        }
        case OP_CLEAR: {
            AV n = pop(an, S);
            cell_clear(an, S, n);
            break;
        }
        case OP_WHERE:
            push(S, mp_value(an, S));
            break;
        case OP_GOTO: {
            AV n = pop(an, S);
            if (S->dead) break;
            if (is_const(n)) {
                S->mbase = 0;
                S->moff = n.k;
            } else if (is_mp(n)) {
                S->mbase = (uint32_t)n.n->b.k;
                S->moff = n.n->a.k;
            } else {
                new_mbase(an, S, W_GOTO, pc);
            }
            break;
        }
        case OP_UP:
            mp_add(S, 1);
            break;
        case OP_DOWN:
            mp_add(S, -1);
            break;
        case OP_MOVE: {
            AV n = pop(an, S);
            if (S->dead) break;
            if (is_const(n)) mp_add(S, n.k);
            else new_mbase(an, S, W_MOVE, pc);
            break;
        }
        case OP_MOVE_CELL: {
            AV n = cell_read(an, S);
            if (is_const(n)) mp_add(S, n.k);
            else new_mbase(an, S, W_MOVE_CELL, pc);
            break;
        }

        /* What the map has is not followed, only whether it may get longer. */
        case OP_MAP_GET:
            pop(an, S);
            push(S, sym(an, false));
            break;
        case OP_MAP_SET:
        case OP_MAP_ADD:
            if (ensure(an, S, 2)) {
                AV key = pop(an, S), v = pop(an, S);
                if (!is_zero(v) && !is_const(key)) S->maps++;
                if (op->kind == OP_MAP_ADD) push(S, sym(an, false));
            }
            break;

        case OP_MAIN_GET:
        case OP_MAIN_SET:
        case OP_MAIN_ADD:
            main_tape(an, S, op->kind, pc);
            break;
        case OP_THREADS:
            threads(an, S, op->arg);
            break;

        case OP_BLOCK:
            push(S, K((int64_t)op->arg));
            pc = p->blocks[op->arg - 1].close;
            break;
        case OP_RETURN:
        case OP_LOOP_END:
        case OP_MLOOP_END:
            break;
        case OP_CALL: {
            AV target = pop(an, S);
            call(an, S, target, pc);
            break;
        }
        case OP_IF:
            if (ensure(an, S, 2)) {
                AV q = K(0), t = pop(an, S), f = pop(an, S);
                branch(an, S, f, t, false, q, pc);
            }
            break;
        case OP_IF_ELSE:
            if (ensure(an, S, 3)) {
                AV q = pop(an, S), t = pop(an, S), f = pop(an, S);
                branch(an, S, f, t, true, q, pc);
            }
            break;
        case OP_LOOP:
        case OP_MLOOP:
            loop_visit(an, S, pc);
            pc = op->arg;
            break;

        case OP_WRITE:
        case OP_PRINT:
            pop(an, S);
            break;
        case OP_FIXED:
            if (ensure(an, S, 2)) {
                pop(an, S);
                pop(an, S);
            }
            break;
        case OP_SYSTEM:
            if (ensure(an, S, op_pops(op))) {
                for (unsigned k = 0; k < op_pops(op); k++) pop(an, S);
                for (unsigned k = 0; k < op_pushes(op); k++) push(S, sym(an, false));
            }
            break;
        case OP_WRITE_CELL:
        case OP_PRINT_CELL:
            break;
        case OP_LINE:
        case OP_NUMBER:
            push(S, sym(an, false));
            break;
        case OP_LINE_CELL:
        case OP_NUMBER_CELL:
            cell_write(an, S, sym(an, false));
            break;

        case OP_KINDS:
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Report                                                              */
/* ------------------------------------------------------------------ */

static const char *plural(int64_t n) { return n == 1 ? "" : "s"; }

static void why_text(const An *an, uint8_t kind, uint32_t op, char *buf, size_t n) {
    const Op *o = &an->p->ops[op < an->p->nops ? op : 0];
    unsigned l = o->line, c = o->col;
    switch (kind) {
    case W_CALL:
        snprintf(buf, n, "the call at %u:%u goes to a block the compiler cannot identify", l, c);
        break;
    case W_MOVE:
        snprintf(buf, n, "j at %u:%u moves MP by a computed number", l, c);
        break;
    case W_GOTO:
        snprintf(buf, n, "t at %u:%u moves MP to a computed position", l, c);
        break;
    case W_MOVE_CELL:
        snprintf(buf, n, "J at %u:%u moves MP by a number the compiler cannot see", l, c);
        break;
    case W_IF:
        snprintf(buf, n, "the block called by ? at %u:%u changes it, and the call depends on a test", l, c);
        break;
    case W_IF_ELSE:
        snprintf(buf, n, "the two blocks called by ; at %u:%u change it differently", l, c);
        break;
    case W_LOOP:
        snprintf(buf, n, "the loop at %u:%u changes it by an amount that depends on its number of passes", l, c);
        break;
    case W_ROUNDS:
        snprintf(buf, n, "the block at %u:%u changes it by an amount that depends on how often it calls itself", l, c);
        break;
    case W_RECURSION:
        snprintf(buf, n, "the block called at %u:%u calls itself in a way the compiler cannot follow", l, c);
        break;
    case W_DEEP:
        snprintf(buf, n, "the calls at %u:%u are nested too deeply to follow", l, c);
        break;
    case W_BUDGET:
        snprintf(buf, n, "the program is too long to follow");
        break;
    case W_TANGLED:
        snprintf(buf, n, "the code at %u:%u is too tangled to follow", l, c);
        break;
    case W_START:
        snprintf(buf, n, "t moved MP to a fixed cell, and how far that was is not known");
        break;
    default:
        snprintf(buf, n, "the compiler cannot see it");
        break;
    }
}

/* The reason for a finding. For a loop whose memory grows it is worded to
 * follow "each pass ...", as the line under a warning. */
static void reason_text(const An *an, const Finding *f, bool block, char *buf, size_t n) {
    char why[200];
    if (f->from > 1) {
        /* The same reason, with the pass it starts to hold at. */
        Finding g = *f;
        g.from = 0;
        reason_text(an, &g, block, buf, n);
        size_t len = strlen(buf);
        snprintf(buf + len, n - len, " (from pass %lld on)", (long long)f->from);
        return;
    }
    const char *dir = f->b < 0 ? "down" : "up";
    long long a = (long long)f->a, b = (long long)(f->b < 0 ? -f->b : f->b);
    const char *unit = block && !f->loops ? "call" : "pass";

    switch (f->code) {
    case R_SAME:
        snprintf(buf, n, "each pass leaves the stack height and MP where they were");
        break;
    case R_RUNS:
        if (a == 1) snprintf(buf, n, "runs once");
        else snprintf(buf, n, "runs %lld times", a);
        break;
    case R_RUNS_MOST:
        snprintf(buf, n, "runs at most %lld times", a);
        break;
    case R_RUNS_KNOWN:
        snprintf(buf, n, "the number of passes is known each time it starts");
        break;
    case R_STUCK:
        snprintf(buf, n, "a pass never gets to the end of the loop");
        break;
    case R_VARIES:
        snprintf(buf, n, "what a %s does to the stack height and MP is known each time, but is not always the same", unit);
        break;
    case R_TAKES:
        if (b) snprintf(buf, n, "each pass takes %lld value%s off the stack and moves MP %s %lld without storing in new cells", a, plural(a), dir, b);
        else snprintf(buf, n, "each pass takes %lld value%s off the stack", a, plural(a));
        break;
    case R_MOVES:
        snprintf(buf, n, "each pass moves MP %s %lld without storing in new cells", dir, b);
        break;
    case R_TALLER:
        snprintf(buf, n, "leaves %lld more value%s on the stack", a, plural(a));
        break;
    case R_FILLS:
        snprintf(buf, n, "stores a value and moves MP %s %lld", dir, b);
        break;
    case R_SQUARE:
        snprintf(buf, n, "%s %s, doubling its length",
                 f->b ? (f->a ? "joins the text in a cell" : "joins a text on the stack")
                      : (f->a ? "multiplies the value in a cell" : "multiplies a value on the stack"),
                 f->b ? "to itself" : "by itself");
        break;
    case R_HEIGHT:
        why_text(an, f->why, f->why_op, why, sizeof why);
        snprintf(buf, n, "the stack height after a %s is not known: %s", unit, why);
        break;
    case R_MP:
        why_text(an, f->why, f->why_op, why, sizeof why);
        snprintf(buf, n, "the position of MP after a %s is not known: %s", unit, why);
        break;
    case R_MAYBE:
        snprintf(buf, n, "each pass moves MP %s %lld and stores into cells that may or may not be in use already", dir, b);
        break;
    case R_MAP:
        snprintf(buf, n, an->keeps ? "each %s may store in the map under a new key or in a new cell of the main tape"
                                   : "each %s may store in the map under a new key", unit);
        break;
    case R_TANGLED:
        snprintf(buf, n, "the code is too tangled to follow");
        break;
    case R_BUDGET:
        snprintf(buf, n, "the program is too long to follow");
        break;
    case R_CALL: {
        char stack[80], mp[60];
        if (a > 0) snprintf(stack, sizeof stack, "leaves %lld more value%s on the stack", a, plural(a));
        else if (a < 0) snprintf(stack, sizeof stack, "takes %lld value%s off the stack", -a, plural(-a));
        else snprintf(stack, sizeof stack, "leaves the stack height where it was");
        if (f->b) snprintf(mp, sizeof mp, "moves MP %s %lld", dir, b);
        else snprintf(mp, sizeof mp, "leaves MP where it was");
        if (!a && !f->b) snprintf(buf, n, "a call leaves the stack height and MP where they were");
        else snprintf(buf, n, "a call %s and %s", stack, mp);
        break;
    }
    case R_NO_RETURN:
        snprintf(buf, n, "a call never returns");
        break;
    case R_TAIL_BACK:
        snprintf(buf, n, "its last step calls block %lld again", a);
        break;
    case R_RECURSES:
        if (a) snprintf(buf, n, "calls itself through block %lld and still has work left to do, so every call waits for the next", a);
        else snprintf(buf, n, "calls itself and still has work left to do, so every call waits for the next");
        break;
    default:
        snprintf(buf, n, "the program is too long to follow");
        break;
    }
}

/* Writes the source line of an operation and a ^ under it, followed by
 * `text`. Long lines are cut to the part around the operation. */
static void show_line(const Program *p, const Op *o, const char *text, FILE *out) {
    size_t a = o->start, b = o->start;
    while (a > 0 && p->src[a - 1] != '\n') a--;
    while (b < p->src_len && p->src[b] != '\n' && p->src[b] != '\r') b++;

    /* Columns count code points, so step over whole ones. */
    uint32_t col = 1, first = o->col > 60 ? o->col - 40 : 1, shown = 0;
    fputs("  ", out);
    for (size_t i = a; i < b && shown < 100;) {
        size_t len = 1;
        while (i + len < b && ((unsigned char)p->src[i + len] & 0xc0) == 0x80) len++;
        if (col >= first) {
            if (p->src[i] == '\t') fputc(' ', out);
            else fwrite(p->src + i, 1, len, out);
            shown++;
        }
        col++;
        i += len;
    }
    fprintf(out, "\n  %*s^ %s\n", (int)(o->col - first), "", text);
}

static unsigned report(const An *an, FILE *out, bool warnings, bool explain) {
    const Program *p = an->p;
    unsigned count = 0;
    char reason[400], name[40];

    for (uint32_t i = 0; i < p->nops; i++) {
        const Op *o = &p->ops[i];
        if (o->kind != OP_BLOCK && o->kind != OP_LOOP && o->kind != OP_MLOOP) continue;
        const Finding *f = &an->find[an->slot[i]];
        bool block = o->kind == OP_BLOCK;
        if (block) snprintf(name, sizeof name, "block %u", (unsigned)o->arg);
        else snprintf(name, sizeof name, "loop");
        reason_text(an, f, block, reason, sizeof reason);

        bool warn = f->seen && f->answer == MEM_GROWS && f->code != R_RECURSES;
        if (warn && warnings) {
            fprintf(out, "%s:%u:%u: warning: %s\n", p->file, (unsigned)o->line, (unsigned)o->col,
                    block ? "memory grows every time this block calls itself"
                          : "memory grows on every pass");
            show_line(p, o, reason, out);
            count++;
        } else if (explain) {
            const char *answer = !f->seen || f->answer == MEM_UNKNOWN ? "is unknown"
                                 : f->answer == MEM_GROWS ? "grows" : "is bounded";
            fprintf(out, "%s:%u:%u: note: %s %s: %s%s%s\n", p->file, (unsigned)o->line,
                    (unsigned)o->col, name, answer,
                    f->loops && f->answer != MEM_GROWS ? "calls itself as its last step, and " : "",
                    reason, f->seen && f->alone ? " (checked on its own)" : "");
        }
        if (explain && f->slow)
            fprintf(out, "%s:%u:%u: note: %s grows slowly: each %s adds to it or multiplies it by another\n",
                    p->file, (unsigned)o->line, (unsigned)o->col,
                    f->slow == 2 ? "the number in a cell" : "a number on the stack",
                    block ? "call" : "pass");
    }
    return count;
}

/* ------------------------------------------------------------------ */

static bool is_region(const Op *o) {
    return o->kind == OP_BLOCK || o->kind == OP_LOOP || o->kind == OP_MLOOP;
}

unsigned memory_check(const Program *p, FILE *out, bool warnings, bool explain) {
    An an;
    State S;
    memset(&an, 0, sizeof an);
    an.p = p;
    ppmp_init(&an.rt, 0);
    an.keeps = program_uses(p, OP_MAIN_SET) || program_uses(p, OP_MAIN_ADD);
    an.slot = xalloc(p->nops * sizeof *an.slot);
    for (uint32_t i = 0; i < p->nops; i++) {
        an.slot[i] = an.nfind;
        if (is_region(&p->ops[i])) an.nfind++;
    }
    an.find = xalloc(an.nfind * sizeof *an.find);
    memset(an.find, 0, an.nfind * sizeof *an.find);
    an.log_at = xalloc(an.nfind * sizeof *an.log_at);
    memset(an.log_at, 0, an.nfind * sizeof *an.log_at);
    an.lit = xalloc(p->nlits * sizeof *an.lit);
    memset(an.lit, 0, p->nlits * sizeof *an.lit);
    base_new(&an, W_START, 0); /* base 0: the start of the program */

    /* From the start of the program: an empty stack and a tape of zeros. */
    st_dead(&S);
    S.dead = false;
    S.floor = true;
    S.rest_zero = true;
    an.budget = STEP_BUDGET;
    run(&an, &S, 0, p->nops);
    st_free(&S);

    /* What that did not reach is looked at on its own, knowing nothing
     * about the stack and the tape. */
    an.alone = true;
    an.steps = 0;
    an.budget = STEP_BUDGET / 2;
    an.gave_up = false;
    for (uint32_t b = 0; b < p->nblocks && !an.gave_up; b++) {
        if (an.find[an.slot[p->blocks[b].open]].seen) continue;
        st_unknown(&an, &S, W_ALONE, p->blocks[b].open);
        block_visit(&an, &S, b + 1, false);
        st_free(&S);
    }
    for (uint32_t i = 0; i < p->nops && !an.gave_up; i++) {
        const Op *o = &p->ops[i];
        if ((o->kind != OP_LOOP && o->kind != OP_MLOOP) || an.find[an.slot[i]].seen) continue;
        st_unknown(&an, &S, W_ALONE, i);
        loop_visit(&an, &S, i);
        st_free(&S);
    }

    unsigned count = report(&an, out, warnings, explain);

    while (an.chunk) {
        Chunk *next = an.chunk->next;
        free(an.chunk);
        an.chunk = next;
    }
    ppmp_destroy(&an.rt);
    free(an.slot);
    free(an.find);
    free(an.log);
    free(an.log_at);
    free(an.lit);
    free(an.whys);
    return count;
}
