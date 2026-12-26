/* PPMP to C, for `ppmp build`.
 *
 * The C file holds the whole runtime followed by the program. Values that the
 * program works on are kept in C variables where that is possible, and the
 * operations themselves use the same runtime functions as the interpreter, so
 * a compiled program cannot drift away from an interpreted one.
 */
#include "compile.h"
#include "ranges.h"
#include "sweep.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

extern const char ppmp_runtime_source[], ppmp_runtime_heads[]; /* made by tools/embed.c */

/* The runtime function for each operation that is a plain call. */
static const char *const op_fn[OP_KINDS] = {
    [OP_ADD] = "ppmp_add", [OP_SUB] = "ppmp_sub", [OP_MUL] = "ppmp_mul",
    [OP_DIV] = "ppmp_div", [OP_MOD] = "ppmp_mod", [OP_NEG] = "ppmp_negate",
    [OP_AND] = "ppmp_and", [OP_OR] = "ppmp_or", [OP_XOR] = "ppmp_xor",
    [OP_EQ] = "ppmp_equal", [OP_LT] = "ppmp_less",
    [OP_GT] = "ppmp_greater", [OP_NOT] = "ppmp_not", [OP_RAND] = "ppmp_random",
    [OP_DUP] = "ppmp_dup", [OP_DROP] = "ppmp_drop", [OP_SWAP] = "ppmp_swap",
    [OP_OVER] = "ppmp_over", [OP_ROT] = "ppmp_rot",
    [OP_GET] = "ppmp_get", [OP_SET] = "ppmp_set", [OP_CLEAR] = "ppmp_clear",
    [OP_WHERE] = "ppmp_where", [OP_GOTO] = "ppmp_goto", [OP_UP] = "ppmp_up",
    [OP_DOWN] = "ppmp_down", [OP_MOVE] = "ppmp_move",
    [OP_MOVE_CELL] = "ppmp_move_cell",
    [OP_MAP_GET] = "ppmp_map_get", [OP_MAP_SET] = "ppmp_map_set", [OP_MAP_ADD] = "ppmp_map_add",
    [OP_JOIN] = "ppmp_join", [OP_LENGTH] = "ppmp_length",
    [OP_TO_INT] = "ppmp_to_int", [OP_SPLIT] = "ppmp_split",
    [OP_CUT] = "ppmp_cut", [OP_FIRST] = "ppmp_first",
    [OP_PREPEND] = "ppmp_prepend",
    [OP_WRITE] = "ppmp_write", [OP_WRITE_CELL] = "ppmp_write_cell",
    [OP_PRINT] = "ppmp_print", [OP_PRINT_CELL] = "ppmp_print_cell",
    [OP_FIXED] = "ppmp_fixed",
    [OP_LINE] = "ppmp_line", [OP_LINE_CELL] = "ppmp_line_cell",
    [OP_NUMBER] = "ppmp_number", [OP_NUMBER_CELL] = "ppmp_number_cell",
    [OP_SYSTEM] = "ppmp_system",
    [OP_MAIN_GET] = "ppmp_main_get", [OP_MAIN_SET] = "ppmp_main_set", [OP_MAIN_ADD] = "ppmp_main_add",
};

/* The call for one of these, or for a `T`. */
typedef struct { char s[128]; } OpCall;
static OpCall op_call(const Program *p, const Ranges *ranges, uint32_t i) {
    const Op *op = &p->ops[i];
    OpCall call;
    int64_t low, high;
    if (op->kind != OP_THREADS) {
        snprintf(call.s, sizeof call.s, "%s(&R)", op->kind == OP_GET && cell_is_replaced(p, i) ? "ppmp_get_last" : op_fn[op->kind]);
        return call;
    }
    ranges_stored_by(ranges, op->arg, &low, &high);
    snprintf(call.s, sizeof call.s, "(R.at = %u, ppmp_run(&R, %u, INT64_C(%lld), INT64_C(%lld)))", (unsigned)i, (unsigned)op->arg, (long long)low, (long long)high);
    return call;
}

static bool reads_input(uint8_t kind) {
    return kind == OP_LINE || kind == OP_LINE_CELL || kind == OP_NUMBER ||
           kind == OP_NUMBER_CELL;
}

static bool uses_mp(uint8_t kind) {
    return kind == OP_CLEAR || kind == OP_MOVE_CELL || kind == OP_WRITE_CELL ||
           kind == OP_PRINT_CELL || kind == OP_LINE_CELL || kind == OP_NUMBER_CELL;
}

static bool uses_tape(uint8_t kind) { return kind == OP_GET || kind == OP_SET || kind == OP_MLOOP_END || uses_mp(kind); }

/* T is not, but the threads can. */
static bool does_io(uint8_t kind) { return kind >= OP_WRITE && kind <= OP_THREADS; }

static bool uses_map(uint8_t kind) { return kind >= OP_MAP_GET && kind <= OP_MAP_ADD; }

static bool uses_main(uint8_t kind) { return kind >= OP_MAIN_GET && kind <= OP_MAIN_ADD; }

static bool is_math(uint8_t kind) {
    return (kind >= OP_ADD && kind <= OP_MOD) || kind == OP_EQ || kind == OP_LT || kind == OP_GT;
}

static bool is_bits(uint8_t kind) { return kind >= OP_AND && kind <= OP_XOR; }

/* These have a function in src/rt/regs.h for small numbers and short texts. It
 * has the name in op_fn, with f_ instead of ppmp_. */
static bool has_fast(uint8_t kind) {
    return is_math(kind) || kind == OP_NEG || kind == OP_NOT || is_bits(kind) || kind == OP_JOIN ||
           kind == OP_LENGTH || kind == OP_FIRST || kind == OP_PREPEND || kind == OP_WRITE || kind == OP_PRINT ||
           kind == OP_WHERE || kind == OP_RAND || uses_map(kind) || uses_main(kind);
}

static void indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("    ", out);
}

static void c_string(FILE *out, const char *s) {
    fputc('"', out);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(out, "\\%c", c);
        else if (c < 0x20 || c >= 0x7f) fprintf(out, "\\%03o", c);
        else fputc(c, out);
    }
    fputc('"', out);
}

/* A cell that is a C variable has one of these kinds. */
typedef enum {
    NOT_OWN,
    OWN_SMALL, /* it only gets small numbers */
    OWN_WORD,  /* it only gets numbers from 0 to 2^64 - 1, and is a uint64_t */
    OWN_ANY,   /* it can get any value */
    OWN_WIDE   /* the same, but most of its numbers are large, with up to 127 bits. These are in
                * a variable of the type Wide, and that is N_FAR if the Val has something else */
} OwnKind;
static OwnKind own_kind(const Ranges *r, uint64_t wides, int n) {
    if (n < 0) return NOT_OWN;
    return !ranges_owned_any(r, n) ? OWN_SMALL : ranges_owned_word(r, n) ? OWN_WORD : wides >> n & 1 ? OWN_WIDE : OWN_ANY;
}
typedef struct { char s[192]; } OwnCode;
/* C code that is right for any value: is it not 0? */
static OwnCode own_test(OwnName own, OwnKind kind) {
    OwnCode c;
    snprintf(c.s, sizeof c.s, kind == OWN_WORD ? "%s != 0" : kind == OWN_WIDE ? "%s_w != 0" : "!val_is_zero(%s)", own.s);
    return c;
}
/* A Val for the caller. */
static OwnCode own_get(OwnName own, OwnKind kind) {
    OwnCode c;
    snprintf(c.s, sizeof c.s, kind == OWN_WORD ? "n_val(%s)" : kind == OWN_WIDE ? "OWN_GET(%s)" : kind == OWN_ANY ? "val_keep(%s)" : "%s", own.s);
    return c;
}
/* A statement that takes a Val. */
static OwnCode own_set(OwnName own, OwnKind kind, const char *val) {
    OwnCode c;
    snprintf(c.s, sizeof c.s, kind == OWN_WORD ? "%s = n_word_of(%s);" : kind == OWN_WIDE ? "OWN_SET_WIDE(%s, %s);" : kind == OWN_ANY ? "OWN_SET(%s, %s);" : "%s = %s;", own.s, val);
    return c;
}

/* The plain form: writes the operations from..to-1 as calls that work on the
 * stack in memory. It is always right, so it is there for when the stack holds
 * fewer values than the fast form counts on. Blocks inside the range are only
 * pushed here; their bodies become functions of their own. `last` says that the
 * C function ends where the block does, so that it can hand on a call. */
static void emit_plain(const Program *p, const Ranges *ranges, uint64_t wides, FILE *out, int depth, uint32_t from, uint32_t to, bool last) {
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
        const OwnName own = ranges_name(ranges, i);
        const OwnKind kind = own_kind(ranges, wides, ranges_owner(ranges, i));
        if (ranges_tested(ranges, i)) indent(out, depth), fputs("if (on_own(R.mp)) ppmp_start_over();\n", out);
        if (op->kind == OP_LOOP_END || op->kind == OP_MLOOP_END) depth--;
        indent(out, depth);
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = p->lits[op->arg];
            if (val_is_small(v))
                fprintf(out, "ppmp_push(&R, val_of_small(INT64_C(%lld)));", (long long)val_small(v));
            else
                fprintf(out, "ppmp_push(&R, val_keep(L[%u]));", (unsigned)op->arg);
            break;
        }
        case OP_BLOCK:
            fprintf(out, "ppmp_push(&R, val_of_small(%u));", (unsigned)op->arg);
            i = p->blocks[op->arg - 1].close;
            break;
        case OP_CALL:
        case OP_IF:
        case OP_IF_ELSE: {
            const char *fn = op->kind == OP_CALL ? "ppmp_call"
                           : op->kind == OP_IF   ? "ppmp_if" : "ppmp_if_else";
            bool tail = i + 1 < p->nops && p->ops[i + 1].kind == OP_RETURN;
            fprintf(out, "OP(%u, %s(&R, NBLOCKS, %s, &t)); ", (unsigned)i, fn,
                    tail ? "true" : "false");
            if (tail && last) fputs("return t;", out);
            else if (op->kind == OP_CALL) fputs("run_block(t);", out);
            else fputs("if (t) run_block(t);", out);
            break;
        }
        case OP_LOOP:
            fputs("for (;;) {", out);
            depth++;
            break;
        case OP_LOOP_END:
            fprintf(out, "    OP(%u, ppmp_loop_test(&R, &again)); if (!again) break; }",
                    (unsigned)i);
            break;
        case OP_MLOOP:
            fputs("do {", out);
            depth++;
            break;
        case OP_MLOOP_END:
            if (kind != NOT_OWN) fprintf(out, "} while (%s);", own_test(own, kind).s);
            else fputs("} while (ppmp_cell_test(&R));", out);
            break;
        case OP_RETURN:
        case OP_KINDS:
            break; /* a } is the end of a range, never inside one */
        default:
            if (kind != NOT_OWN && op->kind == OP_GET) {
                fprintf(out, "OP(%u, ppmp_push(&R, %s)); /* %u:%u */\n", (unsigned)i, own_get(own, kind).s, (unsigned)op->line, (unsigned)op->col);
                continue;
            }
            if (kind != NOT_OWN) {
                fprintf(out, "OP(%u, R.sp ? PPMP_OK : ppmp_too_few(&R)); %s /* %u:%u */\n", (unsigned)i,
                        own_set(own, kind, "R.stack[--R.sp]").s, (unsigned)op->line, (unsigned)op->col);
                continue;
            }
            fprintf(out, "%s(%u, %s);", reads_input(op->kind) ? "READ" : "OP", (unsigned)i, op_call(p, ranges, i).s);
            break;
        }
        fprintf(out, " /* %u:%u */\n", (unsigned)op->line, (unsigned)op->col);
    }
}

/* ------------------------------------------------------------------ */
/* The register form                                                   */
/* ------------------------------------------------------------------ */

/* The generator follows the stack while it writes the C. It knows which values
 * are on top and keeps them in C variables, which the C compiler puts in
 * registers. `:` `z` and `r` then need no code at all. The values below the
 * ones it holds are on the stack in memory.
 *
 * It can hold on to them through a loop, an if or a call if that always takes
 * the same number of values and leaves the same number. `probe` finds out by
 * walking the operations without writing anything. A block like that becomes a
 * C function rN with parameters and a result. Everything else, such as a call
 * to a block that is computed while the program runs, first gets all values
 * put on the stack in memory.
 *
 * Every function is written twice, one version after the other. In the fast
 * version all variables hold small numbers, so it has nothing to test before
 * an operation and no references to count. Where a value turns out not to be
 * small, or anything else is unusual, it goes to the same place in the slow
 * version, which can do everything and gives the errors. It also goes there for
 * operations that take long anyway, so that their code is there only once. The
 * slow version goes back after such an operation and at the start of a loop, if
 * by then all is well.
 *
 * MP and the number of nested calls are in C variables too, `mp` and `depth`.
 * R.mp has the right value only around calls to code that works on R. */

#define MAX_HELD 24 /* values held in variables at once */
#define MAX_VARS (MAX_HELD + 8)
#define MAX_TAKES 6 /* values a function rN takes and leaves */
#define MAX_LEAVES 6
#define CLASSES (MAX_LEAVES + MAX_TAKES + 1)
#define FACTS 4
#define MAX_NEST 6 /* blocks written inside one another */
#define MAX_TWICE 4000 /* operations in a function that is written in two
                        * versions; C compilers get slow on huge functions */

/* A value the generator holds. */
typedef struct {
    /* A BLOCK is a number too, but one that is there to be called. So it is
     * worth it to keep knowing which one it is, also where two ways meet. */
    enum { IN_VAR, NUMBER, LITERAL, BLOCK, TEXT, WIDE } kind;
    int64_t n; /* the variable, the number, or the index of the literal */
    uint32_t at; /* the operation that pushed it, for errors about the stack */
    uint64_t from; /* where it is from, see src/emit_text.h */
    /* One that is IN_VAR can be bare, which means that its variable is iN and not
     * vN, see src/emit_bare.h. With `low` its high bits are lost. */
    bool bare, low;
    /* This TEXT only points to bytes that another held item keeps, see is_lent. */
    bool lent;
    uint32_t node;
} Item;
typedef struct { uint32_t a, b; int64_t cost, weight; } Link;
static Item item(int kind, int64_t n, uint32_t at, uint64_t from) {
    return (Item){.kind = kind, .n = n, .at = at, .from = from};
}

typedef struct {
    int n;
    /* The fast version keeps the value of the cell at MP in the variable
     * `cell`, and stores it on the tape only when it must. */
    struct {
        bool known;  /* `cell` has the value */
        bool dirty;  /* the tape may not have it yet */
        uint32_t at; /* the operation that stored it */
        /* The one that did so first since the tape had the right value. If that
         * finds a small number to replace, so does storing it later on. */
        uint32_t first;
    } cell;
    struct { /* where MP is, see src/emit_mp.h */
        bool known;  /* at cell `pos`, */
        bool framed; /* or `pos` cells from where it was when the function began */
        int64_t pos;
    } mp;
    struct { /* cells that hold a block for sure, since it was just put there */
        int64_t cell;
        uint32_t block; /* or 0 */
    } fact[FACTS];
    Item v[MAX_HELD]; /* the top is last */
} Held;

/* What a block does to the stack. A block starts as NEVER, which means that no
 * way through it is known to return, and can only move down this list. */
typedef struct {
    enum { NEVER, KNOWN, UNKNOWN } kind;
    int takes, leaves;
    bool moves; /* it may move MP, and then leaves the new one in R.mp */
    bool tape;  /* it may use cells, or do output */
    bool reads; /* it may read input */
} Effect;

typedef enum {
    GOES_ON,
    ENDS, /* what follows is not reached from here */
    LOST  /* the effect cannot be known; only while probing */
} Way;

/* The place before or after an operation, in the function being written. */
typedef struct {
    bool wanted; /* the fast version goes there */
    Held *slow;  /* what the slow version holds there, if it has the place */
    Held *back;  /* what the fast one holds, if the slow one can go back here */
    bool gone;   /* and does that from a function of its own */
} Place;

typedef struct {
    size_t place;
    uint32_t at; /* the operation there */
    Held *held;
} Exit; /* from the fast version */

/* A small block is written right where it is called, although it stands
 * somewhere else in the program. Each such copy has places of its own. */
#define COPY_OPS 60    /* operations in a block that is copied, */
#define COPY_LARGE 300 /* or in one that calls a block it is given, */
#define COPY_ALL 1500  /* and in all copies in one function */
#define COPY_NEST 8
#define SELF_COPIES 2
#define COPY_SELF 150 /* operations in one that is copied into itself */
typedef struct {
    uint32_t parent, at, block; /* made for the call at `at` in copy `parent` */
    bool other;                 /* and there in the second block of an if */
    size_t places;              /* the first of them */
} Copy;

/* A call of a computed block. */
typedef struct {
    int class;     /* what it counts on, see find_classes, or -1 for nothing */
    int64_t table; /* its block is in a table from this cell on, or -1 */
    bool given;    /* it is not from a table, but an argument or in a variable */
} Site;

/* A block that is known by the cell it is in. */
typedef struct {
    int64_t cell;
    uint32_t block; /* 0 if the cell gets other values too */
    bool used;      /* the program reads the cell by its number */
} Name;

typedef struct {
    const Program *p;
    const Start *start; /* where the program begins, or NULL */
    Effect *effect; /* of block n at effect[n] */
    FILE *out;      /* NULL while probing */
    int depth;      /* of indentation */

    /* The function being written: rN, bN or, with block 0, the program. */
    uint32_t block;
    bool regs; /* it is rN */
    bool stacked; /* its fast version uses the stack in memory */
    int vars;  /* variables used so far */
    bool moves, tape, reads; /* what was walked so far may do that, as in Effect */
    int inside;  /* calls that the current place is nested in, by blocks that
                  * are written right here */
    int deepest; /* the most that `inside` gets, with a call made there */

    /* The two versions. */
    bool fast;     /* this is the fast one */
    bool again;    /* a block that ends by calling itself has jumped to its start */
    bool split;    /* the slow one is a function of its own, see splits */
    bool deep;     /* and only for calls that are nested too deeply, so it never goes back */
    Place *places; /* before operation i at 2i, and after it at 2i + 1 */
    size_t nplaces, places_cap; /* those of copies come after them */
    Exit *exits;
    size_t nexits, exits_cap;

    /* Copies of blocks. Number 0 is not one: it is the function itself. */
    Copy *copies;
    uint32_t ncopies, copies_cap, copy; /* the one being written */
    uint32_t path[COPY_NEST];           /* the blocks around here that are copies */
    int npath;
    bool other;
    uint32_t copied; /* operations in copies so far */

    /* What the program counts on. Where that turns out to be wrong it starts
     * over, with other functions that do not count on anything. */
    bool assume;
    bool assumed; /* there is a test for that */
    bool collect; /* find the names, that is, what is put in cells */
    Name *names;
    uint32_t nnames;
    /* The blocks that computed calls may well call, by what they do to the
     * height of the stack. `sites` has the class that the call at i counts on. */
    uint32_t *cands, ncands;
    Effect classes[CLASSES];
    Site *sites;
    bool *computes; /* there is a computed call in block n */
    int trying; /* how deep find_fixed is in itself */

    /* What blocks called through a computed number most likely do. The fast
     * version counts on that, and `guessing` allows it. */
    Effect guess;
    bool guessing;
    uint32_t *likely; /* the block that the call at i most likely calls, or 0 */

    /* True while probing, and where a probe has shown that the held values are
     * all that is needed. */
    bool sure;
    int choosing; /* the ifs around that are worked out for all cases, see as_choice */
    int below; /* values the probe has taken from below the ones it began with */

    uint32_t from, to; /* the block being written or probed */
    uint32_t pos, until; /* the last call or if in it, and the end of this stretch of code */
    const struct Rest *rest; /* what comes after the block, if it is written where it is called */
    int nest;          /* blocks around it that are written in the same function */
    bool *written;     /* the blocks that are; each can be only once */
    uint32_t *log;     /* a list of them */
    uint32_t nlog;

    /* Which places have texts and wide numbers, see src/emit_text.h. */
    uint64_t *marks;
    bool *quotes; /* the literals that are texts */
    bool learning, learned;
    uint64_t text_vars, wide_vars; /* the variables of the types Text and Wide */

    /* Which numbers are bare, see src/emit_bare.h. */
    bool weighing;      /* the first time, to find that out */
    uint32_t nodes, nbare;
    uint8_t *bare;      /* node i is, at bare[i], for those up to nbare */
    Link *links;
    size_t nlinks, links_cap;
    int64_t weight;     /* of an instruction here, */
    int64_t *made;      /* and where node i was made */
    size_t made_cap;
    uint64_t bare_vars; /* variables of the type int64_t */
    Item params[MAX_TAKES]; /* what the function takes */

    /* What goes before the function being written, and its extra variables. */
    FILE *sweeps, *more_vars;
    bool threads;     /* does the program use any? */
    bool long_sweeps; /* see ranges_widen */
    int cells;        /* the tape that CELLS_HERE is for now, 1 for the main one and 2 for that of a thread */
    uint32_t nwaits;  /* then each has so many numbers about sweeps for itself */

    Ranges *ranges;
    uint64_t wides, more_wides; /* the cells of the kind OWN_WIDE, and those that should be */
    /* The cells that get texts, which is worth to know for those that something asks about:
     * bit k is for the one that is variable k, and the last one for all others. */
    uint64_t texts, get_texts, ask_texts;
    uint32_t *target; /* the block that the call at i always calls, or 0 */
    bool wide; /* the function counts on a window with all that `sure` says */
    bool unsure; /* which may not be there */
    bool opens; /* some function does */
    uint32_t room; /* the largest window that some operation wants, see room_for, */
    bool near;     /* does the function being written use that, */
    bool rests;    /* may its slow version, a function of its own, leave a Rest? */
    bool within;   /* and look how much there is? */

    /* How MP moves, see src/emit_mp.h. */
    struct Shift *shift; /* what block n does to it */
    uint8_t *stays;      /* 1 if it is in the same place for each pass of the loop at i */
    bool frames;         /* functions can count on a frame. This one does if `framed` is */
    bool framed;         /* set, with the cells from frame_low to frame_high */
    int64_t frame_low, frame_high;

    uint32_t (*tails)[2]; /* if set, collects which rN ends in a call to which */
    size_t ntails, tails_cap;
} Gen;

/* The code from operation `at` to `to`, and then `up`. */
typedef struct Rest {
    uint32_t at, to;
    const struct Rest *up;
} Rest;

static Way walk(Gen *g, Held *h, uint32_t from, uint32_t to, bool last);
static Way branch(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last);

/* What the fast version tests, unless it is sure. */
typedef enum {
    NO_OVERFLOW, /* the result of operation `at`, or MP after it, fits */
    IN_WINDOW,   /* it finds MP in the window */
    IS_SMALL,    /* the cell at MP holds a small number before it */
    ALL_SMALL    /* for a call, all values that the block leaves are small, and
                  * for a { all that its block takes */
} Check;
static bool sure(Gen *g, uint32_t at, Check what) {
    if (!g->ranges) return false;
    switch (what) {
    case NO_OVERFLOW: return ranges_fact(g->ranges, at, FACT_RESULT);
    case IS_SMALL: return ranges_fact(g->ranges, at, FACT_CELL);
    case ALL_SMALL: return ranges_fact(g->ranges, at, FACT_LEFT);
    case IN_WINDOW: break;
    }
    if (!ranges_in_window(g->ranges, at)) return false;
    g->wide = true;
    g->unsure |= !ranges_window_is_there(g->ranges, at);
    return true;
}

static OwnKind own_kind_at(const Gen *g, uint32_t at) { return own_kind(g->ranges, g->wides, ranges_owner(g->ranges, at)); }

/* Writes one line of C, with the position of operation `at`. */
__attribute__((format(printf, 3, 4)))
static void line(Gen *g, uint32_t at, const char *fmt, ...) {
    if (!g->out) return;
    va_list args;
    indent(g->out, g->depth);
    va_start(args, fmt);
    vfprintf(g->out, fmt, args);
    va_end(args);
    fprintf(g->out, " /* %u:%u */\n", (unsigned)g->p->ops[at].line, (unsigned)g->p->ops[at].col);
}

/* The program counts on it that this operation finds MP at none of the cells that are set
 * apart, see ranges_find_apart. */
static void look_apart(Gen *g, uint32_t at) {
    if (ranges_tested(g->ranges, at)) line(g, at, "if (on_own(mp)) ppmp_start_over();");
}

static bool may_move(const Program *p, uint32_t from, uint32_t to);
#include "emit_mp.h"

/* An item as a C expression. Taking it from there makes the C code its owner. */
typedef struct { char s[MAX_VARS * 8]; } Expr;

/* Where operation `at` most likely finds MP: below this, as C code for a_get and
 * the like, or an empty one. It is no more than the window has for good, which a function
 * looks up at its start if it takes more than what is always there. */
static Expr room_for(Gen *g, uint32_t at) {
    Expr e = {""};
    const uint32_t room = g->ranges && g->fast ? ranges_room(g->ranges, at) : 0;
    if (!room) return e;
    g->near = true;
    if (room > g->room) g->room = room;
    if (room <= PPMP_SURE) snprintf(e.s, sizeof e.s, "&(uint32_t){PPMP_BELOW + %u}", (unsigned)room);
    else g->within = true, snprintf(e.s, sizeof e.s, "&within");
    return e;
}
static Expr expr(Item it) {
    Expr e;
    if (it.kind == IN_VAR) snprintf(e.s, sizeof e.s, !it.bare ? "v%d" : it.low ? "b_val_low(i%d)" : "b_val(i%d)", (int)it.n);
    else if (it.kind == TEXT) snprintf(e.s, sizeof e.s, "t_val(t%d)", (int)it.n);
    else if (it.kind == WIDE) snprintf(e.s, sizeof e.s, "n_val(n%d)", (int)it.n);
    else if (it.kind != LITERAL) snprintf(e.s, sizeof e.s, "val_of_small(INT64_C(%lld))", (long long)it.n);
    else snprintf(e.s, sizeof e.s, "val_keep(L[%lld])", (long long)it.n);
    return e;
}

