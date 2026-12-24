/* A session: snapshots, going back, undo and lines typed while paused.
 *
 * Running is deterministic, so the past is not recorded step by step. The
 * session keeps snapshots of the whole state: one after everything the user
 * does, and some while a program runs. Going back to step n means taking the
 * last snapshot from step n or earlier and running the rest again. */
#include "session.h"

#ifndef __wasm__
#include <setjmp.h>
#include <time.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NO_OP UINT32_MAX
#define TIME_SNAPS 40                     /* SNAP_TIME snapshots kept */
#define SNAP_BYTES ((size_t)256 << 20)    /* memory for all snapshots */

struct Snap {
    SnapKind kind;
    uint64_t steps, base_steps;

    Val *stack;
    size_t sp;
    Tape tape;
    Map map;
    int64_t mp;
    uint64_t rng, seed;
    uint32_t depth;
    size_t in_pos;
    size_t log_at; /* and in the log of `I` */
    bool cleared;
    int64_t clear_first, clear_last;

    /* What waits in the main program while a thread runs, or NULL. */
    PpmpSide *side;

    uint32_t pc, end, last, line;
    uint64_t key;
    uint32_t *ret;
    size_t nret;
    Ctx *ctx;
    uint32_t nctx;
    uint32_t nunits;
    uint8_t *tail;
    size_t tail_len;

    /* How it was before what happened here, for undo. */
    uint64_t was_steps, was_seed;
    size_t was_in_len;
    bool was_eof;
    int64_t pos; /* the cell that was edited */
    Val old;     /* and its old value */

    size_t bytes; /* the memory this snapshot takes */
};

/* ------------------------------------------------------------------ */
/* Errors that jump out of an operation                                */
/* ------------------------------------------------------------------ */

volatile int session_stoppable;
double session_snap_every = 0.1;
void (*session_on_exit)(void);

static bool armed;
static const char *jump_msg;

#ifdef __wasm__

/* WebAssembly cannot jump out of a function. The page can: an exception from
 * JavaScript ends the call, and web/engine.js catches it in `guard`. */
__attribute__((import_name("guard"))) int js_guard(Interp *in, uint64_t max_steps);
__attribute__((import_name("escape"), noreturn)) void js_escape(void);
__attribute__((import_name("die"), noreturn)) void js_die(const char *msg, size_t len);
__attribute__((import_name("clock"))) double js_clock(void);

__attribute__((export_name("run_unguarded"))) int run_unguarded(Interp *in, uint64_t max_steps) {
    return interp_run(in, max_steps);
}

static int guarded_run(Interp *in, uint64_t max_steps) { return js_guard(in, max_steps); }

static void on_fatal(const char *msg) {
    if (!armed) js_die(msg, strlen(msg));
    jump_msg = msg;
    js_escape();
}

static double now(void) { return js_clock(); }

#else

static sigjmp_buf jump;

/* Runs the interpreter. Returns -1 if the fatal hook was called. */
static int guarded_run(Interp *in, uint64_t max_steps) {
    if (sigsetjmp(jump, 0)) return -1;
    return interp_run(in, max_steps);
}

static void on_fatal(const char *msg) {
    if (!armed) {
        if (session_on_exit) session_on_exit();
        fprintf(stderr, "ppmp: %s\n", msg);
        exit(1);
    }
    jump_msg = msg;
    siglongjmp(jump, 1);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

#endif

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) on_fatal("out of memory");
    return p;
}

/* ------------------------------------------------------------------ */
/* Copying values                                                      */
/* ------------------------------------------------------------------ */

/* With --max-memory, a snapshot must not keep a value alive that the program
 * has let go of: the program would be charged for it. Snapshots then hold
 * copies of their own. Values that share memory still do so in the copy. */
typedef struct Copier {
    bool deep;
    Big **from, **to;
    size_t n, cap; /* cap is a power of two, or 0 */
} Copier;

static size_t copier_slot(const Copier *c, const Big *b) {
    size_t i = (size_t)(((uintptr_t)b >> 4) * 0x9e3779b97f4a7c15ull >> 20);
    for (i &= c->cap - 1; c->from[i] && c->from[i] != b; i = (i + 1) & (c->cap - 1)) {}
    return i;
}

