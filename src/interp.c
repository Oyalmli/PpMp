/* The interpreter and the execution trace. */
#include "interp.h"

#include <string.h>

static const volatile int never;

void interp_init(Interp *in, const Program *prog, uint64_t seed) {
    memset(in, 0, sizeof *in);
    in->prog = prog;
    in->end = prog->nops;
    in->yield = &never;
    in->seed = seed;
    ppmp_init(&in->rt, seed);
}

void interp_destroy(Interp *in) {
    ppmp_destroy(&in->rt);
    ppmp_free(in->ret, in->ret_cap * sizeof *in->ret);
    ppmp_buf_free(&in->line);
    ppmp_buf_free(&in->tee);
    memset(in, 0, sizeof *in);
}

/* ------------------------------------------------------------------ */
/* Trace                                                               */
/* ------------------------------------------------------------------ */

static void put(PpmpBuf *b, const char *s) { ppmp_buf_add(b, s, strlen(s)); }

static void put_u64(PpmpBuf *b, uint64_t v) {
    char tmp[20];
    int n = 0;
    do tmp[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) ppmp_buf_add(b, &tmp[--n], 1);
}

/* A value as a quoted hexadecimal string. */
static void put_val(PpmpBuf *b, Val v) {
    size_t len, cap;
    char *s = val_to_hex(v, &len, &cap);
    put(b, "\"");
    ppmp_buf_add(b, s, len);
    put(b, "\"");
    ppmp_free(s, cap);
}

static void put_pos(PpmpBuf *b, int64_t pos) {
    Val v = val_from_i64(pos);
    put_val(b, v);
    val_drop(v);
}

static void put_json_string(PpmpBuf *b, const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    put(b, "\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') put(b, "\\\"");
        else if (c == '\\') put(b, "\\\\");
        else if (c == '\n') put(b, "\\n");
        else if (c == '\t') put(b, "\\t");
        else if (c == '\r') put(b, "\\r");
        else if (c < 0x20) {
            char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            ppmp_buf_add(b, esc, 6);
        } else {
            ppmp_buf_add(b, &c, 1);
        }
    }
    put(b, "\"");
}

static void put_hex_bytes(PpmpBuf *b, const uint8_t *p, size_t n) {
    static const char hex[] = "0123456789abcdef";
    put(b, "\"");
    for (size_t i = 0; i < n; i++) {
        char two[2] = {hex[p[i] >> 4], hex[p[i] & 15]};
        ppmp_buf_add(b, two, 2);
    }
    put(b, "\"");
}

static void send(Interp *in) {
    put(&in->line, "\n");
    in->trace(in->trace_ctx, (const char *)in->line.p, in->line.len);
    in->line.len = 0;
}

void interp_trace(Interp *in, TraceFn fn, void *ctx) {
    const Program *p = in->prog;
    PpmpBuf *b = &in->line;
    in->trace = fn;
    in->trace_ctx = ctx;
    in->rt.tee = &in->tee;

    put(b, "{\"ppmp\": 2, \"file\": ");
    put_json_string(b, p->file, strlen(p->file));
    put(b, ", \"seed\": \"");
    put_u64(b, in->seed);
    put(b, "\", \"source\": ");
    put_json_string(b, p->src, p->src_len);
    put(b, ", \"ops\": [");
    for (uint32_t i = 0; i < p->nops; i++) {
        const Op *op = &p->ops[i];
        put(b, i ? ", {\"line\": " : "{\"line\": ");
        put_u64(b, op->line);
        put(b, ", \"col\": ");
        put_u64(b, op->col);
        put(b, ", \"text\": ");
        put_json_string(b, p->src + op->start, op->len);
        put(b, "}");
    }
    put(b, "], \"blocks\": [");
    for (uint32_t i = 0; i < p->nblocks; i++) {
        put(b, i ? ", {\"start\": " : "{\"start\": ");
        put_u64(b, p->blocks[i].open);
        put(b, ", \"end\": ");
        put_u64(b, p->blocks[i].close);
        put(b, "}");
    }
    put(b, "]}");
    send(in);
}

/* What the trace needs to know from before the operation ran. */
typedef struct Before {
    int64_t mp;
    uint32_t depth;
    int64_t thread;
    Val key; /* what S, A, K or D is about to take, or else 0 */
} Before;