/* ------------------------------------------------------------------ */
/* Between the versions                                                */
/* ------------------------------------------------------------------ */

static Held *copy_of(const Held *h) {
    size_t size = offsetof(Held, v) + (size_t)h->n * sizeof h->v[0];
    Held *copy = malloc(size);
    if (!copy) ppmp_fatal("out of memory");
    memcpy(copy, h, size);
    return copy;
}

/* The number of the place before or after operation `at`. */
static size_t place_of(const Gen *g, uint32_t at, bool after) {
    size_t n = (size_t)at * 2 + after;
    if (!g->copy) return n;
    const Copy *c = &g->copies[g->copy - 1];
    return c->places + n - (size_t)g->p->blocks[c->block - 1].open * 2;
}

/* The slow version is before or after operation `at`. */
static void here(Gen *g, const Held *h, uint32_t at, bool after) {
    if (!g->out || g->fast) return;
    size_t n = place_of(g, at, after);
    Place *place = &g->places[n];
    if (!place->wanted || place->slow) return;
    place->slow = copy_of(h);
    line(g, at, "s%zu:;", n);
}

/* The label for the fast version to go to from there. */
static Expr slow(Gen *g, const Held *h, uint32_t at, bool after) {
    Expr label;
    snprintf(label.s, sizeof label.s, "w%zu", g->nexits);
    if (!g->out) return label;
    if (g->nexits == g->exits_cap) {
        g->exits_cap = g->exits_cap ? g->exits_cap * 2 : 64;
        g->exits = realloc(g->exits, g->exits_cap * sizeof *g->exits);
        if (!g->exits) ppmp_fatal("out of memory");
    }
    size_t place = place_of(g, at, after);
    g->exits[g->nexits++] = (Exit){place, at, copy_of(h)};
    g->places[place].wanted = true;
    return label;
}

static bool same(Item a, Item b) { return a.kind == b.kind && a.n == b.n && a.bare == b.bare; }
/* Is it in a C variable? */
static bool in_c(Item it) { return it.kind == IN_VAR || it.kind == TEXT || it.kind == WIDE; }

static Expr var_of(Item it); /* these are in src/emit_text.h */
static char letter_of(int kind);
static Expr bare_expr(Item it); /* and these in src/emit_bare.h */
#define COST 4
/* What goes on to the next pass or leaves an if is often waited for, so changing it
 * there costs more. */
#define COST_WAIT 2
static void used_as_val(Gen *g, Item it);
static void if_apart(Gen *g, Item a, Item b, int cost);

/* Gives each lent text its own bytes, before the item that keeps them moves. */
static void keep_lent(Gen *g, uint32_t at, const Held *h) {
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind == TEXT && h->v[i].lent) line(g, at, "%s = t_own(%s);", var_of(h->v[i]).s, var_of(h->v[i]).s);
}
/* C code to go from holding some of the values to holding others, over the
 * stack. Mostly both versions hold the same. */
static void hold(Gen *g, uint32_t at, const Held *from, const Held *to) {
    keep_lent(g, at, from);
    bool equal = from->n == to->n;
    for (int i = 0; equal && i < to->n; i++)
        equal = (from->v[i].kind == to->v[i].kind || (in_c(from->v[i]) && in_c(to->v[i]))) && from->v[i].n == to->v[i].n;
    if (equal) { /* but it may be in a Text here and in a Val there */
        for (int i = 0; i < to->n; i++) {
            if (from->v[i].kind == to->v[i].kind && from->v[i].bare == to->v[i].bare) continue;
            if (from->v[i].kind != IN_VAR || from->v[i].bare) line(g, at, "v%d = %s;", (int)to->v[i].n, expr(from->v[i]).s);
            if (to->v[i].bare) line(g, at, "i%d = val_small(v%d);", (int)to->v[i].n, (int)to->v[i].n);
            if (to->v[i].kind != IN_VAR) line(g, at, "%s = %c_of(v%d);", var_of(to->v[i]).s, letter_of(to->v[i].kind), (int)to->v[i].n);
        }
        return;
    }
    for (int i = 0; i < from->n; i++) line(g, at, "r_push(%u, %s);", (unsigned)from->v[i].at, expr(from->v[i]).s);
    for (int i = to->n; i-- > 0;)
        if (to->v[i].kind == TEXT || to->v[i].kind == WIDE)
            line(g, at, "%s = %c_of(r_pop());", var_of(to->v[i]).s, letter_of(to->v[i].kind));
        else if (to->v[i].bare) line(g, at, "%s = val_small(r_pop());", var_of(to->v[i]).s);
        else line(g, at, to->v[i].kind == IN_VAR ? "%s = r_pop();" : "val_drop(r_pop());", expr(to->v[i]).s);
}

/* Stores the cell at MP from the fast version. */
static void write_cell(Gen *g, const Held *h) {
    uint32_t at = h->cell.at;
    bool near = sure(g, h->cell.first, IN_WINDOW) || in_frame(g, h), small = sure(g, h->cell.first, IS_SMALL);
    if (near) line(g, at, small ? "u_set(cell0, mp, cell);" : "u_replace(cell0, mp, cell);");
    else if (room_for(g, h->cell.first).s[0])
        line(g, at, "R.at = %u; %s(cell0, mp, cell, %s);", (unsigned)at, small ? "a_set" : "a_replace", room_for(g, h->cell.first).s);
    else line(g, at, "R.at = %u; %s(&R.tape, mp, cell);", (unsigned)at, small ? "u_tape_set" : "tape_set");
}

/* If the slow version is a function of its own, it gets the first so many variables, and the
 * number of the place to begin at. To go back to the fast version it leaves what that one holds
 * in a Rest, with the number of the place, and returns. */
#define SPLIT_MOST 5 /* with the others that is what a C function gets in registers, and more go in the Rest */
static int split_takes(const Gen *g, int takes) {
    for (size_t i = 0; i < g->nexits; i++) {
        const Held *to = g->places[g->exits[i].place].slow;
        for (int k = 0; to && k < to->n; k++)
            if (in_c(to->v[k]) && to->v[k].n >= takes) takes = (int)to->v[k].n + 1;
    }
    return takes;
}

static void go_slow(Gen *g, uint32_t at, size_t place, const char *all);
static void leave_rest(Gen *g, uint32_t at, size_t n, const Held *to);
/* The ways out of the fast version. Returns false if the slow one has no such
 * place, which can happen after a guess. */
static bool write_exits(Gen *g, int split) {
    for (size_t i = 0; i < g->nexits; i++) {
        size_t place = g->exits[i].place;
        uint32_t at = g->exits[i].at;
        const Held *h = g->exits[i].held, *to = g->places[place].slow;
        if (!to) return false;
        fprintf(g->out, "w%zu:;\n", i);
        if (!g->regs) line(g, at, "L_OUT();");
        if (h->cell.dirty) write_cell(g, h);
        hold(g, at, h, to);
        if (!g->split) {
            line(g, at, "goto s%zu;", place);
            continue;
        }
        char all[SPLIT_MOST * 12 + 1] = "";
        for (int k = 0, len = 0; k < split; k++) {
            bool there = false;
            for (int j = 0; j < to->n; j++) there |= in_c(to->v[j]) && to->v[j].n == k;
            if (k < SPLIT_MOST) len += snprintf(all + len, sizeof all - (size_t)len, there ? ", v%d" : ", VAL_ZERO", k);
            else line(g, at, there ? "rest.v%d = v%d;" : "rest.v%d = VAL_ZERO;", k, k);
        }
        go_slow(g, at, place + 1, all);
    }
    return true;
}

/* Calls the slow version, to begin at that place. */
static void go_slow(Gen *g, uint32_t at, size_t place, const char *all) {
    const bool leaves = g->effect[g->block].leaves;
    if (g->rests) line(g, at, "rest.place = 0; %saway%u(depth, mp, %zu%s, &rest); goto back;", leaves ? "got = " : "", (unsigned)g->block, place, all);
    else line(g, at, "%saway%u(depth, mp, %zu%s);%s", leaves ? "return " : "", (unsigned)g->block, place, all, leaves ? "" : " return;");
}

/* The type of what a function returns. */
static Expr returns_as(const Effect *e) {
    Expr type;
    snprintf(type.s, sizeof type.s, e->leaves > 1 ? "Val%d" : e->leaves ? "Val" : "void", e->leaves);
    return type;
}

/* From the slow version as a function of its own to the fast one, */
static void leave_rest(Gen *g, uint32_t at, size_t n, const Held *to) {
    g->rests = g->places[n].gone = true;
    line(g, at, "rest->place = %zu; rest->mp = mp;", n + 1);
    if (to->cell.known) line(g, at, "rest->cell = cell;");
    for (int i = 0; i < to->n; i++) {
        if (!in_c(to->v[i])) continue;
        const Expr var = var_of(to->v[i]);
        line(g, at, "rest->%s = %s;", var.s, var.s);
    }
    const Effect *e = &g->effect[g->block];
    if (e->leaves) line(g, at, "return (%s){0};", returns_as(e).s);
    else line(g, at, "return;");
}
/* and there. */
static void write_backs(Gen *g) {
    if (!g->rests) return;
    fputs("back:;\n    mp = rest.mp;\n    switch (rest.place) {\n", g->out);
    for (size_t n = 0; n < g->nplaces; n++) {
        const Held *to = g->places[n].back;
        if (!g->places[n].gone || !to) continue;
        fprintf(g->out, "    case %zu:", n + 1);
        if (to->cell.known) fputs(" cell = rest.cell;", g->out);
        for (int i = 0; i < to->n; i++)
            if (in_c(to->v[i])) fprintf(g->out, " %s = rest.%s;", var_of(to->v[i]).s, var_of(to->v[i]).s);
        fprintf(g->out, " goto f%zu;\n", n);
    }
    fprintf(g->out, "    default: return%s;\n    }\n", g->effect[g->block].leaves ? " got" : "");
}

static void forget_places(Gen *g, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) {
        free(g->places[i].slow);
        free(g->places[i].back);
        g->places[i] = (Place){0};
    }
}

/* Forgets the versions of the function with operations from..to-1. */
static void forget_exits(Gen *g, uint32_t from, uint32_t to) {
    forget_places(g, (size_t)from * 2, (size_t)to * 2 + 2);
    forget_places(g, (size_t)g->p->nops * 2 + 2, g->nplaces);
    g->nplaces = (size_t)g->p->nops * 2 + 2;
    g->ncopies = 0;
    for (size_t i = 0; i < g->nexits; i++) free(g->exits[i].held);
    g->nexits = 0;
}

/* A C expression that is true if these n values are all small. */
static Expr all_small(const Item *v, int n) {
    Expr e = {"1"};
    size_t len = 0;
    for (int i = 0; i < n; i++)
        if (v[i].kind == IN_VAR && !v[i].bare)
            len += (size_t)snprintf(e.s + len, sizeof e.s - len, "%sv%d", len ? " | " : "val_is_small(", (int)v[i].n);
    if (len) snprintf(e.s + len, sizeof e.s - len, ")");
    return e;
}

/* The values are about to go into variables. The fast version cannot have a
 * literal there that is a number, since those are big. */
static int literal_kind(const Gen *g, Item it); /* in src/emit_text.h */
static bool has_literal(const Gen *g, const Held *h) {
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind == LITERAL && literal_kind(g, h->v[i]) == IN_VAR) return true;
    return false;
}
static void no_literals(Gen *g, const Held *h, uint32_t at, bool after) {
    if (g->fast && has_literal(g, h)) line(g, at, "goto %s;", slow(g, h, at, after).s);
}

/* A place where the slow version goes back to the fast one if it can. */
static void go_back(Gen *g, const Held *h, uint32_t at, bool after) {
    if (!g->out) return;
    size_t n = place_of(g, at, after);
    Place *place = &g->places[n];
    if (g->fast) {
        free(place->back);
        place->back = copy_of(h);
        line(g, at, "f%zu:;", n);
        return;
    }
    const Held *to = place->back;
    if (!to || g->deep) return;
    Expr frame = {""}; /* from a place that is not known the fast version does not get back to it */
    if (g->framed && to->mp.framed)
        snprintf(frame.s, sizeof frame.s, " && f_frame(mp - INT64_C(%lld), FRAME_LOW, FRAME_HIGH, &cell0)", (long long)to->mp.pos);
    Held small = *h; /* those that must be */
    Expr texts = {""};
    size_t len = 0;
    small.n = 0;
    for (int i = 0; i < h->n; i++) {
        int k = i + to->n - h->n;
        if (h->v[i].kind != IN_VAR || k < 0 || (to->v[k].kind != TEXT && to->v[k].kind != WIDE)) small.v[small.n++] = h->v[i];
        else len += (size_t)snprintf(texts.s + len, sizeof texts.s - len, " && %c_fits(v%d)", letter_of(to->v[k].kind), (int)h->v[i].n);
    }
    line(g, at, "if (shallow && (%s)%s && r_top_small(%d)%s%s) {", all_small(small.v, small.n).s, texts.s,
         to->n > h->n ? to->n - h->n : 0, to->cell.known ? " && f_get(mp, &cell)" : "", frame.s);
    g->depth++;
    hold(g, at, h, to);
    if (!g->regs) line(g, at, "L_IN();");
    if (g->split) leave_rest(g, at, n, to);
    else line(g, at, "goto f%zu;", n);
    g->depth--;
    line(g, at, "}");
}

/* ------------------------------------------------------------------ */
/* The cell at MP                                                      */
/* ------------------------------------------------------------------ */

/* Stores the cell at MP if the tape does not have its value yet. */
static void store_cell(Gen *g, Held *h) {
    if (h->cell.dirty && g->fast) write_cell(g, h);
    h->cell.dirty = false;
}
/* The same before MP moves or other code gets to use the tape. */
static void leave_cell(Gen *g, Held *h, uint32_t at) {
    (void)at;
    store_cell(g, h);
    h->cell.known = false;
}

/* Gets the cell in `cell`. */
static void load_cell(Gen *g, Held *h, uint32_t at, bool after) {
    if (!h->cell.known && g->fast) {
        bool near = (!after && sure(g, at, IN_WINDOW)) || in_frame(g, h);
        const Expr room = near || after ? (Expr){""} : room_for(g, at);
        if (room.s[0] && sure(g, at, IS_SMALL)) line(g, at, "cell = a_get(cell0, mp, %s);", room.s);
        else if (room.s[0]) line(g, at, "FAST(cell, a_get_any(cell0, mp, %s, &x_), %s);", room.s, slow(g, h, at, after).s);
        else if (!after && sure(g, at, IS_SMALL)) line(g, at, near ? "cell = u_get(cell0, mp);" : "cell = u_tape_get(mp);");
        else line(g, at, "FAST(cell, %s(%smp, &x_), %s);", near ? "u_get_any" : "f_get", near ? "cell0, " : "", slow(g, h, at, after).s);
    }
    h->cell.known = true;
}

/* The block that is in this cell, as far as the program shows, or 0. */
static uint32_t named(const Gen *g, int64_t cell) {
    for (uint32_t i = 0; i < g->nnames; i++)
        if (g->names[i].cell == cell) return g->names[i].block;
    return 0;
}

/* Operations that can set cells whose number is not known. */
static void forget_facts(Held *h) { memset(h->fact, 0, sizeof h->fact); }
/* The cell at MP gets block n, or something else if n is 0. */
static void note_store(Gen *g, Held *h, uint32_t n) {
    if (!h->mp.known) forget_facts(h);
    if (!h->mp.known || !g->assume) return;
    int at = -1;
    for (int i = 0; i < FACTS; i++) {
        if (h->fact[i].block && h->fact[i].cell == h->mp.pos) h->fact[i].block = 0;
        if (!h->fact[i].block) at = i;
    }
    if (n && at >= 0) h->fact[at].cell = h->mp.pos, h->fact[at].block = n;
}
static uint32_t fact(const Held *h) {
    for (int i = 0; i < FACTS && h->mp.known; i++)
        if (h->fact[i].block && h->fact[i].cell == h->mp.pos) return h->fact[i].block;
    return 0;
}
/* Keeps the facts that hold in both. */
static bool facts_in_both(Held *h, const Held *other) {
    bool changed = false;
    for (int i = 0; i < FACTS; i++) {
        bool there = !h->fact[i].block;
        for (int k = 0; k < FACTS; k++) there |= other->fact[k].block == h->fact[i].block && other->fact[k].cell == h->fact[i].cell;
        if (!there) h->fact[i].block = 0, changed = true;
    }
    return changed;
}

/* The program puts block n in this cell, or something else if n is 0. */
static void add_name(Gen *g, int64_t cell, uint32_t n) {
    uint32_t i = 0;
    while (i < g->nnames && g->names[i].cell != cell) i++;
    if (i < g->nnames) {
        if (g->names[i].block != n) g->names[i].block = 0;
    } else if (i <= g->p->nblocks + 1000) {
        g->names[g->nnames++] = (Name){cell, n, false};
    }
}

/* The cell a block is put in by its name, or -1. */
static int64_t cell_of(const Gen *g, uint32_t n, bool *used) {
    for (uint32_t i = 0; i < g->nnames; i++)
        if (g->names[i].block == n) {
            *used = g->names[i].used;
            return g->names[i].cell;
        }
    return -1;
}

static void use_name(Gen *g, int64_t cell) {
    for (uint32_t i = 0; i < g->nnames; i++)
        if (g->names[i].cell == cell) g->names[i].used = true;
}

/* Reads a cell that holds block n, and starts the program over if it does not.
 * That can happen, since a program may well compute which cell it stores to. */
static void load_named(Gen *g, Held *h, uint32_t at, uint32_t n) {
    const OwnName own = ranges_name(g->ranges, at);
    g->assumed = true;
    if (own_kind_at(g, at) == OWN_WIDE || own_kind_at(g, at) == OWN_WORD) {
        line(g, at, "if (RARELY(%s%s != %u)) ppmp_start_over();", own.s, own_kind_at(g, at) == OWN_WIDE ? "_w" : "", (unsigned)n);
        return;
    }
    if (own.s[0]) {
        line(g, at, "if (RARELY(%s != val_of_small(%u))) ppmp_start_over();", own.s, (unsigned)n);
        return;
    }
    if (g->fast && h->cell.known) line(g, at, "if (RARELY(cell != val_of_small(%u))) ppmp_start_over();", (unsigned)n);
    else line(g, at, "if (RARELY(tape_get(&R.tape, mp) != val_of_small(%u))) ppmp_start_over();", (unsigned)n);
    if (g->fast && !h->cell.dirty) line(g, at, "cell = val_of_small(%u);", (unsigned)n);
    h->cell.known = true;
}

/* True if the operations from..to-1 use the cell at MP and no others, as far
 * as one can tell from looking at them. Then it is worth keeping its value in
 * `cell` throughout. */
static bool stays_on_cell(const Program *p, uint32_t from, uint32_t to, bool *uses) {
    for (uint32_t i = from; i < to; i++)
        switch ((OpKind)p->ops[i].kind) {
        case OP_GET: case OP_SET: case OP_MLOOP: *uses = true; break;
        case OP_PUSH: /* a large one could get on the tape while the cell is in `cell` */
            if (!val_is_small(p->lits[p->ops[i].arg])) return false;
            break;
        case OP_CLEAR: case OP_GOTO: case OP_UP: case OP_DOWN: case OP_MOVE:
        case OP_MOVE_CELL: case OP_CALL: case OP_WRITE: case OP_WRITE_CELL:
        case OP_PRINT: case OP_PRINT_CELL: case OP_FIXED: case OP_LINE:
        case OP_LINE_CELL: case OP_NUMBER: case OP_NUMBER_CELL: case OP_SYSTEM:
        case OP_MAIN_GET: case OP_MAIN_SET: case OP_MAIN_ADD: case OP_THREADS: return false;
        default: break;
        }
    return true;
}

/* ------------------------------------------------------------------ */
/* The held values                                                     */
/* ------------------------------------------------------------------ */

static void stack_out(Gen *g, uint32_t at);
static void stack_in(Gen *g, uint32_t at);

/* Around C code that works on R. */
static void to_r(Gen *g, uint32_t at) {
    stack_out(g, at);
    line(g, at, "R.mp = mp;");
    if (g->inside) line(g, at, "R.depth = depth + %d;", g->inside);
}
static void from_r(Gen *g, uint32_t at) {
    stack_in(g, at);
    line(g, at, "mp = R.mp;");
    if (g->inside) line(g, at, "R.depth = depth;");
    g->moves = g->tape = true;
}

/* A variable that holds none of these values. */
static Item new_var(Gen *g, const Held *h) {
    int k = 0;
    for (int i = 0; i < h->n; i++)
        if (in_c(h->v[i]) && h->v[i].n == k) k++, i = -1;
    if (k >= g->vars) g->vars = k + 1;
    return item(IN_VAR, k, 0, 0);
}

/* The fast version of a function that uses the stack in memory has its height
 * in the variable `sp`, and in R.sp only around calls. See L_IN in regs.h. */
static bool local(const Gen *g) { return g->fast && !g->regs; }
/* May the fast version hold values where the slow one has them on the stack?
 * Not if the slow one then has no place to go on from, see emit_body. */
static bool bold(const Gen *g) { return g->fast && g->assume && g->guessing; }
static void stack_out(Gen *g, uint32_t at) {
    if (local(g)) line(g, at, "L_OUT();");
}
static void stack_in(Gen *g, uint32_t at) {
    if (local(g)) line(g, at, "L_IN();");
}
/* Goes to the slow version unless there are n values on the stack. */
static void check_height(Gen *g, const Held *h, uint32_t at, int n) {
    g->stacked |= local(g);
    line(g, at, local(g) ? "if (RARELY(L_LESS(%d))) goto %s;" : "if (RARELY(R.sp < %d)) goto %s;", n,
         slow(g, h, at, false).s);
}

/* Puts all held values on the stack in memory. */
static void flush(Gen *g, Held *h, uint32_t at) {
    const Item *v = h->v;
    const char *name = local(g) ? "L_PUSH" : "r_push";
    keep_lent(g, at, h);
    for (int i = 0; i < h->n; i++) used_as_val(g, h->v[i]);
    if (h->n) g->stacked |= local(g);
    for (int n; h->n; h->n -= n, v += n) {
        n = h->n > 4 || h->n == 3 ? 3 : h->n == 1 ? 1 : 2;
        if (n == 1) line(g, at, "%s(%u, %s);", name, (unsigned)v[0].at, expr(v[0]).s);
        else if (n == 2)
            line(g, at, "%s2(%u, %s, %u, %s);", name, (unsigned)v[0].at, expr(v[0]).s,
                 (unsigned)v[1].at, expr(v[1]).s);
        else
            line(g, at, "%s3(%u, %s, %u, %s, %u, %s);", name, (unsigned)v[0].at, expr(v[0]).s,
                 (unsigned)v[1].at, expr(v[1]).s, (unsigned)v[2].at, expr(v[2]).s);
    }
}

static Item pop(Held *h) { return h->v[--h->n]; }

static bool push(Gen *g, Held *h, uint32_t at, Item it) {
    if (h->n == MAX_HELD) {
        if (g->sure) return false;
        flush(g, h, at);
    }
    it.at = at;
    h->v[h->n++] = it;
    return true;
}

static void check_taken(Gen *g, Held *h, uint32_t at, int n); /* src/emit_text.h */

/* Puts n values from the stack in memory under the held ones. */
static void take_below(Gen *g, Held *h, uint32_t at, int n) {
    Held was = *h;
    for (int i = 0; i < was.n; i++) h->v[i + n] = was.v[i];
    h->n = was.n + n;
    for (int i = 0; i < n; i++) h->v[i] = item(NUMBER, 0, 0, 0); /* not a variable yet */
    for (int i = n; i-- > 0;) {
        h->v[i] = new_var(g, h);
        h->v[i].at = at;
        line(g, at, local(g) ? "%s = *--sp;" : "%s = r_pop();", expr(h->v[i]).s);
    }
    g->stacked |= local(g);
    check_taken(g, h, at, n);
}

/* Makes sure that at least n values are held. */
static bool want(Gen *g, Held *h, uint32_t at, int n) {
    int more = n - h->n;
    if (more <= 0) return true;
    if (g->sure) g->below += more;
    else if (g->fast) check_height(g, h, at, more);
    else line(g, at, "r_need(%u, %d);", (unsigned)at, more);
    take_below(g, h, at, more);
    return true;
}

#include "emit_text.h"
#include "emit_wide.h"
#include "emit_bare.h"
#include "emit_start.h"

/* Puts numbers and literals in variables too, for where two ways meet. Blocks
 * that are the same on both ways stay as they are, see find_fixed. */
static void all_in_vars(Gen *g, Held *h, uint32_t at) {
    for (int i = 0; i < h->n; i++) {
        if (h->v[i].kind == BLOCK) continue;
        int kind = kind_at(g, h->v[i], at, h->n - 1 - i);
        if (kind != IN_VAR) make_typed(g, h, at, i, kind);
        if (in_c(h->v[i])) continue;
        Item var = new_var(g, h);
        var.at = h->v[i].at;
        if (is_number(h->v[i])) var = with_node(g, var, new_node(g));
        line(g, at, "%s = %s;", var_of(var).s, var.bare ? bare_expr(h->v[i]).s : expr(h->v[i]).s);
        h->v[i] = var;
    }
}