static Val copy_val(Copier *c, Val v) {
    if (val_is_small(v)) return v;
    if (!c->deep) return val_keep(v);
    Big *b = val_big(v);
    if ((c->n + 1) * 2 > c->cap) {
        Copier old = *c;
        c->cap = old.cap ? old.cap * 2 : 64;
        c->from = xrealloc(NULL, c->cap * sizeof *c->from);
        c->to = xrealloc(NULL, c->cap * sizeof *c->to);
        memset(c->from, 0, c->cap * sizeof *c->from);
        for (size_t i = 0; i < old.cap; i++)
            if (old.from[i]) {
                size_t k = copier_slot(c, old.from[i]);
                c->from[k] = old.from[i];
                c->to[k] = old.to[i];
            }
        free(old.from);
        free(old.to);
    }
    size_t i = copier_slot(c, b);
    if (c->from[i]) {
        c->to[i]->refs++;
    } else {
        size_t size = sizeof(Big) + (size_t)b->cap * sizeof b->d[0];
        Big *copy = ppmp_alloc(size);
        memcpy(copy, b, sizeof(Big) + b->start + (size_t)b->len * sizeof b->d[0]);
        copy->refs = 1;
        c->from[i] = b;
        c->to[i] = copy;
        c->n++;
    }
    return val_of_big(c->to[i]);
}

static void copier_free(Copier *c) {
    free(c->from);
    free(c->to);
}

static void copy_tape(Copier *c, Tape *dst, const Tape *src) {
    tape_copy(dst, src);
    if (!c->deep) return;
    Row row;
    for (size_t at = 0; tape_next(dst, &at, &row);) {
        for (int k = 0; k < row.count; k++) {
            Val v = row.cell[k];
            row.cell[k] = copy_val(c, v);
            val_drop(v);
        }
    }
}

static void copy_map(Copier *c, Map *dst, const Map *src) {
    map_copy(dst, src);
    if (!c->deep) return;
    MapSlot *slot;
    for (size_t at = 0; map_next(dst, &at, &slot);) {
        const MapSlot old = *slot;
        *slot = (MapSlot){copy_val(c, old.key), copy_val(c, old.v)};
        val_drop(old.key);
        val_drop(old.v);
    }
}

/* With room for `cap` values on its stack. */
static PpmpSide *side_copy(Copier *c, const PpmpSide *s, size_t cap) {
    PpmpSide *to = ppmp_alloc(sizeof *to);
    *to = *s;
    to->cap = cap;
    to->stack = ppmp_alloc(cap * sizeof *to->stack);
    for (size_t i = 0; i < s->sp; i++) to->stack[i] = copy_val(c, s->stack[i]);
    copy_tape(c, &to->tape, &s->tape);
    copy_map(c, &to->map, &s->map);
    return to;
}
static void side_free(PpmpSide *s) {
    if (!s) return;
    for (size_t i = 0; i < s->sp; i++) val_drop(s->stack[i]);
    ppmp_free(s->stack, s->cap * sizeof *s->stack);
    tape_free(&s->tape);
    map_free(&s->map);
    ppmp_free(s, sizeof *s);
}

static void *copy_mem(const void *p, size_t n) {
    void *q = ppmp_alloc(n);
    if (n) memcpy(q, p, n);
    return q;
}

/* ------------------------------------------------------------------ */
/* Units                                                               */
/* ------------------------------------------------------------------ */

static void *grow_to(void *p, uint32_t *cap, uint32_t need, size_t item) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 64;
    while (n < need) n *= 2;
    p = ppmp_realloc(p, *cap * item, n * item);
    *cap = n;
    return p;
}

/* Adds a parsed program after the others and takes what it holds. */
static void link_unit(Session *s, Program *p, bool typed) {
    Program *m = &s->image;
    if (s->nunits == s->units_cap) {
        s->units_cap = s->units_cap ? s->units_cap * 2 : 16;
        s->units = xrealloc(s->units, s->units_cap * sizeof *s->units);
    }
    Unit *u = &s->units[s->nunits++];
    *u = (Unit){.name = p->file, .src = p->src, .len = p->src_len, .typed = typed,
                .op = m->nops, .end = m->nops + p->nops,
                .lits = m->nlits, .blocks = m->nblocks};

    m->ops = grow_to(m->ops, &m->ops_cap, m->nops + p->nops, sizeof *m->ops);
    m->lits = grow_to(m->lits, &m->lits_cap, m->nlits + p->nlits, sizeof *m->lits);
    m->blocks = grow_to(m->blocks, &m->blocks_cap, m->nblocks + p->nblocks,
                        sizeof *m->blocks);
    for (uint32_t i = 0; i < p->nops; i++) {
        Op op = p->ops[i];
        switch (op.kind) {
        case OP_PUSH: op.arg += u->lits; break;
        case OP_BLOCK: case OP_RETURN: op.arg += u->blocks; break;
        case OP_LOOP: case OP_LOOP_END: case OP_MLOOP: case OP_MLOOP_END:
            op.arg += u->op;
            break;
        }
        m->ops[m->nops++] = op;
    }
    for (uint32_t i = 0; i < p->nlits; i++) m->lits[m->nlits++] = p->lits[i];
    for (uint32_t i = 0; i < p->nblocks; i++) {
        Block b = {p->blocks[i].open + u->op, p->blocks[i].close + u->op};
        m->blocks[m->nblocks++] = b;
    }
    for (uint32_t i = 0; i < p->nuses; i++) {
        Val *v = &m->lits[m->ops[u->op + p->uses[i]].arg];
        *v = val_from_i64(val_small(*v) + u->blocks);
    }
    u->names = m->nnames;
    m->names = grow_to(m->names, &m->names_cap, m->nnames + p->nnames, sizeof *m->names);
    for (uint32_t i = 0; i < p->nnames; i++) {
        Function name = p->names[i];
        name.block += u->blocks;
        m->names[m->nnames++] = name; /* its text is in the source, which stays */
    }
    p->file = p->src = NULL;
    p->src_len = 0;
    p->nlits = 0;
    program_free(p);
}