/* The number of the thread that runs, or -1. */
static int64_t thread_of(const Rt *rt) { return ppmp_in_thread(rt) ? rt->side->thread : -1; }

static void trace_step(Interp *in, const Op *op, uint32_t next, int st,
                       const Before *was) {
    Rt *rt = &in->rt;
    PpmpBuf *b = &in->line;
    const unsigned pops = op_pops(op), pushes = op_pushes(op);

    put(b, "{\"step\": ");
    put_u64(b, in->steps);
    put(b, ", \"op\": ");
    put_u64(b, in->pc);
    put(b, ", \"next\": ");
    put_u64(b, next);
    if (st == PPMP_OK) {
        if (pops) {
            put(b, ", \"pop\": ");
            put_u64(b, pops);
        }
        if (pushes) {
            put(b, ", \"push\": [");
            for (unsigned i = 0; i < pushes; i++) {
                if (i) put(b, ", ");
                put_val(b, rt->stack[rt->sp - pushes + i]);
            }
            put(b, "]");
        }
        if (op->kind == OP_SET || op->kind == OP_LINE_CELL ||
            op->kind == OP_NUMBER_CELL) {
            put(b, ", \"set\": [");
            put_pos(b, rt->mp);
            put(b, ", ");
            put_val(b, tape_get(&rt->tape, rt->mp));
            put(b, "]");
        }
        if (op->kind == OP_MAP_SET || op->kind == OP_MAP_ADD) {
            put(b, ", \"map\": [");
            put_val(b, was->key);
            put(b, ", ");
            put_val(b, map_get_any(&rt->map, was->key));
            put(b, "]");
        }
        if (op->kind == OP_MAIN_SET || op->kind == OP_MAIN_ADD) {
            int64_t pos = 0;
            val_to_i64(was->key, &pos);
            put(b, ", \"main\": [");
            put_pos(b, pos);
            put(b, ", ");
            put_val(b, tape_get(ppmp_in_thread(rt) ? &rt->side->tape : &rt->tape, pos));
            put(b, "]");
        }
        if (was->thread != thread_of(rt)) {
            /* A thread begins, or the main program goes on. */
            put(b, ", \"thread\": ");
            if (thread_of(rt) < 0) put(b, "null");
            else put_u64(b, (uint64_t)thread_of(rt));
        }
        if (rt->cleared) {
            put(b, ", \"clear\": [");
            put_pos(b, rt->clear_first);
            put(b, ", ");
            put_pos(b, rt->clear_last);
            put(b, "]");
        }
        if (rt->mp != was->mp && was->thread == thread_of(rt)) {
            put(b, ", \"mp\": ");
            put_pos(b, rt->mp);
        }
        if (rt->depth != was->depth && was->thread == thread_of(rt)) {
            put(b, ", \"depth\": ");
            put_u64(b, rt->depth);
        }
    }
    if (in->tee.len) {
        put(b, ", \"out\": ");
        put_hex_bytes(b, in->tee.p, in->tee.len);
    }
    if (st == PPMP_ERROR) {
        put(b, ", \"error\": ");
        put_json_string(b, rt->err, strlen(rt->err));
    }
    put(b, "}");
    send(in);
}

void interp_trace_fatal(Interp *in, const char *msg) {
    if (!in->trace) return;
    PpmpBuf *b = &in->line;
    b->len = 0;
    put(b, "{\"step\": ");
    put_u64(b, in->steps + 1);
    put(b, ", \"op\": ");
    put_u64(b, in->pc);
    put(b, ", \"next\": ");
    put_u64(b, in->pc);
    put(b, ", \"error\": ");
    put_json_string(b, msg, strlen(msg));
    put(b, "}");
    send(in);
}

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

static void push_return(Interp *in, uint32_t pos) {
    if (in->nret == in->ret_cap) {
        size_t cap = in->ret_cap ? in->ret_cap * 2 : 64;
        in->ret = ppmp_realloc(in->ret, in->ret_cap * sizeof *in->ret,
                               cap * sizeof *in->ret);
        in->ret_cap = cap;
    }
    in->ret[in->nret++] = pos;
}