/* Moves the values in `from` to the places in `to`, which has as many. */
static void move_to(Gen *g, uint32_t at, const Held *from, const Held *to) {
    int moves = 0;
    for (int i = 0; i < to->n; i++) {
        if (!same(from->v[i], to->v[i])) moves++;
        used_for(g, from->v[i], to->v[i]);
        if_apart(g, from->v[i], to->v[i], COST_WAIT);
    }
    if (!moves || !g->out) return;
    /* All are read before any is written, since they may trade places. */
    line(g, at, "{");
    g->depth++;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < to->n; i++) {
            if (same(from->v[i], to->v[i])) continue;
            int kind = to->v[i].kind;
            if (pass == 0 && to->v[i].bare) line(g, at, "int64_t m%d = %s;", i, bare_expr(from->v[i]).s);
            else if (pass == 0) line(g, at, "%s m%d = %s;", type_of(kind), i, as_kind(g, from->v[i], kind).s);
            else line(g, at, "%s = m%d;", var_of(to->v[i]).s, i);
        }
    g->depth--;
    line(g, at, "}");
}

/* ------------------------------------------------------------------ */
/* Calls, ifs and loops with a known effect                            */
/* ------------------------------------------------------------------ */

static bool is_block(const Gen *g, Item it) {
    return (it.kind == NUMBER || it.kind == BLOCK) && it.n >= 1 && it.n <= (int64_t)g->p->nblocks;
}

/* One more call inside the function being written. */
static void enter(Gen *g, uint32_t at) {
    if (g->inside >= g->deepest) g->deepest = g->inside + 1;
    if (!g->fast) line(g, at, "r_enter(%u, depth + %d);", (unsigned)at, g->inside);
}

/* Writes the call to a C function like rN, which takes and leaves held values. */
static Way write_call(Gen *g, Held *h, uint32_t at, const char *function, Effect e, Shift s, bool tail, bool last) {
    char args[32 + MAX_TAKES * 50];
    if (e.tape || e.moves || last) leave_cell(g, h, at);
    if (!tail) enter(g, at);
    size_t len = (size_t)snprintf(args, sizeof args, "depth + %d, mp", g->inside + !tail);
    h->n -= e.takes;
    for (int i = 0; i < e.takes; i++) {
        len += (size_t)snprintf(args + len, sizeof args - len, ", %s", expr(h->v[h->n + i]).s);
        used_as_val(g, h->v[h->n + i]);
    }
    if (h->n + e.leaves > MAX_HELD) return LOST;
    for (int i = 0; e.reads && i < h->n; i++) /* they may be in the input buffer */
        if (h->v[i].kind == TEXT) line(g, at, "%s = t_own(%s);", text_expr(h->v[i]).s, text_expr(h->v[i]).s);
    if (last && g->regs && !h->n && g->out) {
        /* What that leaves is what this leaves. */
        if (g->effect[g->block].moves && !e.moves) line(g, at, "R.mp = mp;");
        line(g, at, e.leaves ? "return %s(%s);" : "%s(%s); return;", function, args);
        return ENDS;
    }
    g->moves |= e.moves;
    g->tape |= e.tape;
    if (e.tape) forget_facts(h);
    g->reads |= e.reads;
    int base = h->n;
    for (int i = 0; i < e.leaves; i++) {
        Item var = new_var(g, h);
        var.at = at;
        var.from = mark_of(at, FROM_OP, i);
        h->v[h->n++] = var;
    }
    stack_out(g, at);
    if (e.leaves == 0) line(g, at, "%s(%s);", function, args);
    if (e.leaves == 1) line(g, at, "%s = %s(%s);", expr(h->v[base]).s, function, args);
    if (e.leaves > 1) {
        line(g, at, "{ Val%d got = %s(%s);", e.leaves, function, args);
        for (int i = 0; i < e.leaves; i++) line(g, at, "%s = got.v[%d];", expr(h->v[base + i]).s, i);
        line(g, at, "}");
    }
    stack_in(g, at);
    if (e.moves) mp_after(g, h, at, s);
    if (g->fast) take_kinds(g, h, at, true, base, e.leaves, sure(g, at, ALL_SMALL));
    return GOES_ON;
}

/* The function being written ends in a call to block n. */
static void add_tail(Gen *g, uint32_t n) {
    if (!g->tails) return;
    if (g->ntails == g->tails_cap) {
        g->tails_cap = g->tails_cap ? g->tails_cap * 2 : 64;
        g->tails = realloc(g->tails, g->tails_cap * sizeof *g->tails);
        if (!g->tails) ppmp_fatal("out of memory");
    }
    g->tails[g->ntails][0] = g->block;
    g->tails[g->ntails++][1] = n;
}

static bool can_copy(const Gen *g, const Held *h, uint32_t n, bool last);
static Way walk_copy(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last);

/* Calls rN. `tail` says that it is the last operation of its block, and `last`
 * that it is also the last one of the function being written. */
static Way call_known(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last) {
    Effect e = g->effect[n];
    if (e.kind == NEVER) return ENDS;
    if (can_copy(g, h, n, last)) return walk_copy(g, h, at, n, tail, last);
    if (e.kind == UNKNOWN) return LOST;
    if (!want(g, h, at, e.takes)) return LOST;

    if (last && g->regs && n == g->block && g->out) {
        /* A block that ends by calling itself is a loop. */
        Held params = {.n = e.takes};
        for (int i = 0; i < e.takes; i++) params.v[i] = item(IN_VAR, i, at, 0);
        for (int i = 0; g->fast && i < e.takes; i++)
            if (g->params[i].kind == IN_VAR) params.v[i] = g->params[i];
        leave_cell(g, h, at);
        bool fits = g->fast;
        for (int i = 0; fits && i < e.takes; i++) {
            uint32_t open = g->p->blocks[n - 1].open;
            const Item *it = &h->v[h->n - e.takes + i];
            U128 wide;
            bool is_wide = it->kind == WIDE || wide_literal(g, *it, &wide), is_text = it->kind == TEXT || is_quote(g, *it);
            if (is_text || is_wide) mark(g, mark_of(open, AT_START, i), is_text ? TEXT : WIDE);
            int kind = marked(g, open, AT_START, i);
            if (kind != IN_VAR) mark(g, it->from, kind);
            if (kind != IN_VAR) params.v[i] = typed_var(g, params.v[i], kind);
            if (kind == TEXT) fits = it->kind != WIDE;
            else fits = kind == WIDE ? it->kind != TEXT && (it->kind != LITERAL || is_wide) : !is_typed(*it) && it->kind != LITERAL;
        }
        for (int i = 0; !fits && i < e.takes; i++) params.v[i] = item(IN_VAR, i, at, 0);
        move_to(g, at, h, &params);
        line(g, at, fits ? "goto fast;" : "goto top;");
        g->again = true;
        return ENDS;
    }
    if (last && g->regs && n != g->block) add_tail(g, n);
    char function[16];
    snprintf(function, sizeof function, "r%u", (unsigned)n);
    return write_call(g, h, at, function, e, g->shift[n], tail, last);
}

/* Calls the block in variable `block`, which is most likely block n. */
static Way call_likely(Gen *g, Held *h, uint32_t at, Item block, uint32_t n, const Held *was, bool tail, bool last) {
    if (g->effect[n].kind != KNOWN || !want(g, h, at, g->effect[n].takes)) return LOST;
    line(g, at, "if (RARELY(%s != val_of_small(%u))) goto %s;", expr(block).s, (unsigned)n, slow(g, was, at, false).s);
    return call_known(g, h, at, n, tail, last);
}

/* Calls the block in variable `block`, guessing what it does. */
static Way call_guessed(Gen *g, Held *h, uint32_t at, Item block, const Held *was, bool tail) {
    if (!want(g, h, at, g->guess.takes)) return LOST;
    char function[48];
    snprintf(function, sizeof function, "guesses[val_small(%s)]", expr(block).s);
    line(g, at, "if (RARELY((uint64_t)val_small(%s) > NBLOCKS || !%s)) goto %s;", expr(block).s,
         function, slow(g, was, at, false).s);
    if (g->guess.moves) line(g, at, "R.mp = mp;"); /* for one that does not */
    return write_call(g, h, at, function, g->guess, (Shift){GOES_ANYWHERE, 0}, tail, false);
}

/* A block can be written right where it is called if it stands there. */
static bool stands_here(const Gen *g, uint32_t n) {
    const Block *b = &g->p->blocks[n - 1];
    return g->nest < MAX_NEST && !g->written[n] && b->open >= g->from && b->open < g->to;
}

static Way walk_block(Gen *g, Held *h, uint32_t n, bool last) {
    const Block *b = &g->p->blocks[n - 1];
    uint32_t from = g->from, to = g->to, pos = g->pos;
    const Rest rest = {pos + 1, g->until, g->rest};
    g->written[n] = true;
    g->log[g->nlog++] = n;
    g->from = b->open + 1;
    g->to = b->close;
    g->rest = &rest;
    g->nest++;
    Way way = walk(g, h, g->from, g->to, last);
    g->nest--;
    g->rest = rest.up;
    g->from = from;
    g->to = to;
    g->pos = pos;
    return way;
}

/* Makes the blocks that were written since the log had n entries new again. */
static void unwrite(Gen *g, uint32_t n) {
    while (g->nlog > n) g->written[g->log[--g->nlog]] = false;
}

/* Should block n be written right where it is called? Small ones are, and those
 * that call a block they are given, which is then known. One that calls itself
 * gets copies in its own function too, SELF_COPIES inside one another. */
static bool can_copy(const Gen *g, const Held *h, uint32_t n, bool last) {
    const Block *b = &g->p->blocks[n - 1];
    uint32_t size = b->close - b->open;
    if (!g->assume || g->npath == COPY_NEST || h->n > MAX_HELD / 2 || g->copied + size > COPY_ALL) return false;
    int selves = n == g->block;
    for (int i = 0; i < g->npath; i++) selves += g->path[i] == n;
    if (selves > SELF_COPIES || (selves && last)) return false;
    bool given = false;
    for (int i = 0; i < h->n && i < 4; i++) given |= h->v[h->n - 1 - i].kind == BLOCK;
    if (given && g->computes[n]) return size <= COPY_LARGE;
    for (uint32_t i = b->open; i < b->close; i++)
        if (g->p->ops[i].kind == OP_LOOP || g->p->ops[i].kind == OP_MLOOP) return false;
    return size <= (selves ? COPY_SELF : COPY_OPS);
}

/* The copy for a call. Both versions use the same one. */
static uint32_t copy_for(Gen *g, uint32_t at, uint32_t n) {
    for (uint32_t i = 0; i < g->ncopies; i++) {
        const Copy *c = &g->copies[i];
        if (c->parent == g->copy && c->at == at && c->block == n && c->other == g->other) return i + 1;
    }
    if (g->ncopies == g->copies_cap) {
        g->copies_cap = g->copies_cap ? g->copies_cap * 2 : 64;
        g->copies = realloc(g->copies, g->copies_cap * sizeof *g->copies);
        if (!g->copies) ppmp_fatal("out of memory");
    }
    const Block *b = &g->p->blocks[n - 1];
    size_t more = (size_t)(b->close - b->open + 1) * 2;
    if (g->nplaces + more > g->places_cap) {
        size_t cap = (g->nplaces + more) * 2;
        g->places = realloc(g->places, cap * sizeof *g->places);
        if (!g->places) ppmp_fatal("out of memory");
        memset(g->places + g->places_cap, 0, (cap - g->places_cap) * sizeof *g->places);
        g->places_cap = cap;
    }
    g->copies[g->ncopies++] = (Copy){g->copy, at, n, g->other, g->nplaces};
    g->nplaces += more;
    return g->ncopies;
}

static Way walk_copy(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last) {
    const Block *b = &g->p->blocks[n - 1];
    uint32_t copy = g->copy, nlog = g->nlog, inner = n;
    if (!tail) enter(g, at);
    /* The blocks inside it can be written once more. */
    while (inner < g->p->nblocks && g->p->blocks[inner].open < b->close) inner++;
    bool *was = malloc((size_t)(inner - n) + 1);
    if (!was) ppmp_fatal("out of memory");
    memcpy(was, g->written + n + 1, inner - n);
    memset(g->written + n + 1, 0, inner - n);
    bool self = g->written[n];
    if (g->out) g->copy = copy_for(g, at, n);
    bool other = g->other;
    g->other = false;
    g->path[g->npath++] = n;
    g->copied += b->close - b->open;
    g->inside += !tail;
    Way way = walk_block(g, h, n, last);
    g->inside -= !tail;
    g->npath--;
    g->other = other;
    g->copy = copy;
    unwrite(g, nlog);
    memcpy(g->written + n + 1, was, inner - n);
    g->written[n] = self;
    free(was);
    return way;
}

/* One of the blocks of an if. */
static Way branch(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last) {
    if (!stands_here(g, n)) return call_known(g, h, at, n, tail, last);
    if (!tail) enter(g, at);
    g->inside += !tail;
    Way way = walk_block(g, h, n, last);
    g->inside -= !tail;
    return way;
}

static void meet_at(Gen *g, Held *h, uint32_t at, const Held *meet, bool cell);
static bool likely_at(const Gen *g, uint32_t at, uint32_t n);

/* Does block n do what the guess says? One that takes fewer values can. */
static bool fits(const Gen *g, Effect guess, uint32_t n) {
    Effect e = g->effect[n];
    int rest = guess.takes - e.takes;
    return e.kind == KNOWN && rest >= 0 && e.leaves + rest == guess.leaves && e.moves <= guess.moves &&
           e.tape <= guess.tape && e.reads <= guess.reads;
}

/* Calls the block in variable `block`, which the program counts on to do what
 * the guess says. The small ones among the likely blocks are written here. */
static Way call_any(Gen *g, Held *h, uint32_t at, Item block, bool tail, bool last) {
    int class = g->sites[at].class;
    if (class < 0) return LOST;
    Effect e = g->classes[class];
    if (e.kind != KNOWN || block.kind != IN_VAR || !want(g, h, at, e.takes)) return LOST;
    if (h->n - e.takes + e.leaves > MAX_HELD) return LOST;
    g->assumed = true;
    g->moves |= e.moves;
    g->tape |= e.tape;
    g->reads |= e.reads;
    if (last && g->regs)
        for (uint32_t i = 0; i < g->ncands; i++)
            if (fits(g, e, g->cands[i])) add_tail(g, g->cands[i]);
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind == BLOCK) h->v[i].kind = NUMBER;
    Expr which = expr(block);
    line(g, at, "switch (%s) {", which.s);
    if (e.tape || e.moves) leave_cell(g, h, at);
    else store_cell(g, h);
    Held meet = *h;
    meet.n -= e.takes;
    /* The values that were there before are in variables or are numbers that
     * no block changes, since it cannot get at them. */
    for (int i = 0; i < e.leaves; i++) {
        Item var = new_var(g, &meet);
        var.at = at;
        var.from = mark_of(at, FROM_OP, i);
        meet.v[meet.n++] = typed_var(g, var, marked(g, at, FROM_OP, i));
    }
    if (e.moves) mp_lost(&meet);
    if (e.tape) forget_facts(&meet);
    bool all = true;
    for (uint32_t i = 0; i < g->ncands; i++) {
        uint32_t n = g->cands[i];
        if (!fits(g, e, n)) continue;
        if (!likely_at(g, at, n) || !can_copy(g, h, n, last)) {
            all = false;
            continue;
        }
        line(g, at, "case %u: {", (unsigned)n * 2);
        g->depth++;
        Held a = *h;
        Way way = walk_copy(g, &a, at, n, tail, false);
        if (way == LOST || (way == GOES_ON && a.n != meet.n)) return LOST;
        /* An if in the block may have put one of these numbers in a variable. */
        for (int k = 0; k < h->n - e.takes; k++)
            if (h->v[k].kind == NUMBER) a.v[k] = h->v[k];
        if (way == GOES_ON) meet_at(g, &a, at, &meet, false);
        line(g, at, "break; }");
        g->depth--;
    }
    line(g, at, "default: {");
    g->depth++;
    if (all) {
        line(g, at, "ppmp_start_over();");
    } else {
        Held a = *h;
        char function[48];
        snprintf(function, sizeof function, "class%d[val_small(%s)]", class, which.s);
        line(g, at, "if (RARELY((uint64_t)val_small(%s) > NBLOCKS || !%s)) ppmp_start_over();", which.s, function);
        if (e.moves) line(g, at, "R.mp = mp;"); /* for one that does not */
        if (write_call(g, &a, at, function, e, (Shift){GOES_ANYWHERE, 0}, tail, false) != GOES_ON) return LOST;
        meet_at(g, &a, at, &meet, false);
    }
    g->depth--;
    line(g, at, "} }");
    *h = meet;
    return GOES_ON;
}

/* The values that `h` gained below while probing are there on the other ways
 * through the program too. */
static void also_below(Held *h, int n) {
    for (int i = h->n; i-- > 0;) h->v[i + n] = h->v[i];
    for (int i = 0; i < n; i++) h->v[i] = item(IN_VAR, MAX_VARS, 0, 0);
    h->n += n;
}

/* All that the code from operation `at` on does with what is on top is to see if it is 0. */
static bool is_flag(const Program *p, uint32_t at) {
    int blocks = 0;
    for (; at < p->nops && p->ops[at].kind == OP_BLOCK; at = p->blocks[p->ops[at].arg - 1].close + 1) blocks++;
    if (at >= p->nops) return false;
    const uint8_t kind = p->ops[at].kind;
    return blocks == 0 ? kind == OP_LOOP_END || kind == OP_NOT : blocks == 1 ? kind == OP_IF : blocks == 2 && kind == OP_IF_ELSE;
}

/* A copy of a text, made by the operation at `at` with n values held, has to be counted. But
 * often it is gone soon, as in `: 3h $ "the" =`, while the first one stays where it is and
 * keeps the bytes. Then this says that the copy, and what it is cut into, can do without. */
static bool is_lent(const Program *p, uint32_t at, int n) {
    enum { OTHER, OWNER, LENT } s[MAX_HELD + 4], is;
    const bool over = p->ops[at].kind == OP_OVER;
    int have = 0, left = 1;
    const int below = n - (over ? 2 : 1);
    s[have++] = OWNER;
    if (over) s[have++] = OTHER;
    s[have++] = LENT;
    if (below + have > MAX_HELD) return false;
    for (uint32_t i = at + 1; left; i++) {
        if (i >= p->nops || i > at + 30) return false;
        const uint8_t kind = p->ops[i].kind;
        const int pops = (int)op_pops(&p->ops[i]), pushes = op_info[kind].pushes;
        if (pops > have || below + have - pops + pushes > MAX_HELD) return false;
        switch ((OpKind)kind) {
        case OP_DUP: case OP_OVER: /* another copy of the first one counts as a lent one here */
            if (have < 2) return false;
            is = s[have - (kind == OP_DUP ? 1 : 2)] == OTHER ? OTHER : LENT;
            s[have++] = is;
            left += is == LENT;
            continue;
        case OP_SWAP:
            is = s[have - 2], s[have - 2] = s[have - 1], s[have - 1] = is;
            continue;
        case OP_ROT:
            is = s[have - 3], s[have - 3] = s[have - 2], s[have - 2] = s[have - 1], s[have - 1] = is;
            continue;
        case OP_PUSH: case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        case OP_NEG: case OP_AND: case OP_OR: case OP_XOR: case OP_EQ: case OP_LT: case OP_GT: case OP_NOT:
        case OP_DROP: case OP_GOTO: case OP_GET:
        case OP_LENGTH: case OP_TO_INT: case OP_SPLIT: case OP_CUT: case OP_FIRST: case OP_WRITE:
            break;
        default: return false;
        }
        is = pops ? s[have - pops] : OTHER;
        for (int k = 0; k < pops; k++) {
            have--;
            if (s[have] == OWNER) return false;
            left -= s[have] == LENT;
        }
        const bool cuts = kind == OP_SPLIT || kind == OP_CUT || kind == OP_FIRST || kind == OP_DIV;
        for (int k = 0; k < pushes; k++) {
            s[have] = cuts && !(kind == OP_FIRST && k) ? is : OTHER;
            left += s[have++] == LENT;
        }
    }
    return true;
}

/* Turns the value of a flag into a C condition and drops it. */
static Expr take(const Gen *g, Item flag) {
    Expr e;
    if (is_typed(flag)) snprintf(e.s, sizeof e.s, flag.kind == TEXT ? "t_take(t%d)" : "n%d != 0", (int)flag.n);
    else snprintf(e.s, sizeof e.s, "%s(%s)", g->fast ? "!val_is_zero" : "r_take", expr(flag).s);
    return e;
}

/* stays_on_cell for a block. */
static bool block_stays(const Gen *g, Item it, bool *uses) {
    const Block *b = &g->p->blocks[it.n - 1];
    return stands_here(g, (uint32_t)it.n) && stays_on_cell(g->p, b->open, b->close, uses);
}

/* The same for one that may be computed. */
static Way branch_to(Gen *g, Held *h, uint32_t at, Item to, bool tail, bool last) {
    if (is_block(g, to)) return branch(g, h, at, (uint32_t)to.n, tail, last);
    return call_any(g, h, at, to, tail, last);
}

/* Finds out which of the held blocks are still where they are after a pass of
 * the loop at `at`, or after the block n of an if. The others are values like
 * any other from here on, since two ways meet. */
static bool find_fixed(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last) {
    bool changed = false;
    for (bool any = true; any;) {
        any = false;
        for (int i = 0; i < h->n; i++) any |= h->v[i].kind == BLOCK;
        for (int i = 0; i < FACTS && !n; i++) any |= h->fact[i].block != 0;
        if (!any) break;
        any = false;
        Gen dry = *g;
        dry.out = NULL;
        dry.tails = NULL;
        dry.below = 0;
        Held b = *h;
        Way way = LOST;
        if (dry.trying++ < 5) {
            all_in_vars(&dry, &b, at);
            const Op *op = &g->p->ops[at];
            if (n) way = branch(&dry, &b, at, n, tail, last);
            else way = walk(&dry, &b, at + 1, op->arg, false);
            if (op->kind == OP_LOOP && way == GOES_ON && want(&dry, &b, op->arg, 1)) b.n--;
            unwrite(&dry, g->nlog);
            g->learned |= dry.learned;
        }
        if (way == ENDS) break;
        if (way != GOES_ON) forget_facts(&b);
        if (!n && facts_in_both(h, &b)) any = changed = true;
        for (int i = 0; i < h->n; i++) {
            int k = i + dry.below;
            if (h->v[i].kind != BLOCK || (way == GOES_ON && k < b.n && same(b.v[k], h->v[i]))) continue;
            h->v[i].kind = NUMBER;
            any = changed = true;
        }
    }
    return changed;
}

/* May the operations from..to-1 move MP? */
static bool may_move(const Program *p, uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to; i++)
        switch ((OpKind)p->ops[i].kind) {
        case OP_GOTO: case OP_UP: case OP_DOWN: case OP_MOVE: case OP_MOVE_CELL: case OP_CALL: return true;
        case OP_IF: case OP_IF_ELSE:
            /* A block that stands there is looked at as well. */
            if (p->ops[i - 1].kind != OP_RETURN) return true;
            if (p->ops[i].kind == OP_IF_ELSE && p->ops[p->blocks[p->ops[i - 1].arg - 1].open - 1].kind != OP_RETURN)
                return true;
            break;
        default: break;
        }
    return false;
}

/* One way through an if ends, and all is made as `meet` has it. */
static void meet_at(Gen *g, Held *h, uint32_t at, const Held *meet, bool cell) {
    if (cell) load_cell(g, h, at, true);
    else leave_cell(g, h, at);
    no_literals(g, h, at, true);
    make_fit(g, h, at, true, meet);
    move_to(g, at, h, meet);
}

/* Is block n only there for an if around another one, as in f { : 5 < { ... } ? } ?
 * Then this returns the inner block, and *test is what its if asks. Where the
 * processor often guesses the first test wrong, but not the two together, one
 * jump for both is much faster. The second is worked out even if the first says
 * no, so it only has comparisons of numbers that are in variables. */
static uint32_t one_inside(const Gen *g, const Held *h, uint32_t n, Expr *test) {
    const Program *p = g->p;
    const Block *b = &p->blocks[n - 1];
    struct { bool flag; char s[40]; } v[4];
    int nv = 0;
    if (!g->fast || !stands_here(g, n) || b->close < b->open + 4 || p->ops[b->close - 1].kind != OP_IF) return 0;
    for (uint32_t i = b->open + 1; i < b->close; i++) {
        const Op *op = &p->ops[i];
        if (op->kind == OP_BLOCK) {
            if (nv != 1 || !v[0].flag || p->blocks[op->arg - 1].close + 2 != b->close) return 0;
            snprintf(test->s, sizeof test->s, "%s", v[0].s);
            return op->arg;
        }
        const int takes = op->kind == OP_LT || op->kind == OP_GT || op->kind == OP_EQ ? 2 : op->kind == OP_NOT;
        if (takes) {
            if (nv < takes) return 0;
            char s[128];
            const char *x = v[nv - takes].s, *y = v[nv - 1].s;
            if (takes == 1) snprintf(s, sizeof s, v[nv - 1].flag ? "!%s" : "(%s == 0)", x);
            else snprintf(s, sizeof s, "(%s %s %s)", x, op->kind == OP_LT ? "<" : op->kind == OP_GT ? ">" : "==", y);
            if ((takes == 2 && (v[nv - 1].flag || v[nv - 2].flag)) || strlen(s) >= sizeof v[0].s) return 0;
            nv -= takes - 1;
            v[nv - 1].flag = true;
            memcpy(v[nv - 1].s, s, strlen(s) + 1);
            continue;
        }
        /* The others put a number on top. */
        if (nv == 4) return 0;
        Item it = item(NUMBER, 0, i, 0);
        if (op->kind == OP_PUSH && val_is_small(p->lits[op->arg])) {
            it.n = val_small(p->lits[op->arg]);
        } else if ((op->kind == OP_DUP || op->kind == OP_OVER) && nv == 0 && h->n > (op->kind == OP_OVER)) {
            it = h->v[h->n - 1 - (op->kind == OP_OVER)];
        } else {
            return 0;
        }
        if (it.kind == IN_VAR) snprintf(v[nv].s, sizeof v[nv].s, it.bare ? "i%d * 2" : "(int64_t)v%d", (int)it.n);
        else if (it.kind == NUMBER && it.n > -(INT64_C(1) << 40) && it.n < INT64_C(1) << 40) snprintf(v[nv].s, sizeof v[nv].s, "%lld", (long long)it.n * 2);
        else return 0;
        v[nv++].flag = false;
    }
    return 0;
}

