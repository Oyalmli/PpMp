/* PPMP to C, for `ppmp build`.
 *
 * The C file holds the whole runtime followed by the program. Values that the
 * program works on are kept in C variables where that is possible, and the
 * operations themselves use the same runtime functions as the interpreter, so
 * a compiled program cannot drift away from an interpreted one.
 */
#include "compile.h"
#include "sweep.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

extern const char ppmp_runtime_source[]; /* made by tools/embed.c */

/* The runtime function for each operation that is a plain call. */
static const char *const op_fn[OP_KINDS] = {
    [OP_ADD] = "ppmp_add", [OP_SUB] = "ppmp_sub", [OP_MUL] = "ppmp_mul",
    [OP_DIV] = "ppmp_div", [OP_MOD] = "ppmp_mod", [OP_NEG] = "ppmp_negate",
    [OP_XOR] = "ppmp_xor", [OP_EQ] = "ppmp_equal", [OP_LT] = "ppmp_less",
    [OP_GT] = "ppmp_greater", [OP_NOT] = "ppmp_not", [OP_RAND] = "ppmp_random",
    [OP_DUP] = "ppmp_dup", [OP_DROP] = "ppmp_drop", [OP_SWAP] = "ppmp_swap",
    [OP_OVER] = "ppmp_over", [OP_ROT] = "ppmp_rot",
    [OP_GET] = "ppmp_get", [OP_SET] = "ppmp_set", [OP_CLEAR] = "ppmp_clear",
    [OP_WHERE] = "ppmp_where", [OP_GOTO] = "ppmp_goto", [OP_UP] = "ppmp_up",
    [OP_DOWN] = "ppmp_down", [OP_MOVE] = "ppmp_move",
    [OP_MOVE_CELL] = "ppmp_move_cell",
    [OP_JOIN] = "ppmp_join", [OP_LENGTH] = "ppmp_length",
    [OP_TO_INT] = "ppmp_to_int", [OP_SPLIT] = "ppmp_split",
    [OP_CUT] = "ppmp_cut", [OP_FIRST] = "ppmp_first",
    [OP_PREPEND] = "ppmp_prepend",
    [OP_WRITE] = "ppmp_write", [OP_WRITE_CELL] = "ppmp_write_cell",
    [OP_PRINT] = "ppmp_print", [OP_PRINT_CELL] = "ppmp_print_cell",
    [OP_FIXED] = "ppmp_fixed",
    [OP_LINE] = "ppmp_line", [OP_LINE_CELL] = "ppmp_line_cell",
    [OP_NUMBER] = "ppmp_number", [OP_NUMBER_CELL] = "ppmp_number_cell",
};

static bool reads_input(uint8_t kind) {
    return kind == OP_LINE || kind == OP_LINE_CELL || kind == OP_NUMBER ||
           kind == OP_NUMBER_CELL;
}

static bool uses_mp(uint8_t kind) {
    return kind == OP_CLEAR || kind == OP_MOVE_CELL || kind == OP_WRITE_CELL ||
           kind == OP_PRINT_CELL || kind == OP_LINE_CELL || kind == OP_NUMBER_CELL;
}

static bool does_io(uint8_t kind) { return kind >= OP_WRITE && kind <= OP_NUMBER_CELL; }

static bool is_math(uint8_t kind) {
    return (kind >= OP_ADD && kind <= OP_MOD) || kind == OP_EQ || kind == OP_LT || kind == OP_GT;
}

/* These have a function in src/rt/regs.h for small numbers and short texts. It
 * has the name in op_fn, with f_ instead of ppmp_. */
