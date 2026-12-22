/* PPMP to C, for `ppmp build`.
 *
 * The C file holds the whole runtime followed by the program. Values that the
 * program works on are kept in C variables where that is possible, and the
 * operations themselves use the same runtime functions as the interpreter, so
 * a compiled program cannot drift away from an interpreted one.
 */
#include "compile.h"

#include <stdarg.h>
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
 * pushed here; their bodies become functions of their own. */
static void emit_plain(const Program *p, FILE *out, int depth, uint32_t from, uint32_t to) {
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
            if (tail) fputs("return t;", out);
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
                    (unsigned)i, op_fn[op->kind]);
            break;
        }
        fprintf(out, " /* %u:%u */\n", (unsigned)op->line, (unsigned)op->col);
    }
}

/* ------------------------------------------------------------------ */
/* The fast form                                                       */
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
 * put on the stack in memory. */

#define MAX_HELD 24 /* values held in variables at once */
#define MAX_VARS (MAX_HELD + 8)
#define MAX_TAKES 6 /* values a function rN takes and leaves */
#define MAX_LEAVES 6
#define MAX_NEST 6 /* blocks written inside one another */

/* A value the generator holds. */
typedef struct {
    enum { IN_VAR, NUMBER, LITERAL } kind;
    int64_t n; /* the variable, the number, or the index of the literal */
    uint32_t at; /* the operation that pushed it, for errors about the stack */
} Item;

typedef struct {
    Item v[MAX_HELD]; /* the top is last */
    int n;
} Held;

/* What a block does to the stack. A block starts as NEVER, which means that no
 * way through it is known to return, and can only move down this list. */
typedef struct {
    enum { NEVER, KNOWN, UNKNOWN } kind;
    int takes, leaves;
} Effect;

typedef enum {
    GOES_ON,
    ENDS, /* what follows is not reached from here */
    LOST  /* the effect cannot be known; only while probing */
} Way;