static const Block *block_of(const Gen *g, uint32_t n) { return &g->p->blocks[n - 1]; }

/* Do the operations from..to-1 only work with a few small numbers on the stack, so that
 * nothing can go wrong and nobody can tell if they were done in vain? They begin with n values
 * above some that were there, of which they get to at most *takes, and leave *n. */
typedef struct {
    int n, takes, cost, ifs, nest;
} Work;
#define COST_CHOICE 8
static bool is_simple(Gen *g, uint32_t from, uint32_t to, Work *w) {
    const Program *p = g->p;
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
        /* Those of : and o say nothing about what they copy. */
        const int copies = op->kind == OP_DUP ? 1 : op->kind == OP_OVER ? 2 : 0;
        int pops = op_info[op->kind].pops + copies, pushes = op_info[op->kind].pushes + copies;
        uint32_t block[2] = {0, 0};
        switch ((OpKind)op->kind) {
        case OP_PUSH:
            if (!val_is_small(p->lits[op->arg])) return false;
            break;
        case OP_DUP: case OP_DROP: case OP_SWAP: case OP_OVER: case OP_ROT: break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_NEG:
            if (!sure(g, i, NO_OVERFLOW)) return false;
            w->cost += op->kind == OP_MUL ? 2 : 1;
            break;
        case OP_EQ: case OP_LT: case OP_GT: case OP_NOT: w->cost++; break;
        case OP_BLOCK:
            block[0] = op->arg;
            i = p->blocks[op->arg - 1].close + 1;
            if (p->ops[i].kind == OP_BLOCK) {
                block[1] = p->ops[i].arg;
                i = p->blocks[block[1] - 1].close + 1;
            }
            if (i >= to || p->ops[i].kind != (block[1] ? OP_IF_ELSE : OP_IF)) return false;
            pops = 1, pushes = 0;
            w->ifs++;
            break;
        default: return false;
        }
        if (pops - w->n > w->takes) w->takes = pops - w->n;
        w->n += pushes - pops;
        if (w->cost > COST_CHOICE) return false;
        if (!block[0]) continue;
        if (g->nest + ++w->nest >= MAX_NEST) return false;
        const int before = w->n;
        for (int k = 0; k < 2 && block[k]; k++) {
            const int after = w->n;
            const Block *b = &p->blocks[block[k] - 1];
            w->n = before;
            if (g->written[block[k]] || !is_simple(g, b->open + 1, b->close, w) || w->n != (k ? after : block[1] ? w->n : before)) return false;
        }
        w->nest--;
    }
    return true;
}

/* An if-else with others inside, as in :"-"={$1_}{ :"="={$2_}{48-}; }; is best worked out for
 * all cases at once, to select one at the end: the C compiler makes a jump for each case of
 * it, and the processor often guesses those wrong. It makes a selection of a single one
 * outside of these itself. For an if without else `no` is no block. Returns how many of the
 * held values may change, or -1. */
static int as_choice(Gen *g, const Held *h, Item yes, Item no) {
    const Item ways[2] = {yes, no};
    Work w = {.nest = 1};
    int leaves = 0;
    if (!g->fast) return -1;
    for (int k = 0; k < 2; k++) {
        const Block *b = ways[k].kind == BLOCK ? block_of(g, (uint32_t)ways[k].n) : NULL;
        w.n = 0;
        if (b && (!stands_here(g, (uint32_t)ways[k].n) || !is_simple(g, b->open + 1, b->close, &w))) return -1;
        if (k && w.n != leaves) return -1;
        leaves = w.n;
    }
    if ((!w.ifs && !g->choosing) || w.takes > h->n) return -1;
    for (int i = h->n - w.takes; i < h->n; i++)
        if (h->v[i].kind != IN_VAR) return -1;
    return w.takes;
}
/* Keeps the variables of the items from..n-1 under other names. */
static void keep_vars(Gen *g, uint32_t at, const Held *h, int from, const char *as) {
    for (int i = from; i < h->n; i++) {
        const Item it = h->v[i];
        const Expr var = var_of(it);
        line(g, at, "const %s %s_%s = %s;", it.bare ? "int64_t" : type_of(it.kind), as, var.s, var.s);
    }
}
/* Gives them what they were, or what they are on the way through the if. */
static void set_vars(Gen *g, uint32_t at, const Held *h, int from, const char *to) {
    for (int i = from; i < h->n; i++) {
        const Expr var = var_of(h->v[i]);
        if (to[0] == 'w') line(g, at, "%s = was_%s;", var.s, var.s);
        else line(g, at, to[0] == 'y' ? "%s = way ? yes_%s : %s;" : "%s = way ? %s : was_%s;", var.s, var.s, var.s);
    }
}

/* After the ways of a choice, which had to come to its end. */
static void check_choice(const Gen *g, size_t exits, Way a, Way b) {
    if (a != GOES_ON || b != GOES_ON || g->nexits != exits) ppmp_fatal("a choice between numbers goes elsewhere");
}

static Way known_if(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    bool two = g->p->ops[at].kind == OP_IF_ELSE;
    if (!want(g, h, at, two ? 3 : 2)) return LOST;
    no_literals(g, h, at, false);
    bool known = is_block(g, h->v[h->n - 1]) && (!two || is_block(g, h->v[h->n - 2]));
    if (!known && !g->assume) return LOST;
    if (!known) { /* all at once, since the blocks' variables are in use too */
        for (int i = 0; i < h->n - (two ? 2 : 1); i++)
            if (h->v[i].kind == BLOCK) h->v[i].kind = NUMBER;
        all_in_vars(g, h, at);
    }
    Item no = two ? pop(h) : item(NUMBER, 0, 0, 0), yes = pop(h);
    Held rest = *h;
    rest.n--;
    if (known) {
        find_fixed(g, &rest, at, (uint32_t)yes.n, tail, last);
        while (two && find_fixed(g, &rest, at, (uint32_t)no.n, tail, last) &&
               find_fixed(g, &rest, at, (uint32_t)yes.n, tail, last)) {}
    }
    memcpy(h->v, rest.v, (size_t)rest.n * sizeof rest.v[0]);
    if (h->v[rest.n].kind == BLOCK) h->v[rest.n].kind = NUMBER;
    all_in_vars(g, h, at); /* while it knows that the flag's variable is in use */
    Item flag = pop(h);

    /* Afterwards the cell is known if it was before and nothing in between
     * looks like it changes that. */
    bool uses = false;
    bool stays = known && h->cell.known && block_stays(g, yes, &uses) && (!two || block_stays(g, no, &uses));
    if (!two && !stays) store_cell(g, h);
    uint32_t first = h->cell.dirty ? h->cell.first : at;

    Held a = *h, b = *h;
    int below = g->below;
    Expr also;
    const uint32_t inner = two || !known || is_typed(flag) ? 0 : one_inside(g, h, (uint32_t)yes.n, &also);
    const uint32_t outer = (uint32_t)yes.n, from = g->from, to = g->to;
    if (inner) {
        /* As walk_block does it: the slow version writes this block, and both have
         * to come to the same decisions about what is inside. */
        g->written[outer] = true;
        g->log[g->nlog++] = outer;
        g->from = block_of(g, outer)->open + 1;
        g->to = block_of(g, outer)->close;
        g->nest++;
        yes.n = inner;
    }
    const int choice = known && !inner ? as_choice(g, h, yes, no) : -1;
    const size_t exits = g->nexits;
    if (choice >= 0) line(g, at, "{");
    else line(g, at, inner ? "if (%s & %s) {" : "if (%s) {", take(g, flag).s, also.s);
    g->depth++;
    if (choice >= 0) {
        line(g, at, "const bool way = %s;", take(g, flag).s);
        keep_vars(g, at, h, h->n - choice, "was");
        line(g, at, "IN_VAIN(!way);");
        g->choosing++;
    }
    if (!g->fast && two && no.kind == IN_VAR) line(g, at, "val_drop(%s);", expr(no).s);
    Way way_a;
    if (inner) {
        /* The if inside is the last operation there, so only the outer block counts. */
        if (!tail) enter(g, at);
        g->inside += !tail;
        way_a = branch(g, &a, block_of(g, outer)->close - 1, inner, true, last);
        g->inside -= !tail;
        g->from = from;
        g->to = to;
        g->nest--;
    } else {
        way_a = branch_to(g, &a, at, yes, tail, last);
    }
    if (way_a == LOST) return LOST;
    if (g->below > below) {
        if (b.n + g->below - below > MAX_HELD) return LOST;
        also_below(h, g->below - below);
        also_below(&b, g->below - below);
        below = g->below;
    }

    /* Both ways end with the values in the same variables: those that were
     * there before stay where they were. */
    Held meet = *h;
    for (int i = 0; i < meet.n; i++) /* a text from here on if one way changes it to one */
        if (way_a == GOES_ON && meet.v[i].kind == IN_VAR && g->fast) meet.v[i].from = mark_of(at, AT_START, h->n - i);
    if (two && way_a == GOES_ON) {
        while (meet.n > a.n) meet.n--;
        for (int i = 0; i < meet.n; i++) /* is it still what it was? */
            if (is_typed(meet.v[i]) && (a.v[i].kind != meet.v[i].kind || a.v[i].n != meet.v[i].n)) {
                meet.v[i] = typed_var(g, meet.v[i], marked(g, at, AT_START, h->n - i));
                meet.v[i].from = mark_of(at, AT_START, h->n - i);
            }
        while (meet.n < a.n) {
            Item var = new_var(g, &meet);
            int which = meet.n - h->n;
            var.at = at;
            var.from = mark_of(at, FROM_IF, which);
            var = typed_var(g, var, marked(g, at, FROM_IF, which));
            meet.v[meet.n++] = var.kind == IN_VAR ? with_node(g, var, new_node(g)) : var;
        }
    }
    if (!two && way_a == GOES_ON && a.n != h->n) return LOST;
    if (way_a == GOES_ON) meet_at(g, &a, at, &meet, stays);
    if (choice >= 0) line(g, at, "NOT_IN_VAIN(!way);");
    if (choice >= 0 && !two) set_vars(g, at, &meet, h->n - choice, "or was");
    g->depth--;
    if (choice >= 0 && !two) check_choice(g, exits, way_a, way_a);
    if (!two) {
        if (g->fast || yes.kind != IN_VAR) line(g, at, "}");
        else line(g, at, "} else { val_drop(%s); }", expr(yes).s);
        if (way_a == GOES_ON) {
            meet.cell.known = stays;
            if (a.cell.dirty) meet.cell = a.cell;
            meet.cell.first = first;
            if (!same_mp(&a, h)) mp_lost(&meet);
            facts_in_both(&meet, &a);
        }
        *h = meet;
        return GOES_ON;
    }

    if (choice >= 0) {
        g->depth++;
        keep_vars(g, at, &meet, h->n - choice, "yes");
        set_vars(g, at, h, h->n - choice, "was");
        line(g, at, "IN_VAIN(way);");
    } else {
        line(g, at, "} else {");
        g->depth++;
    }
    if (!g->fast && yes.kind == IN_VAR) line(g, at, "val_drop(%s);", expr(yes).s);
    g->other = true;
    Way way_b = branch_to(g, &b, at, no, tail, last);
    g->other = false;
    if (way_b == LOST) return LOST;
    if (g->below > below) {
        if (meet.n + g->below - below > MAX_HELD) return LOST;
        also_below(&meet, g->below - below);
    }
    meet.cell = a.cell;
    meet.mp = a.mp;
    memcpy(meet.fact, a.fact, sizeof meet.fact);
    if (way_b == GOES_ON) {
        if (way_a == GOES_ON) {
            if (b.n != meet.n) return LOST;
            meet_at(g, &b, at, &meet, stays);
            if (choice >= 0) line(g, at, "NOT_IN_VAIN(way);");
            if (choice >= 0) set_vars(g, at, &meet, h->n - choice, "yes");
            if (b.cell.dirty) meet.cell = b.cell;
            meet.cell.first = first;
            if (!same_mp(&b, &a)) mp_lost(&meet);
            facts_in_both(&meet, &b);
        } else {
            meet = b;
        }
    }
    g->depth--;
    line(g, at, "}");
    if (choice >= 0) check_choice(g, exits, way_a, way_b);
    *h = meet;
    return way_a == ENDS && way_b == ENDS ? ENDS : GOES_ON;
}

/* The end of a memory loop. */
static void cell_test(Gen *g, const Held *h, uint32_t at) {
    look_apart(g, at);
    const OwnName own = ranges_name(g->ranges, at);
    if (own.s[0]) line(g, at, "} while (%s);", own_test(own, own_kind_at(g, at)).s);
    else if (g->fast && h->cell.known) line(g, at, "} while (!val_is_zero(cell));");
    else line(g, at, "} while (!val_is_zero(tape_get(&R.tape, mp)));");
}

/* Does many passes of the loop at once, if src/sweep.c can write that. This goes
 * at the start of a pass, and `left` counts the passes until the next try. */
static void sweep(Gen *g, const Held *h, uint32_t at) {
    char name[48];
    unsigned id = (unsigned)at;
    if (g->weighing) return;
    for (uint32_t i = at; i <= g->p->ops[at].arg; i++)
        if (own_kind_at(g, i) == OWN_WIDE || own_kind_at(g, i) == OWN_WORD ||
            (ranges_words(g->ranges) && own_kind_at(g, i) == NOT_OWN && uses_tape(g->p->ops[i].kind))) return;
    uint32_t blocks[MAX_HELD] = {0};
    for (int i = 0; i < h->n; i++)
        if (is_typed(h->v[i])) return;
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind != IN_VAR) blocks[i] = (uint32_t)h->v[i].n;
    SweepName *names = calloc((size_t)g->nnames + FACTS, sizeof *names);
    uint32_t nnames = g->nnames;
    if (!names) ppmp_fatal("out of memory");
    for (uint32_t i = 0; i < g->nnames; i++) names[i] = (SweepName){g->names[i].cell, g->names[i].block, false};
    for (int i = 0; i < FACTS; i++)
        if (h->fact[i].block) names[nnames++] = (SweepName){h->fact[i].cell, h->fact[i].block, false};
    sweep_know(names, nnames, blocks, g->ranges);
    bool changes[SWEEP_HELD + 1];
    snprintf(name, sizeof name, "sweep%u_%u_%u%s", id, (unsigned)g->block, (unsigned)g->copy, g->assume ? "" : "x");
    bool good = sweep_write(g->sweeps, g->p, at, h->n, name, changes);
    sweep_know(NULL, 0, NULL, NULL);
    if (!good) {
        free(names);
        return;
    }
    g->long_sweeps |= sweep_is_long();
    if (sweep_needs_window()) {
        g->wide = true;
        for (uint32_t i = at; i <= g->p->ops[at].arg; i++) g->unsure |= !ranges_window_is_there(g->ranges, i);
    }
    id = (unsigned)place_of(g, at, false);
    /* What it knows about sweeps stays, for a block that is called many times
     * and never runs its loop for long. */
    if (g->block && g->threads) fprintf(g->more_vars, "    int64_t *const wait%u = &HERE->waits[%u], left%u = *wait%u;\n", id, g->nwaits++, id, id);
    else if (g->block) fprintf(g->more_vars, "    static int64_t wait%u;\n    int64_t left%u = wait%u;\n", id, id, id);
    else fprintf(g->more_vars, "    int64_t left%u = 0, wait%u = 0;\n", id, id);
    line(g, at, "if (RARELY(left%u-- <= 0) && depth < PPMP_MAX_DEPTH - 16) {", id);
    g->depth++;
    if (h->cell.dirty) write_cell(g, h);
    char all[SWEEP_HELD * 24 + 1] = "";
    size_t len = 0;
    for (int i = 0; i < h->n; i++)
        len += h->v[i].kind == IN_VAR ? (size_t)snprintf(all + len, sizeof all - len, "(int64_t)%s, ", expr(h->v[i]).s)
                                      : (size_t)snprintf(all + len, sizeof all - len, "%d, ", (int)h->v[i].n * 2);
    for (uint32_t i = 0; i < nnames; i++)
        if (names[i].used) {
            bool own = false;
            for (int k = 0; k < ranges_owned(g->ranges); k++) own |= ranges_owned_cell(g->ranges, k) == names[i].cell && ranges_owned_at(g->ranges, k, at);
            if (own) line(g, at, "if (%s == val_of_small(%u))", ranges_cell_name(names[i].cell).s, (unsigned)names[i].block);
            else line(g, at, "if (tape_get(&R.tape, %lld) == val_of_small(%u))", (long long)names[i].cell, (unsigned)names[i].block);
        }
    free(names);
    line(g, at, "{");
    line(g, at, "int64_t all[] = {%smp};", all);
    line(g, at, "left%u = %s(all, %swait%u);", id, name, g->block && g->threads ? "" : "&", id);
    for (int i = 0; i < h->n; i++)
        if (changes[i]) line(g, at, h->v[i].bare ? "i%d = all[%d] >> 1;" : "v%d = (Val)all[%d];", (int)h->v[i].n, i);
    if (changes[h->n]) line(g, at, "mp = all[%d];", h->n);
    line(g, at, "}");
    if (h->cell.known) line(g, at, "f_get(mp, &cell);"); /* it is still small */
    g->depth--;
    line(g, at, "}");
}

static Way known_loop(Gen *g, Held *h, uint32_t at) {
    const Op *op = &g->p->ops[at];
    bool stack_loop = op->kind == OP_LOOP;
    uint32_t end = op->arg;
    bool uses = false, stays = stays_on_cell(g->p, at, end, &uses) && uses;
    if (reads_text(g, at, end)) stays = false;
    int64_t own;
    for (uint32_t i = at + 1; i <= end && stays; i++) stays = !ranges_own(g->ranges, i, &own);
    no_literals(g, h, at, false);
    if (stays) {
        load_cell(g, h, at, false);
        if (!h->cell.dirty) h->cell.first = at;
        h->cell.dirty = true;
        h->cell.at = at;
    } else {
        leave_cell(g, h, at);
    }
    mp_in_loop(g, h, at);
    find_fixed(g, h, at, 0, false, false);
    all_in_vars(g, h, at);
    const int64_t weight = g->weight;
    more_weight(g);
    settle(g, h, at);
    for (int i = 0; i < h->n; i++) h->v[i].from = mark_of(at, AT_START, h->n - 1 - i);
    Held b = *h;
    int below = g->below;
    if (g->fast) go_back(g, h, at, false);
    line(g, at, stack_loop ? "for (;;) {" : "do {");
    g->depth++;
    if (!g->fast) go_back(g, h, at, false);
    if (g->fast && g->out) sweep(g, h, at);
    Way way = walk(g, &b, at + 1, end, false);
    if (way != GOES_ON) return way;
    here(g, &b, end, false);
    if (stack_loop && !want(g, &b, end, 1)) return LOST;
    no_literals(g, &b, end, false);
    if (stays) load_cell(g, &b, end, false);
    else store_cell(g, &b);
    make_fit(g, &b, end, false, h);
    if (stack_loop) line(g, end, "again = %s;", take(g, pop(&b)).s);
    if (g->below > below) {
        if (h->n + g->below - below > MAX_HELD) return LOST;
        also_below(h, g->below - below);
    }
    if (b.n != h->n) return LOST;
    move_to(g, end, &b, h);
    g->weight = weight;
    if (stack_loop) line(g, end, "if (!again) break;");
    g->depth--;
    if (stack_loop) line(g, end, "}");
    else cell_test(g, &b, end);
    if (!stays) h->cell = b.cell;
    h->mp = b.mp;
    memcpy(h->fact, b.fact, sizeof h->fact);
    return GOES_ON;
}

/* One call, if or loop. Only for when g->sure is set. */
static Way known(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    switch (g->p->ops[at].kind) {
    case OP_CALL: {
        if (!want(g, h, at, 1)) return LOST;
        make_plain(g, h, at, false, 1, TEXT);
        make_plain(g, h, at, false, 1, WIDE);
        Held was = *h;
        if (g->assume && h->v[h->n - 1].kind == IN_VAR) {
            no_literals(g, h, at, false);
            all_in_vars(g, h, at); /* while the block's variable is in use */
        }
        Item to = pop(h);
        if (is_block(g, to)) return call_known(g, h, at, (uint32_t)to.n, tail, last);
        if (g->target[at]) return call_known(g, h, at, g->target[at], tail, last);
        if (g->assume) return call_any(g, h, at, to, tail, last);
        if (g->fast && g->guessing && to.kind == IN_VAR && g->likely[at])
            return call_likely(g, h, at, to, g->likely[at], &was, tail, last);
        bool guess = g->fast && g->guessing && g->guess.kind == KNOWN && to.kind == IN_VAR && !last;
        return guess ? call_guessed(g, h, at, to, &was, tail) : LOST;
    }
    case OP_IF:
    case OP_IF_ELSE: {
        const int choosing = g->choosing;
        const Way way = known_if(g, h, at, tail, last);
        g->choosing = choosing;
        return way;
    }
    default: return known_loop(g, h, at);
    }
}

/* ------------------------------------------------------------------ */
/* The same when the effect is not known                               */
/* ------------------------------------------------------------------ */

/* Values the operation at `at` takes from below the held ones, or -1 if its
 * effect is not known. */
static int probe(Gen *g, const Held *h, uint32_t at, bool tail, bool last) {
    Gen dry = *g;
    dry.out = NULL;
    dry.sure = true;
    dry.below = 0;
    dry.tails = NULL;
    Held held = *h;
    Way way = known(&dry, &held, at, tail, last);
    unwrite(&dry, g->nlog);
    g->learned |= dry.learned;
    return way == GOES_ON ? dry.below : -1;
}

/* Writes from..to-1 in the plain form. All values must be on the stack. */
static void plain(Gen *g, uint32_t from, uint32_t to, bool last) {
    to_r(g, from);
    if (g->out) emit_plain(g->p, g->ranges, g->wides, g->out, g->depth, from, to, last);
    from_r(g, to - 1);
}

/* Does every pass of this loop take and leave the same number of values, only
 * not as many as it takes? */
static bool probe_pass(Gen *g, const Held *h, uint32_t at, int *takes, int *change) {
    const Op *op = &g->p->ops[at];
    Gen dry = *g;
    dry.out = NULL;
    dry.sure = true;
    dry.below = 0;
    dry.tails = NULL;
    Held b = {.n = 0, .cell = h->cell};
    b.cell.known = b.cell.dirty = false;
    Way way = walk(&dry, &b, at + 1, op->arg, false);
    if (way == GOES_ON && op->kind == OP_LOOP && want(&dry, &b, op->arg, 1)) b.n--;
    unwrite(&dry, g->nlog);
    g->learned |= dry.learned;
    *takes = dry.below;
    *change = b.n - dry.below;
    return way == GOES_ON && *takes < MAX_HELD / 2 && b.n < MAX_HELD / 2;
}

/* Puts the lowest n of the held values on the stack in memory. */
static void flush_low(Gen *g, Held *h, uint32_t at, int n) {
    if (n <= 0) return;
    Held low = {.n = n};
    memcpy(low.v, h->v, (size_t)n * sizeof low.v[0]);
    flush(g, &low, at);
    h->n -= n;
    memmove(h->v, h->v + n, (size_t)h->n * sizeof h->v[0]);
}

/* A loop like that in the fast version. The values that a pass takes are in
 * variables when it starts, and between two passes some come from the stack in
 * memory or go there. The slow version has them all there. */
static Way uneven_loop(Gen *g, Held *h, uint32_t at, int takes, int change) {
    const Op *op = &g->p->ops[at];
    uint32_t end = op->arg;
    leave_cell(g, h, at);
    no_literals(g, h, at, false);
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind == BLOCK) h->v[i].kind = NUMBER;
    flush_low(g, h, at, h->n - takes);
    want(g, h, at, takes);
    all_in_vars(g, h, at);
    mp_in_loop(g, h, at);
    forget_facts(h);
    const int64_t weight = g->weight;
    more_weight(g);
    settle(g, h, at);
    for (int i = 0; i < h->n; i++) h->v[i].from = mark_of(at, AT_START, h->n - 1 - i);
    Held b = *h;
    if (g->fast) go_back(g, h, at, false);
    line(g, at, "for (;;) {");
    g->depth++;
    if (!g->fast) go_back(g, h, at, false);
    g->sure = true;
    Way way = walk(g, &b, at + 1, end, false);
    if (way == GOES_ON) {
        want(g, &b, end, op->kind == OP_LOOP);
        no_literals(g, &b, end, false);
        store_cell(g, &b);
        make_fit_at(g, &b, end, false, h, change);
        look_apart(g, end);
        if (op->kind == OP_LOOP) line(g, end, "if (!(%s)) break;", take(g, pop(&b)).s);
        else if (own_kind_at(g, end) != NOT_OWN) line(g, end, "if (!(%s)) break;", own_test(ranges_name(g->ranges, end), own_kind_at(g, end)).s);
        else line(g, end, "if (val_is_zero(%s)) break;", b.cell.known ? "cell" : "tape_get(&R.tape, mp)");
    }
    g->sure = false;
    Held next = b;
    if (way == GOES_ON) {
        next.cell.known = false;
        flush_low(g, &next, end, change);
        if (change < 0) {
            check_height(g, &next, at + 1, -change);
            take_below(g, &next, at + 1, -change);
            make_fit(g, &next, at + 1, false, h);
        }
        move_to(g, end, &next, h);
    }
    g->weight = weight;
    g->depth--;
    line(g, end, "}");
    *h = b;
    return way;
}