static bool has_fast(uint8_t kind) {
    return is_math(kind) || kind == OP_NEG || kind == OP_NOT || kind == OP_XOR || kind == OP_JOIN ||
           kind == OP_LENGTH || kind == OP_FIRST || kind == OP_PREPEND || kind == OP_WRITE || kind == OP_PRINT ||
           kind == OP_WHERE;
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

/* The plain form: writes the operations from..to-1 as calls that work on the
 * stack in memory. It is always right, so it is there for when the stack holds
 * fewer values than the fast form counts on. Blocks inside the range are only
 * pushed here; their bodies become functions of their own. `last` says that the
 * C function ends where the block does, so that it can hand on a call. */
static void emit_plain(const Program *p, FILE *out, int depth, uint32_t from, uint32_t to, bool last) {
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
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
            fputs("} while (ppmp_cell_test(&R));", out);
            break;
        case OP_RETURN:
        case OP_KINDS:
            break; /* a } is the end of a range, never inside one */
        default:
            fprintf(out, "%s(%u, %s(&R));", reads_input(op->kind) ? "READ" : "OP",
                    (unsigned)i, op->kind == OP_GET && cell_is_replaced(p, i) ? "ppmp_get_last" : op_fn[op->kind]);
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
#define MAX_NEST 6 /* blocks written inside one another */
#define MAX_TWICE 4000 /* operations in a function that is written in two
                        * versions; C compilers get slow on huge functions */

/* A value the generator holds. */
typedef struct {
    enum { IN_VAR, NUMBER, LITERAL } kind;
    int64_t n; /* the variable, the number, or the index of the literal */
    uint32_t at; /* the operation that pushed it, for errors about the stack */
} Item;

typedef struct {
    int n;
    /* The fast version keeps the value of the cell at MP in the variable
     * `cell`, and stores it on the tape only when it must. */
    struct {
        bool known;  /* `cell` has the value */
        bool dirty;  /* the tape may not have it yet */
        uint32_t at; /* the operation that stored it */
    } cell;
    Item v[MAX_HELD]; /* the top is last */
} Held;

/* What a block does to the stack. A block starts as NEVER, which means that no
 * way through it is known to return, and can only move down this list. */
typedef struct {
    enum { NEVER, KNOWN, UNKNOWN } kind;
    int takes, leaves;
    bool moves; /* it may move MP, and then leaves the new one in R.mp */
    bool tape;  /* it may use cells, or do output */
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
} Place;

typedef struct {
    size_t place;
    Held *held;
} Exit; /* from the fast version */

typedef struct {
    const Program *p;
    Effect *effect; /* of block n at effect[n] */
    FILE *out;      /* NULL while probing */
    int depth;      /* of indentation */

    /* The function being written: rN, bN or, with block 0, the program. */
    uint32_t block;
    bool regs; /* it is rN */
    int vars;  /* variables used so far */
    bool moves, tape; /* what was walked so far may do that, as in Effect */
    int inside;  /* calls that the current place is nested in, by blocks that
                  * are written right here */
    int deepest; /* the most that `inside` gets, with a call made there */

    /* The two versions. */
    bool fast;     /* this is the fast one */
    Place *places; /* before operation i at 2i, and after it at 2i + 1 */
    Exit *exits;
    size_t nexits, exits_cap;

    /* What blocks called through a computed number most likely do. The fast
     * version counts on that, and `guessing` allows it. */
    Effect guess;
    bool guessing;
    uint32_t *likely; /* the block that the call at i most likely calls, or 0 */

    /* True while probing, and where a probe has shown that the held values are
     * all that is needed. */
    bool sure;
    int below; /* values the probe has taken from below the ones it began with */

    uint32_t from, to; /* the block being written or probed */
    int nest;          /* blocks around it that are written in the same function */
    bool *written;     /* the blocks that are; each can be only once */
    uint32_t *log;     /* a list of them */
    uint32_t nlog;

    /* What goes before the function being written, and its extra variables. */
    FILE *sweeps, *more_vars;

    uint32_t (*tails)[2]; /* if set, collects which rN ends in a call to which */
    size_t ntails, tails_cap;
} Gen;

static Way walk(Gen *g, Held *h, uint32_t from, uint32_t to, bool last);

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

/* An item as a C expression. Taking it from there makes the C code its owner. */
typedef struct { char s[MAX_VARS * 8]; } Expr;
static Expr expr(Item it) {
    Expr e;
    if (it.kind == IN_VAR) snprintf(e.s, sizeof e.s, "v%d", (int)it.n);
    else if (it.kind == NUMBER) snprintf(e.s, sizeof e.s, "val_of_small(INT64_C(%lld))", (long long)it.n);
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

/* The slow version is before or after operation `at`. */
static void here(Gen *g, const Held *h, uint32_t at, bool after) {
    Place *place = &g->places[(size_t)at * 2 + after];
    if (!g->out || g->fast || !place->wanted || place->slow) return;
    place->slow = copy_of(h);
    line(g, at, "s%zu:;", (size_t)at * 2 + after);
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
    size_t place = (size_t)at * 2 + after;
    g->exits[g->nexits++] = (Exit){place, copy_of(h)};
    g->places[place].wanted = true;
    return label;
}

/* C code to go from holding some of the values to holding others, over the
 * stack. Mostly both versions hold the same. */
static void hold(Gen *g, uint32_t at, const Held *from, const Held *to) {
    bool same = from->n == to->n;
    for (int i = 0; same && i < to->n; i++)
        same = from->v[i].kind == to->v[i].kind && from->v[i].n == to->v[i].n;
    if (same) return;
    for (int i = 0; i < from->n; i++) line(g, at, "r_push(%u, %s);", (unsigned)from->v[i].at, expr(from->v[i]).s);
    for (int i = to->n; i-- > 0;)
        line(g, at, to->v[i].kind == IN_VAR ? "%s = r_pop();" : "val_drop(r_pop());", expr(to->v[i]).s);
}

/* The ways out of the fast version. Returns false if the slow one has no such
 * place, which can happen after a guess. */
static bool write_exits(Gen *g) {
    for (size_t i = 0; i < g->nexits; i++) {
        size_t place = g->exits[i].place;
        const Held *h = g->exits[i].held, *to = g->places[place].slow;
        if (!to) return false;
        fprintf(g->out, "w%zu:;\n", i);
        if (h->cell.dirty) line(g, h->cell.at, "R.at = %u; tape_set(&R.tape, mp, cell);", (unsigned)h->cell.at);
        hold(g, (uint32_t)(place / 2), h, to);
        line(g, (uint32_t)(place / 2), "goto s%zu;", place);
    }
    return true;
}

/* Forgets the versions of the function with operations from..to-1. */
static void forget_exits(Gen *g, uint32_t from, uint32_t to) {
    for (size_t i = (size_t)from * 2; i < (size_t)to * 2 + 2; i++) {
        free(g->places[i].slow);
        free(g->places[i].back);
        g->places[i] = (Place){0};
    }
    for (size_t i = 0; i < g->nexits; i++) free(g->exits[i].held);
    g->nexits = 0;
}

/* A C expression that is true if these n values are all small. */
static Expr all_small(const Item *v, int n) {
    Expr e = {"1"};
    size_t len = 0;
    for (int i = 0; i < n; i++)
        if (v[i].kind == IN_VAR)
            len += (size_t)snprintf(e.s + len, sizeof e.s - len, "%sv%d", len ? " | " : "val_is_small(", (int)v[i].n);
    if (len) snprintf(e.s + len, sizeof e.s - len, ")");
    return e;
}

/* After the top n values have come from somewhere where they can be big. */
static void check_small(Gen *g, const Held *h, uint32_t at, bool after, int n) {
    if (n && g->fast)
        line(g, at, "if (RARELY(!(%s))) goto %s;", all_small(h->v + h->n - n, n).s, slow(g, h, at, after).s);
}

/* The values are about to go into variables. The fast version cannot have a
 * literal there, since those are big. */
static bool has_literal(const Held *h) {
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind == LITERAL) return true;
    return false;
}
static void no_literals(Gen *g, const Held *h, uint32_t at, bool after) {
    if (g->fast && has_literal(h)) line(g, at, "goto %s;", slow(g, h, at, after).s);
}

/* A place where the slow version goes back to the fast one if it can. */
static void go_back(Gen *g, const Held *h, uint32_t at, bool after) {
    if (!g->out) return;
    size_t n = (size_t)at * 2 + after;
    Place *place = &g->places[n];
    if (g->fast) {
        free(place->back);
        place->back = copy_of(h);
        line(g, at, "f%zu:;", n);
        return;
    }
    const Held *to = place->back;
    if (!to) return;
    line(g, at, "if (shallow && (%s) && r_top_small(%d)%s) {", all_small(h->v, h->n).s,
         to->n > h->n ? to->n - h->n : 0, to->cell.known ? " && f_get(mp, &cell)" : "");
    g->depth++;
    hold(g, at, h, to);
    line(g, at, "goto f%zu;", n);
    g->depth--;
    line(g, at, "}");
}

/* ------------------------------------------------------------------ */
/* The cell at MP                                                      */
/* ------------------------------------------------------------------ */

/* Stores the cell at MP if the tape does not have its value yet. */
static void store_cell(Gen *g, Held *h, uint32_t at) {
    if (h->cell.dirty && g->fast)
        line(g, at, "R.at = %u; tape_set(&R.tape, mp, cell);", (unsigned)h->cell.at);
    h->cell.dirty = false;
}
/* The same before MP moves or other code gets to use the tape. */
static void leave_cell(Gen *g, Held *h, uint32_t at) {
    store_cell(g, h, at);
    h->cell.known = false;
}

/* Gets the cell in `cell`. */
static void load_cell(Gen *g, Held *h, uint32_t at, bool after) {
    if (!h->cell.known && g->fast) line(g, at, "FAST(cell, f_get(mp, &x_), %s);", slow(g, h, at, after).s);
    h->cell.known = true;
}

/* True if the operations from..to-1 use the cell at MP and no others, as far
 * as one can tell from looking at them. Then it is worth keeping its value in
 * `cell` throughout. */
static bool stays_on_cell(const Program *p, uint32_t from, uint32_t to, bool *uses) {
    for (uint32_t i = from; i < to; i++)
        switch ((OpKind)p->ops[i].kind) {
        case OP_GET: case OP_SET: case OP_MLOOP: *uses = true; break;
        case OP_CLEAR: case OP_GOTO: case OP_UP: case OP_DOWN: case OP_MOVE:
        case OP_MOVE_CELL: case OP_CALL: case OP_WRITE: case OP_WRITE_CELL:
        case OP_PRINT: case OP_PRINT_CELL: case OP_FIXED: case OP_LINE:
        case OP_LINE_CELL: case OP_NUMBER: case OP_NUMBER_CELL: return false;
        default: break;
        }
    return true;
}

/* ------------------------------------------------------------------ */
/* The held values                                                     */
/* ------------------------------------------------------------------ */

/* Around C code that works on R. */
static void to_r(Gen *g, uint32_t at) {
    line(g, at, "R.mp = mp;");
    if (g->inside) line(g, at, "R.depth = depth + %d;", g->inside);
}
static void from_r(Gen *g, uint32_t at) {
    line(g, at, "mp = R.mp;");
    if (g->inside) line(g, at, "R.depth = depth;");
    g->moves = g->tape = true;
}

/* A variable that holds none of these values. */
static Item new_var(Gen *g, const Held *h) {
    int k = 0;
    for (int i = 0; i < h->n; i++)
        if (h->v[i].kind == IN_VAR && h->v[i].n == k) k++, i = -1;
    if (k >= g->vars) g->vars = k + 1;
    return (Item){IN_VAR, k, 0};
}

/* Puts all held values on the stack in memory. */
static void flush(Gen *g, Held *h, uint32_t at) {
    const Item *v = h->v;
    for (int n; h->n; h->n -= n, v += n) {
        n = h->n > 4 || h->n == 3 ? 3 : h->n == 1 ? 1 : 2;
        if (n == 1) line(g, at, "r_push(%u, %s);", (unsigned)v[0].at, expr(v[0]).s);
        else if (n == 2)
            line(g, at, "r_push2(%u, %s, %u, %s);", (unsigned)v[0].at, expr(v[0]).s,
                 (unsigned)v[1].at, expr(v[1]).s);
        else
            line(g, at, "r_push3(%u, %s, %u, %s, %u, %s);", (unsigned)v[0].at, expr(v[0]).s,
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

/* Puts n values from the stack in memory under the held ones. */
static void take_below(Gen *g, Held *h, uint32_t at, int n) {
    Held was = *h;
    for (int i = 0; i < was.n; i++) h->v[i + n] = was.v[i];
    h->n = was.n + n;
    for (int i = 0; i < n; i++) h->v[i] = (Item){NUMBER, 0, 0}; /* not a variable yet */
    for (int i = n; i-- > 0;) {
        h->v[i] = new_var(g, h);
        h->v[i].at = at;
        line(g, at, "%s = r_pop();", expr(h->v[i]).s);
    }
    if (g->fast) line(g, at, "if (RARELY(!(%s))) goto %s;", all_small(h->v, n).s, slow(g, h, at, false).s);
}

/* Makes sure that at least n values are held. */
static bool want(Gen *g, Held *h, uint32_t at, int n) {
    int more = n - h->n;
    if (more <= 0) return true;
    if (g->sure) g->below += more;
    else if (g->fast) line(g, at, "if (RARELY(R.sp < %d)) goto %s;", more, slow(g, h, at, false).s);
    else line(g, at, "r_need(%u, %d);", (unsigned)at, more);
    take_below(g, h, at, more);
    return true;
}

/* Puts numbers and literals in variables too, for where two ways meet. */
static void all_in_vars(Gen *g, Held *h, uint32_t at) {
    for (int i = 0; i < h->n; i++) {
        if (h->v[i].kind == IN_VAR) continue;
        Item var = new_var(g, h);
        var.at = h->v[i].at;
        line(g, at, "%s = %s;", expr(var).s, expr(h->v[i]).s);
        h->v[i] = var;
    }
}

/* Moves the values in `from` to the places in `to`, which has as many. */
static void move_to(Gen *g, uint32_t at, const Held *from, const Held *to) {
    int moves = 0;
    for (int i = 0; i < to->n; i++)
        if (from->v[i].kind != IN_VAR || from->v[i].n != to->v[i].n) moves++;
    if (!moves || !g->out) return;
    /* All are read before any is written, since they may trade places. */
    line(g, at, "{");
    g->depth++;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < to->n; i++) {
            if (from->v[i].kind == IN_VAR && from->v[i].n == to->v[i].n) continue;
            if (pass == 0) line(g, at, "Val m%d = %s;", i, expr(from->v[i]).s);
            else line(g, at, "%s = m%d;", expr(to->v[i]).s, i);
        }
    g->depth--;
    line(g, at, "}");
}

/* ------------------------------------------------------------------ */
/* Calls, ifs and loops with a known effect                            */
/* ------------------------------------------------------------------ */

static bool is_block(const Gen *g, Item it) {
    return it.kind == NUMBER && it.n >= 1 && it.n <= (int64_t)g->p->nblocks;
}

/* One more call inside the function being written. */
static void enter(Gen *g, uint32_t at) {
    if (g->inside >= g->deepest) g->deepest = g->inside + 1;
    if (!g->fast) line(g, at, "r_enter(%u, depth + %d);", (unsigned)at, g->inside);
}

/* Writes the call to a C function like rN, which takes and leaves held values. */
static Way write_call(Gen *g, Held *h, uint32_t at, const char *function, Effect e, bool tail, bool last) {
    char args[32 + MAX_TAKES * 50];
    if (e.tape || e.moves || last) leave_cell(g, h, at);
    if (!tail) enter(g, at);
    size_t len = (size_t)snprintf(args, sizeof args, "depth + %d, mp", g->inside + !tail);
    h->n -= e.takes;
    for (int i = 0; i < e.takes; i++)
        len += (size_t)snprintf(args + len, sizeof args - len, ", %s", expr(h->v[h->n + i]).s);
    if (h->n + e.leaves > MAX_HELD) return LOST;
    if (last && g->regs && !h->n && g->out) {
        /* What that leaves is what this leaves. */
        if (g->effect[g->block].moves && !e.moves) line(g, at, "R.mp = mp;");
        line(g, at, e.leaves ? "return %s(%s);" : "%s(%s); return;", function, args);
        return ENDS;
    }
    g->moves |= e.moves;
    g->tape |= e.tape;
    int base = h->n;
    for (int i = 0; i < e.leaves; i++) {
        Item var = new_var(g, h);
        var.at = at;
        h->v[h->n++] = var;
    }
    if (e.leaves == 0) line(g, at, "%s(%s);", function, args);
    if (e.leaves == 1) line(g, at, "%s = %s(%s);", expr(h->v[base]).s, function, args);
    if (e.leaves > 1) {
        line(g, at, "{ Val%d got = %s(%s);", e.leaves, function, args);
        for (int i = 0; i < e.leaves; i++) line(g, at, "%s = got.v[%d];", expr(h->v[base + i]).s, i);
        line(g, at, "}");
    }
    if (e.moves) line(g, at, "mp = R.mp;");
    check_small(g, h, at, true, e.leaves);
    return GOES_ON;
}

/* Calls rN. `tail` says that it is the last operation of its block, and `last`
 * that it is also the last one of the function being written. */
static Way call_known(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last) {
    Effect e = g->effect[n];
    if (e.kind == NEVER) return ENDS;
    if (e.kind == UNKNOWN) return LOST;
    if (!want(g, h, at, e.takes)) return LOST;

    if (last && g->regs && n == g->block && g->out) {
        /* A block that ends by calling itself is a loop. */
        Held params = {.n = e.takes};
        for (int i = 0; i < e.takes; i++) params.v[i] = (Item){IN_VAR, i, at};
        leave_cell(g, h, at);
        move_to(g, at, h, &params);
        line(g, at, g->fast && !has_literal(h) ? "goto fast;" : "goto top;");
        return ENDS;
    }
    if (last && g->regs && n != g->block && g->tails) {
        if (g->ntails == g->tails_cap) {
            g->tails_cap = g->tails_cap ? g->tails_cap * 2 : 64;
            g->tails = realloc(g->tails, g->tails_cap * sizeof *g->tails);
            if (!g->tails) ppmp_fatal("out of memory");
        }
        g->tails[g->ntails][0] = g->block;
        g->tails[g->ntails++][1] = n;
    }
    char function[16];
    snprintf(function, sizeof function, "r%u", (unsigned)n);
    return write_call(g, h, at, function, e, tail, last);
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
    return write_call(g, h, at, function, g->guess, tail, false);
}

/* A block can be written right where it is called if it stands there. */
static bool stands_here(const Gen *g, uint32_t n) {
    const Block *b = &g->p->blocks[n - 1];
    return g->nest < MAX_NEST && !g->written[n] && b->open >= g->from && b->open < g->to;
}

static Way walk_block(Gen *g, Held *h, uint32_t n, bool last) {
    const Block *b = &g->p->blocks[n - 1];
    uint32_t from = g->from, to = g->to;
    g->written[n] = true;
    g->log[g->nlog++] = n;
    g->from = b->open + 1;
    g->to = b->close;
    g->nest++;
    Way way = walk(g, h, g->from, g->to, last);
    g->nest--;
    g->from = from;
    g->to = to;
    return way;
}

/* Makes the blocks that were written since the log had n entries new again. */
static void unwrite(Gen *g, uint32_t n) {
    while (g->nlog > n) g->written[g->log[--g->nlog]] = false;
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

/* The values that `h` gained below while probing are there on the other ways
 * through the program too. */
static void also_below(Held *h, int n) {
    for (int i = h->n; i-- > 0;) h->v[i + n] = h->v[i];
    for (int i = 0; i < n; i++) h->v[i] = (Item){IN_VAR, MAX_VARS, 0};
    h->n += n;
}

/* Turns the value of a flag into a C condition and drops it. */
static const char *take(const Gen *g) { return g->fast ? "!val_is_zero" : "r_take"; }

/* stays_on_cell for a block. */
static bool block_stays(const Gen *g, Item it, bool *uses) {
    const Block *b = &g->p->blocks[it.n - 1];
    return stands_here(g, (uint32_t)it.n) && stays_on_cell(g->p, b->open, b->close, uses);
}

/* One way through an if ends, and all is made as `meet` has it. */
static void meet_at(Gen *g, Held *h, uint32_t at, const Held *meet, bool cell) {
    if (cell) load_cell(g, h, at, true);
    else leave_cell(g, h, at);
    no_literals(g, h, at, true);
    move_to(g, at, h, meet);
}

static Way known_if(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    bool two = g->p->ops[at].kind == OP_IF_ELSE;
    if (!want(g, h, at, two ? 3 : 2)) return LOST;
    no_literals(g, h, at, false);
    Item no = two ? pop(h) : (Item){NUMBER, 0, 0}, yes = pop(h);
    if (!is_block(g, yes) || (two && !is_block(g, no))) return LOST;
    all_in_vars(g, h, at); /* while it knows that the flag's variable is in use */
    Item flag = pop(h);

    /* Afterwards the cell is known if it was before and nothing in between
     * looks like it changes that. */
    bool uses = false;
    bool stays = h->cell.known && block_stays(g, yes, &uses) && (!two || block_stays(g, no, &uses));
    if (!two && !stays) store_cell(g, h, at);

    Held a = *h, b = *h;
    int below = g->below;
    line(g, at, "if (%s(%s)) {", take(g), expr(flag).s);
    g->depth++;
    Way way_a = branch(g, &a, at, (uint32_t)yes.n, tail, last);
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
    if (two && way_a == GOES_ON) {
        while (meet.n > a.n) meet.n--;
        while (meet.n < a.n) {
            Item var = new_var(g, &meet);
            var.at = at;
            meet.v[meet.n++] = var;
        }
    }
    if (!two && way_a == GOES_ON && a.n != h->n) return LOST;
    if (way_a == GOES_ON) meet_at(g, &a, at, &meet, stays);
    g->depth--;
    if (!two) {
        line(g, at, "}");
        if (way_a == GOES_ON) {
            meet.cell.known = stays;
            if (a.cell.dirty) meet.cell = a.cell;
        }
        *h = meet;
        return GOES_ON;
    }

    line(g, at, "} else {");
    g->depth++;
    Way way_b = branch(g, &b, at, (uint32_t)no.n, tail, last);
    if (way_b == LOST) return LOST;
    if (g->below > below) {
        if (meet.n + g->below - below > MAX_HELD) return LOST;
        also_below(&meet, g->below - below);
    }
    meet.cell = a.cell;
    if (way_b == GOES_ON) {
        if (way_a == GOES_ON) {
            if (b.n != meet.n) return LOST;
            meet_at(g, &b, at, &meet, stays);
            if (b.cell.dirty) meet.cell = b.cell;
        } else {
            meet = b;
        }
    }
    g->depth--;
    line(g, at, "}");
    *h = meet;
    return way_a == ENDS && way_b == ENDS ? ENDS : GOES_ON;
}

/* The end of a memory loop. */
static const char *cell_test(const Gen *g, const Held *h) {
    return g->fast && h->cell.known ? "} while (!val_is_zero(cell));"
                                    : "} while (!val_is_zero(tape_get(&R.tape, mp)));";
}

/* Does many passes of the loop at once, if src/sweep.c can write that. This goes
 * at the start of a pass, and `left` counts the passes until the next try. */
static void sweep(Gen *g, const Held *h, uint32_t at) {
    char name[48];
    unsigned id = (unsigned)at;
    bool changes[SWEEP_HELD + 1];
    snprintf(name, sizeof name, "sweep%u_%u", id, (unsigned)g->block);
    if (!sweep_write(g->sweeps, g->p, at, h->n, name, changes)) return;
    fprintf(g->more_vars, "    int64_t left%u = 0, wait%u = 0;\n", id, id);
    line(g, at, "if (RARELY(left%u-- <= 0) && depth < PPMP_MAX_DEPTH - 16) {", id);
    g->depth++;
    if (h->cell.dirty) line(g, at, "R.at = %u; tape_set(&R.tape, mp, cell);", (unsigned)h->cell.at);
    char all[SWEEP_HELD * 24 + 1] = "";
    size_t len = 0;
    for (int i = 0; i < h->n; i++)
        len += (size_t)snprintf(all + len, sizeof all - len, "(int64_t)v%d, ", (int)h->v[i].n);
    line(g, at, "int64_t all[] = {%smp};", all);
    line(g, at, "left%u = %s(all, &wait%u);", id, name, id);
    for (int i = 0; i < h->n; i++)
        if (changes[i]) line(g, at, "v%d = (Val)all[%d];", (int)h->v[i].n, i);
    if (changes[h->n]) line(g, at, "mp = all[%d];", h->n);
    if (h->cell.known) line(g, at, "f_get(mp, &cell);"); /* it is still small */
    g->depth--;
    line(g, at, "}");
}

static Way known_loop(Gen *g, Held *h, uint32_t at) {
    const Op *op = &g->p->ops[at];
    bool stack_loop = op->kind == OP_LOOP;
    uint32_t end = op->arg;
    bool uses = false, stays = stays_on_cell(g->p, at, end, &uses) && uses;
    no_literals(g, h, at, false);
    if (stays) {
        load_cell(g, h, at, false);
        h->cell.dirty = true;
        h->cell.at = at;
    } else {
        leave_cell(g, h, at);
    }
    all_in_vars(g, h, at);
    Held b = *h;
    int below = g->below;
    line(g, at, stack_loop ? "for (;;) {" : "do {");
    g->depth++;
    go_back(g, h, at, false);
    if (g->fast && g->out) sweep(g, h, at);
    Way way = walk(g, &b, at + 1, end, false);
    if (way != GOES_ON) return way;
    here(g, &b, end, false);
    if (stack_loop && !want(g, &b, end, 1)) return LOST;
    no_literals(g, &b, end, false);
    if (stays) load_cell(g, &b, end, false);
    else store_cell(g, &b, end);
    if (stack_loop) line(g, end, "again = %s(%s);", take(g), expr(pop(&b)).s);
    if (g->below > below) {
        if (h->n + g->below - below > MAX_HELD) return LOST;
        also_below(h, g->below - below);
    }
    if (b.n != h->n) return LOST;
    move_to(g, end, &b, h);
    if (stack_loop) line(g, end, "if (!again) break;");
    g->depth--;
    line(g, end, "%s", stack_loop ? "}" : cell_test(g, &b));
    if (!stays) h->cell = b.cell;
    return GOES_ON;
}

/* One call, if or loop. Only for when g->sure is set. */
static Way known(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    switch (g->p->ops[at].kind) {
    case OP_CALL: {
        if (!want(g, h, at, 1)) return LOST;
        Held was = *h;
        Item to = pop(h);
        if (is_block(g, to)) return call_known(g, h, at, (uint32_t)to.n, tail, last);
        if (g->fast && g->guessing && to.kind == IN_VAR && g->likely[at])
            return call_likely(g, h, at, to, g->likely[at], &was, tail, last);
        bool guess = g->fast && g->guessing && g->guess.kind == KNOWN && to.kind == IN_VAR && !last;
        return guess ? call_guessed(g, h, at, to, &was, tail) : LOST;
    }
    case OP_IF:
    case OP_IF_ELSE: return known_if(g, h, at, tail, last);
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
    return way == GOES_ON ? dry.below : -1;
}

/* Writes from..to-1 in the plain form. All values must be on the stack. */
static void plain(Gen *g, uint32_t from, uint32_t to, bool last) {
    to_r(g, from);
    emit_plain(g->p, g->out, g->depth, from, to, last);
    from_r(g, to - 1);
}

static Way control(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    const Program *p = g->p;
    const Op *op = &p->ops[at];
    if (g->sure) return known(g, h, at, tail, last);
    bool loop = op->kind == OP_LOOP || op->kind == OP_MLOOP;
    uint32_t end = loop ? op->arg + 1 : at + 1;

    int below = probe(g, h, at, tail, last);
    if (below >= 0 && h->n + below <= MAX_HELD) {
        Held was = *h;
        if (below) {
            if (g->fast) line(g, at, "if (RARELY(R.sp < %d)) goto %s;", below, slow(g, h, at, false).s);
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

    if (loop) {
        leave_cell(g, h, at);
        flush(g, h, at);
        line(g, at, op->kind == OP_LOOP ? "for (;;) {" : "do {");
        g->depth++;
        go_back(g, h, at, false);
        walk(g, h, at + 1, op->arg, false);
        here(g, h, op->arg, false);
        if (op->kind == OP_LOOP) {
            want(g, h, op->arg, 1);
            line(g, op->arg, "again = %s(%s);", take(g), expr(pop(h)).s);
        }
        store_cell(g, h, op->arg);
        flush(g, h, op->arg);
        if (op->kind == OP_LOOP) line(g, op->arg, "if (!again) break;");
        g->depth--;
        line(g, op->arg, "%s", op->kind == OP_LOOP ? "}" : cell_test(g, h));
        return GOES_ON;
    }

    if (op->kind == OP_CALL && h->n && is_block(g, h->v[h->n - 1])) {
        unsigned n = (unsigned)pop(h).n;
        leave_cell(g, h, at);
        flush(g, h, at);
        if (last) {
            line(g, at, "R.mp = mp; return %u;", n);
            return ENDS;
        }
        if (!tail) enter(g, at);
        line(g, at, "R.mp = mp; R.depth = depth + %d; run_block(%u);", g->inside + !tail, n);
        line(g, at, "mp = R.mp; R.depth = depth;");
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
        if (!last) {
            leave_cell(g, h, at);
            /* The flag stays in its variable while the others go. */
            flush(g, h, at);
        }
        line(g, at, "if (%s(%s)) {", take(g), expr(flag).s);
        for (int i = 0; i < parts; i++) {
            Held b = *h;
            g->depth++;
            if (!tail) enter(g, at);
            g->inside += !tail;
            Way way = walk_block(g, &b, i ? no : yes, last);
            g->inside -= !tail;
            if (way == GOES_ON) {
                leave_cell(g, &b, at);
                flush(g, &b, at);
                if (last) line(g, at, "R.mp = mp; return 0;");
            }
            g->depth--;
            line(g, at, i + 1 < parts ? "} else {" : "}");
        }
        return last && parts == 2 ? ENDS : GOES_ON;
    }

    leave_cell(g, h, at);
    if (h->n >= (op->kind == OP_CALL ? 1 : parts + 1)) {
        /* The blocks are computed or do something unknown to the stack, but
         * which one it is can still be found without the stack. */
        parts = op->kind == OP_IF_ELSE ? 2 : 1;
        Item second = parts == 2 ? pop(h) : (Item){NUMBER, 0, 0}, first = pop(h);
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
            line(g, at, "R.mp = mp; return t;");
            return ENDS;
        }
        line(g, at, "if (t) {");
        g->depth++;
        if (!tail) enter(g, at);
        line(g, at, "R.mp = mp; R.depth = depth + %d; run_block(t);", g->inside + !tail);
        line(g, at, "mp = R.mp; R.depth = depth;");
        g->depth--;
        line(g, at, "}");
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

/* Writes or probes the operations from..to-1. `last` says that the function
 * being written ends after them. */
static Way walk(Gen *g, Held *h, uint32_t from, uint32_t to, bool last) {
    const Program *p = g->p;
#define WANT(n) do { if (!want(g, h, i, n)) return LOST; } while (0)
#define PUSH(item) do { if (!push(g, h, i, item)) return LOST; } while (0)
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
        unsigned at = (unsigned)i;
        here(g, h, i, false);
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = p->lits[op->arg];
            PUSH((val_is_small(v) ? (Item){NUMBER, val_small(v), i} : (Item){LITERAL, op->arg, i}));
            continue;
        }
        case OP_BLOCK:
            PUSH(((Item){NUMBER, op->arg, i}));
            i = p->blocks[op->arg - 1].close;
            continue;

        case OP_CALL: case OP_IF: case OP_IF_ELSE: case OP_LOOP: case OP_MLOOP: {
            bool tail = i + 1 < p->nops && p->ops[i + 1].kind == OP_RETURN;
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
            if (a.kind == IN_VAR) {
                if (h->n == MAX_HELD) {
                    if (g->sure) return LOST;
                    /* Pushing would let go of the value, so it is read again. */
                    flush(g, h, i);
                    want(g, h, i, n);
                    a = h->v[0];
                }
                Item r = new_var(g, h);
                line(g, i, g->fast ? "%s = %s;" : "%s = val_keep(%s);", expr(r).s, expr(a).s);
                a = r;
            }
            PUSH(a);
            continue;
        }
        case OP_DROP: {
            WANT(1);
            Item a = pop(h);
            if (a.kind == IN_VAR && !g->fast) line(g, i, "val_drop(%s);", expr(a).s);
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
            load_cell(g, h, i, false);
            Item r = new_var(g, h);
            line(g, i, g->fast ? "%s = cell;" : cell_is_replaced(p, i) ? "%s = tape_take(&R.tape, mp);"
                                              : "%s = val_keep(tape_get(&R.tape, mp));", expr(r).s);
            PUSH(r);
            continue;
        }
        case OP_SET: {
            WANT(1);
            Item a = pop(h);
            bool big = a.kind == LITERAL;
            line(g, i, g->fast && !big ? "cell = %s;" : "R.at = %2$u; tape_set(&R.tape, mp, %1$s);", expr(a).s, at);
            g->tape = true;
            h->cell.known = h->cell.dirty = !big;
            h->cell.at = i;
            continue;
        }
        case OP_GOTO:
        case OP_MOVE: {
            bool go = op->kind == OP_GOTO;
            WANT(1);
            leave_cell(g, h, i);
            Held was = *h;
            Item where = pop(h);
            g->moves = true;
            if (!g->fast) line(g, i, "mp = r_%s(%u, mp, %s);", go ? "goto" : "move", at, expr(where).s);
            else if (where.kind == LITERAL) line(g, i, "goto %s;", slow(g, &was, i, false).s);
            else if (go) line(g, i, "mp = val_small(%s);", expr(where).s);
            else line(g, i, "FAST_MOVE(val_small(%s), %s);", expr(where).s, slow(g, &was, i, false).s);
            continue;
        }
        case OP_UP:
        case OP_DOWN: {
            bool up = op->kind == OP_UP;
            leave_cell(g, h, i);
            g->moves = true;
            if (!g->fast) {
                line(g, i, "mp = r_%s(%u, mp);", up ? "up" : "down", at);
                continue;
            }
            /* The fast version takes several steps at once. */
            unsigned steps = 1;
            while (i + steps < to && p->ops[i + steps].kind == op->kind) steps++;
            line(g, i, "FAST_MOVE(%s%u, %s);", up ? "" : "-", steps, slow(g, h, i, false).s);
            i += steps - 1;
            continue;
        }

        case OP_RETURN: case OP_LOOP_END: case OP_MLOOP_END: case OP_KINDS:
            continue; /* these end a range, so they are never inside one */
        default: break;
        }

        if (g->fast && (op->kind == OP_WRITE_CELL || op->kind == OP_PRINT_CELL || op->kind == OP_MOVE_CELL)) {
            g->tape = true;
            store_cell(g, h, i);
            load_cell(g, h, i, false);
            if (op->kind == OP_MOVE_CELL) {
                line(g, i, "FAST_MOVE(val_small(cell), %s);", slow(g, h, i, false).s);
                g->moves = true;
                h->cell.known = false;
            } else {
                line(g, i, "if (RARELY(!f_%s(cell))) goto %s;", op->kind == OP_WRITE_CELL ? "write" : "print",
                     slow(g, h, i, false).s);
            }
            continue;
        }

        /* All others take their values and leave their results in the same way. */
        const OpInfo *info = &op_info[op->kind];
        bool uses_cell = uses_mp(op->kind);
        WANT(info->pops);
        if (op->kind == OP_WHERE && h->n == MAX_HELD && !g->sure) flush(g, h, i);
        if (uses_cell) leave_cell(g, h, i);
        if (does_io(op->kind)) store_cell(g, h, i);
        if (!has_fast(op->kind)) leave_cell(g, h, i); /* the slow version may do it */
        g->tape |= uses_cell || does_io(op->kind);
        g->moves |= op->kind == OP_MOVE_CELL;
        Held was = *h;
        h->n -= info->pops;
        const Item *in = was.v + h->n;
        if (op->kind == OP_NEG && in[0].kind == NUMBER && in[0].n != VAL_SMALL_MIN) {
            PUSH(((Item){NUMBER, -in[0].n, i}));
            continue;
        }

        /* The results go in variables even if there is no room to hold them all:
         * then the values under them are the ones to go on the stack. */
        Item got[2];
        for (int j = info->pushes; j-- > 0;) {
            int var = 0;
            for (bool used = true; used;) { /* free of the held and the new ones */
                used = j + 1 < info->pushes && got[j + 1].n == var;
                for (int m = 0; m < h->n; m++) used |= h->v[m].kind == IN_VAR && h->v[m].n == var;
                var += used;
            }
            if (var >= g->vars) g->vars = var + 1;
            got[j] = (Item){IN_VAR, var, at};
        }

        const char *name = op_fn[op->kind] + strlen("ppmp_");
        /* a * b % n is one step, since a * b may well not be small. */
        Val by = op->kind == OP_MUL && i + 2 < to && op[1].kind == OP_PUSH && op[2].kind == OP_MOD
                     ? p->lits[op[1].arg] : VAL_ZERO;
        if (val_is_small(by) && val_small(by) > 0 && !(g->fast && (in[0].kind == LITERAL || in[1].kind == LITERAL))) {
            char first[32] = "f_mul_mod(";
            if (!g->fast) snprintf(first, sizeof first, "r_mul_mod(%u, ", at);
            line(g, i, "%s = %s%s, %s, INT64_C(%lld));", expr(got[0]).s, first, expr(in[0]).s, expr(in[1]).s,
                 (long long)val_small(by));
            PUSH(got[0]);
            i += 2;
            continue;
        }
        if (g->fast && (op->kind == OP_DIV || op->kind == OP_MOD) && in[0].kind != LITERAL &&
            in[1].kind == NUMBER && in[1].n > 0) {
            line(g, i, "%s = f_%s_by(%s, INT64_C(%lld));", expr(got[0]).s, name, expr(in[0]).s, (long long)in[1].n);
        } else if (g->fast && op->kind == OP_WHERE) {
            line(g, i, "FAST(%s, f_where(mp, &x_), %s);", expr(got[0]).s, slow(g, &was, i, false).s);
        } else if (g->fast && has_fast(op->kind)) {
            char function[32];
            snprintf(function, sizeof function, "f_%s", name);
            fast_op(g, i, &was, function, in, info->pops, got, info->pushes);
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
            if (info->pushes > 1) snprintf(rest, sizeof rest, ", &%s", expr(got[0]).s);
            line(g, i, "%s = r_%s(%u, %s%s%s%s);", expr(got[info->pushes - 1]).s, name, at, expr(in[0]).s,
                 info->pops > 1 ? ", " : "", info->pops > 1 ? expr(in[1]).s : "", rest);
        } else {
            /* Input and output get their values over the stack, which
             * costs little next to what they do. */
            for (int j = 0; j < info->pops; j++) line(g, i, "r_push(%u, %s);", at, expr(in[j]).s);
            if (uses_cell) line(g, i, "R.mp = mp;");
            line(g, i, "%s(%u, %s(&R));", reads_input(op->kind) ? "READ" : "OP", at, op_fn[op->kind]);
            if (op->kind == OP_MOVE_CELL) line(g, i, "mp = R.mp;");
            for (int j = info->pushes; j-- > 0;) line(g, i, "%s = r_pop();", expr(got[j]).s);
        }
        for (int j = 0; j < info->pushes; j++) PUSH(got[j]);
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
    g->moves = g->tape = false;
    unwrite(g, 0);
    Way way = walk(g, &h, g->from, g->to, true);
    if (way == ENDS) return false;
    e->moves |= g->moves;
    e->tape |= g->tape;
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
           e->moves != was.moves || e->tape != was.tape;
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
    }
    g->guess.leaves = g->guess.takes + best - MAX_TAKES;
    if (g->guess.leaves > MAX_LEAVES) g->guess.kind = UNKNOWN;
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
static void emit_guesses(const Gen *g, FILE *out) {
    Effect guess = g->guess;
    if (guess.kind != KNOWN) return;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {
            fputs("\nstatic ", out);
            result_type(out, guess);
            fputs(" (*const guesses[NBLOCKS + 1])(uint32_t, int64_t", out);
            for (int i = 0; i < guess.takes; i++) fputs(", Val", out);
            fputs(") = {\n    0,", out);
        }
        for (uint32_t n = 1; n <= g->p->nblocks; n++) {
            Effect e = g->effect[n];
            int rest = guess.takes - e.takes;
            bool fits = e.kind == KNOWN && rest >= 0 && e.leaves + rest == guess.leaves;
            if (pass) {
                if (fits) fprintf(out, " %c%u,", rest ? 'g' : 'r', (unsigned)n);
                else fputs(" 0,", out);
                continue;
            }
            if (!fits || !rest) continue;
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
    Effect e = g->regs ? g->effect[g->block] : (Effect){KNOWN, 0, 0, true, true};
    Held h = {.n = e.takes};
    for (int i = 0; i < e.takes; i++) h.v[i] = (Item){IN_VAR, i, from - 1};
    g->fast = fast;
    g->inside = g->nest = 0;
    g->sure = g->regs;
    g->from = from;
    g->to = to;
    unwrite(g, 0);
    if (walk(g, &h, from, to, g->block != 0) != GOES_ON) return;

    uint32_t end = to < g->p->nops ? to : to - 1;
    leave_cell(g, &h, end);
    if (!g->regs) {
        flush(g, &h, end);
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

/* Writes the body of a function. The variables come first, so the rest is kept
 * until their number is known. */
static void emit_body(Gen *g, FILE *out, const char *head, uint32_t from, uint32_t to) {
    int takes = g->regs ? g->effect[g->block].takes : 0;
    Item params[MAX_TAKES];
    for (int i = 0; i < takes; i++) params[i] = (Item){IN_VAR, i, from};
    char *text = NULL, *sweeps = NULL, *more_vars = NULL;
    size_t len = 0, sweeps_len = 0, more_len = 0;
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
        if (to - from <= MAX_TWICE) emit_version(g, true, from, to);
        fputs("\n    /* The same for all values. */\nslow:;\n", g->out);
        g->depth = 1;
        emit_version(g, false, from, to);
        fputs("\n    /* From the first to the second. */\n", g->out);
        g->depth = 1;
        done = write_exits(g);
        forget_exits(g, from, to);
        if (fclose(g->out) || fclose(g->sweeps) || fclose(g->more_vars)) ppmp_fatal("out of memory");
        g->out = NULL;
        if (!done && !g->guessing) ppmp_fatal("ppmp build lost its way, which is a bug in ppmp");
    }

    fwrite(sweeps, 1, sweeps_len, out);
    fprintf(out, "%s {\n    uint32_t t = 0;\n    bool again = false;\n", head);
    fwrite(more_vars, 1, more_len, out);
    if (!g->block) fputs("    const uint32_t depth = 0;\n", out);
    else if (!g->regs) fputs("    const uint32_t depth = R.depth;\n", out);
    if (!g->regs) fputs("    int64_t mp = R.mp;\n", out);
    fputs("    Val cell;\n", out);
    for (int i = takes; i < g->vars; i++) fprintf(out, "    Val v%d;\n", i);
    /* The fast version has no tests for too many nested calls. */
    fprintf(out, "    const bool shallow = depth <= PPMP_MAX_DEPTH - %d;\n", g->deepest);
    fprintf(out, "top:;\n    if (RARELY(!(shallow && (%s)))) goto slow;\nfast:;\n",
            all_small(params, takes).s);
    fwrite(text, 1, len, out);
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
    if (e.takes) emit_plain(p, out, 2, b->open + 1, b->close, true);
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
    "#include <pthread.h>\n"
    "\n"
    "static void ppmp_stop(const char *msg) {\n"
    "    ppmp_flush(&R);\n"
    "    ppmp_host_error(ppmp_file, ppmp_pos[R.at][0], ppmp_pos[R.at][1], msg);\n"
    "    exit(1);\n"
    "}\n"
    "\n"
    "static void ppmp_fatal_hook(const char *msg) {\n"
    "    static bool again;\n"
    "    if (again) _exit(1);\n"
    "    again = true;\n"
    "    ppmp_mem_set_limit(0);\n"
    "    ppmp_stop(msg);\n"
    "}\n"
    "\n"
    "/* Runs one operation and stops the program if it fails. */\n"
    "#define OP(i, call) do { R.at = (i); if (call) ppmp_stop(R.err); } while (0)\n"
    "/* The same for an operation that reads, which may have to wait for input. */\n"
    "#define READ(i, call) do { \\\n"
    "        int st_; \\\n"
    "        R.at = (i); \\\n"
    "        while ((st_ = (call)) == PPMP_WAIT) ppmp_host_read(&R); \\\n"
    "        if (st_) ppmp_stop(R.err); \\\n"
    "    } while (0)\n"
    "\n"
    "/* A block returns the block that its last operation calls, or 0. */\n"
    "typedef uint32_t (*Block)(void);\n"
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
    "static void *ppmp_thread(void *arg) {\n"
    "    (void)arg;\n"
    "    program();\n"
    "    return NULL;\n"
    "}\n"
    "\n"
    "int main(int argc, char **argv) {\n"
    "    uint64_t seed = 0;\n"
    "    bool have_seed = false;\n"
    "    size_t limit = 0;\n"
    "    for (int i = 1; i < argc; i++) {\n"
    "        int known = ppmp_host_option(argc, argv, &i, argv[0], &seed, &have_seed, &limit);\n"
    "        if (known < 0) return 2;\n"
    "        if (!known) {\n"
    "            fprintf(stderr, \"%s: unknown argument %s\\nusage: %s [--seed N] [--max-memory SIZE]\\n\",\n"
    "                    argv[0], argv[i], argv[0]);\n"
    "            return 2;\n"
    "        }\n"
    "    }\n"
    "#if USES_RANDOM\n" /* asking the system for a seed takes a while */
    "    if (!have_seed) seed = ppmp_host_seed();\n"
    "#endif\n"
    "    ppmp_set_fatal(ppmp_fatal_hook);\n"
    "    ppmp_init(&R, seed);\n"
    "    R.out_fn = ppmp_host_write;\n"
    "    tape_use_window(&R.tape);\n"
    "    literals();\n"
    "    ppmp_mem_set_limit(limit);\n"
    "\n"
    "#if NBLOCKS == 0\n"
    "    program();\n"
    "#else\n"
    "    /* Nested calls use the C stack, so the program runs on a thread with\n"
    "     * a stack large enough for PPMP_MAX_DEPTH of them. */\n"
    "    pthread_attr_t attr;\n"
    "    pthread_t thread;\n"
    "    if (pthread_attr_init(&attr) == 0 &&\n"
    "        pthread_attr_setstacksize(&attr, (size_t)256 << 20) == 0 &&\n"
    "        pthread_create(&thread, &attr, ppmp_thread, NULL) == 0)\n"
    "        pthread_join(thread, NULL);\n"
    "    else\n"
    "        program();\n"
    "#endif\n"
    "\n"
    "    ppmp_flush(&R);\n"
    "    return 0;\n"
    "}\n";

void compile_to_c(const Program *p, FILE *out) {
    fputs("/* Made by ppmp build from ", out);
    for (const char *s = p->file; *s; s++) /* keep the comment closed */
        fputc(*s == '*' || *s == '/' || (unsigned char)*s < 0x20 ? '_' : *s, out);
    fputs(". */\n", out);
    fputs("#define PPMP_FN static __attribute__((unused))\n", out);
    fprintf(out, "#define NBLOCKS %u\n", (unsigned)p->nblocks);
    fputs(ppmp_runtime_source, out);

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
    fprintf(out, "static Val L[%u];\n\n", (unsigned)p->nlits + 1);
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
    for (uint32_t i = 0; i < p->nlits; i++)
        if (!val_is_small(p->lits[i]))
            fprintf(out, "    L[%u] = val_from_bytes(lit%u, sizeof lit%u);\n",
                    (unsigned)i, (unsigned)i, (unsigned)i);
    fputs("}\n\n", out);

    Gen g = {.p = p, .effect = calloc((size_t)p->nblocks + 1, sizeof(Effect)),
             .places = calloc((size_t)p->nops * 2 + 2, sizeof(Place)),
             .written = calloc((size_t)p->nblocks + 1, sizeof(bool)),
             .log = calloc((size_t)p->nblocks + 1, sizeof(uint32_t))};
    if (!g.effect || !g.places || !g.written || !g.log) ppmp_fatal("out of memory");
    g.sure = g.regs = true;
    find_effects(&g);
    find_guess(&g);
    find_likely(&g);

    for (uint32_t b = 1; b <= p->nblocks; b++) {
        fprintf(out, "static uint32_t b%u(void);\n", (unsigned)b);
        if (g.effect[b].kind != KNOWN) continue;
        head_of(out, 'r', b, g.effect[b]);
        fputs(";\n", out);
    }
    fputs("static const Block blocks[] = {", out);
    for (uint32_t b = 0; b < p->nblocks; b++)
        fprintf(out, "%sb%u,", b % 10 ? " " : "\n    ", (unsigned)b + 1);
    fputs("\n    0\n};\n", out);

    emit_guesses(&g, out);
    for (uint32_t b = 1; b <= p->nblocks; b++) emit_block(&g, out, b);

    /* Inside main, which runs once, a compiler does not try to make it fast. */
    fputc('\n', out);
    g.block = 0;
    g.regs = false;
    emit_body(&g, out, "__attribute__((noinline)) static void program(void)", 0, p->nops);
    free(g.effect);
    free(g.likely);
    free(g.places);
    free(g.exits);
    free(g.written);
    free(g.log);
    fputs(postlude, out);
}
