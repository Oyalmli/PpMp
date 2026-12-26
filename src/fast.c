/* The fast interpreter behind `ppmp run`.
 *
 * interp.c runs one operation at a time and can stop anywhere, which the
 * trace and the terminal view need. This one first translates the program to
 * instructions of its own and then runs those.
 *
 * Within a run of operations without jumps the translator knows where every
 * value is, so `:`, `z`, `o`, `r` and pushed numbers cost nothing: they only
 * change what it knows. `::*7%` becomes two instructions, x*x and %7. Each one
 * takes its values from the stack, from a constant or from the last result,
 * which stays in a register (acc). At every jump the values are back in their
 * own places on the stack. Blocks used right where they are written, as in
 * {..}? and {..}{..}; and {..}@, become jumps.
 *
 * sp points into the stack and stays still for as long as the height is known.
 * Such a stretch of code is a region. It checks once, at its start, that all
 * the values it needs are there and that there is room for what it pushes.
 *
 * Errors, messages and memory counts must be those of interp.c, which
 * tests/run_fuzz.py checks. There is a second translation, the careful one,
 * that checks before every run of operations and lets interp.c do the run if
 * something is missing. It is used when the memory has a limit, when a region
 * finds too few values, and close to the limit of nested calls. */
#include "fast.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct Ins Ins;
typedef struct Fast Fast;

/* ------------------------------------------------------------------ */
/* Instructions                                                        */
/* ------------------------------------------------------------------ */

/* Each instruction holds the address of the code that runs it, and that code
 * ends with a jump to the next one. With musttail each is a function of its
 * own whose parameters stay in registers. Compilers without it get one big
 * function with computed gotos instead. FAST_GOTO=1 asks for that. */
#ifndef FAST_GOTO
#if defined(__has_attribute)
#if __has_attribute(musttail) && (defined(__aarch64__) || defined(__x86_64__))
#define FAST_GOTO 0
#endif
#endif
#endif
#ifndef FAST_GOTO
#define FAST_GOTO 1
#endif

#define ARGS Fast *f, Ins *ip, Val *sp, Val acc, int64_t mp, uint32_t depth
#if FAST_GOTO
typedef const void *Run;
#else
typedef int (*Run)(ARGS);
#endif

struct Ins {
    union {
        Run run;
        size_t id; /* its number, until the translation is done */
    };
    union {
        Val c;    /* a constant, in the form its instruction likes best */
        int64_t n; /* a distance or a position on the tape */
        Ins *to;  /* the code of the block to call */
        int (*fn)(Rt *);
    };
    Val raw;         /* the constant itself, or the block to call */
    int32_t a, b, d; /* places relative to sp, in bytes. d is for the result,
                        and jumps add it to sp */
    int32_t t;       /* how far to jump, in bytes */
    uint32_t pc;     /* the operation, for errors */
    uint8_t kind, mode;
    uint8_t flags;
    uint8_t level; /* how many of the calls around it have become jumps */
};

enum { /* flags */
    DROP_A = 1, /* nothing else holds the value in a, or in b */
    DROP_B = 2,
    KEEP = 4,   /* the stored value is used elsewhere too */
    STORE = 8,  /* the result goes to d as well as to acc */
    TAIL = 16,  /* a call that does not come back here */
    SLOW = 32   /* there is no fast way */
};

/* What math and tests do. A jump takes the kinds from LT on. */
#define KINDS(X) X(ADD) X(SUB) X(MUL) X(DIV) X(MOD) X(AND) X(OR) X(XOR) X(NEG) X(MODP) X(DIVP) \
                 X(LT) X(GE) X(GT) X(LE) X(EQ) X(NE)
#define TESTS(X, ...) X(LT, __VA_ARGS__) X(GE, __VA_ARGS__) X(GT, __VA_ARGS__) \
                      X(LE, __VA_ARGS__) X(EQ, __VA_ARGS__) X(NE, __VA_ARGS__)
enum {
#define X(k) K_##k,
    KINDS(X)
#undef X
    K_COUNT
};

/* Where values come from: S the stack, C a constant, A acc. Math and tests
 * have two, tape instructions a value and a position, where 0 is MP itself and
 * D a distance from it. */
enum { SS, SC, AS, AC, SA };
enum { FROM_S, FROM_C, FROM_A };
enum { AT_0, AT_D, AT_S, AT_A, AT_C };

#define MATH_MODES(X, k)                                                    \
    X(k, S, S, 0) X(k, S, S, 1) X(k, S, C, 0) X(k, S, C, 1) X(k, A, S, 0)   \
    X(k, A, S, 1) X(k, A, C, 0) X(k, A, C, 1) X(k, S, A, 0) X(k, S, A, 1)
#define ALL_MATH(X)                                                         \
    MATH_MODES(X, ADD) MATH_MODES(X, SUB) MATH_MODES(X, MUL)                \
    MATH_MODES(X, DIV) MATH_MODES(X, MOD) MATH_MODES(X, AND)                \
    MATH_MODES(X, OR) MATH_MODES(X, XOR)                                    \
    MATH_MODES(X, NEG) MATH_MODES(X, MODP) MATH_MODES(X, DIVP)              \
    MATH_MODES(X, LT) MATH_MODES(X, GE) MATH_MODES(X, GT)                   \
    MATH_MODES(X, LE) MATH_MODES(X, EQ) MATH_MODES(X, NE)
#define TEST_MODES(X, k) X(k, S, S) X(k, S, C) X(k, A, S) X(k, A, C)
#define ALL_TESTS(X)                                                        \
    TEST_MODES(X, LT) TEST_MODES(X, GE) TEST_MODES(X, GT)                   \
    TEST_MODES(X, LE) TEST_MODES(X, EQ) TEST_MODES(X, NE)
#define ALL_GET(X)                                                          \
    X(0, 0) X(0, 1) X(D, 0) X(D, 1) X(S, 0) X(S, 1) X(A, 0) X(A, 1) X(C, 0) X(C, 1)
#define ALL_SET(X)                                                          \
    X(0, S) X(0, C) X(0, A) X(D, S) X(D, C) X(D, A) X(S, S) X(S, C) X(S, A) \
    X(A, S) X(A, C) X(A, A) X(C, S) X(C, C) X(C, A)
/* On the map: where the key is, or the value and the key. */
#define ALL_MAP_GET(X) X(S, 0) X(S, 1) X(C, 0) X(C, 1) X(A, 0) X(A, 1)
#define ALL_MAP_SET(X) X(S, S) X(S, C) X(S, A) X(C, S) X(C, C) X(C, A) X(A, S) X(A, C) X(A, A)
#define ALL_MAP_ADD(X)                                                      \
    X(S, S, 0) X(S, S, 1) X(S, C, 0) X(S, C, 1) X(S, A, 0) X(S, A, 1)       \
    X(C, S, 0) X(C, S, 1) X(C, C, 0) X(C, C, 1) X(C, A, 0) X(C, A, 1)       \
    X(A, S, 0) X(A, S, 1) X(A, C, 0) X(A, C, 1) X(A, A, 0) X(A, A, 1)
#define OTHERS(X)                                                           \
    X(LDC0) X(LDC1) X(WHERE0) X(WHERE1)                                     \
    X(MP_D) X(MP_S) X(MP_A) X(MP_C) X(MOVE_MP)                              \
    X(CELL_0) X(CELL_D)                                                     \
    X(PUT) X(MOVE) X(COPY) X(SWAP) X(DROP_S) X(DROP_A)                      \
    X(RT) X(THREADS) X(CHECK) X(BLOCK_CHECK) X(ENTER) X(JMP)                           \
    X(CALL) X(TAIL_CALL) X(LINK) X(CAREFUL_CALL) X(CAREFUL_TAIL_CALL) X(CALL_S) X(CALL_A) X(IF) X(IF_ELSE)       \
    X(RET) X(END) X(REPLACED) SLOW_WAYS(X)
/* Kept apart, so that what they need does not get in the way of the others. */
#define SLOW_WAYS(X)                                                        \
    X(math_slow) X(test_slow) X(pos_slow) X(get_slow) X(set_slow)           \
    X(cell_slow) X(map_slow) X(call_slow) X(check_slow) X(block_slow) X(drop_slow)

/* Instructions that often come after each other also exist as one, which does
 * both without the jump between them. The second stays where it is in the
 * code: other jumps may lead to it, and if the first takes its slow way, it
 * goes on with the second as usual. A pair can be the second half of another. */
#define LOOP_ENDS(X, name, how)                                             \
    X(name, ADDSC1_JLTAC, how, DO_ADDSC1_JLTAC)                             \
    X(name, SUBSC1_JNEAC, how, DO_SUBSC1_JNEAC)