/* Is block n one that the computed call at `at` looks like it is meant for? */
static bool likely_at(const Gen *g, uint32_t at, uint32_t n) {
    const Site *s = &g->sites[at];
    bool used = false;
    int64_t in = cell_of(g, n, &used);
    if (s->table >= 0) return in >= s->table && in < s->table + 64;
    return s->given ? in < 0 : in >= 0 && !used;
}

/* How many values are held at the start and the end of every pass of a loop? */
static int loop_holds(Gen *g, const Held *h, uint32_t at) {
    const Op *op = &g->p->ops[at];
    int least = h->n < 3 ? h->n : 3;
    if (g->trying >= 3) return 0;
    for (bool again = true; again && least;) {
        Gen dry = *g;
        dry.out = NULL;
        dry.trying++;
        Held b = {.n = least};
        for (int i = 0; i < least; i++) b.v[i] = item(IN_VAR, i, at, 0);
        Way way = walk(&dry, &b, at + 1, op->arg, false);
        if (op->kind == OP_LOOP && way == GOES_ON) want(&dry, &b, op->arg, 1), b.n--;
        unwrite(&dry, g->nlog);
        g->learned |= dry.learned;
        again = way == GOES_ON && b.n < least;
        if (again) least = b.n;
    }
    return least;
}

/* Takes a value from the stack in memory after operation `at`, or goes on in the
 * slow version, which has all of them there. */
static void take_after(Gen *g, Held *h, uint32_t at) {
    line(g, at, "if (RARELY(L_LESS(1))) goto %s;", slow(g, h, at, true).s);
    h->v[0] = item(IN_VAR, 0, at, mark_of(at, FROM_OP, 0));
    h->n = 1;
    if (g->vars < 1) g->vars = 1;
    line(g, at, "v0 = *--sp;");
    take_kinds(g, h, at, true, 0, 1, false);
    g->stacked = true;
}

/* How many values are held at the end of either block of an if? */
static int both_hold(Gen *g, const Held *h, uint32_t at, uint32_t yes, uint32_t no, bool tail) {
    int least = 2; /* more is not worth moving them */
    if (g->trying >= 4) return 0;
    for (int i = 0; i < 2; i++) {
        Gen dry = *g;
        dry.out = NULL;
        dry.trying++;
        dry.inside += !tail;
        Held b = *h;
        Way way = GOES_ON;
        if (i ? no : yes) way = walk_block(&dry, &b, i ? no : yes, false);
        unwrite(&dry, g->nlog);
        g->learned |= dry.learned;
        if (way == GOES_ON && b.n < least) least = b.n;
    }
    (void)at;
    return least;
}

static Way control(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    const Program *p = g->p;
    const Op *op = &p->ops[at];
    if (g->sure) return known(g, h, at, tail, last);
    bool loop = op->kind == OP_LOOP || op->kind == OP_MLOOP;
    if (g->collect && !loop) {
        int parts = op->kind == OP_IF_ELSE ? 2 : 1;
        for (int i = 1; i <= parts; i++)
            if (h->n < i || !is_block(g, h->v[h->n - i])) g->computes[g->block] = true;
    }
    uint32_t end = loop ? op->arg + 1 : at + 1;

    int below = probe(g, h, at, tail, last);
    if (below >= 0 && h->n + below <= MAX_HELD) {
        Held was = *h;
        if (below) {
            if (g->fast) check_height(g, h, at, below);
            line(g, at, g->fast ? "{" : "if (R.sp >= %d) {", below);
            g->depth++;
            take_below(g, h, at, below);
        }
        g->sure = true;
        Way way = known(g, h, at, tail, last);
        g->sure = false;
        if (!below) return way;
        leave_cell(g, h, end - 1);
        flush(g, h, end - 1);
        g->depth--;
        if (!g->fast) {
            line(g, at, "} else {");
            g->depth++;
            flush(g, &was, at);
            plain(g, at, end, last);
            g->depth--;
        }
        line(g, at, "}");
        return GOES_ON;
    }

    int takes, change;
    if (loop && bold(g) && probe_pass(g, h, at, &takes, &change)) return uneven_loop(g, h, at, takes, change);
    if (loop) {
        leave_cell(g, h, at);
        const int64_t weight = g->weight;
        int keep = bold(g) ? loop_holds(g, h, at) : 0;
        if (keep) {
            no_literals(g, h, at, false);
            for (int i = 0; i < h->n; i++)
                if (h->v[i].kind == BLOCK) h->v[i].kind = NUMBER;
            flush_low(g, h, at, h->n - keep);
            all_in_vars(g, h, at);
            more_weight(g);
            settle(g, h, at);
            g->weight = weight;
            for (int i = 0; i < h->n; i++) h->v[i].from = mark_of(at, AT_START, h->n - 1 - i);
        } else {
            flush(g, h, at);
        }
        const Held start = *h;
        forget_facts(h);
        mp_in_loop(g, h, at);
        more_weight(g);
        if (g->fast) go_back(g, h, at, false);
        line(g, at, op->kind == OP_LOOP ? "for (;;) {" : "do {");
        g->depth++;
        if (!g->fast) go_back(g, h, at, false);
        walk(g, h, at + 1, op->arg, false);
        here(g, h, op->arg, false);
        const int flags = op->kind == OP_LOOP;
        if (flags) want(g, h, op->arg, 1);
        if (keep) {
            no_literals(g, h, op->arg, false);
            make_fit_at(g, h, op->arg, false, &start, h->n - flags - keep);
        }
        if (flags) line(g, op->arg, "again = %s;", take(g, pop(h)).s);
        store_cell(g, h);
        if (keep) {
            flush_low(g, h, op->arg, h->n - keep);
            move_to(g, op->arg, h, &start);
            memcpy(h->v, start.v, sizeof h->v);
        } else {
            flush(g, h, op->arg);
        }
        g->weight = weight;
        if (op->kind == OP_LOOP) line(g, op->arg, "if (!again) break;");
        g->depth--;
        if (op->kind == OP_LOOP) line(g, op->arg, "}");
        else cell_test(g, h, op->arg);
        return GOES_ON;
    }

    if (op->kind == OP_CALL && h->n && is_block(g, h->v[h->n - 1])) {
        unsigned n = (unsigned)pop(h).n;
        /* A small one is written here, although it does not always leave as many values. */
        if (!last && !g->collect && can_copy(g, h, n, false)) return walk_copy(g, h, at, n, tail, false);
        leave_cell(g, h, at);
        mp_lost(h);
        forget_facts(h);
        flush(g, h, at);
        if (last) {
            stack_out(g, at);
            line(g, at, "R.mp = mp; return %u;", n);
            return ENDS;
        }
        if (!tail) enter(g, at);
        stack_out(g, at);
        line(g, at, "R.mp = mp; R.depth = depth + %d; run_block(%u);", g->inside + !tail, n);
        line(g, at, "mp = R.mp; R.depth = depth;");
        stack_in(g, at);
        return GOES_ON;
    }

    /* An if with its blocks right there. */
    int parts = op->kind == OP_IF ? 1 : 2;
    bool inline_if = op->kind != OP_CALL && h->n >= parts;
    for (int i = 1; inline_if && i <= parts; i++)
        inline_if = is_block(g, h->v[h->n - i]) && stands_here(g, (uint32_t)h->v[h->n - i].n);
    if (inline_if) {
        want(g, h, at, parts + 1);
        uint32_t no = parts == 2 ? (uint32_t)pop(h).n : 0, yes = (uint32_t)pop(h).n;
        Item flag = pop(h);
        /* The flag stays in its variable while the others go. The fast version
         * holds on to them, and then to what both ways have on top. */
        int keep = !last && bold(g) ? both_hold(g, h, at, yes, no, tail) : 0;
        Held meet = {.n = 0};
        if (!last && !bold(g)) {
            leave_cell(g, h, at);
            flush(g, h, at);
        }
        for (int i = 0; i < keep; i++) {
            Item var = new_var(g, &meet);
            var.at = at;
            var.from = mark_of(at, FROM_IF, i);
            var = typed_var(g, var, marked(g, at, FROM_IF, i));
            meet.v[meet.n++] = var.kind == IN_VAR ? with_node(g, var, new_node(g)) : var;
        }
        line(g, at, "if (%s) {", take(g, flag).s);
        for (int i = 0; i < 2; i++) {
            if (i == parts && (last || !h->n)) break;
            Held b = *h;
            if (i) line(g, at, "} else {");
            g->depth++;
            Way way = GOES_ON;
            if (i < parts) {
                if (!tail) enter(g, at);
                g->inside += !tail;
                way = walk_block(g, &b, i ? no : yes, last);
                g->inside -= !tail;
            }
            if (way == GOES_ON) {
                if (keep) {
                    no_literals(g, &b, at, true);
                    make_fit_at(g, &b, at, true, &meet, b.n - keep);
                }
                leave_cell(g, &b, at);
                if (keep) {
                    flush_low(g, &b, at, b.n - keep);
                    move_to(g, at, &b, &meet);
                } else {
                    flush(g, &b, at);
                }
                if (last) stack_out(g, at);
                if (last) line(g, at, "R.mp = mp; return 0;");
            }
            g->depth--;
        }
        line(g, at, "}");
        *h = last ? *h : meet;
        mp_lost(h);
        return last && parts == 2 ? ENDS : GOES_ON;
    }

    leave_cell(g, h, at);
    mp_lost(h);
    forget_facts(h);
    if (h->n >= (op->kind == OP_CALL ? 1 : parts + 1)) {
        /* The blocks are computed or do something unknown to the stack, but
         * which one it is can still be found without the stack. */
        parts = op->kind == OP_IF_ELSE ? 2 : 1;
        Item second = parts == 2 ? pop(h) : item(NUMBER, 0, 0, 0), first = pop(h);
        if (op->kind == OP_CALL) {
            flush(g, h, at);
            line(g, at, "t = r_block(%u, %s);", (unsigned)at, expr(first).s);
        } else {
            Item flag = pop(h);
            flush(g, h, at);
            if (parts == 2)
                line(g, at, "t = r_either(%u, %s, %s, %s);", (unsigned)at, expr(flag).s, expr(first).s, expr(second).s);
            else
                line(g, at, "t = r_maybe(%u, %s, %s);", (unsigned)at, expr(flag).s, expr(first).s);
        }
        if (last) {
            stack_out(g, at);
            line(g, at, "R.mp = mp; return t;");
            return ENDS;
        }
        /* The small ones among the likely blocks are written here. They can do
         * anything to the stack, since all is on it before and after. */
        bool some = false;
        int keep = bold(g) && !g->collect && g->trying < 4;
        for (int i = 0; keep && i < (int)g->ncands; i++) {
            uint32_t n = g->cands[i];
            if (!likely_at(g, at, n) || !can_copy(g, h, n, last)) continue;
            Gen dry = *g;
            dry.out = NULL;
            dry.trying++;
            Held a = *h;
            if (walk_copy(&dry, &a, at, n, tail, false) == GOES_ON && !a.n) keep = 0;
            g->learned |= dry.learned;
            some = true;
        }
        keep &= some;
        some = false;
        Held meet = {.n = 0};
        if (keep) {
            Item var = new_var(g, &meet);
            var.at = at;
            var.from = mark_of(at, FROM_OP, 0);
            meet.v[meet.n++] = typed_var(g, var, marked(g, at, FROM_OP, 0));
        }
        for (uint32_t i = 0; i < g->ncands && !g->collect && g->assume; i++) {
            uint32_t n = g->cands[i];
            if (!likely_at(g, at, n) || !can_copy(g, h, n, last)) continue;
            if (!some) line(g, at, "switch (t) {");
            some = true;
            line(g, at, "case %u: {", (unsigned)n);
            g->depth++;
            Held a = *h;
            if (walk_copy(g, &a, at, n, tail, false) == GOES_ON) {
                if (keep) {
                    no_literals(g, &a, at, true);
                    make_fit_at(g, &a, at, true, &meet, a.n - keep);
                }
                leave_cell(g, &a, at);
                flush_low(g, &a, at, a.n - keep);
                move_to(g, at, &a, &meet);
            }
            line(g, at, "break; }");
            g->depth--;
        }
        /* No block is called if t is 0. */
        if (some && !keep) line(g, at, "case 0: break;");
        line(g, at, some ? "default: {" : "if (t) {");
        g->depth++;
        if (!tail) enter(g, at);
        stack_out(g, at);
        if (keep) line(g, at, "if (t) {");
        line(g, at, "R.mp = mp; R.depth = depth + %d; run_block(t);", g->inside + !tail);
        line(g, at, "mp = R.mp; R.depth = depth;");
        if (keep) line(g, at, "}");
        stack_in(g, at);
        if (keep) {
            Held a = {.n = 0};
            take_after(g, &a, at);
            make_fit(g, &a, at, true, &meet);
            move_to(g, at, &a, &meet);
        }
        g->depth--;
        line(g, at, some ? "} }" : "}");
        *h = meet;
        return GOES_ON;
    }
    flush(g, h, at);
    plain(g, at, at + 1, last);
    return last ? ENDS : GOES_ON;
}

/* ------------------------------------------------------------------ */
/* All other operations                                                */
/* ------------------------------------------------------------------ */

/* An operation of the fast version with n arguments that a function from
 * src/rt/regs.h does, if they are small and the result is too. */
static void fast_op(Gen *g, uint32_t at, const Held *was, const char *function, const Item *in, int n,
                    const Item *got, int ngot) {
    Expr a = expr(in[0]), b = n > 1 ? expr(in[1]) : (Expr){""};
    const char *comma = n > 1 ? ", " : "";
    if (in[0].kind == LITERAL || (n > 1 && in[1].kind == LITERAL))
        line(g, at, "goto %s;", slow(g, was, at, false).s);
    else if (ngot == 0)
        line(g, at, "if (RARELY(!%s(%s%s%s))) goto %s;", function, a.s, comma, b.s, slow(g, was, at, false).s);
    else if (ngot == 1)
        line(g, at, "FAST(%s, %s(%s%s%s, &x_), %s);", expr(got[0]).s, function, a.s, comma, b.s,
             slow(g, was, at, false).s);
    else
        line(g, at, "FAST2(%s, %s, %s(%s%s%s, &x_, &y_), %s);", expr(got[0]).s, expr(got[1]).s, function,
             a.s, comma, b.s, slow(g, was, at, false).s);
}

/* G S A, with their values held. In the fast version the key can be a TEXT or a
 * long literal, and what S stores and G finds can be long too. Returns false if
 * there is no room for the result. */
static bool map_op(Gen *g, Held *h, uint32_t i) {
    const uint8_t kind = g->p->ops[i].kind;
    const int n = op_info[kind].pops;
    const unsigned at = (unsigned)i;
    /* What is added must be small, and a key that is a WIDE is no usual one. */
    make_plain(g, h, i, false, kind == OP_MAP_SET ? 1 : n, WIDE);
    if (g->fast && kind == OP_MAP_ADD && h->v[h->n - 2].kind == TEXT) make_plain_one(g, h, i, false, h->n - 2);
    const Held was = *h;
    for (int k = 1; k <= n; k++) used_as_val(g, h->v[h->n - k]);
    h->n -= n;
    const Item *in = was.v + h->n, key = in[n - 1];
    Item got;
    if (kind != OP_MAP_SET) results(g, h, i, 1, &got);

    if (!g->fast) {
        if (kind == OP_MAP_GET) line(g, i, "%s = r_map_get(%u, %s);", expr(got).s, at, expr(key).s);
        if (kind == OP_MAP_SET) line(g, i, "r_map_set(%u, %s, %s);", at, expr(in[0]).s, expr(key).s);
        if (kind == OP_MAP_ADD) line(g, i, "%s = r_map_add(%u, %s, %s);", expr(got).s, at, expr(in[0]).s, expr(key).s);
        return kind == OP_MAP_SET || push(g, h, i, got);
    }

    const int gives = kind == OP_MAP_GET ? marked(g, i, FROM_OP, 0) : IN_VAR;
    const bool long_key = key.kind == TEXT || key.kind == LITERAL;
    const Expr text = long_key ? text_expr(key) : (Expr){""};
    if (long_key) line(g, i, "R.at = %u;", at);
    if (kind == OP_MAP_ADD) {
        if (in[0].kind == LITERAL) line(g, i, "goto %s;", slow(g, &was, i, false).s);
        else if (long_key) line(g, i, "FAST(%s, t_map_add(%s, %s, &x_), %s);", expr(got).s, expr(in[0]).s, text.s, slow(g, &was, i, false).s);
        else fast_op(g, i, &was, "f_map_add", in, n, &got, 1);
    } else if (kind == OP_MAP_SET) {
        const bool any = is_typed(in[0]) || in[0].kind == LITERAL;
        if (long_key) line(g, i, "t_map_set(%s, %s);", text.s, expr(in[0]).s);
        else line(g, i, "map_set%s(&R.map, %s, %s);", any ? "_any" : "", expr(key).s, expr(in[0]).s);
    } else if (!long_key && gives == IN_VAR) {
        fast_op(g, i, &was, "f_map_get", in, n, &got, 1);
    } else {
        line(g, i, "{");
        g->depth++;
        if (long_key) line(g, i, "const Text t_ = %s;", text.s); /* the result may get its variable */
        line(g, i, long_key ? "const Val x_ = t_map_look(t_);" : "const Val x_ = map_get(&R.map, %s);", expr(key).s);
        line(g, i, "if (RARELY(!%s(x_))) goto %s;", gives == IN_VAR ? "val_is_small" : gives == TEXT ? "t_fits" : "n_fits",
             slow(g, &was, i, false).s);
        if (gives != IN_VAR) got = typed_var(g, got, gives);
        line(g, i, gives == TEXT ? "%s = t_of(val_keep(x_));" : gives == WIDE ? "%s = n_look(x_);" : "%s = x_;", var_of(got).s);
        if (long_key) line(g, i, "t_drop(t_);");
        g->depth--;
        line(g, i, "}");
    }
    if (kind == OP_MAP_SET) return true;
    got.from = kind == OP_MAP_GET ? mark_of(i, FROM_OP, 0) : 0;
    return push(g, h, i, got);
}

/* Writes or probes the operations from..to-1. `last` says that the function
 * being written ends after them. */