typedef struct {
    const Program *p;
    Effect *effect; /* of block n at effect[n] */
    FILE *out;      /* NULL while probing */
    int depth;      /* of indentation */

    /* The function being written: rN, bN or, with block 0, the program. */
    uint32_t block;
    bool regs; /* it is rN */
    int vars;  /* variables used so far */

    /* True while probing, and where a probe has shown that the held values are
     * all that is needed. */
    bool sure;
    int below; /* values the probe has taken from below the ones it began with */

    uint32_t from, to; /* the block being written or probed */
    int nest;          /* blocks around it that are written in the same function */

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
typedef struct { char s[48]; } Expr;
static Expr expr(Item it) {
    Expr e;
    if (it.kind == IN_VAR) snprintf(e.s, sizeof e.s, "v%d", (int)it.n);
    else if (it.kind == NUMBER) snprintf(e.s, sizeof e.s, "val_of_small(INT64_C(%lld))", (long long)it.n);
    else snprintf(e.s, sizeof e.s, "val_keep(L[%lld])", (long long)it.n);
    return e;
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
    for (int i = 0; i < h->n; i++) line(g, at, "r_push(%u, %s);", (unsigned)h->v[i].at, expr(h->v[i]).s);
    h->n = 0;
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
}

/* Makes sure that at least n values are held. */
static bool want(Gen *g, Held *h, uint32_t at, int n) {
    int more = n - h->n;
    if (more <= 0) return true;
    if (g->sure) g->below += more;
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
        move_to(g, at, h, &params);
        line(g, at, "goto top;");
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

    char args[MAX_TAKES * 50] = "";
    size_t len = 0;
    h->n -= e.takes;
    for (int i = 0; i < e.takes; i++)
        len += (size_t)snprintf(args + len, sizeof args - len, "%s%s", i ? ", " : "",
                                expr(h->v[h->n + i]).s);
    if (!tail) line(g, at, "r_enter(%u);", (unsigned)at);
    if (h->n + e.leaves > MAX_HELD) return LOST;
    int base = h->n;
    for (int i = 0; i < e.leaves; i++) {
        Item var = new_var(g, h);
        var.at = at;
        h->v[h->n++] = var;
    }
    if (e.leaves) line(g, at, "%s = r%u(%s);", expr(h->v[h->n - 1]).s, (unsigned)n, args);
    else line(g, at, "r%u(%s);", (unsigned)n, args);
    for (int i = 0; i + 1 < e.leaves; i++) line(g, at, "%s = O[%d];", expr(h->v[base + i]).s, i);
    if (!tail) line(g, at, "ppmp_leave(&R);");
    return GOES_ON;
}

/* A block can be written right where it is called if it stands there. */
static bool stands_here(const Gen *g, uint32_t n) {
    const Block *b = &g->p->blocks[n - 1];
    return g->nest < MAX_NEST && b->open >= g->from && b->open < g->to;
}

static Way walk_block(Gen *g, Held *h, uint32_t n, bool last) {
    const Block *b = &g->p->blocks[n - 1];
    uint32_t from = g->from, to = g->to;
    g->from = b->open + 1;
    g->to = b->close;
    g->nest++;
    Way way = walk(g, h, g->from, g->to, last);
    g->nest--;
    g->from = from;
    g->to = to;
    return way;
}

/* One of the blocks of an if. */
static Way branch(Gen *g, Held *h, uint32_t at, uint32_t n, bool tail, bool last) {
    if (!stands_here(g, n)) return call_known(g, h, at, n, tail, last);
    if (!tail) line(g, at, "r_enter(%u);", (unsigned)at);
    Way way = walk_block(g, h, n, last);
    if (!tail && way == GOES_ON) line(g, at, "ppmp_leave(&R);");
    return way;
}

/* The values that `h` gained below while probing are there on the other ways
 * through the program too. */
static void also_below(Held *h, int n) {
    for (int i = h->n; i-- > 0;) h->v[i + n] = h->v[i];
    for (int i = 0; i < n; i++) h->v[i] = (Item){IN_VAR, MAX_VARS, 0};
    h->n += n;
}

static Way known_if(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    bool two = g->p->ops[at].kind == OP_IF_ELSE;
    if (!want(g, h, at, two ? 3 : 2)) return LOST;
    Item no = two ? pop(h) : (Item){NUMBER, 0, 0}, yes = pop(h);
    if (!is_block(g, yes) || (two && !is_block(g, no))) return LOST;
    all_in_vars(g, h, at); /* while it knows that the flag's variable is in use */
    Item flag = pop(h);

    Held a = *h, b = *h;
    int below = g->below;
    line(g, at, "if (r_take(%s)) {", expr(flag).s);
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
    if (way_a == GOES_ON) move_to(g, at, &a, &meet);
    g->depth--;
    if (!two) {
        line(g, at, "}");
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
    if (way_b == GOES_ON) {
        if (way_a == GOES_ON) {
            if (b.n != meet.n) return LOST;
            move_to(g, at, &b, &meet);
        } else {
            meet = b;
        }
    }
    g->depth--;
    line(g, at, "}");
    *h = meet;
    return way_a == ENDS && way_b == ENDS ? ENDS : GOES_ON;
}

static Way known_loop(Gen *g, Held *h, uint32_t at) {
    const Op *op = &g->p->ops[at];
    bool stack_loop = op->kind == OP_LOOP;
    uint32_t end = op->arg;
    all_in_vars(g, h, at);
    Held b = *h;
    int below = g->below;
    line(g, at, stack_loop ? "for (;;) {" : "do {");
    g->depth++;
    Way way = walk(g, &b, at + 1, end, false);
    if (way != GOES_ON) return way;
    if (stack_loop) {
        if (!want(g, &b, end, 1)) return LOST;
        line(g, end, "bool again = r_take(%s);", expr(pop(&b)).s);
    }
    if (g->below > below) {
        if (h->n + g->below - below > MAX_HELD) return LOST;
        also_below(h, g->below - below);
    }
    if (b.n != h->n) return LOST;
    move_to(g, end, &b, h);
    if (stack_loop) line(g, end, "if (!again) break;");
    g->depth--;
    line(g, end, stack_loop ? "}" : "} while (ppmp_cell_test(&R));");
    return GOES_ON;
}

/* One call, if or loop. Only for when g->sure is set. */
static Way known(Gen *g, Held *h, uint32_t at, bool tail, bool last) {
    switch (g->p->ops[at].kind) {
    case OP_CALL: {
        if (!want(g, h, at, 1)) return LOST;
        Item to = pop(h);
        return is_block(g, to) ? call_known(g, h, at, (uint32_t)to.n, tail, last) : LOST;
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
static int probe(const Gen *g, const Held *h, uint32_t at, bool tail, bool last) {
    Gen dry = *g;
    dry.out = NULL;
    dry.sure = true;
    dry.below = 0;
    dry.tails = NULL;
    Held held = *h;
    return known(&dry, &held, at, tail, last) == GOES_ON ? dry.below : -1;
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
            line(g, at, "if (R.sp >= %d) {", below);
            g->depth++;
            take_below(g, h, at, below);
        }
        g->sure = true;
        Way way = known(g, h, at, tail, last);
        g->sure = false;
        if (!below) return way;
        flush(g, h, end - 1);
        g->depth--;
        line(g, at, "} else {");
        g->depth++;
        flush(g, &was, at);
        emit_plain(p, g->out, g->depth, at, end);
        g->depth--;
        line(g, at, "}");
        return GOES_ON;
    }

    if (loop) {
        flush(g, h, at);
        line(g, at, op->kind == OP_LOOP ? "for (;;) {" : "do {");
        g->depth++;
        walk(g, h, at + 1, op->arg, false);
        if (op->kind == OP_LOOP) {
            want(g, h, op->arg, 1);
            line(g, op->arg, "bool again = r_take(%s);", expr(pop(h)).s);
            flush(g, h, op->arg);
            line(g, op->arg, "if (!again) break;");
        } else {
            flush(g, h, op->arg);
        }
        g->depth--;
        line(g, op->arg, op->kind == OP_LOOP ? "}" : "} while (ppmp_cell_test(&R));");
        return GOES_ON;
    }

    if (op->kind == OP_CALL && h->n && is_block(g, h->v[h->n - 1])) {
        unsigned n = (unsigned)pop(h).n;
        flush(g, h, at);
        if (last) {
            line(g, at, "return %u;", n);
            return ENDS;
        }
        line(g, at, "r_enter(%u); run_block(%u);", (unsigned)at, n);
        return GOES_ON;
    }

    /* An if at the end of the function, with its blocks right there. */
    int parts = op->kind == OP_IF ? 1 : 2;
    bool here = last && op->kind != OP_CALL && h->n >= parts;
    for (int i = 1; here && i <= parts; i++)
        here = is_block(g, h->v[h->n - i]) && stands_here(g, (uint32_t)h->v[h->n - i].n);
    if (here) {
        want(g, h, at, parts + 1);
        uint32_t no = parts == 2 ? (uint32_t)pop(h).n : 0, yes = (uint32_t)pop(h).n;
        line(g, at, "if (r_take(%s)) {", expr(pop(h)).s);
        for (int i = 0; i < parts; i++) {
            Held b = *h;
            g->depth++;
            if (walk_block(g, &b, i ? no : yes, true) == GOES_ON) {
                flush(g, &b, at);
                line(g, at, "return 0;");
            }
            g->depth--;
            line(g, at, i + 1 < parts ? "} else {" : "}");
        }
        return parts == 2 ? ENDS : GOES_ON;
    }

    flush(g, h, at);
    emit_plain(p, g->out, g->depth, at, at + 1);
    return last ? ENDS : GOES_ON;
}

/* ------------------------------------------------------------------ */
/* All other operations                                                */
/* ------------------------------------------------------------------ */

/* Writes or probes the operations from..to-1. `last` says that the function
 * being written ends after them. */
static Way walk(Gen *g, Held *h, uint32_t from, uint32_t to, bool last) {
    const Program *p = g->p;
#define WANT(n) do { if (!want(g, h, i, n)) return LOST; } while (0)
#define PUSH(item) do { if (!push(g, h, i, item)) return LOST; } while (0)
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
        unsigned at = (unsigned)i;
        const char *math = NULL;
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
            if (op->kind == OP_LOOP || op->kind == OP_MLOOP) i = op->arg;
            continue;
        }

        case OP_ADD: math = "add"; break;
        case OP_SUB: math = "sub"; break;
        case OP_MUL: math = "mul"; break;
        case OP_DIV: math = "div"; break;
        case OP_MOD: math = "mod"; break;
        case OP_EQ: math = "equal"; break;
        case OP_LT: math = "less"; break;
        case OP_GT: math = "greater"; break;

        case OP_NEG:
        case OP_NOT: {
            WANT(1);
            Item a = pop(h);
            if (op->kind == OP_NEG && a.kind == NUMBER && a.n != VAL_SMALL_MIN) {
                PUSH(((Item){NUMBER, -a.n, i}));
                continue;
            }
            Item r = new_var(g, h);
            if (op->kind == OP_NEG) line(g, i, "%s = r_negate(%u, %s);", expr(r).s, at, expr(a).s);
            else line(g, i, "%s = r_not(%s);", expr(r).s, expr(a).s);
            PUSH(r);
            continue;
        }

        case OP_DUP:
        case OP_OVER: {
            WANT(op->kind == OP_DUP ? 1 : 2);
            Item a = h->v[h->n - (op->kind == OP_DUP ? 1 : 2)];
            if (a.kind == IN_VAR) {
                if (h->n == MAX_HELD) {
                    if (g->sure) return LOST;
                    /* Pushing would let go of the value, so it is read again. */
                    flush(g, h, i);
                    want(g, h, i, op->kind == OP_DUP ? 1 : 2);
                    a = h->v[0];
                }
                Item r = new_var(g, h);
                line(g, i, "%s = val_keep(%s);", expr(r).s, expr(a).s);
                a = r;
            }
            PUSH(a);
            continue;
        }
        case OP_DROP: {
            WANT(1);
            Item a = pop(h);
            if (a.kind == IN_VAR) line(g, i, "val_drop(%s);", expr(a).s);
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
            Item r = new_var(g, h);
            line(g, i, "%s = val_keep(tape_get(&R.tape, R.mp));", expr(r).s);
            PUSH(r);
            continue;
        }
        case OP_SET:
            WANT(1);
            line(g, i, "R.at = %u; tape_set(&R.tape, R.mp, %s);", at, expr(pop(h)).s);
            continue;
        case OP_GOTO:
            WANT(1);
            line(g, i, "r_goto(%u, %s);", at, expr(pop(h)).s);
            continue;
        case OP_UP:
        case OP_DOWN:
            line(g, i, "TRY(%u, %s(&R));", at, op_fn[op->kind]);
            continue;

        case OP_RETURN: case OP_LOOP_END: case OP_MLOOP_END: case OP_KINDS:
            continue; /* these end a range, so they are never inside one */
        default: break;
        }

        if (math) {
            WANT(2);
            Item b = pop(h), a = pop(h), r = new_var(g, h);
            line(g, i, "%s = r_%s(%u, %s, %s);", expr(r).s, math, at, expr(a).s, expr(b).s);
            PUSH(r);
            continue;
        }

        /* The rest work on text or do input and output. They get their values
         * over the stack, which costs little next to what they do. */
        const OpInfo *info = &op_info[op->kind];
        WANT(info->pops);
        h->n -= info->pops;
        for (int k = 0; k < info->pops; k++)
            line(g, i, "r_push(%u, %s);", at, expr(h->v[h->n + k]).s);
        line(g, i, "%s(%u, %s(&R));", reads_input(op->kind) ? "READ" : "OP", at, op_fn[op->kind]);
        /* The results go in variables even if there is no room to hold them all:
         * then the values under them are the ones to go on the stack. */
        Held got = {.n = info->pushes}, all = *h;
        for (int k = info->pushes; k-- > 0;) {
            Item r;
            int n = 0;
            for (bool used = true; used;) { /* free of the held and the new ones */
                used = false;
                for (int j = 0; j < all.n; j++)
                    used |= all.v[j].kind == IN_VAR && all.v[j].n == n;
                for (int j = k + 1; j < got.n; j++) used |= got.v[j].n == n;
                if (used) n++;
            }
            if (n >= g->vars) g->vars = n + 1;
            r = (Item){IN_VAR, n, at};
            got.v[k] = r;
            line(g, i, "%s = r_pop();", expr(r).s);
        }
        for (int k = 0; k < got.n; k++) PUSH(got.v[k]);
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
    Way way = walk(g, &h, g->from, g->to, true);
    if (way == ENDS) return false;
    int takes = g->below, leaves = h.n;
    if (way == LOST) {
        e->kind = UNKNOWN;
    } else if (was.kind == KNOWN) {
        if (leaves - takes != was.leaves - was.takes) e->kind = UNKNOWN;
        else if (takes > was.takes) e->takes = takes, e->leaves = leaves;
    } else {
        *e = (Effect){KNOWN, takes, leaves};
    }
    if (e->takes > MAX_TAKES || e->leaves > MAX_LEAVES) e->kind = UNKNOWN;
    return e->kind != was.kind || e->takes != was.takes;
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

/* ------------------------------------------------------------------ */
/* Functions                                                           */
/* ------------------------------------------------------------------ */

static void head_of(FILE *out, uint32_t n, Effect e) {
    fprintf(out, "static %s r%u(", e.leaves ? "Val" : "void", (unsigned)n);
    for (int i = 0; i < e.takes; i++) fprintf(out, "%sVal v%d", i ? ", " : "", i);
    fputs(e.takes ? ")" : "void)", out);
}

/* Writes the operations from..to-1 as the body of a function. The variables
 * come first, so the rest is kept until their number is known. */
static void emit_body(Gen *g, FILE *out, uint32_t from, uint32_t to) {
    Effect e = g->regs ? g->effect[g->block] : (Effect){KNOWN, 0, 0};
    Held h = {.n = e.takes};
    for (int i = 0; i < e.takes; i++) h.v[i] = (Item){IN_VAR, i, from - 1};
    char *text = NULL;
    size_t len = 0;
    g->out = open_memstream(&text, &len);
    if (!g->out) ppmp_fatal("out of memory");
    g->depth = 1;
    g->vars = e.takes;
    g->sure = g->regs;
    g->from = from;
    g->to = to;
    g->nest = 0;

    if (walk(g, &h, from, to, g->block != 0) == GOES_ON && to > 0) {
        uint32_t end = to < g->p->nops ? to : to - 1;
        if (!g->regs) {
            flush(g, &h, end);
            if (g->block) line(g, end, "return 0;");
        } else {
            for (int i = 0; i + 1 < h.n; i++) line(g, end, "O[%d] = %s;", i, expr(h.v[i]).s);
            if (h.n) line(g, end, "return %s;", expr(h.v[h.n - 1]).s);
        }
    }
    if (fclose(g->out) != 0) ppmp_fatal("out of memory");
    g->out = NULL;

    fputs(" {\n", out);
    if (!g->regs) fputs("    uint32_t t = 0;\n    bool again = false;\n", out);
    for (int i = e.takes; i < g->vars; i++) fprintf(out, "    Val v%d;\n", i);
    if (g->regs) fputs("top:;\n", out);
    fwrite(text, 1, len, out);
    fputs("}\n", out);
    free(text);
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
        fprintf(out, "static uint32_t b%u(void)", (unsigned)n);
        g->regs = false;
        emit_body(g, out, b->open + 1, b->close);
        return;
    }
    head_of(out, n, e);
    g->regs = true;
    emit_body(g, out, b->open + 1, b->close);

    fprintf(out, "static uint32_t b%u(void) {\n", (unsigned)n);
    fputs("    uint32_t t = 0;\n    bool again = false;\n", out);
    if (e.takes) fprintf(out, "    if (R.sp < %d) {\n", e.takes);
    if (e.takes) emit_plain(p, out, 2, b->open + 1, b->close);
    if (e.takes) fputs("        return 0;\n    }\n", out);
    for (int i = e.takes; i-- > 0;) fprintf(out, "    Val v%d = r_pop();\n", i);
    fprintf(out, "    %sr%u(", e.leaves ? "Val top = " : "", (unsigned)n);
    for (int i = 0; i < e.takes; i++) fprintf(out, "%sv%d", i ? ", " : "", i);
    fputs(");\n", out);
    /* What the block leaves can call for a larger stack, so take the others
     * out of O before anything else happens. */
    for (int i = 0; i + 1 < e.leaves; i++) fprintf(out, "    r_push(%u, O[%d]);\n", (unsigned)b->close, i);
    if (e.leaves) fprintf(out, "    r_push(%u, top);\n", (unsigned)b->close);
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
    "    if (!have_seed) seed = ppmp_host_seed();\n"
    "    ppmp_set_fatal(ppmp_fatal_hook);\n"
    "    ppmp_init(&R, seed);\n"
    "    R.out_fn = ppmp_host_write;\n"
    "    literals();\n"
    "    ppmp_mem_set_limit(limit);\n"
    "\n"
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
    fputs(ppmp_runtime_source, out);

    fputs("\nstatic const char ppmp_file[] = ", out);
    c_string(out, p->file);
    fputs(";\n\n/* The line and column of every operation, for error messages. */\n", out);
    fprintf(out, "static const uint32_t ppmp_pos[%u][2] = {", (unsigned)p->nops + 1);
    for (uint32_t i = 0; i < p->nops; i++)
        fprintf(out, "%s{%u, %u},", i % 8 ? " " : "\n    ", (unsigned)p->ops[i].line,
                (unsigned)p->ops[i].col);
    fputs("\n    {1, 1}\n};\n", out);
    fprintf(out, "\n#define NBLOCKS %u\n", (unsigned)p->nblocks);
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

    Gen g = {.p = p, .effect = calloc((size_t)p->nblocks + 1, sizeof(Effect))};
    if (!g.effect) ppmp_fatal("out of memory");
    g.sure = g.regs = true;
    find_effects(&g);

    for (uint32_t b = 1; b <= p->nblocks; b++) {
        fprintf(out, "static uint32_t b%u(void);\n", (unsigned)b);
        if (g.effect[b].kind != KNOWN) continue;
        head_of(out, b, g.effect[b]);
        fputs(";\n", out);
    }
    fputs("static const Block blocks[] = {", out);
    for (uint32_t b = 0; b < p->nblocks; b++)
        fprintf(out, "%sb%u,", b % 10 ? " " : "\n    ", (unsigned)b + 1);
    fputs("\n    0\n};\n", out);

    for (uint32_t b = 1; b <= p->nblocks; b++) emit_block(&g, out, b);

    fputs("\nstatic void program(void)", out);
    g.block = 0;
    g.regs = false;
    emit_body(&g, out, 0, p->nops);
    free(g.effect);
    fputs(postlude, out);
}