#define DO_ADDSC1_JLTAC DO_MATH(ADD, S, C, 1) DO_TEST(LT, A, C)
#define DO_SUBSC1_JNEAC DO_MATH(SUB, S, C, 1) DO_TEST(NE, A, C)
#define DO_ADDAS0_SET0A DO_MATH(ADD, A, S, 0) DO_SET(0, A)
#define DO_ADDAC0_SET0A DO_MATH(ADD, A, C, 0) DO_SET(0, A)
#define AFTER_GET(X, p)                                                     \
    X(GET##p##0, ADDAS0, DO_GET(p, 0), DO_MATH(ADD, A, S, 0))               \
    X(GET##p##0, ADDAC0, DO_GET(p, 0), DO_MATH(ADD, A, C, 0))               \
    X(GET##p##0, ADDAS0_SET0A, DO_GET(p, 0), DO_ADDAS0_SET0A)               \
    X(GET##p##0, ADDAC0_SET0A, DO_GET(p, 0), DO_ADDAC0_SET0A)               \
    X(GET##p##0, JNEAC, DO_GET(p, 0), DO_TEST(NE, A, C))                    \
    X(GET##p##0, JEQAC, DO_GET(p, 0), DO_TEST(EQ, A, C))
#define PAIRS(X)                                                            \
    X(ADDSC1, JLTAC, DO_MATH(ADD, S, C, 1), DO_TEST(LT, A, C))              \
    X(ADDSC1, JLTAS, DO_MATH(ADD, S, C, 1), DO_TEST(LT, A, S))              \
    X(ADDSC1, JNEAC, DO_MATH(ADD, S, C, 1), DO_TEST(NE, A, C))              \
    X(SUBSC1, JNEAC, DO_MATH(SUB, S, C, 1), DO_TEST(NE, A, C))              \
    X(SUBSC1, JGTAC, DO_MATH(SUB, S, C, 1), DO_TEST(GT, A, C))              \
    X(ADDSS1, JLTAC, DO_MATH(ADD, S, S, 1), DO_TEST(LT, A, C))              \
    LOOP_ENDS(X, SET0A, DO_SET(0, A))                                       \
    LOOP_ENDS(X, SETSA, DO_SET(S, A))                                       \
    LOOP_ENDS(X, SETAS, DO_SET(A, S))                                       \
    LOOP_ENDS(X, SETSC, DO_SET(S, C))                                       \
    X(ADDAS0, SET0A, DO_MATH(ADD, A, S, 0), DO_SET(0, A))                   \
    X(ADDAC0, SET0A, DO_MATH(ADD, A, C, 0), DO_SET(0, A))                   \
    X(SUBAC0, SET0A, DO_MATH(SUB, A, C, 0), DO_SET(0, A))                   \
    AFTER_GET(X, 0) AFTER_GET(X, D) AFTER_GET(X, S) AFTER_GET(X, A) AFTER_GET(X, C) \
    X(MULSC0, ADDAC0, DO_MATH(MUL, S, C, 0), DO_MATH(ADD, A, C, 0))         \
    X(MULAC0, ADDAS0, DO_MATH(MUL, A, C, 0), DO_MATH(ADD, A, S, 0))         \
    X(MULAC0, ADDAC0, DO_MATH(MUL, A, C, 0), DO_MATH(ADD, A, C, 0))         \
    X(ADDAC0, MODAC0, DO_MATH(ADD, A, C, 0), DO_MATH(MOD, A, C, 0))         \
    X(ADDAC0, MODAC1, DO_MATH(ADD, A, C, 0), DO_MATH(MOD, A, C, 1))         \
    X(ADDAC0, MODPAC1, DO_MATH(ADD, A, C, 0), DO_MATH(MODP, A, C, 1))       \
    X(ADDAS0, MODAC0, DO_MATH(ADD, A, S, 0), DO_MATH(MOD, A, C, 0))         \
    X(ADDAS0, MODAC1, DO_MATH(ADD, A, S, 0), DO_MATH(MOD, A, C, 1))         \
    X(MODSC0, JEQAC, DO_MATH(MOD, S, C, 0), DO_TEST(EQ, A, C))              \
    X(MODSC0, JNEAC, DO_MATH(MOD, S, C, 0), DO_TEST(NE, A, C))              \
    X(MODPSC0, JEQAC, DO_MATH(MODP, S, C, 0), DO_TEST(EQ, A, C))            \
    X(MODPSC0, JNEAC, DO_MATH(MODP, S, C, 0), DO_TEST(NE, A, C))            \
    X(ADDSC1, JMP, DO_MATH(ADD, S, C, 1), JUMP;)                            \
    X(ADDAC1, JMP, DO_MATH(ADD, A, C, 1), JUMP;)                            \
    X(ADDSS1, RET, DO_MATH(ADD, S, S, 1), DO_RET)                           \
    X(ADDSC1, RET, DO_MATH(ADD, S, C, 1), DO_RET)                           \
    X(CHECK, ADDSS1, DO_CHECK, DO_MATH(ADD, S, S, 1))                       \
    X(CHECK, SUBSC1, DO_CHECK, DO_MATH(SUB, S, C, 1))                       \
    X(CHECK, SUBSC1_JNEAC, DO_CHECK, DO_SUBSC1_JNEAC)                       \
    X(CHECK, JLTSC, DO_CHECK, DO_TEST(LT, S, C))                            \
    X(CHECK, JGESC, DO_CHECK, DO_TEST(GE, S, C))                            \
    X(CHECK, JEQSC, DO_CHECK, DO_TEST(EQ, S, C))                            \
    X(CHECK, JNESC, DO_CHECK, DO_TEST(NE, S, C))

enum { /* instructions */
#define X(k, a, b, d) R_##k##a##b##d,
    ALL_MATH(X)
#undef X
#define X(k, a, b) R_J##k##a##b,
    ALL_TESTS(X)
#undef X
#define X(p, d) R_GET##p##d,
    ALL_GET(X)
#undef X
#define X(p, v) R_SET##p##v,
    ALL_SET(X)
#undef X
#define X(k, d) R_MAPGET##k##d,
    ALL_MAP_GET(X)
#undef X
#define X(v, k) R_MAPSET##v##k,
    ALL_MAP_SET(X)
#undef X
#define X(v, k, d) R_MAPADD##v##k##d,
    ALL_MAP_ADD(X)
#undef X
#define X(name) R_##name,
    OTHERS(X)
#undef X
#define X(first, second, do1, do2) R_##first##_##second,
    PAIRS(X)
#undef X
    R_COUNT
};
static Run runs[R_COUNT];

/* The two translations of a block, or of the whole program (unit 0). */
typedef struct Unit {
    Ins *code[2];      /* [1] is the careful one; NULL until it is needed */
    uint32_t n[2];     /* instructions in it */
    struct Region *regions; /* those of the careful one */
} Unit;

typedef struct Region { /* where a region starts */
    uint32_t pc, ins;
} Region;

struct Fast {
    Val *lo, *hi;     /* the ends of the stack */
    Rt *rt;
    const Ins **ret;  /* the call each waiting block returns to */
    Ins **entry;      /* units[i + 1].code[0], for block i + 1 */
    uint32_t nblocks;
    uint32_t deep;    /* from here on calls go the careful way */
    uint32_t callee;  /* for call_slow */
    bool limited;     /* memory is limited, so everything is careful */
    Interp *in;
    const Program *prog;
    void (*need_input)(Rt *rt);
    Unit *units;
    uint8_t *role;     /* for each { and [, see find_shapes */
    const Ins **threads_ret; /* what `ret` is for threads, or NULL */
};

static Ins *unit_code(Fast *f, uint32_t unit, bool careful);
static int run_threads(Fast *f, uint32_t block, uint32_t depth);

/* A block with this many calls around it that have become jumps is called in
 * the usual way, so that depth can be checked once for all of them. */
#define MAX_LEVEL 16

/* ------------------------------------------------------------------ */
/* The rare cases, which take their time                               */
/* ------------------------------------------------------------------ */

#define RARE __attribute__((noinline, cold))

static void (*replaced)(void); /* see fast_replace */

static void *need_mem(void *p) {
    if (!p) ppmp_fatal("out of memory");
    return p;
}

static void stack_moved(Fast *f) {
    f->lo = f->rt->stack;
    f->hi = f->rt->stack + f->rt->cap;
}

static Val *place(Val *sp, int32_t offset) { return (Val *)((char *)sp + offset); }

/* The two operands of math or a test. */
static void operands(const Ins *ip, Val *sp, Val acc, Val *a, Val *b) {
    *a = ip->mode == AS || ip->mode == AC ? acc : *place(sp, ip->a);
    *b = ip->mode == SC || ip->mode == AC ? ip->raw : ip->mode == SA ? acc : *place(sp, ip->b);
}

/* Math and tests on any values, done by the runtime's own operations on a stack
 * with room for just the two. So nothing here depends on how large numbers are
 * kept, and the count of each value is what interp.c would have. Returns false
 * for an error. */
static __attribute__((noinline)) bool by_runtime(Fast *f, const Ins *ip, Val *sp, Val acc, Val *result) {
    static int (*const fn[K_COUNT])(Rt *) = {
        [K_ADD] = ppmp_add_any, [K_SUB] = ppmp_sub_any, [K_MUL] = ppmp_mul_any,
        [K_DIV] = ppmp_div_any, [K_DIVP] = ppmp_div_any, [K_MOD] = ppmp_mod_any,
        [K_MODP] = ppmp_mod_any, [K_AND] = ppmp_and_any, [K_OR] = ppmp_or_any, [K_XOR] = ppmp_xor_any, [K_NEG] = ppmp_negate,
        [K_LT] = ppmp_less_any, [K_GE] = ppmp_less_any, [K_GT] = ppmp_greater_any,
        [K_LE] = ppmp_greater_any, [K_EQ] = ppmp_equal_any, [K_NE] = ppmp_equal_any,
    };
    Rt *rt = f->rt;
    Val two[2];
    operands(ip, sp, acc, &two[0], &two[1]);
    if (!(ip->flags & DROP_A)) val_keep(two[0]);
    if (!(ip->flags & DROP_B)) val_keep(two[1]);
    f->in->pc = ip->pc;
    rt->stack = two;
    rt->cap = 2;
    rt->sp = ip->kind == K_NEG ? 1 : 2;
    int st = fn[ip->kind](rt);
    rt->stack = f->lo;
    rt->cap = (size_t)(f->hi - f->lo);
    if (st != PPMP_OK) return false;
    /* There are no operations for the opposite tests. */
    bool turn = ip->kind == K_GE || ip->kind == K_LE || ip->kind == K_NE;
    *result = turn ? VAL_ONE - two[0] : two[0];
    return true;
}

/* MP moves: a distance that leaves the tape, or a position that is not a
 * small number. Returns false for an error. */
static RARE bool slow_pos(Fast *f, const Ins *ip, Val *sp, Val acc, int64_t *mp) {
    f->in->pc = ip->pc;
    if (ip->mode == AT_D) {
        int64_t to;
        if (!__builtin_add_overflow(*mp, ip->n, &to)) {
            *mp = to;
            return true;
        }
        /* One of several ^ or v in a row goes too far: find out which. */
        OpKind kind = ip->n > 0 ? OP_UP : OP_DOWN;
        uint64_t left = ip->n > 0 ? (uint64_t)INT64_MAX - (uint64_t)*mp
                                  : (uint64_t)*mp - (uint64_t)INT64_MIN;
        uint32_t pc = ip->pc;
        for (;; pc++)
            if (f->prog->ops[pc].kind == kind && left-- == 0) break;
        f->in->pc = pc;
        ppmp_off_tape(f->rt);
        return false;
    }
    Val v = ip->mode == AT_S ? *place(sp, ip->b) : ip->mode == AT_A ? acc : ip->raw;
    if (!val_to_i64(v, mp)) {
        ppmp_off_tape(f->rt);
        return false;
    }
    if (ip->flags & DROP_B) val_drop(v);
    return true;
}

static __attribute__((noinline)) void slow_set(Fast *f, const Ins *ip, Val *sp, Val acc, int64_t mp) {
    Val v = ip->kind == FROM_S ? *place(sp, ip->a) : ip->kind == FROM_A ? acc : ip->raw;
    if (ip->flags & KEEP) val_keep(v);
    f->in->pc = (uint32_t)ip->d;
    tape_set(&f->rt->tape, mp, v);
}

static __attribute__((noinline)) Val slow_get(Fast *f, int64_t mp) {
    return val_keep(tape_get(&f->rt->tape, mp));
}

/* G S A on any values. The mode says where they are. */
enum { MAP_GET, MAP_SET, MAP_ADD };
static __attribute__((noinline)) Val slow_map(Fast *f, const Ins *ip, Val *sp, Val acc) {
    Map *m = &f->rt->map;
    const int from_v = ip->mode / 3, from_k = ip->mode % 3;
    const Val v = from_v == FROM_S ? *place(sp, ip->a) : from_v == FROM_A ? acc : ip->raw;
    const Val key = from_k == FROM_S ? *place(sp, ip->b) : from_k == FROM_A ? acc : ip->c;
    Val r = VAL_ZERO;
    f->in->pc = ip->pc;
    if (ip->kind != MAP_GET && !(ip->flags & DROP_A)) val_keep(v);
    if (ip->kind == MAP_GET) r = val_keep(map_get_any(m, key));
    else if (ip->kind == MAP_SET) map_set_any(m, key, v);
    else r = map_add_any(m, key, v);
    if (ip->flags & DROP_B) val_drop(key);
    return r;
}

/* Lets interp.c run the next n operations, which have no jumps in them. */
static RARE int run_exact(Fast *f, uint64_t n) {
    Interp *in = f->in;
    uint64_t end = in->steps + n;
    while (in->steps < end) {
        int st = interp_run(in, end - in->steps);
        if (st == INTERP_WAIT) f->need_input(f->rt);
        else if (st == INTERP_ERROR) return st;
        else if (st == INTERP_DONE) break;
    }
    return INTERP_MORE;
}

/* interp.c keeps 4 bytes for each waiting call. Where memory is limited, they
 * must be counted here too. */
static RARE void count_calls(Fast *f, size_t n) {
    Interp *in = f->in;
    while (n > in->ret_cap) {
        size_t cap = in->ret_cap ? in->ret_cap * 2 : 64;
        in->ret = ppmp_realloc(in->ret, in->ret_cap * sizeof *in->ret, cap * sizeof *in->ret);
        in->ret_cap = cap;
    }
}

/* Calls take the slow way where they get near the limit, or would need more
 * memory that is counted. */
static void set_deep(Fast *f) {
    f->deep = PPMP_MAX_DEPTH - MAX_LEVEL - 1;
    if (f->limited && f->in->ret_cap < f->deep) f->deep = (uint32_t)f->in->ret_cap;
}

/* One more call, when `depth` calls are waiting. */
static bool enter(Fast *f, uint32_t pc, uint32_t depth) {
    f->in->pc = pc;
    if (depth >= PPMP_MAX_DEPTH) {
        ppmp_too_deep(f->rt);
        return false;
    }
    if (f->limited) {
        count_calls(f, (size_t)depth + 1);
        set_deep(f);
    }
    return true;
}

/* The same for operations that come right after each other, where a T is one of them
 * with all that its threads do. */
static RARE int run_these(Fast *f, uint64_t n, uint32_t depth) {
    Interp *in = f->in;
    const Program *p = f->prog;
    const Op *ops = p->ops;
    while (n) {
        uint64_t k = 0;
        for (uint32_t pc = in->pc; k < n && ops[pc].kind != OP_THREADS; k++)
            pc = ops[pc].kind == OP_BLOCK ? p->blocks[ops[pc].arg - 1].close + 1 : pc + 1;
        int st = k ? run_exact(f, k) : INTERP_MORE;
        if (st != INTERP_MORE || !(n -= k)) return st;
        const uint32_t pc = in->pc;
        in->last = pc;
        if (run_threads(f, ops[pc].arg, depth) != PPMP_OK) return INTERP_ERROR;
        in->pc = pc + 1;
        n--;
    }
    return INTERP_MORE;
}

/* The start of a block when its stack is too short or too full. */
static RARE int slow_block(Fast *f, const Ins *ip, Val **sp, int64_t *mp, uint32_t depth) {
    Rt *rt = f->rt;
    *sp = place(*sp, ip->d);
    bool few = (char *)*sp - (char *)f->lo < ip->a;
    rt->sp = (size_t)(place(*sp, ip[1].a) - rt->stack);
    rt->mp = *mp;
    f->in->pc = ip->pc;
    int st = run_these(f, (uint64_t)ip[1].d, depth);
    /* With too few values, one of the operations fails. If it was none of
     * these, it is the one that ends the block. */
    if (st == INTERP_MORE && few) st = run_these(f, 1, depth);
    if (st == INTERP_ERROR) return st;
    stack_moved(f);
    *sp = rt->stack + rt->sp - ip[1].b / (int32_t)sizeof(Val);
    *mp = rt->mp;
    return INTERP_MORE;
}

/* The start of a region when the stack is too short or too full. */
static RARE Ins *slow_check(Fast *f, Ins *ip, Val **sp) {
    Val *top = place(*sp, ip->d);
    if ((char *)top - (char *)f->lo < ip->a) {
        /* It may still be fine if the program never gets to where the values
         * are needed. */
        uint32_t unit = (uint32_t)ip->raw;
        Ins *code = unit_code(f, unit, true);
        const Region *region = f->units[unit].regions;
        while (region->pc != ip->pc) region++;
        *sp = place(top, -code[region->ins].d);
        return code + region->ins;
    }
    size_t at = (size_t)(top - f->lo);
    f->in->pc = ip->pc;
    while ((char *)f->hi - (char *)(f->lo + at) < ip->b) {
        ppmp_grow(f->rt);
        stack_moved(f);
    }
    *sp = f->lo + at;
    return ip + 1;
}

/* ------------------------------------------------------------------ */
/* The instructions                                                    */
/* ------------------------------------------------------------------ */

/* The cell at pos if there is a quick way to it, or NULL. */
PPMP_HOT Val *near_cell(Fast *f, int64_t pos) {
    Tape *t = &f->rt->tape;
    if (tape_in_window(t, pos)) return (Val *)t->cell0 + pos;
    uint64_t k = (uint64_t)pos - (uint64_t)t->far.last;
    return k < t->far.nlast ? &t->far.last_cell[k] : NULL;
}
/* The same for storing v. A 0 outside the window has to be counted. */
PPMP_HOT Val *near_cell_for(Fast *f, int64_t pos, Val v) {
    Tape *t = &f->rt->tape;
    if (tape_in_window(t, pos)) return (Val *)t->cell0 + pos;
    uint64_t k = (uint64_t)pos - (uint64_t)t->far.last;
    return k < t->far.nlast && !val_is_zero(v) ? &t->far.last_cell[k] : NULL;
}

#if FAST_GOTO
#pragma GCC diagnostic ignored "-Wpedantic"
#define RUN(name) R_##name##_: __attribute__((unused));
#define NEXT goto *ip->run
#define GO(name) goto R_##name##_
#else
#define CALL_ARGS f, ip, sp, acc, mp, depth
#define RUN(name) static int run_##name(ARGS)
#define NEXT __attribute__((musttail)) return ip->run(CALL_ARGS)
#define GO(name) __attribute__((musttail)) return run_##name(CALL_ARGS)
#define X(name) static int run_##name(ARGS);
OTHERS(X)
#undef X
#define X(name) static __attribute__((noinline)) int run_##name(ARGS);
SLOW_WAYS(X)
#undef X
#pragma GCC diagnostic ignored "-Wunused-parameter"
#if defined(__GNUC__) && !defined(__clang__)
/* Nothing keeps the addresses that the slow ways are given. */
#pragma GCC diagnostic ignored "-Wmaybe-musttail-local-addr"
#endif
#endif
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define AT(offset) (*(Val *)((char *)sp + (offset)))
#define SMALL(v) LIKELY(val_is_small(v))
#define JUMP do { sp = (Val *)((char *)sp + ip->d); ip = (Ins *)((char *)ip + ip->t); NEXT; } while (0)

#define A_S AT(ip->a)
#define A_A acc
#define B_S AT(ip->b)
#define B_A acc
#define B_C ip->c

/* Math on small numbers, true if it worked: _V on two values, _C with a
 * constant that prepare() has changed to suit. */
#define ADD_V(a, b, r) val_small_add(a, b, r)
#define SUB_V(a, b, r) val_small_sub(a, b, r)
#define MUL_V(a, b, r) val_small_mul(a, b, r)
#define DIV_V(a, b, r) val_small_div(a, b, r)
#define MOD_V(a, b, r) val_small_mod(a, b, r)
#define AND_V(a, b, r) val_small_and(a, b, r)
#define OR_V(a, b, r) val_small_or(a, b, r)
#define XOR_V(a, b, r) val_small_xor(a, b, r)
#define NEG_V(a, b, r) (val_is_small(a) && !__builtin_sub_overflow((int64_t)0, (int64_t)(a), (int64_t *)(r)))
#define ADD_C(a, c, r) (val_is_small(a) && !__builtin_add_overflow((int64_t)(a), (int64_t)(c), (int64_t *)(r)))
#define SUB_C(a, c, r) (val_is_small(a) && !__builtin_sub_overflow((int64_t)(a), (int64_t)(c), (int64_t *)(r)))
#define MUL_C(a, c, r) (val_is_small(a) && !__builtin_mul_overflow((int64_t)(a), (int64_t)(c), (int64_t *)(r)))
/* c is a word here, see val_small_div. */
PPMP_HOT bool DIV_C(Val a, Val c, Val *r) {
    int64_t n = (int64_t)a, b = (int64_t)c, q = n / b, m = n % b;
    *r = val_of_small(q - (m != 0 && (m ^ b) < 0));
    return val_is_small(a);
}
PPMP_HOT bool MOD_C(Val a, Val c, Val *r) {
    int64_t b = (int64_t)c, m = (int64_t)a % b;
    *r = (Val)(m != 0 && (m ^ b) < 0 ? m + b : m);
    return val_is_small(a);
}
#define AND_C(a, c, r) (*(r) = (a) & (c), val_is_small(a))
#define OR_C(a, c, r) (*(r) = (a) | (c), val_is_small(a))
#define XOR_C(a, c, r) (*(r) = (a) ^ (c), val_is_small(a))
#define NEG_C NEG_V
/* By a power of two: the word of n is 2n, so both work on it directly. */
#define MODP_C(a, c, r) (*(r) = (a) & (c), val_is_small(a))
#define DIVP_C(a, c, r) (*(r) = (Val)((int64_t)(a) >> (c)) & ~(Val)1, val_is_small(a))
#define MODP_V MODP_C
#define DIVP_V DIVP_C
#define TEST_LT <
#define TEST_GE >=
#define TEST_GT >
#define TEST_LE <=
#define TEST_EQ ==
#define TEST_NE !=
#define TEST_V(k, a, b, r) (*(r) = (Val)((int64_t)(a) TEST_##k (int64_t)(b)) * 2, val_is_small((a) | (b)))
#define TEST_C(k, a, c, r) (*(r) = (Val)((int64_t)(a) TEST_##k (int64_t)(c)) * 2, val_is_small(a))
#define LT_V(a, b, r) TEST_V(LT, a, b, r)
#define GE_V(a, b, r) TEST_V(GE, a, b, r)
#define GT_V(a, b, r) TEST_V(GT, a, b, r)
#define LE_V(a, b, r) TEST_V(LE, a, b, r)
#define EQ_V(a, b, r) TEST_V(EQ, a, b, r)
#define NE_V(a, b, r) TEST_V(NE, a, b, r)
#define LT_C(a, b, r) TEST_C(LT, a, b, r)
#define GE_C(a, b, r) TEST_C(GE, a, b, r)
#define GT_C(a, b, r) TEST_C(GT, a, b, r)
#define LE_C(a, b, r) TEST_C(LE, a, b, r)
#define EQ_C(a, b, r) TEST_C(EQ, a, b, r)
#define NE_C(a, b, r) TEST_C(NE, a, b, r)

#define WAY_S V
#define WAY_A V
#define WAY_C C
#define PASTE_(x, y) x##_##y
#define PASTE(x, y) PASTE_(x, y)
#define BOTH_SMALL_S(a, b) val_is_small((a) | (b))
#define BOTH_SMALL_C(a, b) val_is_small(a)

/* What an instruction does, without going on to the next. */
#define DO_MATH(k, x, y, store)                                             \
    {                                                                       \
        Val va = A_##x, vb = B_##y, r;                                      \
        (void)vb;                                                           \
        if (!LIKELY(PASTE(k, WAY_##y)(va, vb, &r))) GO(math_slow);          \
        acc = r;                                                            \
        if (store) AT(ip->d) = r;                                           \
        ip++;                                                               \
    }
#define DO_TEST(k, x, y)                                                    \
    {                                                                       \
        Val va = A_##x, vb = B_##y;                                         \
        if (!LIKELY(BOTH_SMALL_##y(va, vb))) GO(test_slow);                 \
        if ((int64_t)va TEST_##k (int64_t)vb) JUMP;                         \
        ip++;                                                               \
    }
#define POS_0
#define POS_D                                                               \
    {                                                                       \
        int64_t to;                                                         \
        if (__builtin_expect(__builtin_add_overflow(mp, ip->n, &to), 0)) GO(pos_slow); \
        mp = to;                                                            \
    }
#define POS_S { Val to = AT(ip->b); if (!SMALL(to)) GO(pos_slow); mp = val_small(to); }
#define POS_A { if (!SMALL(acc)) GO(pos_slow); mp = val_small(acc); }
#define POS_C mp = ip->n;
#define DO_GET(p, store)                                                    \
    {                                                                       \
        POS_##p                                                             \
        const Val *cell = near_cell(f, mp);                                 \
        if (!LIKELY(cell && val_is_small(*cell))) GO(get_slow);                       \
        acc = *cell;                                                        \
        if (store) AT(ip->d) = acc;                                         \
        ip++;                                                               \
    }
#define V_S AT(ip->a)
#define V_C ip->raw
#define V_A acc
/* Only a cell that has a small number and gets one is changed here. */
#define DO_SET(p, v)                                                        \
    {                                                                       \
        Val value = V_##v;                                                  \
        POS_##p                                                             \
        Val *cell = near_cell_for(f, mp, value);                                       \
        if (!LIKELY(cell && val_is_small(*cell | value))) GO(set_slow);     \
        *cell = value;                                                      \
        ip++;                                                               \
    }

/* The map, for small keys that have small values. */
#define DO_MAPGET(k, store)                                                 \
    {                                                                       \
        const Val key = B_##k;                                              \
        if (!SMALL(key)) GO(map_slow);                                      \
        const Val v = map_get(&f->rt->map, key);                            \
        if (!SMALL(v)) GO(map_slow);                                        \
        acc = v;                                                            \
        if (store) AT(ip->d) = v;                                           \
        ip++;                                                               \
    }
/* What was found last is stored right here. All else is a call anyway. */
#define DO_MAPSET(v, k)                                                     \
    {                                                                       \
        const Val value = V_##v, key = B_##k;                               \
        Map *m = &f->rt->map;                                               \
        if (!LIKELY(m->last && m->last_key == key && val_is_small(value | *m->last))) GO(map_slow); \
        *m->last = value;                                                   \
        ip++;                                                               \
    }
#define DO_MAPADD(v, k, store)                                              \
    {                                                                       \
        const Val value = V_##v, key = B_##k;                               \
        Val sum;                                                            \
        if (!LIKELY(val_is_small(key) && map_add(&f->rt->map, key, value, &sum))) GO(map_slow); \
        acc = sum;                                                          \
        if (store) AT(ip->d) = sum;                                         \
        ip++;                                                               \
    }

#if FAST_GOTO
static int run_code(ARGS) {
    if (!f) { /* fill in the table */
#define X(k, a, b, d) runs[R_##k##a##b##d] = &&R_##k##a##b##d##_;
        ALL_MATH(X)
#undef X
#define X(k, a, b) runs[R_J##k##a##b] = &&R_J##k##a##b##_;
        ALL_TESTS(X)
#undef X
#define X(p, d) runs[R_GET##p##d] = &&R_GET##p##d##_;
        ALL_GET(X)
#undef X
#define X(p, v) runs[R_SET##p##v] = &&R_SET##p##v##_;
        ALL_SET(X)
#undef X
#define X(k, d) runs[R_MAPGET##k##d] = &&R_MAPGET##k##d##_;
        ALL_MAP_GET(X)
#undef X
#define X(v, k) runs[R_MAPSET##v##k] = &&R_MAPSET##v##k##_;
        ALL_MAP_SET(X)
#undef X
#define X(v, k, d) runs[R_MAPADD##v##k##d] = &&R_MAPADD##v##k##d##_;
        ALL_MAP_ADD(X)
#undef X
#define X(name) runs[R_##name] = &&R_##name##_;
        OTHERS(X)
#undef X
#define X(first, second, do1, do2) runs[R_##first##_##second] = &&R_##first##_##second##_;
        PAIRS(X)
#undef X
        return 0;
    }
    NEXT;
#endif

#define X(k, a, b, d) RUN(k##a##b##d) { DO_MATH(k, a, b, d) NEXT; }
ALL_MATH(X)
#undef X
#define X(k, a, b) RUN(J##k##a##b) { DO_TEST(k, a, b) NEXT; }
ALL_TESTS(X)
#undef X
#define X(p, d) RUN(GET##p##d) { DO_GET(p, d) NEXT; }
ALL_GET(X)
#undef X
#define X(p, v) RUN(SET##p##v) { DO_SET(p, v) NEXT; }
ALL_SET(X)
#undef X

#define X(k, d) RUN(MAPGET##k##d) { DO_MAPGET(k, d) NEXT; }
ALL_MAP_GET(X)
#undef X
#define X(v, k) RUN(MAPSET##v##k) { DO_MAPSET(v, k) NEXT; }
ALL_MAP_SET(X)
#undef X
#define X(v, k, d) RUN(MAPADD##v##k##d) { DO_MAPADD(v, k, d) NEXT; }
ALL_MAP_ADD(X)
#undef X

RUN(math_slow) {
    Val r;
    if (!by_runtime(f, ip, sp, acc, &r)) return INTERP_ERROR;
    acc = r;
    if (ip->flags & STORE) AT(ip->d) = r;
    ip++;
    NEXT;
}
RUN(test_slow) {
    Val yes;
    if (ip->kind >= K_EQ && !(ip->flags & SLOW) && (ip->mode == SC || ip->mode == AC)) {
        /* A large value is never equal to a small constant. This is what the
         * end of a loop over a text asks each time. */
        if (ip->flags & DROP_A) val_drop(ip->mode == AC ? acc : AT(ip->a));
        if (ip->kind == K_NE) JUMP;
        ip++;
        NEXT;
    }
    by_runtime(f, ip, sp, acc, &yes); /* tests do not fail */
    if (!val_is_zero(yes)) JUMP;
    ip++;
    NEXT;
}
RUN(pos_slow) {
    if (!slow_pos(f, ip, sp, acc, &mp)) return INTERP_ERROR;
    if (ip->level == OP_GET) GO(get_slow);
    if (ip->level == OP_SET) GO(set_slow);
    if (ip->level == OP_MLOOP_END) GO(cell_slow);
    ip++;
    NEXT;
}
RUN(get_slow) {
    acc = slow_get(f, mp);
    if (ip->flags & STORE) AT(ip->d) = acc;
    ip++;
    NEXT;
}
RUN(set_slow) {
    slow_set(f, ip, sp, acc, mp);
    ip++;
    NEXT;
}

RUN(map_slow) {
    const Val r = slow_map(f, ip, sp, acc);
    if (ip->kind != MAP_SET) acc = r;
    if (ip->flags & STORE) AT(ip->d) = r;
    ip++;
    NEXT;
}

RUN(LDC0) { acc = val_keep(ip->raw); ip++; NEXT; }
RUN(LDC1) { acc = val_keep(ip->raw); AT(ip->d) = acc; ip++; NEXT; }
RUN(WHERE0) {
    f->in->pc = ip->pc;
    acc = val_from_i64(mp);
    ip++;
    NEXT;
}
RUN(WHERE1) {
    f->in->pc = ip->pc;
    AT(ip->d) = acc = val_from_i64(mp);
    ip++;
    NEXT;
}

RUN(MP_D) { POS_D ip++; NEXT; }
RUN(MP_S) { POS_S ip++; NEXT; }
RUN(MP_A) { POS_A ip++; NEXT; }
RUN(MP_C) { POS_C ip++; NEXT; }
RUN(MOVE_MP) {
    Val v = ip->mode == AT_S ? AT(ip->b) : ip->mode == AT_A ? acc : ip->raw;
    int64_t n;
    if (!val_to_i64(v, &n) || __builtin_add_overflow(mp, n, &mp)) {
        f->in->pc = ip->pc;
        ppmp_off_tape(f->rt);
        return INTERP_ERROR;
    }
    if (ip->flags & DROP_B) val_drop(v);
    ip++;
    NEXT;
}

/* The end of a memory loop. */
RUN(CELL_0) {
    const Val *cell = near_cell(f, mp);
    if (!LIKELY(cell)) GO(cell_slow);
    if (*cell != VAL_ZERO) JUMP;
    ip++;
    NEXT;
}
RUN(CELL_D) { POS_D GO(CELL_0); }
RUN(cell_slow) {
    if (tape_get(&f->rt->tape, mp) != VAL_ZERO) JUMP;
    ip++;
    NEXT;
}

/* Between places on the stack. */
RUN(PUT) { AT(ip->d) = val_keep(ip->raw); ip++; NEXT; }
RUN(MOVE) { AT(ip->d) = AT(ip->a); ip++; NEXT; }
RUN(COPY) { AT(ip->d) = val_keep(AT(ip->a)); ip++; NEXT; }
RUN(SWAP) {
    Val v = AT(ip->a);
    AT(ip->a) = AT(ip->d);
    AT(ip->d) = v;
    ip++;
    NEXT;
}
RUN(DROP_S) { if (!SMALL(AT(ip->a))) GO(drop_slow); ip++; NEXT; }
RUN(DROP_A) { if (!SMALL(acc)) GO(drop_slow); ip++; NEXT; }
RUN(drop_slow) { val_drop(ip->mode == FROM_A ? acc : AT(ip->a)); ip++; NEXT; }

/* An operation that the runtime does on the stack itself. */
RUN(RT) {
    Rt *rt = f->rt;
    rt->sp = (size_t)(place(sp, ip->a) - rt->stack);
    rt->mp = mp;
    f->in->pc = ip->pc;
    int st;
    while ((st = ip->fn(rt)) == PPMP_WAIT) f->need_input(rt);
    if (st != PPMP_OK) return INTERP_ERROR;
    if (rt->stack != f->lo) stack_moved(f);
    sp = place(rt->stack + rt->sp, -ip->b);
    mp = rt->mp;
    ip++;
    NEXT;
}

RUN(THREADS) {
    Rt *rt = f->rt;
    rt->sp = (size_t)(place(sp, ip->a) - rt->stack);
    rt->mp = mp;
    f->in->pc = ip->pc;
    if (run_threads(f, (uint32_t)ip->raw, depth + ip->level) != PPMP_OK) return INTERP_ERROR;
    ip++;
    NEXT;
}

#define DO_CHECK                                                            \
    {                                                                       \
        Val *top = place(sp, ip->d);                                        \
        if (!LIKELY((char *)top - (char *)f->lo >= ip->a &&                 \
                    (char *)f->hi - (char *)top >= ip->b))                  \
            GO(check_slow);                                                 \
        sp = top;                                                           \
        ip++;                                                               \
    }
RUN(CHECK) { DO_CHECK NEXT; }
RUN(check_slow) {
    ip = slow_check(f, ip, &sp);
    NEXT;
}
RUN(BLOCK_CHECK) {
    Val *top = place(sp, ip->d);
    if (!LIKELY((char *)top - (char *)f->lo >= ip->a && (char *)f->hi - (char *)top >= ip->b))
        GO(block_slow);
    sp = top;
    ip += 2;
    NEXT;
}
RUN(block_slow) {
    if (slow_block(f, ip, &sp, &mp, depth + ip->level) != INTERP_MORE) return INTERP_ERROR;
    ip = (Ins *)((char *)ip + ip->t);
    NEXT;
}
RUN(ENTER) {
    if (!enter(f, ip->pc, depth + ip->level)) return INTERP_ERROR;
    ip++;
    NEXT;
}

RUN(JMP) { JUMP; }

/* depth counts the calls that are waiting, without those around this place
 * that have become jumps: ip->level says how many they are. */
#define DO_CALL                                                             \
    {                                                                       \
        uint32_t at = depth + ip->level;                                    \
        if (!LIKELY(at < f->deep)) {                                        \
            f->callee = (uint32_t)ip->raw;                                  \
            GO(call_slow);                                                  \
        }                                                                   \
        f->ret[at] = ip;                                                    \
        depth = at + 1;                                                     \
        sp = place(sp, ip->d);                                              \
        ip = ip->to;                                                        \
    }
#define DO_TAIL_CALL                                                        \
    {                                                                       \
        if (!LIKELY(depth < f->deep)) {                                     \
            f->callee = (uint32_t)ip->raw;                                  \
            GO(call_slow);                                                  \
        }                                                                   \
        sp = place(sp, ip->d);                                              \
        ip = ip->to;                                                        \
    }
/* What every block starts with is a check, so do that right here. */
RUN(CALL) { DO_CALL DO_CHECK NEXT; }
RUN(TAIL_CALL) { DO_TAIL_CALL DO_CHECK NEXT; }
RUN(CAREFUL_CALL) { DO_CALL NEXT; }
RUN(CAREFUL_TAIL_CALL) { DO_TAIL_CALL NEXT; }
/* A call that runs for the first time. */
RUN(LINK) {
    int to = ip->flags & TAIL ? R_TAIL_CALL : R_CALL;
    if (f->limited) to += R_CAREFUL_CALL - R_CALL;
    ip->to = unit_code(f, (uint32_t)ip->raw, f->limited);
    ip->run = runs[to];
    NEXT;
}
#define DO_CALL_VALUE(v)                                                    \
    {                                                                       \
        Val p = v;                                                          \
        uint64_t i = (p >> 1) - 1;                                          \
        if (!LIKELY(val_is_small(p) && i < f->nblocks)) {                   \
            f->in->pc = ip->pc;                                             \
            ppmp_bad_call(f->rt, p);                                        \
            return INTERP_ERROR;                                            \
        }                                                                   \
        uint32_t at = depth + ip->level;                                    \
        Ins *to = f->entry[i];                                              \
        if (!LIKELY(to && at < f->deep)) {                                  \
            f->callee = (uint32_t)i + 1;                                    \
            GO(call_slow);                                                  \
        }                                                                   \
        sp = place(sp, ip->d);                                              \
        if (!(ip->flags & TAIL)) {                                          \
            f->ret[at] = ip;                                                \
            depth = at + 1;                                                 \
        }                                                                   \
        ip = to;                                                            \
        DO_CHECK                                                            \
        NEXT;                                                               \
    }
RUN(CALL_S) DO_CALL_VALUE(AT(ip->a))
RUN(CALL_A) DO_CALL_VALUE(acc)
RUN(call_slow) { /* calls f->callee */
    uint32_t at = depth + ip->level;
    bool careful = f->limited || at >= f->deep;
    if (!(ip->flags & TAIL)) {
        if (!enter(f, ip->pc, at)) return INTERP_ERROR;
        f->ret[at] = ip;
        depth = at + 1;
    }
    sp = place(sp, ip->d);
    ip = unit_code(f, f->callee, careful);
    NEXT;
}
/* ? and ; with blocks that are not known. */
RUN(IF) {
    Rt *rt = f->rt;
    uint32_t to = 0;
    rt->sp = (size_t)(place(sp, ip->a) - rt->stack);
    f->in->pc = ip->pc;
    /* true: the depth is checked in call_slow. */
    if (ppmp_if(rt, f->nblocks, true, &to)) return INTERP_ERROR;
    f->callee = to;
    if (to) GO(call_slow);
    sp = place(sp, ip->d);
    ip++;
    NEXT;
}
RUN(IF_ELSE) {
    Rt *rt = f->rt;
    rt->sp = (size_t)(place(sp, ip->a) - rt->stack);
    f->in->pc = ip->pc;
    if (ppmp_if_else(rt, f->nblocks, true, &f->callee)) return INTERP_ERROR;
    GO(call_slow);
}
#define DO_RET                                                              \
    {                                                                       \
        const Ins *from = f->ret[--depth];                                  \
        sp = place(sp, ip->d);                                              \
        depth -= from->level;                                               \
        ip = (Ins *)from + 1;                                               \
    }
RUN(RET) { DO_RET NEXT; }
RUN(END) {
    f->rt->sp = (size_t)(place(sp, ip->d) - f->rt->stack);
    f->rt->mp = mp;
    f->in->pc = ip->pc;
    return INTERP_DONE;
}

RUN(REPLACED) {
    replaced();
    return INTERP_ERROR;
}

#define X(first, second, do1, do2) RUN(first##_##second) { do1 do2 NEXT; }
PAIRS(X)
#undef X

#if FAST_GOTO
}
static void fill_runs(void) { run_code(NULL, NULL, NULL, 0, 0, 0); }
#else
static int run_code(ARGS) { return ip->run(CALL_ARGS); }
static Run runs[R_COUNT] = {
#define X(k, a, b, d) [R_##k##a##b##d] = run_##k##a##b##d,
    ALL_MATH(X)
#undef X
#define X(k, a, b) [R_J##k##a##b] = run_J##k##a##b,
    ALL_TESTS(X)
#undef X
#define X(p, d) [R_GET##p##d] = run_GET##p##d,
    ALL_GET(X)
#undef X
#define X(p, v) [R_SET##p##v] = run_SET##p##v,
    ALL_SET(X)
#undef X
#define X(k, d) [R_MAPGET##k##d] = run_MAPGET##k##d,
    ALL_MAP_GET(X)
#undef X
#define X(v, k) [R_MAPSET##v##k] = run_MAPSET##v##k,
    ALL_MAP_SET(X)
#undef X
#define X(v, k, d) [R_MAPADD##v##k##d] = run_MAPADD##v##k##d,
    ALL_MAP_ADD(X)
#undef X
#define X(name) [R_##name] = run_##name,
    OTHERS(X)
#undef X
#define X(first, second, do1, do2) [R_##first##_##second] = run_##first##_##second,
    PAIRS(X)
#undef X
};
static void fill_runs(void) {}
#endif

/* ------------------------------------------------------------------ */
/* Shapes                                                              */
/* ------------------------------------------------------------------ */

/* What fast.role says about a {: how the block is used, if that is right
 * where it is written. About a [ or (: whether it is EVEN, which means that
 * every pass surely leaves the stack as high as it was. */
enum { ROLE_NONE, ROLE_CALL, ROLE_IF, ROLE_THEN, ROLE_ELSE, ROLE_EVEN };

static uint8_t kind_at(const Program *p, uint32_t i) {
    return i < p->nops ? p->ops[i].kind : OP_KINDS;
}

static uint8_t block_role(const Program *p, const uint8_t *role, uint32_t i) {
    uint32_t next = p->blocks[p->ops[i].arg - 1].close + 1;
    uint8_t kind = kind_at(p, next);
    if (kind == OP_CALL) return ROLE_CALL;
    if (kind == OP_IF) return ROLE_IF;
    if (i && p->ops[i - 1].kind == OP_RETURN &&
        role[p->blocks[p->ops[i - 1].arg - 1].open] == ROLE_THEN)
        return ROLE_ELSE;
    if (kind == OP_BLOCK &&
        kind_at(p, p->blocks[p->ops[next].arg - 1].close + 1) == OP_IF_ELSE)
        return ROLE_THEN;
    return ROLE_NONE;
}

/* How much higher the stack is after a stretch of code, if that is known. */
typedef struct Change {
    int64_t by;
    bool known;
} Change;

static void find_shapes(Fast *f) {
    const Program *p = f->prog;
    f->role = need_mem(calloc(p->nops + 1, 1));
    Change *block = need_mem(calloc(p->nblocks + 1, sizeof *block));
    typedef struct Open {
        Change was;
        uint32_t nest;
    } Open;
    Open *open = NULL;
    size_t nopen = 0, cap = 0;
    Change now = {0, true};
    uint32_t nest = 0;
    for (uint32_t i = 0; i < p->nops; i++) {
        const Op *op = &p->ops[i];
        /* The block that ends right before this operation, if it has a role. */
        uint32_t last = i && p->ops[i - 1].kind == OP_RETURN ? p->ops[i - 1].arg : 0;
        if (last && f->role[p->blocks[last - 1].open] == ROLE_NONE) last = 0;
        switch (op->kind) {
        case OP_BLOCK:
        case OP_LOOP:
        case OP_MLOOP:
            if (nopen == cap) {
                cap = cap ? cap * 2 : 64;
                open = need_mem(realloc(open, cap * sizeof *open));
            }
            open[nopen++] = (Open){now, nest};
            now = (Change){0, true};
            if (op->kind != OP_BLOCK) break;
            if (++nest % MAX_LEVEL) f->role[i] = block_role(p, f->role, i);
            break;
        case OP_RETURN:
            block[op->arg - 1] = now;
            nopen--;
            now = open[nopen].was;
            nest = open[nopen].nest;
            if (f->role[p->blocks[op->arg - 1].open] == ROLE_NONE) now.by++;
            break;
        case OP_LOOP_END:
            now.by--;
            /* fallthrough */
        case OP_MLOOP_END: {
            bool even = now.known && now.by == 0;
            if (even) f->role[op->arg] = ROLE_EVEN;
            now = open[--nopen].was;
            if (!even) now.known = false;
            break;
        }
        case OP_CALL:
            if (last) now.by += block[last - 1].by;
            now.known = now.known && last && block[last - 1].known;
            break;
        case OP_IF:
            now.by--;
            now.known = now.known && last && block[last - 1].known && !block[last - 1].by;
            break;
        case OP_IF_ELSE:
            if (last) {
                Change other = block[p->ops[p->blocks[last - 1].open - 1].arg - 1];
                now.by += block[last - 1].by - 1;
                now.known = now.known && block[last - 1].known && other.known &&
                            other.by == block[last - 1].by;
            } else {
                now.known = false;
            }
            break;
        default: now.by += (int64_t)op_pushes(op) - op_pops(op);
        }
    }
    free(open);
    free(block);
}

/* ------------------------------------------------------------------ */
/* Translation                                                         */
/* ------------------------------------------------------------------ */

/* A value the translator knows about. */
typedef struct Value {
    enum { ON_STACK, CONSTANT, IN_ACC } where; /* IN_ACC: nowhere else */
    bool small;    /* surely a small number, so nothing to count */
    int uses;      /* places on the stack that hold it, plus 1 if held */
    int32_t slot;  /* where it is, or for IN_ACC where it would fit */
    uint32_t made; /* the instruction that made it */
    Val c;
} Value;

/* A jump to the place where two ways meet, before that place is known. */
typedef struct Arrival {
    uint32_t ins, region;
    int32_t h;
    int next;
} Arrival;

typedef struct Frame { /* an open [, ( or block that has become part of this */
    bool loop, tail, last;
    uint8_t level;      /* the level outside */
    uint32_t use;       /* the operation that calls the block */
    uint32_t branch;    /* the jump over the first of two blocks */
    int32_t h;          /* the state at that jump, or at the head of a loop */
    uint32_t region, head;
    int arrivals;
} Frame;

#define WINDOW 1024 /* places on the stack that one run of operations can use */
#define MAX_VALUES 512
#define IN_WINDOW(slot) ((slot) & (WINDOW - 1))
#define WORD ((int32_t)sizeof(Val))
#define NOBODY (-1)

typedef struct Trans {
    Fast *f;
    const Program *p;
    uint32_t unit;
    bool careful;
    bool dead; /* nothing gets here */
    Ins *code;
    uint32_t n, cap;
    uint32_t finished; /* the code before this is */

    /* The stack from low to h as it should be, as numbers of values. Below
     * low everything is in its place. Positions count from sp. */
    int32_t low, h;
    int stack[WINDOW];
    Value values[MAX_VALUES];
    int nvalues;
    int acc;                /* the value that is in acc, or NOBODY */
    int owner[WINDOW];      /* the value that each place really holds */
    int64_t busy[WINDOW];   /* the last instruction that uses the place */
    int32_t slot_lo, slot_hi; /* places with an owner since the last flush */

    /* Moves of MP not made yet. */
    struct {
        bool on;
        uint8_t at, flags;
        int64_t n;
        int32_t b;
        uint32_t pc;
    } mp;

    uint32_t region;        /* the number of the region */
    uint32_t check;         /* the instruction that starts it */
    int32_t need, room;     /* how far below and above sp it goes */
    uint32_t block;         /* the same for a block in careful code */
    int32_t block_need, block_room, steps;
    Region *regions;
    size_t regions_cap;

    uint8_t level;
    Frame *frames;
    size_t nframes, frames_cap;
    Arrival *arrivals;
    int narrivals, arrivals_cap;
    int returns;            /* arrivals at a common RET */
} Trans;

#define GROW(array, n, cap)                                                 \
    do {                                                                    \
        if ((size_t)(n) == (size_t)(cap)) {                                 \
            cap = cap ? cap * 2 : 64;                                       \
            array = need_mem(realloc(array, (size_t)cap * sizeof *array));  \
        }                                                                   \
    } while (0)

static Ins *emit(Trans *t, int run, uint32_t pc) {
    GROW(t->code, t->n, t->cap);
    Ins *ins = &t->code[t->n++];
    memset(ins, 0, sizeof *ins);
    ins->id = (size_t)run;
    ins->pc = pc;
    return ins;
}

static void set_need(Trans *t, int32_t need) {
    if (need > t->need) t->need = need;
    if (need > t->block_need) t->block_need = need;
}
static void set_room(Trans *t, int32_t room) {
    if (room > t->room) t->room = room;
    if (room > t->block_room) t->block_room = room;
}

/* ---- values ---- */

static int new_value(Trans *t, Value v) {
    t->values[t->nvalues] = v;
    return t->nvalues++;
}

static void own(Trans *t, int32_t slot, int id) {
    t->owner[IN_WINDOW(slot)] = id;
    if (slot < t->slot_lo) t->slot_lo = slot;
    if (slot > t->slot_hi) t->slot_hi = slot;
}

/* The value at a position, which must be below h. */
static int peek(Trans *t, int32_t pos) {
    while (pos < t->low) {
        int32_t slot = --t->low;
        int id = new_value(t, (Value){.where = ON_STACK, .uses = 1, .slot = slot});
        own(t, slot, id);
        t->stack[IN_WINDOW(slot)] = id;
        set_need(t, -slot);
    }
    return t->stack[IN_WINDOW(pos)];
}
static int pop(Trans *t) {
    int id = peek(t, t->h - 1);
    t->h--;
    return id;
}
static void push(Trans *t, int id) {
    t->stack[IN_WINDOW(t->h)] = id;
    set_room(t, ++t->h);
}
static void push_const(Trans *t, Val c) {
    push(t, new_value(t, (Value){.where = CONSTANT, .small = val_is_small(c), .uses = 1, .c = c}));
}

/* May the result of instruction `made` go to this place? */
static bool can_hold(const Trans *t, int32_t slot, uint32_t made) {
    return slot >= t->low && t->owner[IN_WINDOW(slot)] == NOBODY &&
           t->busy[IN_WINDOW(slot)] <= (int64_t)made;
}

/* Gives the value in acc a place on the stack too, by changing the
 * instruction that made it. */
static void store_acc(Trans *t) {
    Value *v = &t->values[t->acc];
    /* Its lowest position is likely to be the one that stays. The place it was
     * made to fit is mostly that of the value it replaces. */
    int32_t slot = t->low;
    while (slot < t->h && t->stack[IN_WINDOW(slot)] != t->acc) slot++;
    if (!can_hold(t, slot, v->made)) slot = v->slot;
    if (!can_hold(t, slot, v->made))
        for (slot = t->h; !can_hold(t, slot, v->made);) slot++;
    v->where = ON_STACK;
    v->slot = slot;
    own(t, slot, t->acc);
    if (t->busy[IN_WINDOW(slot)] < (int64_t)v->made) t->busy[IN_WINDOW(slot)] = v->made;
    set_room(t, slot + 1);
    Ins *ins = &t->code[v->made];
    ins->d = slot * WORD;
    ins->flags |= STORE;
    if (!(ins->flags & SLOW)) ins->id++; /* the one that stores is the next */
}

/* The next instruction changes acc. a and b are the values it uses up. */
static void leave_acc(Trans *t, int a, int b) {
    if (t->acc == NOBODY) return;
    const Value *v = &t->values[t->acc];
    if (v->where == IN_ACC && v->uses > (a == t->acc) + (b == t->acc)) store_acc(t);
}

/* Uses up a value in the next instruction. Returns where it is, sets *offset,
 * and adds `drop` to *flags if the instruction must drop it. */
static int take(Trans *t, int id, bool from_stack, int32_t *offset, uint8_t *flags, uint8_t drop) {
    Value *v = &t->values[id];
    v->uses--;
    if (v->where == CONSTANT) return FROM_C;
    if (v->uses == 0) {
        if (!v->small) *flags |= drop;
        if (v->where == ON_STACK) t->owner[IN_WINDOW(v->slot)] = NOBODY;
    }
    if (t->acc == id && !from_stack) return FROM_A;
    *offset = v->slot * WORD;
    t->busy[IN_WINDOW(v->slot)] = t->n;
    return FROM_S;
}

/* The last instruction left a new value in acc. */
static void push_result(Trans *t, bool small, int32_t fits) {
    t->acc = new_value(t, (Value){.where = IN_ACC, .small = small, .uses = 1,
                                  .slot = fits, .made = t->n - 1});
    push(t, t->acc);
}

/* ---- MP ---- */

static void flush_mp(Trans *t) {
    if (!t->mp.on) return;
    t->mp.on = false;
    Ins *ins = emit(t, R_MP_D + t->mp.at - AT_D, t->mp.pc);
    ins->mode = t->mp.at;
    ins->flags = t->mp.flags;
    ins->n = t->mp.n;
    ins->b = t->mp.b;
}

/* Sets the position part of an instruction on a cell. */
static size_t cell_position(Trans *t, Ins *ins, uint8_t kind) {
    ins->level = kind; /* tells pos_slow what to go on with */
    if (!t->mp.on) return ins->mode = AT_0;
    t->mp.on = false;
    ins->flags |= t->mp.flags;
    ins->n = t->mp.n;
    ins->b = t->mp.b;
    ins->pc = t->mp.pc;
    return ins->mode = t->mp.at;
}

static void step_mp(Trans *t, int64_t by, uint32_t pc) {
    int64_t to;
    /* Steps up and down do not add up: both can leave the tape. */
    if (t->mp.on && ((t->mp.at == AT_D && (t->mp.n > 0) == (by > 0)) ||
                     (t->mp.at == AT_C && !__builtin_add_overflow(t->mp.n, by, &to)))) {
        t->mp.n += by;
        return;
    }
    flush_mp(t);
    t->mp.on = true;
    t->mp.at = AT_D;
    t->mp.flags = 0;
    t->mp.n = by;
    t->mp.pc = pc;
}

static void goto_mp(Trans *t, uint32_t pc) {
    if (t->mp.on && t->mp.at == AT_C) t->mp.on = false;
    flush_mp(t);
    int id = pop(t);
    const Value *v = &t->values[id];
    t->mp.flags = 0;
    t->mp.pc = pc;
    if (v->where == CONSTANT && !val_to_i64(v->c, &t->mp.n)) {
        Ins *ins = emit(t, R_pos_slow, pc);
        ins->mode = AT_C;
        ins->raw = v->c;
        return;
    }
    static const uint8_t at[] = {[FROM_S] = AT_S, [FROM_C] = AT_C, [FROM_A] = AT_A};
    t->mp.at = at[take(t, id, false, &t->mp.b, &t->mp.flags, DROP_B)];
    t->mp.on = true;
}

/* ---- math ---- */

/* Finds the best way to do math or a test with the constant ins->raw. */
static void prepare(Ins *ins) {
    Val raw = ins->raw;
    int64_t n = val_small(raw);
    ins->c = raw;
    if (ins->kind == K_NEG) return;
    if (!val_is_small(raw)) {
        ins->flags |= SLOW;
        return;
    }
    switch (ins->kind) {
    case K_MUL: ins->n = n; break;
    case K_DIV:
        if (n == 0 || n == -1) ins->flags |= SLOW;
        else if (n > 0 && !(n & (n - 1))) {
            ins->kind = K_DIVP;
            ins->n = __builtin_ctzll((uint64_t)n);
        }
        break;
    case K_MOD:
        if (n == 0) ins->flags |= SLOW;
        else if (n > 0 && !(n & (n - 1))) {
            ins->kind = K_MODP;
            ins->c = val_of_small(n - 1);
        }
        break;
    }
}

static size_t math_id(const Ins *ins) {
    return ins->flags & SLOW ? R_math_slow : R_ADDSS0 + ins->kind * 10u + ins->mode * 2u;
}

/* The kind that says the same with a and b the other way round. */
static uint8_t turned(uint8_t kind) {
    switch (kind) {
    case K_LT: return K_GT;
    case K_GT: return K_LT;
    case K_LE: return K_GE;
    case K_GE: return K_LE;
    default: return kind;
    }
}
static bool can_turn(uint8_t kind) {
    return kind >= K_LT || kind == K_ADD || kind == K_MUL || kind == K_AND || kind == K_OR || kind == K_XOR;
}
static uint8_t opposite(uint8_t kind) { return (uint8_t)(((kind - K_LT) ^ 1) + K_LT); }

static bool is_const(const Trans *t, int id) { return t->values[id].where == CONSTANT; }

static void emit_math(Trans *t, uint8_t kind, int a, int b, uint32_t pc) {
    if (can_turn(kind) && (is_const(t, a) || (b == t->acc && a != t->acc))) {
        int other = a;
        a = b;
        b = other;
        kind = turned(kind);
    }
    if (is_const(t, a)) {
        /* Only when both are constants, or for 5 x -. */
        leave_acc(t, NOBODY, NOBODY);
        Ins *ins = emit(t, R_LDC0, pc);
        ins->raw = t->values[a].c;
        a = t->acc = new_value(t, (Value){.where = IN_ACC, .small = val_is_small(ins->raw),
                                          .uses = 1, .slot = t->low - 1, .made = t->n - 1});
    }
    if (a == b && a == t->acc && t->values[a].where == IN_ACC) store_acc(t);
    leave_acc(t, a, b);

    Ins ins = {.kind = kind, .pc = pc};
    int32_t fits = t->low - 1;
    if (t->values[a].where == ON_STACK) fits = t->values[a].slot;
    else if (t->values[b].where == ON_STACK) fits = t->values[b].slot;
    int from_a = take(t, a, false, &ins.a, &ins.flags, DROP_A);
    int from_b = take(t, b, a == b, &ins.b, &ins.flags, DROP_B);
    bool small = kind >= K_LT;
    if (from_b == FROM_C) {
        ins.raw = t->values[b].c;
        prepare(&ins);
        small = small || (kind == K_MOD && val_is_small(ins.raw));
    }
    ins.mode = from_b == FROM_A ? SA
             : from_a == FROM_A ? (from_b == FROM_C ? AC : AS)
                                : (from_b == FROM_C ? SC : SS);
    ins.id = math_id(&ins);
    *emit(t, 0, pc) = ins;
    push_result(t, small, fits);
}

/* G S A. The value that S and A take is in a, and the key in b. */
static void emit_map(Trans *t, uint8_t kind, uint32_t pc) {
    flush_mp(t);
    const int b = pop(t), a = kind == MAP_GET ? NOBODY : pop(t);
    if (a == b && a == t->acc && t->values[a].where == IN_ACC) store_acc(t);
    if (kind != MAP_SET) leave_acc(t, a, b);

    Ins ins = {.kind = kind, .pc = pc};
    int32_t fits = t->low - 1;
    if (a != NOBODY && t->values[a].where == ON_STACK) fits = t->values[a].slot;
    else if (t->values[b].where == ON_STACK) fits = t->values[b].slot;
    const int from_a = a == NOBODY ? 0 : take(t, a, false, &ins.a, &ins.flags, DROP_A);
    const int from_b = take(t, b, a == b, &ins.b, &ins.flags, DROP_B);
    if (a != NOBODY && from_a == FROM_C) ins.raw = t->values[a].c;
    if (from_b == FROM_C) ins.c = t->values[b].c;
    ins.mode = (uint8_t)(from_a * 3 + from_b);
    if (from_b == FROM_C && !val_is_small(ins.c)) ins.flags |= SLOW;
    ins.id = ins.flags & SLOW ? R_map_slow : kind == MAP_GET ? R_MAPGETS0 + from_b * 2u
           : kind == MAP_SET ? R_MAPSETSS + (size_t)ins.mode : R_MAPADDSS0 + ins.mode * 2u;
    *emit(t, 0, pc) = ins;
    if (kind != MAP_SET) push_result(t, false, fits);
}

/* ! turns the test around that comes before it, or tests for 0. */
static void emit_not(Trans *t, uint32_t pc) {
    int id = pop(t);
    Value *v = &t->values[id];
    if (is_const(t, id)) {
        push_const(t, val_is_zero(v->c) ? VAL_ONE : VAL_ZERO);
        return;
    }
    Ins *ins = v->where == IN_ACC && v->uses == 1 ? &t->code[v->made] : NULL;
    if (ins && ins->kind >= K_LT && !(ins->flags & STORE)) {
        ins->kind = opposite(ins->kind);
        ins->id = math_id(ins);
        push(t, id);
        return;
    }
    push_const(t, VAL_ZERO);
    emit_math(t, K_EQ, id, pop(t), pc);
}

/* ---- the stack at jumps ---- */

static void emit_move(Trans *t, int run, int32_t from, int32_t to) {
    Ins *ins = emit(t, run, 0);
    ins->a = from * WORD;
    ins->d = to * WORD;
    t->busy[IN_WINDOW(from)] = t->busy[IN_WINDOW(to)] = t->n - 1;
}

/* Puts every value in its place on the stack. `held`, if not NOBODY, is one
 * that was popped already and is still needed. It is returned with the place
 * where it is now, and with uses 0 if it is also on the stack. */
static Value flush(Trans *t, int held, bool *held_in_acc) {
    Value *v;
    Value result = {.uses = 1};
    if (held != NOBODY) {
        for (int32_t pos = t->low; pos < t->h; pos++)
            if (t->stack[IN_WINDOW(pos)] == held) result.uses = 0;
        /* If it is, both share one count. */
        if (!result.uses) t->values[held].uses--;
    }
    if (t->acc != NOBODY && t->values[t->acc].where == IN_ACC &&
        t->values[t->acc].uses > (t->acc == held && result.uses))
        store_acc(t);

    int32_t left = 0;
    for (int32_t pos = t->low; pos < t->h; pos++) {
        v = &t->values[t->stack[IN_WINDOW(pos)]];
        if (v->where == CONSTANT || v->slot != pos) left++;
    }
    while (left) {
        int32_t before = left, stuck = INT32_MIN;
        for (int32_t pos = t->low; pos < t->h; pos++) {
            int id = t->stack[IN_WINDOW(pos)];
            v = &t->values[id];
            if (v->where == ON_STACK && v->slot == pos) continue;
            if (t->owner[IN_WINDOW(pos)] != NOBODY) {
                /* Not if it is also needed where it is now. */
                if (v->where == ON_STACK &&
                    (v->slot >= t->h || t->stack[IN_WINDOW(v->slot)] != id))
                    stuck = pos;
                continue;
            }
            if (v->where == CONSTANT) {
                /* From here on it is a value of its own. */
                Ins *ins = emit(t, R_PUT, 0);
                ins->raw = v->c;
                ins->d = pos * WORD;
                t->busy[IN_WINDOW(pos)] = t->n - 1;
                id = t->stack[IN_WINDOW(pos)] =
                    new_value(t, (Value){.where = ON_STACK, .uses = 1, .slot = pos});
                own(t, pos, id);
            } else if (v->uses > 1) {
                emit_move(t, R_COPY, v->slot, pos);
                v->uses--;
                id = t->stack[IN_WINDOW(pos)] =
                    new_value(t, (Value){.where = ON_STACK, .uses = 1, .slot = pos});
                own(t, pos, id);
            } else {
                emit_move(t, R_MOVE, v->slot, pos);
                t->owner[IN_WINDOW(v->slot)] = NOBODY;
                v->slot = pos;
                own(t, pos, id);
            }
            left--;
        }
        if (left == before && stuck == INT32_MIN) {
            /* Only the held value is in the way. */
            v = &t->values[held];
            int32_t from = v->slot;
            for (v->slot = t->h; t->owner[IN_WINDOW(v->slot)] != NOBODY;) v->slot++;
            emit_move(t, R_MOVE, from, v->slot);
            set_room(t, v->slot + 1);
            t->owner[IN_WINDOW(from)] = NOBODY;
            own(t, v->slot, held);
        } else if (left == before) {
            /* Only circles are left, so change two of them round. */
            int id = t->stack[IN_WINDOW(stuck)], other = t->owner[IN_WINDOW(stuck)];
            int32_t from = t->values[id].slot;
            emit_move(t, R_SWAP, from, stuck);
            t->values[id].slot = stuck;
            t->values[other].slot = from;
            own(t, stuck, id);
            own(t, from, other);
            left = 0;
            for (int32_t pos = t->low; pos < t->h; pos++) {
                v = &t->values[t->stack[IN_WINDOW(pos)]];
                if (v->where == CONSTANT || v->slot != pos) left++;
            }
        }
    }

    if (held != NOBODY) {
        int uses = result.uses;
        result = t->values[held];
        result.uses = uses;
        *held_in_acc = t->acc == held;
    }
    for (int32_t slot = t->slot_lo; slot <= t->slot_hi; slot++) t->owner[IN_WINDOW(slot)] = NOBODY;
    t->slot_lo = INT32_MAX;
    t->slot_hi = INT32_MIN;
    t->low = t->h;
    t->nvalues = 0;
    t->acc = NOBODY;
    return result;
}

static void settle(Trans *t) {
    flush_mp(t);
    flush(t, NOBODY, NULL);
}

/* ---- blocks and regions ---- */

static void close_block(Trans *t) {
    if (!t->careful || !t->region) return;
    t->code[t->block].a = t->block_need * WORD;
    t->code[t->block].b = t->block_room * WORD;
}

static void close_region(Trans *t) {
    if (t->careful || !t->region) return;
    t->code[t->check].a = t->need * WORD;
    t->code[t->check].b = t->room * WORD;
}

/* Replaces instructions by pairs and their numbers by addresses. */
static void finish_code(Ins *code, size_t n) {
    static const uint16_t pairs[][3] = {
#define X(first, second, do1, do2) {R_##first, R_##second, R_##first##_##second},
        PAIRS(X)
#undef X
    };
    /* The pairs that start with each instruction, as lists of indexes + 1. */
    static uint16_t first_pair[R_COUNT], more[sizeof pairs / sizeof *pairs];
    if (!first_pair[pairs[0][0]])
        for (uint16_t i = 0; i < sizeof pairs / sizeof *pairs; i++) {
            more[i] = first_pair[pairs[i][0]];
            first_pair[pairs[i][0]] = (uint16_t)(i + 1);
        }
    size_t next = R_END, next_pair = R_END; /* what comes after code[i] */
    for (size_t i = n; i-- > 0;) {
        size_t id = code[i].id, pair = id;
        for (size_t k = first_pair[id]; k; k = more[k - 1]) {
            if (pairs[k - 1][1] == next) pair = pairs[k - 1][2];
            if (pairs[k - 1][1] == next_pair) { /* three in one */
                pair = pairs[k - 1][2];
                break;
            }
        }
        next = id;
        next_pair = pair;
        code[i].run = runs[pair];
    }
}

/* From here on only the distances of jumps in the code so far will change. */
static void finish(Trans *t) {
    finish_code(t->code + t->finished, t->n - t->finished);
    t->finished = t->n;
}

static void start_block(Trans *t, uint32_t pc, bool new_region) {
    finish(t);
    close_block(t);
    if (new_region) {
        close_region(t);
        GROW(t->regions, t->region, t->regions_cap);
        t->regions[t->region++] = (Region){pc, t->n};
        t->check = t->n;
    }
    int32_t adjust = new_region ? t->h : 0;
    if (new_region) t->h = t->low = t->need = t->room = 0;
    if (t->careful) {
        t->block = t->n;
        t->block_need = -t->h;
        t->block_room = t->h;
        t->steps = 0;
        emit(t, R_BLOCK_CHECK, pc)->d = adjust * WORD;
        Ins *more = emit(t, R_END, pc);
        more->a = more->b = t->h * WORD;
        t->code[t->block].t = 2 * (int32_t)sizeof(Ins);
    } else if (new_region) {
        Ins *ins = emit(t, R_CHECK, pc);
        ins->d = adjust * WORD;
        ins->raw = t->unit;
    }
}

/* Here a block ends, before the operation that jumps. `pushed` is how many
 * blocks have just been pushed that the code here leaves out. */
static void end_block(Trans *t, int32_t pushed) {
    flush_mp(t);
    set_room(t, t->h + pushed);
    if (!t->careful) return;
    flush(t, NOBODY, NULL);
    t->code[t->block].t = (int32_t)((t->n - t->block) * sizeof(Ins));
    t->code[t->block + 1].b = (t->h + pushed) * WORD;
    t->code[t->block + 1].d = t->steps;
}

/* ---- jumps ---- */

static int32_t distance(uint32_t from, uint32_t to) {
    return (int32_t)(((int64_t)to - (int64_t)from) * (int64_t)sizeof(Ins));
}

/* Pops a value, settles the rest of the stack and jumps if the value is not 0,
 * or if it is. Returns the jump. */
static uint32_t branch(Trans *t, bool if_true, uint32_t pc) {
    bool in_acc;
    Value v = flush(t, pop(t), &in_acc);
    Ins ins = {.pc = pc};
    if (v.where == CONSTANT) { /* always or never */
        if (val_is_zero(v.c) == if_true) /* never: this skips the jump */
            emit(t, R_JMP, pc)->t = 2 * (int32_t)sizeof(Ins);
        emit(t, R_JMP, pc);
        return t->n - 1;
    }
    const Ins *made = v.where == IN_ACC && v.made == t->n - 1 ? &t->code[v.made] : NULL;
    if (made && made->kind >= K_LT) {
        ins = *made;
        ins.d = 0;
        if (!if_true) ins.kind = opposite(ins.kind);
        t->n--;
    } else {
        ins.kind = if_true ? K_NE : K_EQ;
        ins.mode = in_acc ? AC : SC;
        ins.c = ins.raw = VAL_ZERO;
        ins.a = v.slot * WORD;
        if (v.uses && !v.small) ins.flags |= DROP_A;
    }
    ins.id = ins.flags & SLOW ? R_test_slow : R_JLTSS + (ins.kind - K_LT) * 4u + ins.mode;
    *emit(t, 0, pc) = ins;
    return t->n - 1;
}

static void arrive(Trans *t, int *list, uint32_t ins) {
    GROW(t->arrivals, t->narrivals, t->arrivals_cap);
    t->arrivals[t->narrivals] = (Arrival){ins, t->region, t->h, *list};
    *list = t->narrivals++;
}

/* The jump `ins` leaves the block of the top frame. If more blocks end right
 * there, it goes to the end of the last of them. */
static void leave(Trans *t, uint32_t ins) {
    Frame *fr = &t->frames[t->nframes - 1];
    while (fr->tail && fr > t->frames && !fr[-1].loop) fr--;
    arrive(t, fr->tail ? &t->returns : &fr->arrivals, ins);
}
/* Does the end of the top frame's block end the unit? */
static bool leaves_unit(const Trans *t) {
    const Frame *fr = &t->frames[t->nframes - 1];
    while (fr->tail && fr > t->frames && !fr[-1].loop) fr--;
    return fr->tail;
}

static void emit_ret(Trans *t, uint32_t pc) {
    Ins *ins = emit(t, t->unit ? R_RET : R_END, pc);
    ins->d = t->h * WORD;
}

/* The place where the jumps in the list meet the code before it. */
static void meet(Trans *t, int list, uint32_t pc) {
    bool same = true;
    if (t->dead) {
        if (list < 0) return;
        t->h = t->low = t->arrivals[list].h;
    }
    uint32_t region = t->dead ? t->arrivals[list].region : t->region;
    for (int i = list; i >= 0; i = t->arrivals[i].next)
        if (t->arrivals[i].h != t->h || t->arrivals[i].region != region) same = false;
    if (region != t->region) same = false;
    t->dead = false;
    int32_t h = t->h;
    for (int i = list; i >= 0; i = t->arrivals[i].next) {
        Ins *ins = &t->code[t->arrivals[i].ins];
        ins->t = distance(t->arrivals[i].ins, t->n);
        ins->d = (t->arrivals[i].h - h) * WORD;
    }
    start_block(t, pc, !same);
}

static Frame *open_frame(Trans *t) {
    GROW(t->frames, t->nframes, t->frames_cap);
    Frame *fr = &t->frames[t->nframes++];
    memset(fr, 0, sizeof *fr);
    fr->arrivals = -1;
    return fr;
}

/* The start of a block that has become part of the code around it. */
static void enter_block(Trans *t, const Frame *fr, uint32_t pc) {
    if (!fr->tail) {
        /* The same count that interp.c would do. */
        if (t->careful) emit(t, R_ENTER, fr->use)->level = fr->level;
    }
    start_block(t, pc, false);
}

/* The parts that all calls share. sp must be where the values for the call are
 * gone. Returns false if the call does not come back here. */
static bool finish_call(Trans *t, Ins *ins) {
    bool tail = kind_at(t->p, ins->pc + 1) == OP_RETURN;
    ins->d = t->h * WORD;
    if (tail && t->level == 0) {
        ins->flags = TAIL;
        return false;
    }
    /* A last call from a block that has become part of this one returns to
     * where that block was called. */
    ins->level = (uint8_t)(tail ? t->level - 1 : t->level);
    t->h = t->low = 0; /* counted from the top the callee leaves */
    return true;
}

static void emit_link(Trans *t, uint32_t to, uint32_t pc) {
    emit(t, R_LINK, pc)->raw = to;
}

/* A call to a known block or, if to is 0, to the value on top. */
static void emit_call(Trans *t, uint32_t to, uint32_t pc) {
    if (to) {
        pop(t);
        flush(t, NOBODY, NULL);
        emit_link(t, to, pc);
    } else {
        bool in_acc;
        int id = pop(t);
        if (is_const(t, id)) { /* not a block, but that is found out later */
            push(t, id);
            flush(t, NOBODY, NULL);
            id = pop(t);
        }
        Value v = flush(t, id, &in_acc);
        emit(t, in_acc ? R_CALL_A : R_CALL_S, pc)->a = v.slot * WORD;
    }
    if (finish_call(t, &t->code[t->n - 1])) start_block(t, pc + 1, true);
    else t->dead = true;
}

/* The block a constant on the stack stands for, or 0. */
static uint32_t known_block(Trans *t, int32_t below) {
    if (t->h - 1 - below < t->low) return 0;
    int id = peek(t, t->h - 1 - below);
    if (!is_const(t, id)) return 0;
    Val c = t->values[id].c;
    return val_is_small(c) && val_small(c) >= 1 && val_small(c) <= (int64_t)t->p->nblocks
               ? (uint32_t)val_small(c) : 0;
}

static int (*const rt_fn[OP_KINDS])(Rt *) = {
    [OP_RAND] = ppmp_random, [OP_CLEAR] = ppmp_clear, [OP_MOVE_CELL] = ppmp_move_cell,
    [OP_JOIN] = ppmp_join, [OP_LENGTH] = ppmp_length, [OP_TO_INT] = ppmp_to_int,
    [OP_SPLIT] = ppmp_split, [OP_CUT] = ppmp_cut, [OP_FIRST] = ppmp_first,
    [OP_PREPEND] = ppmp_prepend, [OP_WRITE] = ppmp_write, [OP_WRITE_CELL] = ppmp_write_cell,
    [OP_PRINT] = ppmp_print, [OP_PRINT_CELL] = ppmp_print_cell, [OP_FIXED] = ppmp_fixed,
    [OP_LINE] = ppmp_line, [OP_LINE_CELL] = ppmp_line_cell, [OP_NUMBER] = ppmp_number,
    [OP_NUMBER_CELL] = ppmp_number_cell, [OP_SYSTEM] = ppmp_system,
    [OP_MAIN_GET] = ppmp_main_get, [OP_MAIN_SET] = ppmp_main_set, [OP_MAIN_ADD] = ppmp_main_add,
};

/* One operation that does not jump. */
static void translate_op(Trans *t, const Op *op, uint32_t pc) {
    static const uint8_t math[OP_KINDS] = {
        [OP_ADD] = K_ADD, [OP_SUB] = K_SUB, [OP_MUL] = K_MUL, [OP_DIV] = K_DIV,
        [OP_MOD] = K_MOD, [OP_AND] = K_AND, [OP_OR] = K_OR, [OP_XOR] = K_XOR, [OP_EQ] = K_EQ, [OP_LT] = K_LT, [OP_GT] = K_GT,
    };
    static const uint8_t at_of[] = {[FROM_S] = AT_S, [FROM_C] = AT_C, [FROM_A] = AT_A};
    int a, b, c;
    Ins *ins;
    t->steps++;
    switch (op->kind) {
    case OP_PUSH: push_const(t, t->p->lits[op->arg]); break;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_AND: case OP_OR: case OP_XOR:
    case OP_EQ: case OP_LT: case OP_GT:
        flush_mp(t);
        b = pop(t);
        a = pop(t);
        emit_math(t, math[op->kind], a, b, pc);
        break;
    case OP_NEG: {
        a = pop(t);
        Val v = t->values[a].c;
        if (is_const(t, a) && val_is_small(v) && val_small(v) != VAL_SMALL_MIN) {
            push_const(t, val_of_small(-val_small(v)));
            break;
        }
        flush_mp(t);
        push_const(t, VAL_ZERO);
        emit_math(t, K_NEG, a, pop(t), pc);
        break;
    }
    case OP_NOT:
        flush_mp(t);
        emit_not(t, pc);
        break;

    case OP_DUP:
        a = peek(t, t->h - 1);
        t->values[a].uses++;
        push(t, a);
        break;
    case OP_DROP:
        a = pop(t);
        if (t->values[a].uses == 1 && t->values[a].where != CONSTANT && !t->values[a].small) {
            uint8_t flags = 0;
            int32_t place = 0;
            flush_mp(t);
            bool in_acc = take(t, a, false, &place, &flags, DROP_A) == FROM_A;
            ins = emit(t, in_acc ? R_DROP_A : R_DROP_S, pc);
            ins->a = place;
            ins->mode = in_acc ? FROM_A : FROM_S;
        } else if (--t->values[a].uses == 0 && t->values[a].where == ON_STACK) {
            t->owner[IN_WINDOW(t->values[a].slot)] = NOBODY;
        }
        break;
    case OP_SWAP:
        b = pop(t);
        a = pop(t);
        push(t, b);
        push(t, a);
        break;
    case OP_OVER:
        a = peek(t, t->h - 2);
        t->values[a].uses++;
        push(t, a);
        break;
    case OP_ROT:
        c = pop(t);
        b = pop(t);
        a = pop(t);
        push(t, b);
        push(t, c);
        push(t, a);
        break;

    case OP_GET:
        leave_acc(t, NOBODY, NOBODY);
        ins = emit(t, R_GET00, pc);
        ins->id += 2 * cell_position(t, ins, OP_GET);
        push_result(t, false, t->low - 1);
        break;
    case OP_SET: {
        a = pop(t);
        int32_t place = 0;
        uint8_t flags = 0;
        int from = take(t, a, false, &place, &flags, DROP_A);
        ins = emit(t, R_SET0S, pc);
        ins->a = place;
        ins->kind = (uint8_t)from;
        ins->d = (int32_t)pc;
        if (from == FROM_C) ins->raw = t->values[a].c;
        /* The cell takes over the place in the count, if there is one. */
        ins->flags = from == FROM_C || t->values[a].uses ? KEEP : 0;
        ins->id += 3 * cell_position(t, ins, OP_SET) + (size_t)from;
        break;
    }
    case OP_MAP_GET: case OP_MAP_SET: case OP_MAP_ADD: emit_map(t, (uint8_t)(op->kind - OP_MAP_GET), pc); break;
    case OP_WHERE:
        flush_mp(t);
        leave_acc(t, NOBODY, NOBODY);
        emit(t, R_WHERE0, pc);
        push_result(t, false, t->low - 1);
        break;
    case OP_GOTO: goto_mp(t, pc); break;
    case OP_UP: step_mp(t, 1, pc); break;
    case OP_DOWN: step_mp(t, -1, pc); break;
    case OP_MOVE: {
        flush_mp(t);
        a = pop(t);
        int32_t place = 0;
        uint8_t flags = 0;
        int from = take(t, a, false, &place, &flags, DROP_B);
        ins = emit(t, R_MOVE_MP, pc);
        ins->mode = at_of[from];
        ins->b = place;
        ins->flags = flags;
        if (from == FROM_C) ins->raw = t->values[a].c;
        break;
    }
    default: {
        settle(t);
        ins = emit(t, op->kind == OP_THREADS ? R_THREADS : R_RT, pc);
        if (op->kind == OP_THREADS) ins->raw = op->arg;
        else ins->fn = rt_fn[op->kind];
        ins->a = t->h * WORD;
        t->h -= op_pops(op);
        set_need(t, -t->h);
        t->h += op_pushes(op);
        set_room(t, t->h);
        t->low = t->h;
        ins->b = t->h * WORD;
    }
    }
}

/* Translates a block, or the whole program for unit 0. */
static void translate(Trans *t) {
    const Program *p = t->p;
    uint32_t pc = 0, end = p->nops;
    if (t->unit) {
        pc = p->blocks[t->unit - 1].open + 1;
        end = p->blocks[t->unit - 1].close;
    }
    for (int i = 0; i < WINDOW; i++) {
        t->owner[i] = NOBODY;
        t->busy[i] = -1;
    }
    t->slot_lo = INT32_MAX;
    t->slot_hi = INT32_MIN;
    t->acc = NOBODY;
    t->returns = -1;
    start_block(t, pc, true);

    while (pc != end) {
        const Op *op = &p->ops[pc];
        if (t->h - t->low > 200 || t->nvalues > 300) settle(t);
        switch (op->kind) {
        case OP_BLOCK: {
            const Block *block = &p->blocks[op->arg - 1];
            uint8_t role = t->f->role[pc];
            t->steps++;
            if (role == ROLE_NONE) {
                push_const(t, val_of_small(op->arg));
                pc = block->close + 1;
                continue;
            }
            uint32_t use = block->close + 1;
            if (role == ROLE_THEN) {
                t->steps++;
                use = p->blocks[p->ops[use].arg - 1].close + 1;
            }
            end_block(t, role == ROLE_THEN ? 2 : 1);
            Frame *fr = open_frame(t);
            fr->use = use;
            fr->tail = kind_at(p, use + 1) == OP_RETURN;
            fr->last = role != ROLE_THEN;
            fr->level = t->level;
            if (role == ROLE_CALL) {
                flush(t, NOBODY, NULL);
            } else {
                uint32_t jump;
                bool empty = role == ROLE_THEN && block->close == pc + 1 && !t->careful;
                jump = branch(t, empty, use);
                fr->h = t->h;
                fr->region = t->region;
                if (role == ROLE_IF) {
                    leave(t, jump);
                } else if (empty) {
                    /* {}{..}; jumps over the second block instead. */
                    leave(t, jump);
                    fr->last = true;
                    pc = block->close + 1;
                } else if (p->ops[use - 1].kind == OP_RETURN && !t->careful &&
                           p->ops[use - 2].kind == OP_BLOCK) {
                    /* {..}{}; is {..}? */
                    leave(t, jump);
                    fr->last = true;
                } else {
                    fr->branch = jump;
                }
            }
            if (!fr->tail) t->level++;
            enter_block(t, fr, pc + 1);
            break;
        }
        case OP_RETURN: { /* of a block that has become part of this code */
            Frame *fr = &t->frames[t->nframes - 1];
            if (!t->dead) {
                end_block(t, 0);
                flush(t, NOBODY, NULL);
                if (leaves_unit(t)) {
                    emit_ret(t, pc);
                    t->dead = true;
                } else if (!fr->last) {
                    emit(t, R_JMP, pc);
                    leave(t, t->n - 1);
                    t->dead = true;
                }
            }
            if (!fr->last) {
                fr->last = true;
                Ins *jump = &t->code[fr->branch];
                jump->t = distance(fr->branch, t->n);
                pc++; /* the { of the second block */
                t->dead = false;
                t->h = t->low = fr->h;
                bool same = fr->region == t->region;
                if (same) {
                    enter_block(t, fr, pc + 1);
                } else {
                    if (t->careful && !fr->tail) emit(t, R_ENTER, fr->use)->level = fr->level;
                    start_block(t, pc + 1, true);
                }
                break;
            }
            t->level = fr->level;
            int list = fr->arrivals;
            pc = fr->use + 1;
            t->nframes--;
            meet(t, list, pc);
            continue;
        }
        case OP_LOOP:
        case OP_MLOOP: {
            end_block(t, 0);
            flush(t, NOBODY, NULL);
            Frame *fr = open_frame(t);
            fr->loop = true;
            fr->head = t->n;
            fr->h = t->h;
            start_block(t, pc + 1, t->f->role[pc] != ROLE_EVEN);
            fr->region = t->region;
            break;
        }
        case OP_LOOP_END:
        case OP_MLOOP_END: {
            uint32_t jump;
            const Frame *fr = &t->frames[--t->nframes];
            if (op->kind == OP_LOOP_END) {
                end_block(t, 0);
                jump = branch(t, true, pc);
            } else {
                if (t->careful) end_block(t, 0);
                if (t->mp.on && t->mp.at != AT_D) flush_mp(t);
                flush(t, NOBODY, NULL);
                Ins *ins = emit(t, R_CELL_0, pc);
                if (cell_position(t, ins, OP_MLOOP_END) == AT_D) ins->id = R_CELL_D;
                jump = t->n - 1;
            }
            t->code[jump].t = distance(jump, fr->head);
            /* An uneven loop starts with a check that moves sp. */
            t->code[jump].d = (t->h - fr->h) * WORD;
            start_block(t, pc + 1, false);
            break;
        }
        case OP_CALL: {
            uint32_t to = known_block(t, 0);
            end_block(t, 0);
            emit_call(t, to, pc);
            break;
        }
        case OP_IF:
        case OP_IF_ELSE: {
            uint32_t to = op->kind == OP_IF ? known_block(t, 0) : 0;
            end_block(t, 0);
            if (to) {
                int list = -1;
                pop(t);
                arrive(t, &list, branch(t, false, pc));
                emit_link(t, to, pc);
                t->dead = !finish_call(t, &t->code[t->n - 1]);
                /* What the block leaves on the stack is not known. */
                if (!t->dead) t->arrivals[list].region = UINT32_MAX;
                meet(t, list, pc + 1);
                break;
            }
            flush(t, NOBODY, NULL);
            Ins *ins = emit(t, op->kind == OP_IF ? R_IF : R_IF_ELSE, pc);
            ins->a = t->h * WORD;
            for (int i = 0; i < op_info[op->kind].pops; i++) pop(t);
            flush(t, NOBODY, NULL);
            if (!finish_call(t, ins)) {
                t->h = t->low = 0; /* ? may go on here */
                t->dead = op->kind == OP_IF_ELSE;
            }
            if (!t->dead) start_block(t, pc + 1, true);
            break;
        }
        default: translate_op(t, op, pc);
        }
        pc++;
    }
    if (!t->dead) {
        end_block(t, 0);
        flush(t, NOBODY, NULL);
        emit_ret(t, pc);
    }
    close_block(t);
    close_region(t);
    if (t->returns >= 0) {
        for (int i = t->returns; i >= 0; i = t->arrivals[i].next) {
            Ins *ins = &t->code[t->arrivals[i].ins];
            ins->t = distance(t->arrivals[i].ins, t->n);
            ins->d = t->arrivals[i].h * WORD;
        }
        t->h = 0;
        emit_ret(t, end);
    }
}

/* Another thread can put a function in place of all instructions, and does not
 * have to know where the program is. It costs the interpreter nothing until then.
 * The lock is for the list of what there is, not for the code itself. */
static pthread_mutex_t replacing = PTHREAD_MUTEX_INITIALIZER;
static Fast *running;
static bool never_replaced;

static void replace(const Unit *u, int careful) {
    if (u->code[careful])
        for (uint32_t i = 0; i < u->n[careful]; i++) __atomic_store_n(&u->code[careful][i].run, runs[R_REPLACED], __ATOMIC_RELAXED);
}

bool fast_never_replace(void) {
    pthread_mutex_lock(&replacing);
    never_replaced = !replaced;
    pthread_mutex_unlock(&replacing);
    return never_replaced;
}

void fast_replace(void (*with)(void)) {
    pthread_mutex_lock(&replacing);
    if (!never_replaced) replaced = with;
    if (running && replaced)
        for (uint32_t i = 0; i <= running->nblocks; i++) replace(&running->units[i], 0), replace(&running->units[i], 1);
    pthread_mutex_unlock(&replacing);
}

static Ins *unit_code(Fast *f, uint32_t unit, bool careful) {
    Unit *u = &f->units[unit];
    if (u->code[careful]) return u->code[careful];
    Trans *t = need_mem(calloc(1, sizeof *t));
    t->f = f;
    t->p = f->prog;
    t->unit = unit;
    t->careful = careful;
    translate(t);
    finish(t);
    pthread_mutex_lock(&replacing);
    u->n[careful] = t->n;
    u->code[careful] = need_mem(realloc(t->code, t->n * sizeof *t->code));
    if (replaced) replace(u, careful);
    pthread_mutex_unlock(&replacing);
    if (careful) u->regions = t->regions;
    else free(t->regions);
    if (!careful && unit) f->entry[unit - 1] = u->code[0];
    free(t->frames);
    free(t->arrivals);
    free(t);
    return u->code[careful];
}

/* T: the threads run one after another. The number of them and the block are on the
 * stack, and `depth` calls are waiting. */
static __attribute__((noinline)) int run_threads(Fast *f, uint32_t block, uint32_t depth) {
    Rt *rt = f->rt;
    Interp *in = f->in;
    bool any;
    if (f->limited) { /* interp.c knows how much memory it takes */
        const size_t nret = in->nret;
        in->nret = depth;
        do
            if (interp_run(in, 1) == INTERP_ERROR) return PPMP_ERROR;
        while (ppmp_in_thread(rt));
        in->nret = nret;
        stack_moved(f);
        set_deep(f);
        return PPMP_OK;
    }
    if (ppmp_threads(rt, block, &any)) return PPMP_ERROR;
    if (!any) return PPMP_OK;
    if (!f->threads_ret) f->threads_ret = need_mem(malloc((PPMP_MAX_DEPTH + MAX_LEVEL + 1) * sizeof *f->ret));
    const Ins **ret = f->ret;
    /* The block goes back to here, as if it had been called. */
    Ins back[2] = {{.level = 0}, {.pc = in->pc}};
    back[1].run = runs[R_END];
    f->ret = f->threads_ret;
    f->ret[0] = &back[0];
    int st;
    do {
        stack_moved(f);
        st = run_code(f, unit_code(f, block, false), rt->stack + rt->sp, VAL_ZERO, 0, 1);
    } while (st == INTERP_DONE && ppmp_threads_next(rt));
    f->ret = ret;
    if (st != INTERP_DONE) return PPMP_ERROR;
    stack_moved(f);
    return PPMP_OK;
}

int fast_run(Interp *in, bool limited, void (*need_input)(Rt *rt)) {
    const Program *p = in->prog;
    Fast f = {.rt = &in->rt, .in = in, .prog = p, .need_input = need_input,
              .nblocks = p->nblocks, .limited = limited};
    set_deep(&f);
    /* Translating an operation takes as long as running it a few times and
     * needs 50 to 100 bytes. So large a program is mostly data to go through once. */
    if (p->nops > 1000000) {
        run_exact(&f, UINT64_MAX);
        return in->pc < in->end ? INTERP_ERROR : INTERP_DONE;
    }
    if (!runs[0]) fill_runs();
    find_shapes(&f);
    f.units = need_mem(calloc((size_t)p->nblocks + 1, sizeof *f.units));
    f.entry = need_mem(calloc((size_t)p->nblocks + 1, sizeof *f.entry));
    /* Only what is used of this takes memory. */
    f.ret = need_mem(malloc((PPMP_MAX_DEPTH + MAX_LEVEL + 1) * sizeof *f.ret));
    stack_moved(&f);
    pthread_mutex_lock(&replacing);
    running = &f;
    pthread_mutex_unlock(&replacing);
    int st = run_code(&f, unit_code(&f, 0, limited), in->rt.stack + in->rt.sp, VAL_ZERO, in->rt.mp, 0);
    pthread_mutex_lock(&replacing);
    running = NULL;
    pthread_mutex_unlock(&replacing);

    for (uint32_t i = 0; i <= p->nblocks; i++) {
        free(f.units[i].code[0]);
        free(f.units[i].code[1]);
        free(f.units[i].regions);
    }
    free(f.units);
    free(f.entry);
    free(f.ret);
    free(f.threads_ret);
    free(f.role);
    return st;
}