static Way walk_ops(Gen *g, Held *h, uint32_t from, uint32_t to, bool last);
static Way walk(Gen *g, Held *h, uint32_t from, uint32_t to, bool last) {
    const uint32_t until = g->until;
    const Rest *rest = g->rest;
    const uint8_t end = to < g->p->nops ? g->p->ops[to].kind : OP_KINDS;
    /* What comes after a pass of a loop is most likely the next one. */
    if (end == OP_LOOP_END || end == OP_MLOOP_END) g->rest = NULL;
    g->until = to;
    Way way = walk_ops(g, h, from, to, last);
    g->until = until;
    g->rest = rest;
    return way;
}
static Way walk_ops(Gen *g, Held *h, uint32_t from, uint32_t to, bool last) {
    const Program *p = g->p;
#define WANT(n) do { if (!want(g, h, i, n)) return LOST; } while (0)
#define PUSH(item) do { if (!push(g, h, i, item)) return LOST; } while (0)
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
        unsigned at = (unsigned)i;
        here(g, h, i, false);
        look_apart(g, i);
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = p->lits[op->arg];
            PUSH((val_is_small(v) ? item(NUMBER, val_small(v), i, 0) : item(LITERAL, op->arg, i, 0)));
            continue;
        }
        case OP_BLOCK:
            PUSH((item(BLOCK, op->arg, i, 0)));
            i = p->blocks[op->arg - 1].close;
            continue;

        case OP_CALL: case OP_IF: case OP_IF_ELSE: case OP_LOOP: case OP_MLOOP: {
            bool tail = i + 1 < p->nops && p->ops[i + 1].kind == OP_RETURN;
            g->pos = i;
            Way way = control(g, h, i, tail, last && tail);
            if (way != GOES_ON) return way;
            here(g, h, i, true);
            if (op->kind == OP_LOOP || op->kind == OP_MLOOP) i = op->arg;
            continue;
        }

        case OP_DUP:
        case OP_OVER: {
            int n = op->kind == OP_DUP ? 1 : 2;
            WANT(n);
            Item a = h->v[h->n - n];
            if (g->fast && a.kind == TEXT && is_flag(p, i + 1) && h->n < MAX_HELD) {
                /* This text goes on to be used, so that nobody has to count one more. */
                Item r = new_var(g, h);
                line(g, i, "%s = %s.n ? VAL_ONE : VAL_ZERO;", expr(r).s, text_expr(a).s);
                PUSH(r);
                continue;
            }
            if (in_c(a)) {
                if (h->n == MAX_HELD) {
                    if (g->sure) return LOST;
                    /* Pushing would let go of the value, so it is read again. */
                    flush(g, h, i);
                    want(g, h, i, n);
                    a = h->v[0];
                }
                Item r = new_var(g, h);
                r.from = a.from;
                r.node = a.node, r.bare = a.bare, r.low = a.low;
                if (r.bare) {
                    g->bare_vars |= (uint64_t)1 << r.n;
                    line(g, i, "%s = %s;", var_of(r).s, var_of(a).s);
                } else if (is_typed(a)) {
                    r = typed_var(g, r, a.kind);
                    r.lent = a.kind == TEXT && (a.lent || is_lent(p, i, h->n));
                    line(g, i, a.kind != TEXT ? "%s = %s;" : r.lent ? "%s = t_lend(%s);" : "%s = t_keep(%s);", var_of(r).s, var_of(a).s);
                } else {
                    line(g, i, g->fast ? "%s = %s;" : "%s = val_keep(%s);", expr(r).s, expr(a).s);
                }
                a = r;
            }
            PUSH(a);
            continue;
        }
        case OP_DROP: {
            WANT(1);
            Item a = pop(h);
            if (a.kind == IN_VAR && !g->fast) line(g, i, "val_drop(%s);", expr(a).s);
            if (a.kind == TEXT) line(g, i, "t_drop(%s);", text_expr(a).s);
            continue;
        }
        case OP_SWAP: {
            WANT(2);
            Item b = pop(h), a = pop(h);
            PUSH(b);
            PUSH(a);
            continue;
        }
        case OP_ROT: {
            WANT(3);
            Item c = pop(h), b = pop(h), a = pop(h);
            PUSH(b);
            PUSH(c);
            PUSH(a);
            continue;
        }

        case OP_GET: {
            if (h->n == MAX_HELD && !g->sure) flush(g, h, i);
            g->tape = true;
            const OwnName own = ranges_name(g->ranges, i);
            uint32_t name = h->mp.known ? named(g, h->mp.pos) : 0;
            if (g->collect && h->mp.known) use_name(g, h->mp.pos);
            if (!name && fact(h) && !g->collect) {
                PUSH((item(BLOCK, fact(h), i, 0)));
                continue;
            }
            if (name && i + 1 < p->nops && p->ops[i + 1].kind == OP_CALL && g->target[i + 1] == name) {
                PUSH((item(BLOCK, name, i, 0))); /* proven, so there is no need to look */
                continue;
            }
            if (name) {
                load_named(g, h, i, name);
                PUSH((item(BLOCK, name, i, 0)));
                continue;
            }
            int64_t n;
            if (g->ranges && !g->collect && ranges_always(g->ranges, i, &n)) {
                /* It is there to give a number a name, so it is as good as the number. */
                if (own_kind_at(g, i) == OWN_SMALL || own_kind_at(g, i) == OWN_ANY) line(g, i, "SURE(%s == val_of_small(INT64_C(%lld)));", own.s, (long long)n);
                else if (!own.s[0] && !h->cell.known) line(g, i, "SURE(tape_get(&R.tape, mp) == val_of_small(INT64_C(%lld)));", (long long)n);
                PUSH((item(NUMBER, n, i, 0)));
                continue;
            }
            int kind = marked(g, i, FROM_OP, 0);
            const OwnKind own_is = own_kind_at(g, i);
            if (own_is > OWN_SMALL) {
                const bool wide = own_is != OWN_ANY;
                line(g, i, "OWNED(%s, mp);", own.s);
                if (!g->fast) {
                    Item r = new_var(g, h);
                    if (!wide && cell_is_replaced(p, i)) line(g, i, "%s = %s; %s = VAL_ZERO;", expr(r).s, own.s, own.s);
                    else line(g, i, "%s = %s;", expr(r).s, own_get(own, own_is).s);
                    r.from = mark_of(i, FROM_OP, 0);
                    PUSH(r);
                    continue;
                }
                if (i + 1 < p->nops && p->ops[i + 1].kind == OP_LOOP_END) {
                    Item r = new_var(g, h);
                    line(g, i, "%s = %s ? VAL_ONE : VAL_ZERO;", expr(r).s, own_test(own, own_is).s);
                    PUSH(r);
                    continue;
                }
                if (wide) kind = WIDE;
                Item r = new_var(g, h);
                if (kind != IN_VAR) r = typed_var(g, r, kind);
                else r = with_node(g, r, new_node(g));
                r.from = mark_of(i, FROM_OP, 0);
                if (kind == IN_VAR) if_bare(g, r, COST);
                if (own_is == OWN_WORD) line(g, i, "%s = %s;", var_of(r).s, own.s);
                else if (wide) line(g, i, "if (RARELY(n_is_far(%s_w))) goto %s;", own.s, slow(g, h, i, false).s);
                else if (kind == IN_VAR) line(g, i, "if (RARELY(!val_is_small(%s))) goto %s;", own.s, slow(g, h, i, false).s);
                else line(g, i, "if (RARELY(!%c_fits(%s))) goto %s;", letter_of(kind), own.s, slow(g, h, i, false).s);
                if (own_is == OWN_WIDE) line(g, i, "%s = %s_w;", var_of(r).s, own.s);
                else if (wide) {}
                else if (kind == WIDE) line(g, i, "%s = n_look(%s);", var_of(r).s, own.s);
                else if (kind == TEXT && cell_is_replaced(p, i)) line(g, i, "%s = t_of(%s); %s = VAL_ZERO;", var_of(r).s, own.s, own.s);
                else if (kind == TEXT) line(g, i, "%s = t_of(val_keep(%s));", var_of(r).s, own.s);
                else line(g, i, r.bare ? "%s = val_small(%s);" : "%s = %s;", var_of(r).s, own.s);
                PUSH(r);
                continue;
            }
            if (own.s[0]) {
                line(g, i, "OWNED(%s, mp);", own.s);
                Item r = typed_var(g, new_var(g, h), kind);
                r.from = mark_of(i, FROM_OP, 0);
                if (kind == IN_VAR) r = with_node(g, r, new_node(g));
                if_bare(g, r, COST);
                if (kind == IN_VAR) line(g, i, r.bare ? "%s = val_small(%s);" : "%s = %s;", var_of(r).s, own.s);
                else line(g, i, "%s = %c_of(%s);", var_of(r).s, letter_of(kind), own.s);
                PUSH(r);
                continue;
            }
            const bool words = g->fast && ranges_words(g->ranges) && !h->cell.known;
            if (words && !sure(g, i, IS_SMALL)) kind = WIDE; /* that takes no more than looking if it is small */
            if (words && kind == WIDE) {
                Item r = typed_var(g, new_var(g, h), kind);
                const bool near = sure(g, i, IN_WINDOW) || in_frame(g, h);
                const Expr room = near ? (Expr){""} : room_for(g, i);
                if (near) line(g, i, "%s = u_get_word(cell0, mp);", var_of(r).s);
                else if (room.s[0]) line(g, i, "if (RARELY(!a_get_word(cell0, mp, %s, &%s))) goto %s;", room.s, var_of(r).s, slow(g, h, i, false).s);
                else line(g, i, "if (RARELY(!n_get(mp, &%s))) goto %s;", var_of(r).s, slow(g, h, i, false).s);
                PUSH(r);
                continue;
            }
            if (kind == WIDE && !h->cell.known) {
                Item r = typed_var(g, new_var(g, h), kind);
                line(g, i, "if (RARELY(!n_get(mp, &%s))) goto %s;", var_of(r).s, slow(g, h, i, false).s);
                PUSH(r);
                continue;
            }
            if (kind == TEXT && !h->cell.known) {
                Item r = typed_var(g, new_var(g, h), kind);
                line(g, i, "if (RARELY(!t_get(mp, %s, &%s))) goto %s;", cell_is_replaced(p, i) ? "true" : "false",
                     text_expr(r).s, slow(g, h, i, false).s);
                PUSH(r);
                continue;
            }
            if (g->fast && !h->cell.known && i + 1 < p->nops && p->ops[i + 1].kind == OP_LOOP_END) {
                /* Only a flag, so it may as well be a long text. */
                Item r = new_var(g, h);
                line(g, i, "%s = val_is_zero(tape_get(&R.tape, mp)) ? VAL_ZERO : VAL_ONE;", expr(r).s);
                PUSH(r);
                continue;
            }
            load_cell(g, h, i, false);
            Item r = with_node(g, new_var(g, h), new_node(g));
            r.from = mark_of(i, FROM_OP, 0);
            if_bare(g, r, COST);
            line(g, i, r.bare ? "%s = val_small(cell);" : g->fast ? "%s = cell;" : cell_is_replaced(p, i) ? "%s = tape_take(&R.tape, mp);"
                                              : "%s = val_keep(tape_get(&R.tape, mp));", var_of(r).s);
            PUSH(r);
            continue;
        }
        case OP_SET: {
            WANT(1);
            Item a = pop(h);
            used_as_val(g, a);
            if (g->collect && h->mp.known) add_name(g, h->mp.pos, a.kind == BLOCK ? (uint32_t)a.n : 0);
            note_store(g, h, a.kind == BLOCK ? (uint32_t)a.n : 0);
            const OwnName own = ranges_name(g->ranges, i);
            const OwnKind own_is = own_kind_at(g, i);
            if (a.kind == TEXT || (a.kind == LITERAL && is_quote(g, a))) g->get_texts |= text_cell(g, i);
            if (own_is > OWN_SMALL) {
                if (a.kind == WIDE || (a.kind == LITERAL && literal_kind(g, a) == WIDE)) g->more_wides |= UINT64_C(1) << ranges_owner(g->ranges, i);
                line(g, i, "OWNED(%s, mp);", own.s);
                if (own_is != OWN_WORD && !(g->fast && a.kind != LITERAL && a.kind != TEXT)) line(g, i, "R.at = %u;", at);
                if (g->fast && own_is == OWN_WORD && (a.kind == WIDE || in_c(a) || a.kind == NUMBER)) {
                    line(g, i, "%s = (uint64_t)%s;", own.s, wide_expr(g, a).s);
                } else if (g->fast && own_is == OWN_WIDE && a.kind == WIDE) {
                    line(g, i, "if (RARELY(n_is_far(n%d))) OWN_SET_WIDE(%s, n_val(n%d)); else %s_w = n%d;", (int)a.n, own.s, (int)a.n, own.s, (int)a.n);
                } else if (g->fast && own_is == OWN_WIDE && in_c(a)) {
                    line(g, i, "%s_w = n_word(%s);", own.s, expr(a).s);
                } else if (a.kind == TEXT && own_is == OWN_ANY) {
                    line(g, i, "OWN_SET_TEXT(%s, %s);", own.s, text_expr(a).s);
                } else {
                    char val[64];
                    if (is_typed(a)) snprintf(val, sizeof val, "%c_val(%s)", letter_of(a.kind), var_of(a).s);
                    else snprintf(val, sizeof val, "%s", expr(a).s);
                    line(g, i, "%s", own_set(own, own_is, val).s);
                }
                g->tape = true;
                continue;
            }
            if (own.s[0]) {
                line(g, i, "OWNED(%s, mp);", own.s);
                line(g, i, "%s = %s;", own.s, expr(a).s);
                g->tape = true;
                continue;
            }
            bool big = a.kind == LITERAL || is_typed(a);
            if (a.kind == WIDE && ranges_words(g->ranges)) {
                const bool near = sure(g, i, IN_WINDOW) || in_frame(g, h);
                const Expr room = near ? (Expr){""} : room_for(g, i);
                if (near) line(g, i, "u_set_word(cell0, mp, %s);", var_of(a).s);
                else if (room.s[0]) line(g, i, "R.at = %u; a_set_word(cell0, mp, %s, %s);", at, var_of(a).s, room.s);
                else line(g, i, "R.at = %u; n_store(mp, %s);", at, var_of(a).s);
            } else if (is_typed(a)) line(g, i, "R.at = %u; %c_store(mp, %s);", at, letter_of(a.kind), var_of(a).s);
            else line(g, i, g->fast && !big ? "cell = %s;" : "R.at = %2$u; tape_set(&R.tape, mp, %1$s);", expr(a).s, at);
            g->tape = true;
            if (!h->cell.dirty) h->cell.first = i;
            h->cell.known = h->cell.dirty = !big;
            h->cell.at = i;
            continue;
        }
        case OP_GOTO:
        case OP_MOVE: {
            bool go = op->kind == OP_GOTO;
            WANT(1);
            leave_cell(g, h, i);
            make_plain(g, h, i, false, 1, TEXT);
            make_plain(g, h, i, false, 1, WIDE);
            Held was = *h;
            Item where = pop(h);
            used_as_bare(g, where);
            g->moves = true;
            if (where.kind != NUMBER) mp_lost(h);
            else if (go) mp_to(h, where.n);
            else mp_by(h, where.n);
            if (!g->fast) line(g, i, "mp = r_%s(%u, mp, %s);", go ? "goto" : "move", at, expr(where).s);
            else if (where.kind == LITERAL) line(g, i, "goto %s;", slow(g, &was, i, false).s);
            else if (go) line(g, i, "mp = %s;", bare_expr(where).s);
            else if (sure(g, i, NO_OVERFLOW)) line(g, i, "mp += %s;", bare_expr(where).s);
            else line(g, i, "FAST_MOVE(%s, %s);", bare_expr(where).s, slow(g, &was, i, false).s);
            continue;
        }
        case OP_UP:
        case OP_DOWN: {
            bool up = op->kind == OP_UP;
            leave_cell(g, h, i);
            g->moves = true;
            if (!g->fast) {
                mp_by(h, up ? 1 : -1);
                line(g, i, "mp = r_%s(%u, mp);", up ? "up" : "down", at);
                continue;
            }
            /* The fast version takes several steps at once. */
            unsigned steps = 1;
            while (i + steps < to && p->ops[i + steps].kind == op->kind) steps++;
            if (sure(g, i, NO_OVERFLOW)) line(g, i, "mp %s= %u;", up ? "+" : "-", steps);
            else line(g, i, "FAST_MOVE(%s%u, %s);", up ? "" : "-", steps, slow(g, h, i, false).s);
            mp_by(h, up ? (int64_t)steps : -(int64_t)steps);
            i += steps - 1;
            continue;
        }

        case OP_MAP_GET: case OP_MAP_SET: case OP_MAP_ADD:
            WANT(op_info[op->kind].pops);
            if (!map_op(g, h, i)) return LOST;
            continue;

        case OP_RETURN: case OP_LOOP_END: case OP_MLOOP_END: case OP_KINDS:
            continue; /* these end a range, so they are never inside one */
        default: break;
        }

        if (g->fast && (op->kind == OP_WRITE_CELL || op->kind == OP_PRINT_CELL || op->kind == OP_MOVE_CELL)) {
            g->tape = true;
            store_cell(g, h);
            if (op->kind == OP_WRITE_CELL && !h->cell.known) {
                line(g, i, "if (RARELY(!t_write_cell(mp))) goto %s;", slow(g, h, i, false).s);
                continue;
            }
            load_cell(g, h, i, false);
            if (op->kind == OP_MOVE_CELL) {
                if (sure(g, i, NO_OVERFLOW)) line(g, i, "mp += val_small(cell);");
                else line(g, i, "FAST_MOVE(val_small(cell), %s);", slow(g, h, i, false).s);
                g->moves = true;
                h->cell.known = false;
                mp_lost(h);
            } else {
                line(g, i, "if (RARELY(!f_%s(cell))) goto %s;", op->kind == OP_WRITE_CELL ? "write" : "print",
                     slow(g, h, i, false).s);
            }
            continue;
        }

        if (g->fast && (op->kind == OP_LINE_CELL || op->kind == OP_NUMBER_CELL)) {
            leave_cell(g, h, i);
            g->tape = g->reads = true;
            line(g, i, op->kind == OP_LINE_CELL ? "{ Text x_; if (RARELY(!t_line(&x_))) goto %s; %s; }"
                                               : "{ Val x_; if (RARELY(!t_number(&x_))) goto %s; %s; }",
                 slow(g, h, i, false).s, op->kind == OP_LINE_CELL ? "tape_set(&R.tape, mp, t_val(x_))" : "cell = x_");
            h->cell.known = h->cell.dirty = op->kind == OP_NUMBER_CELL;
            h->cell.at = h->cell.first = i;
            go_back(g, h, i, true);
            continue;
        }

        /* All others take their values and leave their results in the same way. */
        const int pops = (int)op_pops(op), pushes = (int)op_pushes(op);
        bool uses_cell = uses_mp(op->kind);
        if (g->collect && h->mp.known && (op->kind == OP_LINE_CELL || op->kind == OP_NUMBER_CELL))
            add_name(g, h->mp.pos, 0);
        if (op->kind == OP_CLEAR || op->kind == OP_LINE_CELL || op->kind == OP_NUMBER_CELL || op->kind == OP_MAIN_SET ||
            op->kind == OP_MAIN_ADD || op->kind == OP_THREADS)
            forget_facts(h);
        WANT(pops);
        if (op->kind == OP_WHERE && h->n == MAX_HELD && !g->sure) flush(g, h, i);
        g->reads |= reads_input(op->kind);
        int done = g->fast ? wide_op(g, h, i, to) : NOT_DONE;
        if (done == NOT_DONE && g->fast) done = text_op(g, h, i);
        if (done == NO_ROOM) return LOST;
        if (done == DONE) continue;
        if (uses_cell) leave_cell(g, h, i);
        if (does_io(op->kind) || op->kind == OP_MAIN_GET) store_cell(g, h);
        if (!has_fast(op->kind) || op->kind == OP_MAIN_SET || op->kind == OP_MAIN_ADD) leave_cell(g, h, i); /* the slow version may do it */
        g->tape |= uses_cell || does_io(op->kind) || uses_main(op->kind);
        g->moves |= op->kind == OP_MOVE_CELL;
        Held was = *h;
        h->n -= pops;
        const Item *in = was.v + h->n;
        /* A number that is always the same is as good as one that stands here. */
        Item better[2] = {0};
        int64_t n;
        if (g->fast && g->ranges && pops == 2 && in[1].kind == IN_VAR && ranges_always_with(g->ranges, i, &n)) {
            line(g, i, "SURE(%s == val_of_small(INT64_C(%lld)));", expr(in[1]).s, (long long)n);
            better[0] = in[0];
            better[1] = item(NUMBER, n, in[1].at, 0);
            in = better;
        }
        if (op->kind == OP_NEG && in[0].kind == NUMBER && in[0].n != VAL_SMALL_MIN) {
            PUSH((item(NUMBER, -in[0].n, i, 0)));
            continue;
        }

        /* The results go in variables even if there is no room to hold them all:
         * then the values under them are the ones to go on the stack. */
        Item got[PPMP_SYSTEM_MOST + 1];
        results(g, h, i, pushes, got);

        const char *name = op_fn[op->kind] ? op_fn[op->kind] + strlen("ppmp_") : "";
        /* a * b % n is one step, since a * b may well not be small. */
        Val by = op->kind == OP_MUL && i + 2 < to && op[1].kind == OP_PUSH && op[2].kind == OP_MOD
                     ? p->lits[op[1].arg] : VAL_ZERO;
        const bool one_step = val_is_small(by) && val_small(by) > 0 && !(g->fast && (in[0].kind == LITERAL || in[1].kind == LITERAL));
        const bool low = g->fast && op->kind >= OP_ADD && op->kind <= OP_NEG && only_low(g, i, to);
        if (g->fast && pushes == 1 && pops <= 2) {
            for (int k = 0; k < pops; k++) better[k] = in[k];
            in = better;
            if (bare_op(g, &was, i, better, pops, got, low, one_step ? val_small(by) : 0)) {
                PUSH(got[0]);
                i += one_step ? 2 : 0;
                continue;
            }
        }
        if (one_step) {
            char first[32] = "f_mul_mod(";
            if (g->fast && sure(g, i, NO_OVERFLOW))
                strcpy(first, ranges_fact(g->ranges, i + 2, FACT_NATURAL) && (val_small(by) & (val_small(by) - 1))
                                  ? "u_mul_mod_natural(" : "u_mul_mod(");
            if (!g->fast) snprintf(first, sizeof first, "r_mul_mod(%u, ", at);
            line(g, i, "%s = %s%s, %s, INT64_C(%lld));", expr(got[0]).s, first, expr(in[0]).s, expr(in[1]).s,
                 (long long)val_small(by));
            PUSH(got[0]);
            i += 2;
            continue;
        }
        const bool main_cell = op->kind == OP_MAIN_GET || op->kind == OP_MAIN_SET;
        if (g->fast && main_cell && in[pops - 1].kind != LITERAL && (g->ranges ? !ranges_no_sum(g->ranges, i) : program_uses(p, OP_MAIN_ADD)))
            line(g, i, "f_main_now(%s);", expr(in[pops - 1]).s);
        /* Where the divisor is a power of two, the other number may have lost its high
         * bits, and be below 0 for that. */
        const bool power = in[1].kind == NUMBER && in[1].n > 0 && (in[1].n & (in[1].n - 1)) == 0;
        bool natural = g->fast && (op->kind == OP_DIV || op->kind == OP_MOD) && in[0].kind != LITERAL && !power &&
                       in[1].kind != LITERAL && ranges_fact(g->ranges, i, FACT_ABOVE);
        const Nearness near = g->fast && op->kind == OP_MOD && in[0].kind != LITERAL && in[1].kind == NUMBER ? ranges_near(g->ranges, i) : FAR;
        if (near == NEAR) {
            line(g, i, "%s = %s;", expr(got[0]).s, expr(in[0]).s);
        } else if (near) {
            line(g, i, "%s = f_mod_%s(%s, INT64_C(%lld));", expr(got[0]).s, near_name(near), expr(in[0]).s, (long long)in[1].n);
        } else if (natural && (in[1].kind != NUMBER || ranges_fact(g->ranges, i, FACT_NATURAL))) {
            line(g, i, "%s = u_%s%s(%s, %s);", expr(got[0]).s, name, ranges_fact(g->ranges, i, FACT_NATURAL) ? "_natural" : "",
                 expr(in[0]).s, expr(in[1]).s);
        } else if (g->fast && (op->kind == OP_DIV || op->kind == OP_MOD) && in[0].kind != LITERAL &&
            in[1].kind == NUMBER && in[1].n > 0) {
            line(g, i, "%s = f_%s_by(%s, INT64_C(%lld));", expr(got[0]).s, name, expr(in[0]).s, (long long)in[1].n);
        } else if (g->fast && op->kind == OP_WHERE && sure(g, i, NO_OVERFLOW)) {
            line(g, i, "%s = val_of_small(mp);", expr(got[0]).s);
        } else if (g->fast && (op->kind == OP_ADD || op->kind == OP_SUB || op->kind == OP_MUL) && in[0].kind != LITERAL &&
                   in[1].kind != LITERAL && (low || sure(g, i, NO_OVERFLOW))) {
            line(g, i, "%s = %c_%s(%s, %s);", expr(got[0]).s, low || g->choosing ? 'l' : 'u', name, expr(in[0]).s, expr(in[1]).s);
        } else if (g->fast && op->kind == OP_NEG && in[0].kind != LITERAL && (low || sure(g, i, NO_OVERFLOW))) {
            line(g, i, "%s = %c_negate(%s);", expr(got[0]).s, low || g->choosing ? 'l' : 'u', expr(in[0]).s);
        } else if (g->fast && (op->kind == OP_EQ || op->kind == OP_LT || op->kind == OP_GT || is_bits(op->kind)) &&
                   in[0].kind != LITERAL && in[1].kind != LITERAL) {
            line(g, i, "f_%s(%s, %s, &%s);", name, expr(in[0]).s, expr(in[1]).s, expr(got[0]).s);
        } else if (g->fast && op->kind == OP_NOT && in[0].kind != LITERAL) {
            line(g, i, "f_not(%s, &%s);", expr(in[0]).s, expr(got[0]).s);
        } else if (g->fast && op->kind == OP_RAND && in[0].kind != LITERAL && g->ranges && ranges_fact(g->ranges, i, FACT_ABOVE)) {
            line(g, i, "%s = u_random(%s);", expr(got[0]).s, expr(in[0]).s);
        } else if (g->fast && op->kind == OP_WHERE) {
            line(g, i, "FAST(%s, f_where(mp, &x_), %s);", expr(got[0]).s, slow(g, &was, i, false).s);
        } else if (g->fast && main_cell && in[0].kind != LITERAL && in[pops - 1].kind != LITERAL &&
                   sure(g, i, IS_SMALL) && sure(g, i, IN_WINDOW)) {
            if (pushes) line(g, i, "%s = u_main_get(%s);", expr(got[0]).s, expr(in[0]).s);
            else line(g, i, "u_main_set(%s, %s);", expr(in[0]).s, expr(in[1]).s);
        } else if (g->fast && has_fast(op->kind)) {
            char function[32];
            snprintf(function, sizeof function, "f_%s", name);
            fast_op(g, i, &was, function, in, pops, got, pushes);
        } else if (g->fast) {
            line(g, i, "goto %s;", slow(g, &was, i, false).s);
        } else if (op->kind == OP_WHERE) {
            line(g, i, "%s = val_from_i64(mp);", expr(got[0]).s);
        } else if (op->kind == OP_NOT) {
            line(g, i, "%s = r_not(%s);", expr(got[0]).s, expr(in[0]).s);
        } else if (op->kind == OP_NEG) {
            line(g, i, "%s = r_negate(%u, %s);", expr(got[0]).s, at, expr(in[0]).s);
        } else if (is_math(op->kind)) {
            line(g, i, "%s = r_%s(%u, %s, %s);", expr(got[0]).s, name, at, expr(in[0]).s, expr(in[1]).s);
        } else if (op->kind >= OP_JOIN && op->kind <= OP_PREPEND && op->kind != OP_TO_INT) {
            char rest[16] = "";
            if (pushes > 1) snprintf(rest, sizeof rest, ", &%s", expr(got[0]).s);
            line(g, i, "%s = r_%s(%u, %s%s%s%s);", expr(got[pushes - 1]).s, name, at, expr(in[0]).s,
                 pops > 1 ? ", " : "", pops > 1 ? expr(in[1]).s : "", rest);
        } else {
            /* Input and output get their values over the stack, which
             * costs little next to what they do. */
            for (int j = 0; j < pops; j++) line(g, i, "r_push(%u, %s);", at, expr(in[j]).s);
            if (uses_cell) line(g, i, "R.mp = mp;");
            line(g, i, "%s(%u, %s);", reads_input(op->kind) ? "READ" : "OP", at, op_call(p, g->ranges, i).s);
            if (op->kind == OP_MOVE_CELL) line(g, i, "mp = R.mp;"), mp_lost(h);
            for (int j = pushes; j-- > 0;) line(g, i, "%s = r_pop();", expr(got[j]).s);
        }
        for (int j = 0; j < pushes; j++) PUSH(got[j]);
        if (!has_fast(op->kind)) go_back(g, h, i, true);
    }
    return GOES_ON;
#undef WANT
#undef PUSH
}

/* ------------------------------------------------------------------ */
/* What each block does to the stack                                   */
/* ------------------------------------------------------------------ */

/* Walks through block n and updates its effect. Returns true if it changed. */
static bool look_at(Gen *g, uint32_t n) {
    Effect *e = &g->effect[n], was = *e;
    if (was.kind == UNKNOWN) return false;
    const Block *b = &g->p->blocks[n - 1];
    Held h = {.n = 0};
    g->block = n;
    g->from = b->open + 1;
    g->to = b->close;
    g->below = 0;
    g->nest = 0;
    g->copied = 0;
    g->moves = g->tape = g->reads = false;
    unwrite(g, 0);
    Way way = walk(g, &h, g->from, g->to, true);
    if (way == ENDS) return false;
    e->moves |= g->moves;
    e->tape |= g->tape;
    e->reads |= g->reads;
    int takes = g->below, leaves = h.n;
    if (way == LOST) {
        e->kind = UNKNOWN;
    } else if (was.kind == KNOWN) {
        if (leaves - takes != was.leaves - was.takes) e->kind = UNKNOWN;
        else if (takes > was.takes) e->takes = takes, e->leaves = leaves;
    } else {
        e->kind = KNOWN, e->takes = takes, e->leaves = leaves;
    }
    if (e->takes > MAX_TAKES || e->leaves > MAX_LEAVES) e->kind = UNKNOWN;
    return e->kind != was.kind || e->takes != was.takes ||
           e->moves != was.moves || e->tape != was.tape || e->reads != was.reads;
}

static void find_effects(Gen *g) {
    uint32_t nblocks = g->p->nblocks;
    int *calls = calloc((size_t)nblocks + 1, sizeof *calls);
    if (!calls) ppmp_fatal("out of memory");
    for (bool again = true; again;) {
        for (bool changed = true; changed;) {
            changed = false;
            /* Later blocks first, since blocks mostly use the ones inside them. */
            for (uint32_t n = nblocks; n > 0; n--) changed |= look_at(g, n);
        }
        again = false;
        for (uint32_t n = 1; n <= nblocks; n++)
            if (g->effect[n].kind == NEVER) g->effect[n].kind = UNKNOWN, again = true;
        if (again) continue;

        /* A call in last place must not use up the C stack, however often it
         * happens. That holds for a block that ends by calling itself, which
         * becomes a loop, but not for blocks that take turns calling each
         * other. Take away the blocks that end in no call to a remaining one
         * until only those in a circle, or leading to one, are left. */
        g->tails_cap = 64;
        g->tails = malloc(g->tails_cap * sizeof *g->tails);
        if (!g->tails) ppmp_fatal("out of memory");
        g->ntails = 0;
        for (uint32_t n = 1; n <= nblocks; n++) look_at(g, n);
        memset(calls, 0, ((size_t)nblocks + 1) * sizeof *calls);
        for (size_t i = 0; i < g->ntails; i++) calls[g->tails[i][0]]++;
        for (bool taken = true; taken;) {
            taken = false;
            for (size_t i = 0; i < g->ntails; i++) {
                uint32_t *t = g->tails[i];
                if (t[0] && !calls[t[1]]) calls[t[0]]--, t[0] = 0, taken = true;
            }
        }
        for (uint32_t n = 1; n <= nblocks; n++)
            if (calls[n]) g->effect[n].kind = UNKNOWN, again = true;
        free(g->tails);
        g->tails = NULL;
    }
    free(calls);
}

/* Has src/ranges.c look at the program. It may find that a call through a cell
 * always calls the same block. Then more blocks have a known effect, and with
 * that it can find out more. */
static void find_ranges(Gen *g) {
    const Program *p = g->p;
    BlockEffect *effect = calloc((size_t)p->nblocks + 1, sizeof *effect);
    if (!effect) ppmp_fatal("out of memory");
    for (int turn = 0;; turn++) {
        for (uint32_t b = 1; b <= p->nblocks; b++) {
            Effect e = g->effect[b];
            effect[b] = (BlockEffect){e.kind == KNOWN, e.takes, e.leaves, e.moves, e.tape};
        }
        if (g->ranges) ranges_free(g->ranges);
        g->ranges = ranges_find(p, effect, g->start);
        bool more = false;
        for (uint32_t i = 1; i < p->nops && turn < 4; i++) {
            if (p->ops[i].kind != OP_CALL || g->target[i] || !ranges_target(g->ranges, i)) continue;
            g->target[i] = ranges_target(g->ranges, i);
            more |= p->ops[i - 1].kind != OP_PUSH && p->ops[i - 1].kind != OP_RETURN;
        }
        if (!more) break;
        memset(g->effect, 0, ((size_t)p->nblocks + 1) * sizeof *g->effect);
        find_effects(g);
    }
    free(effect);
}