/* After a g that pushed a large value: takes it out of the cell if that is
 * about to be set, so that the value can change where it is. */
__attribute__((noinline)) static void got_large(Interp *in) {
    Rt *rt = &in->rt;
    if (!in->unseen || !cell_is_replaced(in->prog, in->pc)) return;
    val_drop(rt->stack[rt->sp - 1]);
    rt->stack[rt->sp - 1] = tape_take(&rt->tape, rt->mp);
}

int interp_run(Interp *in, uint64_t max_steps) {
    const Program *p = in->prog;
    const Op *ops = p->ops;
    Rt *rt = &in->rt;
    const bool *brk = in->brk;
    const volatile int *yield = in->yield;
    const uint32_t end = in->end;
    bool tracing = in->trace != NULL;

    while (max_steps--) {
        uint32_t pc = in->pc;
        if (pc >= end) return INTERP_DONE;
        if (*yield) return INTERP_MORE;
        if (brk && brk[pc] && in->steps != in->brk_pass) return INTERP_BREAK;
        const Op *op = &ops[pc];
        uint32_t next = pc + 1, target = 0;
        int st = PPMP_OK;

        Before was = {rt->mp, rt->depth, -1, VAL_ZERO};
        if (tracing) {
            in->tee.len = 0;
            rt->cleared = false;
            was.thread = thread_of(rt);
            if (((op->kind >= OP_MAP_SET && op->kind <= OP_MAP_ADD) || (op->kind >= OP_MAIN_SET && op->kind <= OP_MAIN_ADD)) && rt->sp)
                was.key = val_keep(rt->stack[rt->sp - 1]);
        }
        rt->at = pc;

        switch ((OpKind)op->kind) {
        case OP_PUSH: st = ppmp_push(rt, val_keep(p->lits[op->arg])); break;

        case OP_ADD: st = ppmp_add(rt); break;
        case OP_SUB: st = ppmp_sub(rt); break;
        case OP_MUL: st = ppmp_mul(rt); break;
        case OP_DIV: st = ppmp_div(rt); break;
        case OP_MOD: st = ppmp_mod(rt); break;
        case OP_NEG: st = ppmp_negate(rt); break;
        case OP_AND: st = ppmp_and(rt); break;
        case OP_OR: st = ppmp_or(rt); break;
        case OP_XOR: st = ppmp_xor(rt); break;
        case OP_EQ: st = ppmp_equal(rt); break;
        case OP_LT: st = ppmp_less(rt); break;
        case OP_GT: st = ppmp_greater(rt); break;
        case OP_NOT: st = ppmp_not(rt); break;
        case OP_RAND: st = ppmp_random(rt); break;

        case OP_DUP: st = ppmp_dup(rt); break;
        case OP_DROP: st = ppmp_drop(rt); break;
        case OP_SWAP: st = ppmp_swap(rt); break;
        case OP_OVER: st = ppmp_over(rt); break;
        case OP_ROT: st = ppmp_rot(rt); break;

        case OP_GET:
            st = ppmp_get(rt);
            if (st == PPMP_OK && !val_is_small(rt->stack[rt->sp - 1])) got_large(in);
            break;
        case OP_SET: st = ppmp_set(rt); break;
        case OP_CLEAR: rt->cleared = false; st = ppmp_clear(rt); break;
        case OP_WHERE: st = ppmp_where(rt); break;
        case OP_GOTO: st = ppmp_goto(rt); break;
        case OP_UP: st = ppmp_up(rt); break;
        case OP_DOWN: st = ppmp_down(rt); break;
        case OP_MOVE: st = ppmp_move(rt); break;
        case OP_MOVE_CELL: st = ppmp_move_cell(rt); break;

        case OP_MAP_GET: case OP_MAP_SET: case OP_MAP_ADD: {
            const uint64_t key = rt->sp ? map_id(rt->stack[rt->sp - 1]) : 0;
            st = op->kind == OP_MAP_GET ? ppmp_map_get(rt) : op->kind == OP_MAP_SET ? ppmp_map_set(rt) : ppmp_map_add(rt);
            if (st == PPMP_OK) in->key = key;
            break;
        }

        case OP_MAIN_GET: st = ppmp_main_get(rt); break;
        case OP_MAIN_SET: case OP_MAIN_ADD: {
            const uint64_t key = rt->sp ? map_id(rt->stack[rt->sp - 1]) : 0;
            st = op->kind == OP_MAIN_SET ? ppmp_main_set(rt) : ppmp_main_add(rt);
            if (st == PPMP_OK) in->key = key;
            break;
        }

        case OP_BLOCK:
            st = ppmp_push(rt, val_of_small(op->arg));
            next = p->blocks[op->arg - 1].close + 1;
            break;
        case OP_RETURN:
            if (ppmp_in_thread(rt) && in->nret == rt->side->calls) {
                /* A thread ends, and the next one begins. */
                const uint32_t at = rt->side->at;
                next = ppmp_threads_next(rt) ? p->blocks[ops[at].arg - 1].open + 1 : at + 1;
                break;
            }
            next = in->ret[--in->nret];
            ppmp_leave(rt);
            break;
        case OP_THREADS: {
            bool any;
            st = ppmp_threads(rt, op->arg, &any);
            if (st == PPMP_OK && any) {
                rt->side->calls = in->nret;
                next = p->blocks[op->arg - 1].open + 1;
            }
            break;
        }
        case OP_CALL:
        case OP_IF:
        case OP_IF_ELSE: {
            /* A call right before } has nothing to come back to, so the
             * block it calls returns straight to the earlier caller. */
            bool tail = pc + 1 < p->nops && ops[pc + 1].kind == OP_RETURN;
            st = op->kind == OP_CALL ? ppmp_call(rt, p->nblocks, tail, &target)
               : op->kind == OP_IF   ? ppmp_if(rt, p->nblocks, tail, &target)
                                     : ppmp_if_else(rt, p->nblocks, tail, &target);
            if (st == PPMP_OK && target) {
                if (!tail) push_return(in, pc + 1);
                next = p->blocks[target - 1].open + 1;
            }
            break;
        }
        case OP_LOOP:
        case OP_MLOOP:
            break;
        case OP_LOOP_END: {
            bool again;
            st = ppmp_loop_test(rt, &again);
            if (st == PPMP_OK && again) next = op->arg + 1;
            break;
        }
        case OP_MLOOP_END:
            if (ppmp_cell_test(rt)) next = op->arg + 1;
            break;

        case OP_JOIN: st = ppmp_join(rt); break;
        case OP_LENGTH: st = ppmp_length(rt); break;
        case OP_TO_INT: st = ppmp_to_int(rt); break;
        case OP_SPLIT: st = ppmp_split(rt); break;
        case OP_CUT: st = ppmp_cut(rt); break;
        case OP_FIRST: st = ppmp_first(rt); break;
        case OP_PREPEND: st = ppmp_prepend(rt); break;

        case OP_WRITE: st = ppmp_write(rt); break;
        case OP_WRITE_CELL: st = ppmp_write_cell(rt); break;
        case OP_PRINT: st = ppmp_print(rt); break;
        case OP_PRINT_CELL: st = ppmp_print_cell(rt); break;
        case OP_FIXED: st = ppmp_fixed(rt); break;
        case OP_LINE: st = ppmp_line(rt); break;
        case OP_LINE_CELL: st = ppmp_line_cell(rt); break;
        case OP_NUMBER: st = ppmp_number(rt); break;
        case OP_NUMBER_CELL: st = ppmp_number_cell(rt); break;
        case OP_SYSTEM:
            if (rt->log && rt->log->show && in->steps != rt->log->shown && (rt->log->show > 1 || ppmp_system_waits(rt))) return INTERP_MORE;
            st = ppmp_system(rt);
            break;

        case OP_KINDS: break;
        }

        if (st == PPMP_WAIT) return INTERP_WAIT;
        if (st == PPMP_ERROR) next = pc;
        in->steps++;
        in->last = pc;
        if (tracing) {
            trace_step(in, op, next, st, &was);
            val_drop(was.key);
        }
        if (st == PPMP_ERROR) return INTERP_ERROR;
        in->pc = next;
    }
    return in->pc >= end ? INTERP_DONE : INTERP_MORE;
}