/* Reads what is typed. It may call the functions of the lines before it and those of
 * the file, but not those that only an earlier version of the file has. */
static bool parse_line(Session *s, Program *p, const char *src, size_t len, Diag *err) {
    const Program *m = &s->image;
    Function *known = xrealloc(NULL, m->nnames * sizeof *known);
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->nunits; i++) {
        if (!s->units[i].typed && s->file != (int32_t)i) continue;
        uint32_t end = i + 1 < s->nunits ? s->units[i + 1].names : m->nnames;
        for (uint32_t k = s->units[i].names; k < end; k++) known[n++] = m->names[k];
    }
    bool ok = program_parse_after(p, known, n, "prompt", src, len, err);
    free(known);
    return ok;
}

/* Takes out all units but the first n. */
static void drop_units(Session *s, uint32_t n) {
    Program *m = &s->image;
    while (s->nunits > n) {
        Unit *u = &s->units[--s->nunits];
        while (m->nlits > u->lits) val_drop(m->lits[--m->nlits]);
        m->nops = u->op;
        m->nblocks = u->blocks;
        m->nnames = u->names;
        ppmp_free(u->name, strlen(u->name) + 1);
        ppmp_free(u->src, u->len + 1);
    }
}

const Unit *session_unit(const Session *s, uint32_t op) {
    for (uint32_t i = 0; i < s->nunits; i++)
        if (op >= s->units[i].op && op < s->units[i].end) return &s->units[i];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* The state                                                           */
/* ------------------------------------------------------------------ */

static void on_output(void *ctx, const uint8_t *p, size_t n) {
    Session *s = ctx;
    if (n >= OUT_TAIL) {
        memcpy(s->tail, p + (n - OUT_TAIL), OUT_TAIL);
        s->tail_len = OUT_TAIL;
        return;
    }
    if (s->tail_len + n > OUT_TAIL) {
        size_t drop = s->tail_len + n - OUT_TAIL;
        memmove(s->tail, s->tail + drop, s->tail_len - drop);
        s->tail_len -= drop;
    }
    memcpy(s->tail + s->tail_len, p, n);
    s->tail_len += n;
}

/* Empties the stack, the tape and the map and forgets all calls. */
static void clear_state(Session *s) {
    Rt *rt = &s->in.rt;
    while (rt->sp) val_drop(rt->stack[--rt->sp]);
    ppmp_free(rt->stack, rt->cap * sizeof *rt->stack);
    rt->cap = 0;
    rt->stack = NULL;
    tape_free(&rt->tape);
    map_free(&rt->map);
    side_free(rt->side);
    rt->side = NULL;
    rt->mp = 0;
    rt->depth = 0;
    rt->out_len = 0;
    rt->in_scan = 0;
    rt->cleared = false;
    ppmp_free(s->in.ret, s->in.ret_cap * sizeof *s->in.ret);
    s->in.ret = NULL;
    s->in.nret = s->in.ret_cap = 0;
    s->in.last = NO_OP;
    s->nctx = 0;
    s->line = 0;
    s->overhead = ppmp_mem_used();
    size_t cap = 256;
    rt->stack = ppmp_alloc(cap * sizeof *rt->stack);
    rt->cap = cap;
}

static void load_state(Session *s, const Snap *n) {
    Interp *in = &s->in;
    Rt *rt = &in->rt;
    clear_state(s);
    Copier c = {.deep = s->limit != 0};
    for (size_t i = 0; i < n->sp; i++) ppmp_push(rt, copy_val(&c, n->stack[i]));
    copy_tape(&c, &rt->tape, &n->tape);
    copy_map(&c, &rt->map, &n->map);
    if (n->side) rt->side = side_copy(&c, n->side, n->side->cap);
    copier_free(&c);
    rt->mp = n->mp;
    rt->rng = n->rng;
    rt->depth = n->depth;
    rt->in_pos = n->in_pos;
    s->log.at = n->log_at;
    rt->cleared = n->cleared;
    rt->clear_first = n->clear_first;
    rt->clear_last = n->clear_last;
    in->seed = n->seed;
    in->pc = n->pc;
    in->end = n->end;
    in->last = n->last;
    in->key = n->key;
    in->steps = n->steps;
    s->line = n->line;
    s->base_steps = n->base_steps;
    if (n->nret) {
        in->ret = copy_mem(n->ret, n->nret * sizeof *n->ret);
        in->nret = in->ret_cap = n->nret;
    }
    if (n->nctx > s->ctx_cap) {
        s->ctx_cap = n->nctx;
        s->ctx = xrealloc(s->ctx, s->ctx_cap * sizeof *s->ctx);
    }
    if (n->nctx) memcpy(s->ctx, n->ctx, n->nctx * sizeof *s->ctx);
    s->nctx = n->nctx;
    memcpy(s->tail, n->tail, n->tail_len);
    s->tail_len = n->tail_len;
}

/* ------------------------------------------------------------------ */
/* Snapshots                                                           */
/* ------------------------------------------------------------------ */

static void snap_remove(Session *s, size_t i) {
    Snap *n = s->snaps[i];
    size_t before = ppmp_mem_used();
    for (size_t k = 0; k < n->sp; k++) val_drop(n->stack[k]);
    ppmp_free(n->stack, n->sp * sizeof *n->stack);
    tape_free(&n->tape);
    map_free(&n->map);
    side_free(n->side);
    ppmp_free(n->ret, n->nret * sizeof *n->ret);
    ppmp_free(n->ctx, n->nctx * sizeof *n->ctx);
    ppmp_free(n->tail, n->tail_len);
    val_drop(n->old);
    s->overhead -= before - ppmp_mem_used();
    s->snap_bytes -= n->bytes;
    free(n);
    s->nsnaps--;
    memmove(s->snaps + i, s->snaps + i + 1, (s->nsnaps - i) * sizeof *s->snaps);
}

static void snaps_cut(Session *s, size_t n) {
    while (s->nsnaps > n) snap_remove(s, s->nsnaps - 1);
}

/* Keeps the number and size of the snapshots in bounds. Snapshots taken
 * while running go first, and those far back become sparse. */
static void snaps_thin(Session *s) {
    for (;;) {
        size_t times = 0, best = 0;
        double best_gap = 0, last = (double)s->in.steps;
        for (size_t i = 1; i + 1 < s->nsnaps; i++) {
            if (s->snaps[i]->kind != SNAP_TIME) continue;
            times++;
            double gap = (double)s->snaps[i + 1]->steps - (double)s->snaps[i - 1]->steps;
            double age = last - (double)s->snaps[i]->steps + 1;
            if (age < 1) age = 1;
            if (!best || gap / age < best_gap) best = i, best_gap = gap / age;
        }
        bool large = s->snap_bytes > SNAP_BYTES;
        if (times > TIME_SNAPS || (large && best)) snap_remove(s, best);
        else if (large && s->nsnaps > 2) snap_remove(s, 0);
        else return;
    }
}

static Snap *take(Session *s, SnapKind kind) {
    Interp *in = &s->in;
    Rt *rt = &in->rt;
    double start = now();
    size_t before = ppmp_mem_used();
    Snap *n = xrealloc(NULL, sizeof *n);
    memset(n, 0, sizeof *n);
    n->kind = kind;
    if (kind != SNAP_TIME) ppmp_system_log_cut(&s->log); /* from here on it goes another way */
    n->steps = n->was_steps = in->steps;
    n->base_steps = s->base_steps;
    Copier c = {.deep = s->limit != 0};
    n->sp = rt->sp;
    n->stack = ppmp_alloc(rt->sp * sizeof *n->stack);
    for (size_t i = 0; i < rt->sp; i++) n->stack[i] = copy_val(&c, rt->stack[i]);
    copy_tape(&c, &n->tape, &rt->tape);
    copy_map(&c, &n->map, &rt->map);
    if (rt->side) n->side = side_copy(&c, rt->side, rt->side->cap);
    copier_free(&c);
    n->mp = rt->mp;
    n->rng = rt->rng;
    n->seed = n->was_seed = in->seed;
    n->depth = rt->depth;
    n->in_pos = rt->in_pos;
    n->log_at = s->log.at;
    n->cleared = rt->cleared;
    n->clear_first = rt->clear_first;
    n->clear_last = rt->clear_last;
    n->pc = in->pc;
    n->end = in->end;
    n->last = in->last;
    n->key = in->key;
    n->line = s->line;
    n->nret = in->nret;
    n->ret = copy_mem(in->ret, in->nret * sizeof *in->ret);
    n->nctx = s->nctx;
    n->ctx = copy_mem(s->ctx, s->nctx * sizeof *s->ctx);
    n->nunits = s->nunits;
    n->tail_len = s->tail_len;
    n->tail = copy_mem(s->tail, s->tail_len);
    n->was_in_len = rt->in_len;
    n->was_eof = s->in_eof;
    n->old = VAL_ZERO;
    n->bytes = ppmp_mem_used() - before + sizeof *n;
    s->overhead += ppmp_mem_used() - before;
    s->snap_bytes += n->bytes;

    if (s->nsnaps == s->snaps_cap) {
        s->snaps_cap = s->snaps_cap ? s->snaps_cap * 2 : 32;
        s->snaps = xrealloc(s->snaps, s->snaps_cap * sizeof *s->snaps);
    }
    s->snaps[s->nsnaps++] = n;
    snaps_thin(s);
    s->ran = 0;
    s->snap_cost = now() - start;
    return n;
}

/* Snapshots of a large state cost more, and are taken less often. */
static void take_if_due(Session *s) {
    if (s->scratch || s->ran < session_snap_every) return;
    if (session_snap_every > 0 && s->ran < 10 * s->snap_cost) return;
    take(s, SNAP_TIME);
}

/* Goes to snapshot i and forgets everything after it. */
static void restore(Session *s, size_t i) {
    snaps_cut(s, i + 1);
    drop_units(s, s->snaps[i]->nunits);
    load_state(s, s->snaps[i]);
}

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

static void pop_line(Session *s) {
    Ctx c = s->ctx[--s->nctx];
    s->in.pc = c.pc;
    s->in.end = c.end;
    s->line = c.line;
}

/* What happens after the interpreter stopped. */
static void ran(Session *s, uint64_t from, double start) {
    ppmp_flush(&s->in.rt);
    if (!s->line) s->base_steps += s->in.steps - from;
    if (s->line && s->in.pc >= s->in.end) pop_line(s);
    s->ran += now() - start;
}

/* Runs until the step counter says `steps`, as it did the first time. */
static void replay(Session *s, uint64_t steps, bool snaps) {
    static const volatile int never;
    const volatile int *yield = s->in.yield;
    s->in.yield = &never;
    s->in.brk = NULL;
    while (s->in.steps < steps) {
        uint64_t from = s->in.steps, todo = steps - from;
        double start = now();
        int st = interp_run(&s->in, todo < 200000 ? todo : 200000);
        ran(s, from, start);
        if (st == INTERP_ERROR || st == INTERP_WAIT || s->in.steps == from) break;
        if (snaps) take_if_due(s);
    }
    s->in.yield = yield;
}

static void set_error(Session *s, uint32_t pc, const char *msg) {
    const Unit *u = session_unit(s, pc);
    SessionError *e = &s->error;
    free(e->where);
    e->where = NULL;
    if (u) {
        const Op *op = &s->image.ops[pc];
        size_t n = strlen(u->name) + 32;
        e->where = xrealloc(NULL, n);
        snprintf(e->where, n, "%s:%u:%u", u->name, op->line, op->col);
    }
    snprintf(e->msg, sizeof e->msg, "%s", msg);
    e->taken_back = false;
}

/* Makes the snapshot from when a line was entered into one from right before
 * that, and goes there. */
static void untype(Session *s, size_t i) {
    Snap *n = s->snaps[i];
    Ctx c = n->ctx[n->nctx - 1];
    size_t size = n->nctx * sizeof *n->ctx, before = ppmp_mem_used();
    n->ctx = ppmp_realloc(n->ctx, size, size - sizeof c);
    s->overhead -= before - ppmp_mem_used();
    n->nctx--;
    n->pc = c.pc;
    n->end = c.end;
    n->line = c.line;
    n->nunits--;
    n->kind = SNAP_TIME;
    restore(s, i);
    ppmp_system_log_cut(&s->log);
}

int session_go(Session *s, uint64_t max_steps, const bool *brk, bool resume) {
    Interp *in = &s->in;
    in->brk = brk;
    in->brk_pass = resume ? in->steps : UINT64_MAX;
    uint64_t from = in->steps;
    double start = now();

    ppmp_mem_set_limit(s->limit ? s->overhead + s->limit : 0);
    armed = true;
    session_stoppable = 1;
    int st = guarded_run(in, max_steps);
    s->log.show = 0;
    session_stoppable = 0;
    armed = false;
    ppmp_interrupt(false);
    ppmp_mem_set_limit(0);
    if (st < 0) {
        /* The operation may be half done, so the state is made again. */
        uint64_t steps = in->steps;
        restore(s, s->nsnaps - 1);
        replay(s, steps, true);
        if (!strcmp(jump_msg, "stopped")) return GO_STOPPED;
        from = in->steps;
        in->rt.err = jump_msg;
        in->steps++; /* as interp_run counts a failed step */
        st = INTERP_ERROR;
    }

    if (st == INTERP_ERROR) {
        in->steps--; /* it can be tried again */
        set_error(s, in->pc, in->rt.err);
        ran(s, from, start);
        if (s->line) {
            for (size_t i = s->nsnaps; i-- > 0;) {
                if (s->snaps[i]->kind != SNAP_LINE || s->snaps[i]->line != s->line) continue;
                untype(s, i);
                s->error.taken_back = true;
                break;
            }
        }
        return GO_ERROR;
    }

    bool ended = in->pc >= in->end;
    ran(s, from, start);
    take_if_due(s);
    if (ended) return GO_END;
    return st == INTERP_WAIT ? GO_WAIT : st == INTERP_BREAK ? GO_BREAK : GO_MORE;
}

bool session_ended(const Session *s) {
    return !s->line && s->in.pc >= s->in.end;
}

/* ------------------------------------------------------------------ */
/* What the user does                                                  */
/* ------------------------------------------------------------------ */

void session_init(Session *s, uint64_t seed, size_t limit) {
    memset(s, 0, sizeof *s);
    ppmp_set_fatal(on_fatal);
    s->file = -1;
    s->limit = limit;
    s->next_line = 1;
    interp_init(&s->in, &s->image, seed);
    s->in.rt.out_fn = on_output;
    s->in.rt.out_ctx = s;
    s->in.rt.log = &s->log;
    s->in.last = NO_OP;
    s->overhead = ppmp_mem_used();
    take(s, SNAP_START);
}

void session_free(Session *s) {
    snaps_cut(s, 0);
    drop_units(s, 0);
    s->log.at = 0;
    ppmp_system_log_cut(&s->log);
    free(s->log.calls);
    program_free(&s->image);
    interp_destroy(&s->in);
    free(s->units);
    free(s->ctx);
    free(s->snaps);
    free(s->error.where);
    memset(s, 0, sizeof *s);
}

static void to_start(Session *s) {
    const Unit *u = s->file >= 0 ? &s->units[s->file] : NULL;
    s->in.pc = u ? u->op : 0;
    s->in.end = u ? u->end : 0;
    s->base_steps = 0;
}

bool session_load(Session *s, const char *name, const char *src, size_t len,
                  bool keep, bool keep_input, Diag *err) {
    Program p;
    if (src && !program_parse(&p, name, src, len, err)) return false;
    Rt *rt = &s->in.rt;
    snaps_cut(s, 0);
    if (!keep) {
        drop_units(s, 0);
        clear_state(s);
        s->in.steps = 0;
        s->log.at = 0;
        ppmp_system_log_cut(&s->log);
        s->tail_len = 0;
        rt->rng = s->in.seed;
        rt->in_pos = 0;
        if (!keep_input) {
            rt->in_len = 0;
            s->in_eof = rt->in_eof = false;
        }
    }
    /* Calls that were running are over, whatever they left on the stack, and so are threads. */
    ppmp_threads_end(rt);
    s->in.nret = 0;
    rt->depth = 0;
    s->nctx = 0;
    s->line = 0;
    size_t before = ppmp_mem_used();
    s->file = -1;
    if (src) {
        link_unit(s, &p, false);
        s->file = (int32_t)s->nunits - 1;
    }
    s->overhead += ppmp_mem_used() - before;
    to_start(s);
    take(s, SNAP_START);
    return true;
}

bool session_enter(Session *s, const char *src, size_t len, Diag *err) {
    Program p;
    size_t before = ppmp_mem_used();
    if (!parse_line(s, &p, src, len, err)) return false;
    link_unit(s, &p, true);
    s->overhead += ppmp_mem_used() - before;
    if (s->nctx == s->ctx_cap) {
        s->ctx_cap = s->ctx_cap ? s->ctx_cap * 2 : 8;
        s->ctx = xrealloc(s->ctx, s->ctx_cap * sizeof *s->ctx);
    }
    s->ctx[s->nctx++] = (Ctx){s->in.pc, s->in.end, s->line};
    const Unit *u = &s->units[s->nunits - 1];
    s->in.pc = u->op;
    s->in.end = u->end;
    s->line = s->next_line++;
    if (!s->scratch) take(s, SNAP_LINE);
    return true;
}

void session_input(Session *s, const uint8_t *p, size_t n, bool eof) {
    Rt *rt = &s->in.rt;
    size_t was_len = rt->in_len, before = ppmp_mem_used();
    bool was_eof = s->in_eof;
    if (n > rt->in_cap - rt->in_len) {
        size_t cap = rt->in_cap ? rt->in_cap : 4096;
        while (n > cap - rt->in_len) cap *= 2;
        rt->in = ppmp_realloc(rt->in, rt->in_cap, cap);
        rt->in_cap = cap;
    }
    if (n) memcpy(rt->in + rt->in_len, p, n);
    rt->in_len += n;
    s->overhead += ppmp_mem_used() - before;
    if (eof) s->in_eof = rt->in_eof = true;
    Snap *snap = take(s, SNAP_INPUT);
    snap->was_in_len = was_len;
    snap->was_eof = was_eof;
}

void session_edit(Session *s, int64_t pos, Val v) {
    Tape *tape = &s->in.rt.tape;
    Val old = val_keep(tape_get(tape, pos));
    tape_set(tape, pos, v);
    Snap *snap = take(s, SNAP_EDIT);
    size_t before = ppmp_mem_used();
    Copier c = {.deep = s->limit != 0};
    snap->pos = pos;
    snap->old = copy_val(&c, old);
    copier_free(&c);
    s->overhead += ppmp_mem_used() - before;
    val_drop(old);
}

void session_reset(Session *s, uint64_t seed) {
    Rt *rt = &s->in.rt;
    uint64_t was_steps = s->in.steps, was_seed = s->in.seed;
    bool was_eof = s->in_eof;
    clear_state(s);
    s->in.steps = 0;
    s->in.seed = rt->rng = seed;
    s->tail_len = 0;
    rt->in_pos = 0;
    s->in_eof = rt->in_eof = false;
    to_start(s);
    s->log.at = s->log.n; /* the calls are made for real once more */
    ppmp_system_log_close(&s->log, 0);
    Snap *snap = take(s, SNAP_RESET);
    snap->was_steps = was_steps;
    snap->was_seed = was_seed;
    snap->was_eof = was_eof;
}

/* The first snapshot that belongs to this run of the program. */
static size_t floor_of(const Session *s) {
    size_t i = s->nsnaps - 1;
    while (i > 0 && s->snaps[i]->kind != SNAP_RESET) i--;
    return i;
}

/* Goes to step `steps`, starting from a snapshot between first and last. */
static void go_to(Session *s, size_t first, size_t last, uint64_t steps) {
    size_t i = last;
    while (i > first && s->snaps[i]->steps > steps) i--;
    restore(s, i);
    replay(s, steps, true);
}

uint64_t session_back(Session *s, uint64_t n) {
    size_t first = floor_of(s);
    uint64_t most = s->in.steps - s->snaps[first]->steps;
    if (n > most) n = most;
    if (n) go_to(s, first, s->nsnaps - 1, s->in.steps - n);
    return n;
}

SnapKind session_undo(Session *s) {
    size_t i = s->nsnaps - 1;
    while (i > 0 && s->snaps[i]->kind == SNAP_TIME) i--;
    Snap *n = s->snaps[i];
    SnapKind kind = n->kind;
    Rt *rt = &s->in.rt;
    switch (kind) {
    case SNAP_LINE:
        untype(s, i);
        return kind;
    case SNAP_EDIT: {
        size_t before = ppmp_mem_used();
        tape_set(&n->tape, n->pos, n->old);
        s->overhead += ppmp_mem_used() - before;
        n->old = VAL_ZERO;
        break;
    }
    case SNAP_INPUT:
        rt->in_len = n->was_in_len;
        s->in_eof = rt->in_eof = n->was_eof;
        break;
    case SNAP_RESET: {
        if (i == 0) return SNAP_TIME;
        uint64_t steps = n->was_steps;
        s->in_eof = rt->in_eof = n->was_eof;
        go_to(s, i - 1, i - 1, steps);
        ppmp_system_log_cut(&s->log);
        return kind;
    }
    default:
        return SNAP_TIME;
    }
    n->kind = i ? SNAP_TIME : SNAP_START;
    restore(s, i);
    return kind;
}

uint64_t session_arrivals(Session *s, uint32_t op) {
    uint64_t steps = s->in.steps, count = 0;
    static const volatile int never;
    const volatile int *yield = s->in.yield;
    bool *brk = xrealloc(NULL, s->image.nops);
    memset(brk, 0, s->image.nops);
    brk[op] = true;
    s->in.yield = &never;
    for (size_t i = floor_of(s); i < s->nsnaps; i++) {
        uint64_t to = i + 1 < s->nsnaps ? s->snaps[i + 1]->steps : steps;
        load_state(s, s->snaps[i]);
        s->in.brk = brk;
        s->in.brk_pass = UINT64_MAX;
        while (s->in.steps < to) {
            uint64_t from = s->in.steps;
            int st = interp_run(&s->in, to - from);
            if (st == INTERP_BREAK) {
                if (!s->line) count++;
                s->in.brk_pass = s->in.steps;
            }
            ran(s, from, now());
            if (st == INTERP_ERROR || st == INTERP_WAIT) break;
        }
    }
    s->in.brk = NULL;
    s->in.yield = yield;
    free(brk);
    return count + 1;
}

/* ------------------------------------------------------------------ */
/* Looking                                                             */
/* ------------------------------------------------------------------ */

/* As map_id. */
static uint64_t cell_id(int64_t pos) {
    const Val v = val_from_i64(pos);
    const uint64_t id = map_id(v);
    val_drop(v);
    return id;
}

bool session_changed(Session *s, int64_t pos, bool whole_line) {
    Rt *rt = &s->in.rt;
    if (whole_line) {
        for (size_t i = s->nsnaps; i-- > 0;)
            if (s->snaps[i]->kind == SNAP_LINE)
                return !val_eq(tape_get(&s->snaps[i]->tape, pos), tape_get(&rt->tape, pos));
        return false;
    }
    if (s->in.last >= s->image.nops) return false;
    switch (s->image.ops[s->in.last].kind) {
    case OP_SET: case OP_LINE_CELL: case OP_NUMBER_CELL:
        return pos == rt->mp;
    case OP_CLEAR:
        return rt->cleared && pos >= rt->clear_first && pos <= rt->clear_last;
    case OP_MAIN_SET: case OP_MAIN_ADD:
        return !ppmp_in_thread(rt) && s->in.key == cell_id(pos);
    default:
        return false;
    }
}

bool session_find_cell(const Session *s, int64_t pos, int dir, int64_t *out) {
    bool found = false;
    Row row;
    for (size_t i = 0; tape_next(&s->in.rt.tape, &i, &row);) {
        int64_t end = row.first + (row.count - 1);
        /* Skip rows that cannot hold a nearer cell. */
        if (dir > 0 ? end <= pos : row.first >= pos) continue;
        if (found && (dir > 0 ? row.first > *out : end < *out)) continue;
        for (int k = 0; k < row.count; k++) {
            int64_t at = row.first + k;
            if (val_is_zero(row.cell[k]) || (dir > 0 ? at <= pos : at >= pos)) continue;
            if (!found || (dir > 0 ? at < *out : at > *out)) *out = at, found = true;
        }
    }
    return found;
}

bool session_map_changed(Session *s, Val key, bool whole_line) {
    if (whole_line) {
        for (size_t i = s->nsnaps; i-- > 0;)
            if (s->snaps[i]->kind == SNAP_LINE)
                return !val_eq(map_get_any(&s->snaps[i]->map, key), map_get_any(&s->in.rt.map, key));
        return false;
    }
    if (s->in.last >= s->image.nops) return false;
    const uint8_t kind = s->image.ops[s->in.last].kind;
    return (kind == OP_MAP_SET || kind == OP_MAP_ADD) && s->in.key == map_id(key);
}

static size_t first_keys(const Map *m, const Val *from, const MapSlot **out, size_t most, size_t *all) {
    size_t n = 0;
    MapSlot *slot;
    *all = 0;
    for (size_t at = 0; map_next(m, &at, &slot);) {
        ++*all;
        if (from && val_cmp(slot->key, *from) < 0) continue;
        if (n == most && (!n || val_cmp(slot->key, out[n - 1]->key) > 0)) continue;
        size_t k = n < most ? n++ : n - 1;
        for (; k && val_cmp(slot->key, out[k - 1]->key) < 0; k--) out[k] = out[k - 1];
        out[k] = slot;
    }
    return n;
}

size_t session_map(const Session *s, const Val *from, const MapSlot **out, size_t most, size_t *all) {
    const Map *m = &s->in.rt.map;
    size_t n = first_keys(m, from, out, most, all);
    if (from || n == *all) return n;
    for (size_t i = 0; i < n; i++)
        if (map_id(out[i]->key) == s->in.key) return n;
    MapSlot *slot;
    for (size_t at = 0; map_next(m, &at, &slot);)
        if (map_id(slot->key) == s->in.key) return first_keys(m, &slot->key, out, most, all);
    return n;
}