/* The number that operation i pushes, or -1. */
static int64_t pushed(const Program *p, uint32_t i) {
    if (p->ops[i].kind != OP_PUSH) return -1;
    Val v = p->lits[p->ops[i].arg];
    return val_is_small(v) ? val_small(v) : -1;
}

/* Blocks get names by being put in cells, as in {...}5ts, and are called with
 * 5tg@. Where only one block is put in a cell that way, a call through that
 * cell most likely calls it. The program still checks that it does. */
static void find_likely(Gen *g) {
    const Program *p = g->p;
    struct Name { int64_t cell; uint32_t block; } *names = calloc((size_t)p->nblocks + 1, sizeof *names);
    g->likely = calloc((size_t)p->nops + 1, sizeof *g->likely);
    if (!names || !g->likely) ppmp_fatal("out of memory");
    size_t n = 0;
    for (uint32_t b = 1; b <= p->nblocks && n < 1000; b++) {
        uint32_t i = p->blocks[b - 1].close;
        if (i + 3 >= p->nops || p->ops[i + 2].kind != OP_GOTO || p->ops[i + 3].kind != OP_SET) continue;
        int64_t cell = pushed(p, i + 1);
        if (cell < 0) continue;
        size_t k = 0;
        while (k < n && names[k].cell != cell) k++;
        if (k == n) names[n++] = (struct Name){cell, b};
        else names[k].block = 0;
    }
    for (uint32_t i = 3; i < p->nops && n; i++) {
        if (p->ops[i].kind != OP_CALL || p->ops[i - 1].kind != OP_GET || p->ops[i - 2].kind != OP_GOTO) continue;
        int64_t cell = pushed(p, i - 3);
        for (size_t k = 0; k < n && cell >= 0; k++)
            if (names[k].cell == cell) g->likely[i] = names[k].block;
    }
    free(names);
}

/* Goes through the whole program for what it puts in cells with a fixed number. */
static void find_names(Gen *g) {
    const Program *p = g->p;
    g->names = calloc((size_t)p->nblocks + 1002, sizeof *g->names);
    Effect *effects = g->effect;
    g->effect = calloc((size_t)p->nblocks + 1, sizeof *g->effect);
    if (!g->names || !g->effect) ppmp_fatal("out of memory");
    for (uint32_t n = 1; n <= p->nblocks; n++) g->effect[n].kind = UNKNOWN;
    g->collect = true;
    for (uint32_t k = 0; k <= 2 * p->nblocks + 1; k++) { /* twice, since names can be used before they are given */
        uint32_t n = k % (p->nblocks + 1);
        Held h = {.n = 0};
        g->block = n;
        g->from = n ? p->blocks[n - 1].open + 1 : 0;
        g->to = n ? p->blocks[n - 1].close : p->nops;
        g->nest = g->inside = 0;
        g->regs = g->sure = false;
        g->copied = 0;
        unwrite(g, 0);
        walk(g, &h, g->from, g->to, false);
    }
    g->collect = false;
    free(g->effect);
    g->effect = effects;
}

/* A block that is not called where it stands is mostly called through a cell or
 * as an argument. If enough of those do the same to the stack, that is what the
 * fast version expects of a call to a computed block. */
static void find_guess(Gen *g) {
    int votes[MAX_LEAVES + MAX_TAKES + 1] = {0}, best = -1;
    const Program *p = g->p;
    for (uint32_t n = 1; n <= p->nblocks; n++) {
        const Effect *e = &g->effect[n];
        uint32_t next = p->blocks[n - 1].close + 1;
        uint8_t kind = next < p->nops ? p->ops[next].kind : OP_DROP;
        bool here = kind == OP_CALL || kind == OP_IF || kind == OP_IF_ELSE || kind == OP_BLOCK || kind == OP_DROP;
        if (e->kind != KNOWN || here) continue;
        int change = e->leaves - e->takes + MAX_TAKES;
        votes[change]++;
        if (best < 0 || votes[change] > votes[best]) best = change;
    }
    if (best < 0) return;
    g->guess.kind = KNOWN;
    for (uint32_t n = 1; n <= p->nblocks; n++) {
        const Effect *e = &g->effect[n];
        if (e->kind != KNOWN || e->leaves - e->takes + MAX_TAKES != best) continue;
        if (e->takes > g->guess.takes) g->guess.takes = e->takes;
        g->guess.moves |= e->moves;
        g->guess.tape |= e->tape;
        g->guess.reads |= e->reads;
    }
    g->guess.leaves = g->guess.takes + best - MAX_TAKES;
    if (g->guess.leaves > MAX_LEAVES) g->guess.kind = UNKNOWN;
}

/* What the program counts on for each computed call. The blocks that do the
 * same to the height of the stack are a class, and a call gets the class that
 * most of the blocks have that look like they are meant for it. */
