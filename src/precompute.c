#include "precompute.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#define MEMORY_MOST ((size_t)1 << 30) /* while it runs */
#define LONG_STEPS 1024 /* a part of a long operation counts as so many steps */
#define KEPT_MOST ((size_t)64 << 20)  /* in the program that is built */

static jmp_buf out_of_memory;
static void on_fatal(const char *msg) {
    (void)msg;
    longjmp(out_of_memory, 1);
}

static void collect(void *ctx, const uint8_t *p, size_t n) { ppmp_buf_add(ctx, p, n); }

/* Is this an operation where the program can be cut? Those in loops and blocks
 * are not, since there is more to keep then: where the calls return to. */
static bool *find_cuts(const Program *p) {
    bool *cut = calloc((size_t)p->nops + 1, sizeof *cut);
    if (!cut) ppmp_fatal("out of memory");
    for (uint32_t i = 0; i < p->nops; i++) {
        const Op *op = &p->ops[i];
        cut[i] = true;
        if (op->kind == OP_BLOCK) i = p->blocks[op->arg - 1].close;
        else if (op->kind == OP_LOOP || op->kind == OP_MLOOP) i = op->arg;
    }
    return cut;
}

static int by_position(const void *a, const void *b) {
    int64_t x = ((const Cell *)a)->pos, y = ((const Cell *)b)->pos;
    return x < y ? -1 : x > y;
}
static void list_cells(Start *s) {
    size_t at = 0, cap = 0;
    Row row;
    while (tape_next(&s->in.rt.tape, &at, &row))
        for (int i = 0; i < row.count; i++) {
            if (val_is_zero(row.cell[i])) continue;
            if (s->ncells == cap) {
                cap = cap * 2 + 256;
                s->cells = realloc(s->cells, cap * sizeof *s->cells);
                if (!s->cells) ppmp_fatal("out of memory");
            }
            s->cells[s->ncells++] = (Cell){row.first + i, row.cell[i]};
        }
    if (s->ncells) qsort(s->cells, s->ncells, sizeof *s->cells, by_position);
}
Val start_cell(const Start *s, int64_t pos) {
    const Cell key = {pos, VAL_ZERO};
    const Cell *c = s->ncells ? bsearch(&key, s->cells, s->ncells, sizeof key, by_position) : NULL;
    return c ? c->v : VAL_ZERO;
}

static size_t kept(const Start *s) {
    const Rt *rt = &s->in.rt;
    size_t n = s->out.len + rt->sp * sizeof(Val), at = 0;
    Row row;
    MapSlot *slot;
    while (tape_next(&rt->tape, &at, &row)) n += (size_t)row.count * sizeof(Val);
    for (at = 0; map_next(&rt->map, &at, &slot);) n += sizeof *slot;
    return n;
}

bool precompute(const Program *p, uint64_t most, Start *s) {
    /* These have to be there after a longjmp. */
    static uint64_t good;
    static bool *cut, *stop;
    static uint32_t at;
    static bool stopped;
    good = 0;
    at = 0;
    stopped = true;
    cut = find_cuts(p);
    stop = calloc((size_t)p->nops + 1, sizeof *stop);
    if (!stop) ppmp_fatal("out of memory");
    for (uint32_t i = 0; i < p->nops; i++) stop[i] = cut[i] || p->ops[i].kind == OP_RAND || p->ops[i].kind == OP_SYSTEM || p->ops[i].kind == OP_THREADS;

    /* Once to see how far it gets, */
    memset(s, 0, sizeof *s);
    interp_init(&s->in, p, 0);
    s->in.rt.out_fn = collect;
    s->in.rt.out_ctx = &s->out;
    ppmp_mem_set_limit(ppmp_mem_used() + MEMORY_MOST);
    ppmp_poll_most(most / LONG_STEPS + 1);
    ppmp_set_fatal(on_fatal);
    if (!setjmp(out_of_memory)) {
        s->in.brk = stop;
        s->in.brk_pass = UINT64_MAX;
        for (int st = INTERP_BREAK; st == INTERP_BREAK;) {
            st = interp_run(&s->in, most - s->in.steps);
            const uint32_t pc = s->in.pc;
            if (st == INTERP_DONE || (st == INTERP_BREAK && cut[pc])) good = s->in.steps, at = pc;
            if (st == INTERP_BREAK && (p->ops[pc].kind == OP_RAND || p->ops[pc].kind == OP_SYSTEM || p->ops[pc].kind == OP_THREADS)) break;
            s->in.brk_pass = s->in.steps;
        }
        stopped = false;
    }
    ppmp_poll_most(0);
    free(cut);
    free(stop);
    /* What was in the middle of something is better left alone. */
    if (stopped) memset(s, 0, sizeof *s);
    else precompute_free(s);

    /* and once more to get there. */
    bool fine = good > 0 && !setjmp(out_of_memory);
    if (fine) {
        ppmp_mem_set_limit(ppmp_mem_used() + MEMORY_MOST);
        interp_init(&s->in, p, 0);
        s->in.rt.out_fn = collect;
        s->in.rt.out_ctx = &s->out;
        interp_run(&s->in, good);
        ppmp_flush(&s->in.rt);
        s->steps = s->in.steps;
        s->at = at;
        fine = s->steps == good && s->in.pc == at && kept(s) <= KEPT_MOST;
        if (fine) list_cells(s);
    }
    ppmp_mem_set_limit(0);
    return fine;
}

void precompute_free(Start *s) {
    interp_destroy(&s->in);
    ppmp_buf_free(&s->out);
    free(s->cells);
    memset(s, 0, sizeof *s);
}