static void find_classes(Gen *g) {
    const Program *p = g->p;
    g->ncands = 0;
    memset(g->classes, 0, sizeof g->classes);
    for (uint32_t n = 1; n <= p->nblocks; n++) {
        const Effect *e = &g->effect[n];
        uint32_t next = p->blocks[n - 1].close + 1;
        uint8_t kind = next < p->nops ? p->ops[next].kind : OP_DROP;
        bool here = kind == OP_CALL || kind == OP_IF || kind == OP_IF_ELSE || kind == OP_DROP ||
                    (kind == OP_BLOCK && p->blocks[p->ops[next].arg - 1].close + 1 < p->nops &&
                     p->ops[p->blocks[p->ops[next].arg - 1].close + 1].kind == OP_IF_ELSE);
        if (here) continue;
        g->cands[g->ncands++] = n;
        if (e->kind != KNOWN) continue;
        Effect *c = &g->classes[e->leaves - e->takes + MAX_TAKES];
        c->kind = KNOWN;
        if (e->takes > c->takes) c->takes = e->takes;
        c->moves |= e->moves;
        c->tape |= e->tape;
        c->reads |= e->reads;
    }
    for (int i = 0; i < CLASSES; i++) {
        Effect *c = &g->classes[i];
        c->leaves = c->takes + i - MAX_TAKES;
        if (c->leaves > MAX_LEAVES) c->kind = UNKNOWN;
    }
    for (uint32_t i = 0; i < p->nops; i++) {
        Site *s = &g->sites[i];
        *s = (Site){-1, -1, true};
        if (p->ops[i].kind != OP_CALL && p->ops[i].kind != OP_IF && p->ops[i].kind != OP_IF_ELSE) continue;
        if (i > 3 && p->ops[i - 1].kind == OP_GET && p->ops[i - 2].kind == OP_GOTO) {
            /* As in `20+tg@`: a table of blocks from cell 20 on. */
            if (p->ops[i - 3].kind == OP_ADD) s->table = pushed(p, i - 4);
            s->given = pushed(p, i - 3) >= 0; /* a variable, since it is not a name */
        } else if (i && p->ops[i - 1].kind == OP_GET) {
            s->given = false;
        }
        int votes[CLASSES] = {0}, all = 0, best = 0;
        for (uint32_t k = 0; k < g->ncands; k++) {
            const Effect *e = &g->effect[g->cands[k]];
            if (!likely_at(g, i, g->cands[k])) continue;
            all++;
            if (e->kind == KNOWN) votes[e->leaves - e->takes + MAX_TAKES]++;
        }
        for (int c = 1; c < CLASSES; c++)
            if (votes[c] > votes[best]) best = c;
        if (votes[best] * 3 >= all * 2 && (s->table < 0 || votes[best] == all) && all && g->classes[best].kind == KNOWN)
            s->class = best;
        if (votes[best] == all || s->table >= 0) continue;

        /* In a loop, the right one is one that every pass can do. */
        uint32_t loop = i;
        while (loop > 0 && !((p->ops[loop].kind == OP_LOOP || p->ops[loop].kind == OP_MLOOP) && p->ops[loop].arg > i)) loop--;
        if (p->ops[loop].kind != OP_LOOP && p->ops[loop].kind != OP_MLOOP) continue;
        while (votes[best] > 0) {
            Gen dry = *g;
            dry.block = 0;
            dry.from = 0;
            dry.to = p->nops;
            dry.nest = dry.copied = 0;
            Held h = {.n = 0};
            s->class = g->classes[best].kind == KNOWN ? best : -1;
            Way way = known(&dry, &h, loop, false, false);
            unwrite(&dry, 0);
            if (way == GOES_ON) break;
            votes[best] = 0;
            for (int c = 0; c < CLASSES; c++)
                if (votes[c] > votes[best]) best = c;
            s->class = -1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Functions                                                           */
/* ------------------------------------------------------------------ */

static void result_type(FILE *out, Effect e) {
    if (e.leaves > 1) fprintf(out, "Val%d", e.leaves);
    else fputs(e.leaves ? "Val" : "void", out);
}
static void head_of(FILE *out, char letter, uint32_t n, Effect e) {
    fputs("static ", out);
    result_type(out, e);
    fprintf(out, " %c%u(uint32_t depth, int64_t mp", letter, (unsigned)n);
    for (int i = 0; i < e.takes; i++) fprintf(out, ", Val v%d", i);
    fputs(")", out);
}

/* The table of the blocks that do what the guess says. One that takes fewer
 * values than others gets a function gN, which passes on the rest. */
static void emit_guesses(const Gen *g, FILE *out, Effect guess, const char *name) {
    if (guess.kind != KNOWN) return;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {
            fputs("\nstatic ", out);
            result_type(out, guess);
            fprintf(out, " (*const %s[NBLOCKS + 1])(uint32_t, int64_t", name);
            for (int i = 0; i < guess.takes; i++) fputs(", Val", out);
            fputs(") = {\n    0,", out);
        }
        for (uint32_t n = 1; n <= g->p->nblocks; n++) {
            Effect e = g->effect[n];
            int rest = guess.takes - e.takes;
            bool good = fits(g, guess, n);
            if (pass) {
                if (good) fprintf(out, " %c%u,", rest ? 'g' : 'r', (unsigned)n);
                else fputs(" 0,", out);
                continue;
            }
            if (!good || !rest) continue;
            head_of(out, 'g', n, guess);
            fputs(" {\n    ", out);
            if (guess.leaves > 1) fprintf(out, "Val%d all;\n    ", guess.leaves);
            if (e.leaves) result_type(out, e), fputs(" got = ", out);
            fprintf(out, "r%u(depth, mp", (unsigned)n);
            for (int i = rest; i < guess.takes; i++) fprintf(out, ", v%d", i);
            fputs(");\n", out);
            for (int i = 0; i < guess.leaves; i++) {
                fprintf(out, guess.leaves > 1 ? "    all.v[%d] = " : "    return ", i);
                if (i < rest) fprintf(out, "v%d;\n", i);
                else if (e.leaves > 1) fprintf(out, "got.v[%d];\n", i - rest);
                else fputs("got;\n", out);
            }
            fputs(guess.leaves > 1 ? "    return all;\n}\n" : "}\n", out);
        }
    }
    fputs("\n};\n", out);
}

/* Writes the operations from..to-1 in the fast or the slow version. */
static void emit_version(Gen *g, bool fast, uint32_t from, uint32_t to) {
    Effect e = g->regs ? g->effect[g->block] : (Effect){KNOWN, 0, 0, true, true, true};
    Held h = {.n = e.takes, .mp = {.framed = g->block != 0}};
    g->fast = fast;
    g->copied = 0;
    g->nodes = 0;
    g->weight = 1;
    for (int i = 0; i < e.takes; i++) {
        h.v[i] = item(IN_VAR, i, from - 1, mark_of(from - 1, AT_START, i));
        h.v[i] = typed_var(g, h.v[i], marked(g, from - 1, AT_START, i));
        if (h.v[i].kind == IN_VAR) h.v[i] = with_node(g, h.v[i], new_node(g));
        if_bare(g, h.v[i], COST);
        if (fast) g->params[i] = h.v[i];
    }
    if (!g->block && g->start) {
        /* What restore() leaves out: the C compiler does more with numbers it sees. */
        const Rt *rt = &g->start->in.rt;
        for (size_t i = start_on_stack(g->start); i < rt->sp; i++) h.v[h.n++] = item(NUMBER, val_small(rt->stack[i]), from, 0);
        mp_to(&h, rt->mp);
    }
    g->inside = g->nest = 0;
    g->weight = 1;
    g->sure = g->regs;
    g->from = from;
    g->to = to;
    unwrite(g, 0);
    if (walk(g, &h, from, to, g->block != 0) != GOES_ON) return;

    uint32_t end = to < g->p->nops ? to : to - 1;
    leave_cell(g, &h, end);
    if (!g->regs) {
        flush(g, &h, end);
        stack_out(g, end);
        line(g, end, g->block ? "R.mp = mp; return 0;" : "return;");
        return;
    }
    if (e.moves) line(g, end, "R.mp = mp;");
    if (h.n < 2) {
        line(g, end, "return %s;", h.n ? expr(h.v[0]).s : "");
        return;
    }
    line(g, end, "{ Val%d all;", h.n);
    for (int i = 0; i < h.n; i++) line(g, end, "all.v[%d] = %s;", i, expr(h.v[i]).s);
    line(g, end, "return all; }");
}

/* True if the values that the function takes need no test. */
static bool takes_all(Gen *g, uint32_t from, int takes) {
    for (int i = 0; i < takes; i++)
        if (marked(g, from - 1, AT_START, i) != IN_VAR) return false;
    g->fast = true;
    return !takes || (g->block && sure(g, g->p->blocks[g->block - 1].open, ALL_SMALL));
}

/* When the fast version has been written: can the slow one be a function of its
 * own? The C compiler then sees how small the fast one is, and writes it right
 * where it is called, or at least needs fewer registers. */
static bool splits(Gen *g, uint32_t from, int takes) {
    if (!g->regs || g->framed) return false;
    g->deep = !g->nexits && takes_all(g, from, takes);
    return g->deep || !g->again;
}

/* In a program with threads each tape has a kind of cell of its own, and a function runs
 * either on the main tape or on those of threads, or the two have the same. This says so,
 * see CELLS_HERE in src/rt/regs.h. */
static void emit_cells(Gen *g, FILE *out, bool thread) {
    if (!g->threads || g->cells == 1 + thread) return;
    g->cells = 1 + thread;
    const char *whose = thread ? "THREAD" : "MAIN", *type = thread ? "NearThread" : "NearMain";
    fprintf(out, "\n#undef CELLS_HERE\n#undef Near\n#define CELLS_HERE CELLS_%s\n#define Near %s\n", whose, type);
}
/* Do only threads run what is from `from` to `to`? */
static bool in_threads(const Gen *g, uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to; i++) {
        const uint8_t kind = g->p->ops[i].kind;
        if (kind == OP_BLOCK) i = g->p->blocks[g->p->ops[i].arg - 1].close; /* another function */
        else if (ranges_cells_at(g->ranges, i) != ranges_cells(g->ranges, false)) return true;
    }
    return false;
}

/* The variables that hold what is on the stack, from the first so many on. */
static void emit_held(const Gen *g, FILE *out, int from) {
    for (int i = from; i < g->vars; i++) fprintf(out, "    Val v%d;\n", i);
    for (int i = 0; i < 64; i++)
        if (g->text_vars >> i & 1) fprintf(out, "    Text t%d;\n", i);
    for (int i = 0; i < 64; i++)
        if (g->wide_vars >> i & 1) fprintf(out, "    Wide n%d;\n", i);
    for (int i = 0; i < 64; i++)
        if (g->bare_vars >> i & 1) fprintf(out, "    int64_t i%d;\n", i);
}
/* The start of a function, up to its first operation. */
static void emit_variables(Gen *g, FILE *out, int takes, const char *more_vars, size_t more_len) {
    fputs(" {\n    uint32_t t = 0;\n    bool again = false;\n", out);
    fwrite(more_vars, 1, more_len, out);
    if (!g->block) fputs("    const uint32_t depth = 0;\n", out);
    else if (!g->regs) fputs("    const uint32_t depth = R.depth;\n", out);
    if (!g->regs) fputs("    int64_t mp = R.mp;\n", out);
    fputs("    Val cell;\n", out);
    emit_held(g, out, takes);
    /* The fast version has no tests for too many nested calls. */
    /* A window that was made larger at the start stays where it is. */
    g->opens |= g->wide || g->near;
    if (g->wide || g->near || g->framed) fprintf(out, "    Near *%scell0 = R.tape.cell0;\n", g->framed ? "" : "const ");
    if (g->within) fputs("    uint32_t within = R.tape.nleast;\n", out);
    if (g->framed) fprintf(out, "    enum { FRAME_LOW = %lld, FRAME_HIGH = %lld };\n", (long long)g->frame_low, (long long)g->frame_high);
    /* The program itself has the test always. It runs only once, and knowing that the
     * fast version comes first makes C compilers take its loops apart. */
    const bool may_fail = g->wide && (!g->block || g->unsure);
    if (g->ranges && ranges_depth(g->ranges, g->block) <= PPMP_MAX_DEPTH - g->deepest) {
        fprintf(out, "    const bool shallow = %s;\n", may_fail ? "u_deepest > 0" : "true");
        fprintf(out, "    SURE(depth <= %d);\n", (int)ranges_depth(g->ranges, g->block));
    } else if (may_fail) fprintf(out, "    const bool shallow = depth + %d < u_deepest;\n", g->deepest);
    else fprintf(out, "    const bool shallow = depth <= PPMP_MAX_DEPTH - %d;\n", g->deepest);
    if (!g->regs) fprintf(out, "    enum { STACKED = %d };\n    Val *sp, *bot, *lim;\n", g->stacked);
}

/* Writes the fast version for nobody, to find out which numbers are best bare. */
static void weigh(Gen *g, uint32_t from, uint32_t to) {
    FILE *out = g->out;
    uint32_t (*tails)[2] = g->tails;
    char *text = NULL;
    size_t len = 0;
    g->out = open_memstream(&text, &len);
    if (!g->out) ppmp_fatal("out of memory");
    g->tails = NULL;
    g->nlinks = 0;
    g->weighing = true;
    emit_version(g, true, from, to);
    g->weighing = g->again = false;
    forget_exits(g, from, to);
    if (fclose(g->out)) ppmp_fatal("out of memory");
    free(text);
    g->out = out;
    g->tails = tails;
    choose_bare(g);
}

/* Writes the body of a function. The variables come first, so the rest is kept
 * until their number is known. */
static void emit_body(Gen *g, FILE *out, const char *head, uint32_t from, uint32_t to) {
    int takes = g->regs ? g->effect[g->block].takes : 0;
    Item params[MAX_TAKES];
    for (int i = 0; i < takes; i++) params[i] = item(IN_VAR, i, from, 0);
    char *text = NULL, *sweeps = NULL, *more_vars = NULL;
    size_t len = 0, fast_len = 0, slow_len = 0, sweeps_len = 0, more_len = 0;
    int split = 0;
    size_t *left = NULL, nleft = 0; /* the places that the exits go to */
    bool done = false;
    if (from == to && !g->block) { /* there is no program */
        fprintf(out, "%s {}\n", head);
        return;
    }
    for (g->guessing = true; !done; g->guessing = false) {
        free(text);
        free(sweeps);
        free(more_vars);
        g->out = open_memstream(&text, &len);
        g->sweeps = open_memstream(&sweeps, &sweeps_len);
        g->more_vars = open_memstream(&more_vars, &more_len);
        if (!g->out || !g->sweeps || !g->more_vars) ppmp_fatal("out of memory");
        g->depth = 1;
        g->vars = takes;
        g->deepest = 0;
        g->text_vars = g->wide_vars = g->bare_vars = 0;
        g->wide = g->near = g->unsure = g->within = g->framed = g->again = g->split = g->deep = g->rests = false;
        if (to - from <= MAX_TWICE) {
            learn_texts(g, from, to);
            weigh(g, from, to);
            g->stacked = g->wide = g->near = g->unsure = g->within = g->framed = false;
            emit_version(g, true, from, to);
            g->split = splits(g, from, takes);
        }
        if (fflush(g->out)) ppmp_fatal("out of memory");
        fast_len = len;
        g->depth = 1;
        emit_version(g, false, from, to);
        if (fflush(g->out)) ppmp_fatal("out of memory");
        slow_len = len;
        split = split_takes(g, takes);
        if (g->split && split > SPLIT_MOST) g->rests = true;
        if (!g->split) fputs("\n    /* From the first to the second. */\n", g->out);
        g->depth = 1;
        done = write_exits(g, split);
        write_backs(g);
        free(left);
        nleft = g->nexits;
        left = calloc(nleft + 1, sizeof *left);
        if (!left) ppmp_fatal("out of memory");
        for (size_t i = 0; i < nleft; i++) left[i] = g->exits[i].place;
        forget_exits(g, from, to);
        if (fclose(g->out) || fclose(g->sweeps) || fclose(g->more_vars)) ppmp_fatal("out of memory");
        g->out = NULL;
        if (!done && !g->guessing) ppmp_fatal("ppmp build lost its way, which is a bug in ppmp");
    }

    emit_cells(g, out, in_threads(g, from, to));
    fwrite(sweeps, 1, sweeps_len, out);
    if (g->split) {
        if (g->rests) {
            fputs("typedef struct {\n    size_t place;\n    int64_t mp;\n    Val cell;\n", out);
            emit_held(g, out, 0);
            fprintf(out, "} Rest%u;\n", (unsigned)g->block);
        }
        fprintf(out, "__attribute__((noinline)) static %s slow%u(uint32_t depth, int64_t mp, uint32_t place", returns_as(&g->effect[g->block]).s, (unsigned)g->block);
        const int few = split < SPLIT_MOST ? split : SPLIT_MOST;
        for (int i = 0; i < few; i++) fprintf(out, ", Val v%d", i);
        if (g->rests) fprintf(out, ", Rest%u *rest", (unsigned)g->block);
        fputs(")", out);
        emit_variables(g, out, few, more_vars, more_len);
        for (int i = few; i < split; i++) fprintf(out, "    v%d = rest->v%d;\n", i, i);
        fputs("    switch (place) {\n", out);
        for (size_t i = 0; i < nleft; i++) {
            bool seen = false; /* there are not many */
            for (size_t k = 0; k < i && !seen; k++) seen = left[k] == left[i];
            if (!seen) fprintf(out, "    case %zu: goto s%zu;\n", left[i] + 1, left[i]);
        }
        fputs("    default: break;\n    }\ntop:;\n", out);
        fwrite(text + fast_len, 1, slow_len - fast_len, out);
        /* The fast version gets there through a cold function, which tells the C compiler that
         * it seldom does. The slow one is not cold itself, since that would make it smaller
         * and slower. */
        const Expr type = returns_as(&g->effect[g->block]);
        fprintf(out, "}\n__attribute__((noinline, cold)) static %s away%u(uint32_t depth, int64_t mp, uint32_t place", type.s, (unsigned)g->block);
        for (int i = 0; i < few; i++) fprintf(out, ", Val v%d", i);
        if (g->rests) fprintf(out, ", Rest%u *rest", (unsigned)g->block);
        fprintf(out, ") {\n    %sslow%u(depth, mp, place", g->effect[g->block].leaves ? "return " : "", (unsigned)g->block);
        for (int i = 0; i < few; i++) fprintf(out, ", v%d", i);
        fprintf(out, "%s);\n}\n\ninline ", g->rests ? ", rest" : "");
    }
    free(left);
    fputs(head, out);
    emit_variables(g, out, takes, more_vars, more_len);
    if (g->split && g->rests) {
        const Effect *e = &g->effect[g->block];
        fprintf(out, "    Rest%u rest;\n", (unsigned)g->block);
        if (e->leaves) fprintf(out, "    %s got;\n", returns_as(e).s);
    }
    int small = 0;
    g->fast = true;
    fputs("top:;\n    if (RARELY(!(shallow", out);
    for (int i = 0; i < takes; i++) {
        int kind = marked(g, from - 1, AT_START, i);
        if (kind != IN_VAR) fprintf(out, " && %c_fits(v%d)", letter_of(kind), i);
        else params[small++] = params[i];
    }
    if (g->block && sure(g, g->p->blocks[g->block - 1].open, ALL_SMALL)) small = 0;
    fprintf(out, " && (%s)))) ", all_small(params, small).s);
    if (g->split) {
        char all[SPLIT_MOST * 12 + 1] = "";
        for (int i = 0, n = 0; i < split && i < SPLIT_MOST; i++) n += snprintf(all + n, sizeof all - (size_t)n, i < takes ? ", v%d" : ", VAL_ZERO", i);
        fputs("{\n", out);
        for (int i = SPLIT_MOST; i < split; i++) fprintf(out, i < takes ? "        rest.v%d = v%d;\n" : "        rest.v%d = VAL_ZERO;\n", i, i);
        g->out = out;
        g->depth = 2;
        go_slow(g, from, 0, all);
        g->out = NULL;
        fputs("    }\n", out);
    } else {
        fputs("goto slow;\n", out);
    }
    Item params_as[MAX_TAKES];
    for (int i = 0; i < takes; i++) {
        int kind = marked(g, from - 1, AT_START, i);
        params_as[i] = item(kind, i, from, 0);
        if (kind == IN_VAR && to - from <= MAX_TWICE) params_as[i] = g->params[i];
        if (params_as[i].bare) fprintf(out, "    i%d = val_small(v%d);\n", i, i);
        if (kind != IN_VAR) fprintf(out, "    %c%d = %c_of(v%d);\n", letter_of(kind), i, letter_of(kind), i);
    }
    fputs("fast:;\n", out);
    if (g->framed) {
        fputs("    if (RARELY(!f_frame(mp, FRAME_LOW, FRAME_HIGH, &cell0))) {\n", out);
        for (int i = 0; i < takes; i++) {
            Item it = params_as[i];
            if (it.kind != IN_VAR || it.bare) fprintf(out, "        v%d = %s;\n", i, expr(it).s);
        }
        fputs("        goto slow;\n    }\n", out);
    }
    if (!g->regs) fputs("    L_IN();\n", out);
    from -= from > 0;
    memset(g->marks + (size_t)from * MARKS * 2, 0, (size_t)(to - from) * MARKS * 2 * sizeof *g->marks);
    fwrite(text, 1, fast_len, out);
    if (!g->split) {
        fputs("\n    /* The same for all values. */\nslow:;\n", out);
        fwrite(text + fast_len, 1, slow_len - fast_len, out);
    }
    fwrite(text + slow_len, 1, len - slow_len, out);
    fputs("}\n", out);
    free(text);
    free(sweeps);
    free(more_vars);
}

/* bN works on the stack in memory. For a block with a known effect it only
 * hands the values over to rN. */
static void emit_block(Gen *g, FILE *out, uint32_t n) {
    const Program *p = g->p;
    const Block *b = &p->blocks[n - 1];
    Effect e = g->effect[n];
    unsigned line_no = (unsigned)p->ops[b->open].line, col = (unsigned)p->ops[b->open].col;
    g->block = n;
    fprintf(out, "\n/* The block at %u:%u. */\n", line_no, col);
    if (e.kind != KNOWN) {
        char head[48];
        snprintf(head, sizeof head, "static uint32_t b%u(void)", (unsigned)n);
        g->regs = false;
        emit_body(g, out, head, b->open + 1, b->close);
        return;
    }
    char *head = NULL;
    size_t len = 0;
    FILE *head_out = open_memstream(&head, &len);
    if (!head_out) ppmp_fatal("out of memory");
    head_of(head_out, 'r', n, e);
    if (fclose(head_out)) ppmp_fatal("out of memory");
    g->regs = true;
    emit_body(g, out, head, b->open + 1, b->close);
    free(head);

    fprintf(out, "static uint32_t b%u(void) {\n", (unsigned)n);
    fputs("    uint32_t t = 0;\n    bool again = false;\n", out);
    if (e.takes) fprintf(out, "    if (R.sp < %d) {\n", e.takes);
    if (e.takes) emit_plain(p, g->ranges, g->wides, out, 2, b->open + 1, b->close, true);
    if (e.takes) fputs("        return 0;\n    }\n", out);
    for (int i = e.takes; i-- > 0;) fprintf(out, "    Val v%d = r_pop();\n", i);
    fputs("    ", out);
    if (e.leaves == 1) fputs("Val all = ", out);
    if (e.leaves > 1) fprintf(out, "Val%d all = ", e.leaves);
    fprintf(out, "r%u(R.depth, R.mp", (unsigned)n);
    for (int i = 0; i < e.takes; i++) fprintf(out, ", v%d", i);
    fputs(");\n", out);
    if (e.leaves == 1) fprintf(out, "    r_push(%u, all);\n", (unsigned)b->close);
    for (int i = 0; i < e.leaves && e.leaves > 1; i++) fprintf(out, "    r_push(%u, all.v[%d]);\n", (unsigned)b->close, i);
    fputs("    return 0;\n}\n", out);
}

static const char prelude[] =
    "\n"
    "/* ---- the program ---- */\n"
    "\n"
    "/* Runs one operation and stops the program if it fails. */\n"
    "#define OP(i, call) do { R.at = (i); if (call) ppmp_stop(R.err); } while (0)\n"
    "/* The same for an operation that reads, which may have to wait for input. */\n"
    "#define READ(i, call) do { \\\n"
    "        int st_; \\\n"
    "        R.at = (i); \\\n"
    "        while ((st_ = (call)) == PPMP_WAIT) ppmp_read_more(); \\\n"
    "        if (st_) ppmp_stop(R.err); \\\n"
    "    } while (0)\n"
    "\n"
    "/* A block returns the block that its last operation calls, or 0. */\n"
    "typedef uint32_t (*Block)(void);\n"
    "\n";

static const char run_block[] =
    "static const Block blocks[];\n"
    "\n"
    "/* Runs block t, then every block handed on by a call in last place. */\n"
    "static void run_block(uint32_t t) {\n"
    "    do t = blocks[t - 1]();\n"
    "    while (t);\n"
    "    ppmp_leave(&R);\n"
    "}\n"
    "\n";

static const char postlude[] =
    "\n"
    "static void fresh(void) {\n"
    "    u_open(WINDOW, ROOM);\n"
    "    own_clear();\n"
    "    restore();\n"
    "}\n"
    "#if PPMP_THREADS\n"
    "static void first(void) {\n"
    "    literals();\n"
    "    HERE->waits = ppmp_alloc((WAITS + 1) * sizeof(int64_t));\n"
    "    for (int i = 0; i <= WAITS; i++) HERE->waits[i] = 0;\n"
    "}\n"
    "/* These are not for the main program, so what HERE says there does not count here. */\n"
    "static __attribute__((noinline)) void begin(void) {\n"
    "    first();\n"
    "    u_open(THREAD_WINDOW, THREAD_ROOM);\n"
    "}\n"
    "static __attribute__((noinline)) void thread(uint32_t block) {\n"
    "    own_clear();\n"
    "    run_block(block);\n"
    "}\n"
    "static const PpmpProgram all = {NULL, ppmp_file, ppmp_pos, first, fresh, program, PLAIN, NBLOCKS > 0, USES_RANDOM, begin, thread, CELLS_MAIN, CELLS_THREAD};\n"
    "#else\n"
    "#define u_main_begin() ((void)0)\n"
    "static const PpmpProgram all = {&R, ppmp_file, ppmp_pos, literals, fresh, program, PLAIN, NBLOCKS > 0, USES_RANDOM};\n"
    "#endif\n"
    "\n"
    "#if TAKES_OVER\n"
    "void ppmp_take_over(const PpmpTakeover *from) {\n"
    "    u_main_begin();\n"
    "    ppmp_main_from(&all, from);\n"
    "}\n"
    "#else\n"
    "int main(int argc, char **argv) {\n"
    "    u_main_begin();\n"
    "    return ppmp_main(&all, argc, argv);\n"
    "}\n"
    "#endif\n";

/* All functions of the program. */
static void emit_program(Gen *g, FILE *out, uint32_t from) {
    const Program *p = g->p;
    g->sure = g->regs = true;
    find_effects(g);
    find_guess(g);
    if (g->assume) {
        /* Now that computed calls do something known, so may their callers. */
        find_classes(g);
        memset(g->effect, 0, ((size_t)p->nblocks + 1) * sizeof *g->effect);
        g->sure = g->regs = true;
        find_effects(g);
    }
    free(g->likely);
    find_likely(g);

    fputs(run_block, out);
    for (uint32_t b = 1; b <= p->nblocks; b++) {
        fprintf(out, "static uint32_t b%u(void);\n", (unsigned)b);
        if (g->effect[b].kind != KNOWN) continue;
        head_of(out, 'r', b, g->effect[b]);
        fputs(";\n", out);
    }
    fputs("static const Block blocks[] = {", out);
    for (uint32_t b = 0; b < p->nblocks; b++)
        fprintf(out, "%sb%u,", b % 10 ? " " : "\n    ", (unsigned)b + 1);
    fputs("\n    0\n};\n", out);

    if (!g->assume) emit_guesses(g, out, g->guess, "guesses");
    for (int i = 0; i < CLASSES; i++) {
        char name[16];
        snprintf(name, sizeof name, "class%d", i);
        if (g->assume) emit_guesses(g, out, g->classes[i], name);
    }
    for (uint32_t b = 1; b <= p->nblocks; b++) emit_block(g, out, b);

    /* Inside main, which runs once, a compiler does not try to make it fast. */
    fputc('\n', out);
    g->block = 0;
    g->regs = false;
    emit_body(g, out, "__attribute__((noinline)) static void program(void)", from, p->nops);
}

#define ANSWERS_MOST 16000000 /* bytes, for a program that has to note what the system gave */

/* For writing them once more, so that the program never has to start over. */
static void count_on_nothing(Gen *g) {
    g->assume = false;
    memset(g->computes, 0, g->p->nblocks + 1);
    g->nnames = 0;
    g->guess = (Effect){0};
    memset(g->effect, 0, ((size_t)g->p->nblocks + 1) * sizeof *g->effect);
}

/* What stays the same if a program is written again. A program that counts on something is
 * there twice, and the first may count on what its ranges say too. */
typedef struct {
    Ranges *ranges;
    uint64_t wides, texts; /* these may get more */
} Side;
typedef struct {
    Side plain, apart; /* the second has no ranges if there is nothing to count on */
    uint32_t *target; /* as in Gen */
    bool looked;
    bool long_sweeps;
} Kept;

/* What follows is about this one. */
static void take_side(Gen *g, const Side *side) {
    g->ranges = side->ranges, g->wides = side->wides, g->texts = side->texts;
    g->more_wides = g->get_texts = g->ask_texts = 0;
}
static void leave_side(const Gen *g, Side *side) {
    side->wides |= g->more_wides;
    side->texts |= g->get_texts & g->ask_texts;
}

/* The cells that are C variables. */
static void emit_own(const Gen *g, FILE *out, bool threads, const char *clear) {
    if (ranges_owned(g->ranges)) fputs("/* Cells that are used in no other way than by their number. */\n", out);
    for (int k = 0; k < ranges_owned(g->ranges); k++) {
        const OwnName name = ranges_cell_name(ranges_owned_cell(g->ranges, k));
        if (threads) fprintf(out, "#define %s (HERE->own[%d])\n", name.s, k);
        else fprintf(out, "static %s %s;\n", own_kind(g->ranges, g->wides, k) == OWN_WORD ? "uint64_t" : "Val", name.s);
        if (own_kind(g->ranges, g->wides, k) != OWN_WIDE) continue;
        if (threads) fprintf(out, "#define %s_w (HERE->own_wide[%d])\n", name.s, k);
        else fprintf(out, "static Wide %s_w;\n", name.s);
    }
    fprintf(out, "static void %s(void) {", clear);
    for (int k = 0; k < ranges_owned(g->ranges); k++)
        fprintf(out, "\n    %s", own_set(ranges_cell_name(ranges_owned_cell(g->ranges, k)), own_kind(g->ranges, g->wides, k), "VAL_ZERO").s);
    fputs("\n}\n\n", out);
}

/* on_own() says whether this cell is one of those that are set apart. */
static void emit_apart(const Ranges *r, FILE *out) {
    int64_t low = ranges_apart_cell(r, 0), high = low;
    for (int k = 1; k < ranges_set_apart(r); k++) {
        const int64_t cell = ranges_apart_cell(r, k);
        low = cell < low ? cell : low, high = cell > high ? cell : high;
    }
    const uint64_t more = (uint64_t)high - (uint64_t)low;
    fputs("/* The program counts on it that no computed number leads to one of these. */\n", out);
    fprintf(out, "enum { APART_LOW = %lld, APART_HIGH = %lld };\n", (long long)low, (long long)high);
    fputs("PPMP_HOT bool on_own(int64_t mp) {\n    const uint64_t n = (uint64_t)mp - (uint64_t)APART_LOW;\n", out);
    if (more < 64) {
        uint64_t bits = 0;
        for (int k = 0; k < ranges_set_apart(r); k++) bits |= UINT64_C(1) << (ranges_apart_cell(r, k) - low);
        fprintf(out, "    return RARELY(n <= %llu) && UINT64_C(0x%llx) >> n & 1;\n}\n", (unsigned long long)more, (unsigned long long)bits);
    } else {
        fprintf(out, "    if (!RARELY(n <= UINT64_C(%llu))) return false;\n    switch (mp) {\n   ", (unsigned long long)more);
        for (int k = 0; k < ranges_set_apart(r); k++) fprintf(out, " case INT64_C(%lld):", (long long)ranges_apart_cell(r, k));
        fputs("\n        return true;\n    default: return false;\n    }\n}\n", out);
    }
    fputs("/* The passes, at most n, before one of them gets near these cells. */\n"
          "PPMP_HOT int64_t w_no_own(int64_t p, int64_t by, int64_t n) {\n"
          "    if (p > APART_HIGH) return by >= 0 || p + (n - 1) * by > APART_HIGH ? n : w_least(n, (p - APART_HIGH - by - 1) / -by);\n"
          "    if (p < APART_LOW) return by <= 0 || p + (n - 1) * by < APART_LOW ? n : w_least(n, (APART_LOW - p + by - 1) / by);\n"
          "    return 0;\n}\n\n", out);
}

/* For checks: does an operation that uses the tape get to a cell that is a C variable? */
static void emit_owned(const Ranges *r, FILE *out, bool threads) {
    fputs("(0", out);
    for (int k = 0; k < ranges_owned(r); k++) {
        const long long cell = ranges_owned_cell(r, k);
        const bool main = ranges_owned_by(r, k, false), thread = ranges_owned_by(r, k, true);
        fprintf(out, " || ((first) <= INT64_C(%lld) && (last) >= INT64_C(%lld)%s)", cell, cell,
                !threads || (main && thread) ? "" : main ? " && !ppmp_is_worker()" : " && ppmp_is_worker()");
    }
    fputs(")", out);
}

static const RuntimeObject *write_all(const Program *p, FILE *out, CKind kind, const Start *start, Kept *kept) {
    const uint32_t from = start ? start->at : 0;
    const bool apart = kind != C_WHOLE;
    Gen g = {.p = p, .start = start, .effect = calloc((size_t)p->nblocks + 1, sizeof(Effect)),
             .places = calloc((size_t)p->nops * 2 + 2, sizeof(Place)),
             .nplaces = (size_t)p->nops * 2 + 2, .places_cap = (size_t)p->nops * 2 + 2,
             .written = calloc((size_t)p->nblocks + 1, sizeof(bool)),
             /* In a copy of a block, those inside it are written once more. */
             .log = calloc(((size_t)p->nblocks + 1) * (COPY_NEST + 1), sizeof(uint32_t)),
             .cands = calloc((size_t)p->nblocks + 1, sizeof(uint32_t)),
             .computes = calloc((size_t)p->nblocks + 1, sizeof(bool)), .sites = calloc((size_t)p->nops + 1, sizeof(Site)),
             .target = kept->target, .ranges = kept->plain.ranges,
             .shift = calloc((size_t)p->nblocks + 1, sizeof(Shift)), .stays = calloc((size_t)p->nops + 1, 1),
             .marks = calloc(((size_t)p->nops + 1) * MARKS * 2, sizeof(uint64_t)),
             .quotes = calloc((size_t)p->nlits + 1, sizeof(bool))};
    if (!g.cands || !g.computes || !g.sites || !g.marks || !g.quotes) ppmp_fatal("out of memory");
    if (!g.effect || !g.places || !g.written || !g.log || !g.shift || !g.stays) ppmp_fatal("out of memory");
    for (uint32_t i = 0; i < p->nops; i++)
        if (p->ops[i].kind == OP_PUSH) g.quotes[p->ops[i].arg] = p->src[p->ops[i].start] == '"';
    /* This counts on nothing, so what it finds holds for both programs below. */
    g.sure = g.regs = true;
    find_effects(&g);
    if (!g.ranges) find_ranges(&g);
    kept->plain.ranges = g.ranges;
    find_shifts(&g);
    /* A program that starts over must not call the system twice, so what the calls gave is
     * noted. If that can be much, the program may count on something only if that needs no
     * test. */
    const bool twice = program_uses(p, OP_SYSTEM) && (program_forks(p) || ranges_answers(g.ranges) > ANSWERS_MOST);
    if (!kept->looked) {
        bool tests;
        Ranges *other = ranges_find_apart(g.ranges, &tests);
        kept->looked = true;
        if (other && !tests) { /* it is right in any case */
            ranges_free(g.ranges);
            kept->plain.ranges = other;
        } else if (other && twice) {
            ranges_free(other);
        } else if (other) {
            ranges_share(g.ranges, other);
            kept->apart.ranges = other;
        }
    }
    const Side *side = kept->apart.ranges ? &kept->apart : &kept->plain;
    const bool two = side == &kept->apart;
    take_side(&g, side);

    fputs("/* Made by ppmp build from ", out);
    for (const char *s = p->file; *s; s++) /* keep the comment closed */
        fputc(*s == '*' || *s == '/' || (unsigned char)*s < 0x20 ? '_' : *s, out);
    fputs(". */\n", out);
    fputs(apart ? "#define PPMP_APART\n" : "#define PPMP_FN static __attribute__((unused))\n", out);
    fprintf(out, "#define NBLOCKS %u\n#define TAKES_OVER %d\n", (unsigned)p->nblocks, kind == C_TAKEOVER);
    const Cells *cells = ranges_cells(g.ranges, false);
    const int bits = cells->bits;
    const bool sign = bits < 64 ? cells->low < 0 : ranges_words(g.ranges);
    const bool threads = program_uses(p, OP_THREADS) || program_uses(p, OP_MAIN_GET) || program_uses(p, OP_MAIN_SET) || program_uses(p, OP_MAIN_ADD);
    fprintf(out, "#define PPMP_THREADS %d\n", threads);
    if (threads) {
        const Cells *other = ranges_cells(g.ranges, true);
        fprintf(out, "#define PPMP_USES_D %d\n#define PPMP_CELLS_APART\n", program_uses(p, OP_MAIN_ADD));
        fprintf(out, "#define CELLS_MAIN CELLS_KIND(%d, %d)\n#define NearMain %sint%d_t\n", bits, sign, sign ? "" : "u", bits);
        fprintf(out, "#define CELLS_THREAD CELLS_KIND(%d, %d)\n#define NearThread %sint%d_t\n", other->bits, other->low < 0, other->low < 0 ? "" : "u", other->bits);
    } else {
        fprintf(out, "#define PPMP_CELL_BITS %d\n#define PPMP_CELL_SIGN %d\n", bits, sign);
    }
    fputs("#ifdef PPMP_CHECK\nstatic int ppmp_side;\n#define PPMP_OWNED(first, last) (ppmp_side ? ", out);
    emit_owned(kept->plain.ranges, out, threads);
    fputs(" : ", out);
    emit_owned(g.ranges, out, threads);
    fputs(")\n#endif\n", out);
    /* These would come with string.h, which takes longer to read than some programs. */
    if (apart)
        fputs("#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t);\nvoid *memmove(void *, const void *, size_t);\n"
              "void *memset(void *, int, size_t);\nvoid *memchr(const void *, int, size_t);\n"
              "int memcmp(const void *, const void *, size_t);\nsize_t strlen(const char *);\n", out);
    fputs(apart ? ppmp_runtime_heads : ppmp_runtime_source, out);

    fputs("\nstatic const char ppmp_file[] = ", out);
    c_string(out, p->file);
    fputs(";\n\n/* The line and column of every operation, for error messages. */\n", out);
    fprintf(out, "static const uint32_t ppmp_pos[%u][2] = {", (unsigned)p->nops + 1);
    for (uint32_t i = 0; i < p->nops; i++)
        fprintf(out, "%s{%u, %u},", i % 8 ? " " : "\n    ", (unsigned)p->ops[i].line,
                (unsigned)p->ops[i].col);
    fputs("\n    {1, 1}\n};\n", out);
    bool random = false;
    for (uint32_t i = 0; i < p->nops; i++) random |= p->ops[i].kind == OP_RAND;
    fprintf(out, "\n#define USES_RANDOM %d\n", random);
    fputs(prelude, out);

    /* Numbers and texts too large for one word are built once at the start. */
    if (threads) fputs("#define L (HERE->lits)\n\n", out);
    else fprintf(out, "static Val L[%u];\n\n", (unsigned)p->nlits + 1);
    for (uint32_t i = 0; i < p->nlits; i++) {
        Val v = p->lits[i];
        if (val_is_small(v)) continue;
        uint64_t n = val_text_len(v);
        fprintf(out, "static const uint8_t lit%u[] = {", (unsigned)i);
        for (uint64_t k = 0; k < n; k++)
            fprintf(out, "%s%u,", k % 20 ? "" : "\n    ", (unsigned)val_text_byte(v, k));
        fputs("\n};\n", out);
    }
    fputs("\nstatic void literals(void) {\n", out);
    if (threads) fprintf(out, "    L = ppmp_alloc(%u * sizeof(Val));\n", (unsigned)p->nlits + 1);
    for (uint32_t i = 0; i < p->nlits; i++)
        if (!val_is_small(p->lits[i]))
            fprintf(out, "    L[%u] = val_from_bytes(lit%u, sizeof lit%u);\n",
                    (unsigned)i, (unsigned)i, (unsigned)i);
    fputs("}\n\n", out);

    fputs("enum { at_none", out); /* for OWNED. The other one has no more of them, see ranges_find_apart */
    for (int k = 0; k < ranges_owned(g.ranges); k++)
        fprintf(out, ", at_%s = %lld", ranges_cell_name(ranges_owned_cell(g.ranges, k)).s, (long long)ranges_owned_cell(g.ranges, k));
    fputs(" };\n", out);
    emit_own(&g, out, threads, "own_clear");
    if (two) emit_apart(g.ranges, out);

    memset(g.effect, 0, ((size_t)p->nblocks + 1) * sizeof *g.effect);
    find_names(&g);
    g.assume = true;
    /* A thread cannot start over either, and what the program stores in a cell is not on its
     * tape. */
    if (threads) g.threads = true, count_on_nothing(&g);
    char *text = NULL;
    size_t size = 0;
    FILE *aside = twice ? open_memstream(&text, &size) : NULL;
    emit_program(&g, aside ? aside : out, from);
    if (aside) {
        fclose(aside);
        if (g.assumed) count_on_nothing(&g), g.assumed = false, emit_program(&g, out, from);
        else fwrite(text, 1, size, out);
        free(text);
    }
    if (threads) g.assumed = false;
    g.assumed |= two;
    emit_cells(&g, out, false);
    emit_start(&g, out);
    leave_side(&g, two ? &kept->apart : &kept->plain);
    fprintf(out, "\n#define PLAIN %s\n#define WAITS %u\n", two ? "from_plain" : g.assumed ? "xprogram" : "0", (unsigned)g.nwaits);
    if (g.assumed) {
        /* The same without counting on anything, under other names. */
        fputs("#define blocks xblocks\n#define run_block xrun_block\n#define program xprogram\n", out);
        for (uint32_t b = 1; b <= p->nblocks; b++)
            for (int i = 0; i < 6; i++) {
                const char *name = (const char *[]){"b", "r", "g", "slow", "away", "Rest"}[i];
                fprintf(out, "#define %s%u x%s%u\n", name, (unsigned)b, name, (unsigned)b);
            }
        if (two) {
            take_side(&g, &kept->plain);
            for (int k = 0; k < ranges_owned(g.ranges); k++) {
                const OwnName name = ranges_cell_name(ranges_owned_cell(g.ranges, k));
                fprintf(out, "#define %s x%s\n#define %s_w x%s_w\n", name.s, name.s, name.s, name.s);
            }
            emit_own(&g, out, false, "xown_clear");
        }
        count_on_nothing(&g);
        emit_program(&g, out, from);
        fputs("#undef program\n", out);
        if (two) {
            /* What it had in variables until now is on the tape for this one. */
            fputs("static void from_plain(void) {\n#ifdef PPMP_CHECK\n    ppmp_side = 1;\n#endif\n    xown_clear();\n", out);
            if (start) start_cells(&g, out, start, kept->apart.ranges);
            fputs("    xprogram();\n}\n", out);
        }
        leave_side(&g, &kept->plain);
    }
    for (int thread = 0; thread <= threads; thread++) {
        const char *whose = thread ? "THREAD_" : "";
        fprintf(out, "#define %sWINDOW %u\n#define %sROOM %u\n", whose, g.opens ? (unsigned)ranges_window(g.ranges, thread) : 0, whose, (unsigned)g.room);
    }
    const RuntimeObject *object = ppmp_runtime_objects;
    while (object->bytes && (object->threads != threads || (!threads && (object->bits != bits || object->sign != sign)))) object++;
    kept->long_sweeps = g.long_sweeps;
    free(g.shift);
    free(g.stays);
    free(g.names);
    free(g.cands);
    free(g.computes);
    free(g.sites);
    free(g.copies);
    free(g.effect);
    free(g.likely);
    free(g.places);
    free(g.exits);
    free(g.written);
    free(g.log);
    free(g.marks);
    free(g.quotes);
    fputs(postlude, out);
    return apart && object->bytes ? object : NULL;
}

/* Which cells should be of the kind OWN_WIDE, which have texts and whether threads should have larger ones turns
 * out when the program has been written, and then it is written again. */
const RuntimeObject *compile_to_c(const Program *p, FILE *out, CKind kind, const Start *start) {
    Kept kept = {.target = calloc((size_t)p->nops + 1, sizeof(uint32_t))};
    if (!kept.target) ppmp_fatal("out of memory");
    for (;;) {
        char *text = NULL;
        size_t size = 0;
        FILE *aside = open_memstream(&text, &size);
        if (!aside) ppmp_fatal("out of memory");
        const Side plain = kept.plain, apart = kept.apart;
        const RuntimeObject *object = write_all(p, aside, kind, start, &kept);
        if (fclose(aside)) ppmp_fatal("out of memory");
        const bool same = kept.plain.wides == plain.wides && kept.plain.texts == plain.texts && kept.apart.wides == apart.wides && kept.apart.texts == apart.texts;
        const bool done = same && (kept.long_sweeps || !ranges_widen(kept.plain.ranges));
        if (done) fwrite(text, 1, size, out);
        free(text);
        if (!done) continue;
        ranges_free(kept.plain.ranges);
        if (kept.apart.ranges) ranges_free(kept.apart.ranges);
        free(kept.target);
        return object;
    }
}
