/* What the visualizer calls in the WebAssembly build. web/engine.js is the
 * other side. There is one session, and answers are JSON in `out`. */
#include "../session.h"

#include <stdlib.h>
#include <string.h>

#define EXPORT(name) __attribute__((export_name(#name)))

#define MEMORY_LIMIT ((size_t)256 << 20) /* for the program's own data */
#define SHORT_BITS 4096                  /* longer numbers go as their size */
#define FULL_BITS 400000                 /* and these are not written out at all */
#define HEAD_BYTES 48                    /* the text shown of a long value */
#define CELLS 40                         /* cells sent on each side of MP */
#define KEYS 60                          /* keys of the map sent */
#define CALLS 24                         /* waiting calls sent */

static Session S;
static bool started;
static bool *breaks;

/* These use malloc and not the runtime's memory, which counts as the
 * program's. */
static char *in_buf, *out;
static size_t in_cap, out_len, out_cap;

__attribute__((import_name("die"), noreturn)) void js_die(const char *msg, size_t len);

static void *need(void *p) {
    static const char msg[] = "out of memory";
    if (!p) js_die(msg, sizeof msg - 1);
    return p;
}

static void add(const char *p, size_t n) {
    if (n > out_cap - out_len) {
        size_t cap = out_cap ? out_cap : 4096;
        while (n > cap - out_len) cap *= 2;
        out = need(realloc(out, cap));
        out_cap = cap;
    }
    memcpy(out + out_len, p, n);
    out_len += n;
}

static void put(const char *s) { add(s, strlen(s)); }

static void put_num(uint64_t v) {
    char tmp[20];
    int n = 20;
    do tmp[--n] = (char)('0' + v % 10); while (v /= 10);
    add(tmp + n, (size_t)(20 - n));
}

static void put_int(int64_t v) {
    if (v < 0) put("-");
    put_num(v < 0 ? 0 - (uint64_t)v : (uint64_t)v);
}

static void put_str(const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    put("\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') put("\\");
        if (c < 0x20) {
            char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            add(esc, 6);
        } else {
            add(s + i, 1);
        }
    }
    put("\"");
}

static void put_dec(Val v) {
    size_t n, cap;
    char *digits = val_to_dec(v, &n, &cap);
    if (val_is_neg(v)) put("-");
    add(digits, n);
    ppmp_free(digits, cap);
}

static void put_hex_text(Val v, size_t most) {
    static const char hex[] = "0123456789abcdef";
    uint64_t n = val_is_neg(v) ? 0 : val_text_len(v);
    put("\"");
    for (uint64_t i = 0; i < n && i < most; i++) {
        uint8_t c = val_text_byte(v, i);
        char two[2] = {hex[c >> 4], hex[c & 15]};
        add(two, 2);
    }
    put("\"");
}

/* "123", or for a long value {"bits": .., "neg": .., "head": "hex"}. */
static void put_val(Val v) {
    uint64_t bits = val_bit_len(v);
    if (bits <= SHORT_BITS) {
        put("\"");
        put_dec(v);
        put("\"");
        return;
    }
    put("{\"bits\":");
    put_num(bits);
    put(val_is_neg(v) ? ",\"neg\":true,\"head\":" : ",\"neg\":false,\"head\":");
    put_hex_text(v, HEAD_BYTES);
    put("}");
}

EXPORT(out_at) const char *out_at(void) { return out; }
EXPORT(out_size) size_t out_size(void) { return out_len; }

/* Room for n bytes from the page. */
EXPORT(room) char *room(size_t n) {
    if (n > in_cap) {
        in_buf = need(realloc(in_buf, n));
        in_cap = n;
    }
    return in_buf;
}

/* What each kind of operation is. */
EXPORT(kinds) void kinds(void) {
    out_len = 0;
    put("[");
    for (int i = 0; i < OP_KINDS; i++) {
        const OpInfo *o = &op_info[i];
        put(i ? ",{\"ch\":" : "{\"ch\":");
        put_str(&o->ch, o->ch ? 1 : 0);
        put(",\"pops\":");
        put_num(o->pops);
        put(",\"pushes\":");
        put_num(o->pushes);
        put(",\"stack\":");
        put_str(o->stack, strlen(o->stack));
        put(",\"help\":");
        put_str(o->help, strlen(o->help));
        put("}");
    }
    put("]");
}

/* Loads the n bytes of source in the room. Answers {"error": ..} or
 * {"ops": [[kind, arg, line, col, start, len], ..], "blocks": [..]}. */
EXPORT(load) bool load(size_t n, uint64_t seed) {
    out_len = 0;
    if (!started) session_init(&S, seed, MEMORY_LIMIT);
    started = true;
    S.in.seed = seed;
    Diag err;
    memset(&err, 0, sizeof err);
    if (!session_load(&S, "program", in_buf, n, false, false, &err)) {
        put("{\"error\":");
        put_str(err.msg, strlen(err.msg));
        put(",\"line\":");
        put_num(err.line);
        put(",\"col\":");
        put_num(err.col);
        put("}");
        return false;
    }
    free(S.error.where);
    S.error.where = NULL;
    const Program *p = &S.image;
    free(breaks);
    breaks = need(malloc(p->nops + 1));
    memset(breaks, 0, p->nops + 1);
    put("{\"ops\":[");
    for (uint32_t i = 0; i < p->nops; i++) {
        const Op *op = &p->ops[i];
        uint32_t f[6] = {op->kind, op->arg, op->line, op->col, op->start, op->len};
        for (int k = 0; k < 6; k++) {
            put(k ? "," : i ? ",[" : "[");
            put_num(f[k]);
        }
        put("]");
    }
    put("],\"blocks\":[");
    for (uint32_t i = 0; i < p->nblocks; i++) {
        put(i ? ",[" : "[");
        put_num(p->blocks[i].open);
        put(",");
        put_num(p->blocks[i].close);
        put("]");
    }
    put("]}");
    return true;
}

EXPORT(set_break) void set_break(uint32_t op, bool on) {
    if (started && op < S.image.nops) breaks[op] = on;
}

EXPORT(feed) void feed(size_t n, bool eof) { session_input(&S, (const uint8_t *)in_buf, n, eof); }

EXPORT(go) int go(uint64_t steps, bool resume) { return session_go(&S, steps, breaks, resume); }

EXPORT(back) void back(uint64_t n) { session_back(&S, n); }

/* The message of the last error, and the operation it is about. */
EXPORT(error) void error(void) {
    out_len = 0;
    put_str(S.error.msg, strlen(S.error.msg));
}

/* How many keys the map has, and the first of them, as [key, value, state]. The
 * state is 1 for the key that was used last, and 2 if its value was stored. */
static void put_map(void) {
    const MapSlot *at[KEYS];
    size_t all, n = session_map(&S, NULL, at, KEYS, &all);
    put(",\"keys\":");
    put_num(all);
    put(",\"map\":[");
    for (size_t i = 0; i < n; i++) {
        put(i ? ",[" : "[");
        put_val(at[i]->key);
        put(",");
        put_val(at[i]->v);
        put(map_id(at[i]->key) != S.in.key ? ",0]" : session_map_changed(&S, at[i]->key, false) ? ",2]" : ",1]");
    }
    put("]");
}

/* The state, with the top `most` values of the stack, top last, and the
 * cells near MP that are not 0. "map" is there only if the program has used it, and
 * "thread" and "threads" only while one runs. All the rest is then that of the thread. */
EXPORT(view) void view(size_t most) {
    const Interp *in = &S.in;
    Rt *rt = &S.in.rt;
    out_len = 0;
    put("{\"step\":");
    put_num(in->steps);
    put(",\"pc\":");
    put_num(in->pc);
    put(",\"ended\":");
    put(session_ended(&S) ? "true" : "false");
    if (ppmp_in_thread(rt)) {
        put(",\"thread\":");
        put_int(rt->side->thread);
        put(",\"threads\":");
        put_int(rt->side->threads);
    }
    put(",\"sp\":");
    put_num(rt->sp);
    put(",\"stack\":[");
    for (size_t i = rt->sp > most ? rt->sp - most : 0, first = i; i < rt->sp; i++) {
        if (i > first) put(",");
        put_val(rt->stack[i]);
    }
    put("],\"mp\":\"");
    put_int(rt->mp);
    put("\",\"cells\":[");
    bool some = false;
    for (int i = -CELLS; i <= CELLS; i++) {
        int64_t pos;
        if (__builtin_add_overflow(rt->mp, (int64_t)i, &pos)) continue;
        Val v = tape_get(&rt->tape, pos);
        if (val_is_zero(v)) continue;
        put(some ? ",[" : "[");
        some = true;
        put_int(i);
        put(",");
        put_val(v);
        put("]");
    }
    put("]");
    if (rt->map.nslots) put_map();
    put(",\"cleared\":");
    if (rt->cleared) {
        put("[\"");
        put_int(rt->clear_first);
        put("\",\"");
        put_int(rt->clear_last);
        put("\"]");
    } else {
        put("null");
    }
    put(",\"depth\":");
    put_num(in->nret);
    put(",\"calls\":[");
    for (size_t i = in->nret > CALLS ? in->nret - CALLS : 0, first = i; i < in->nret; i++) {
        if (i > first) put(",");
        put_num(in->ret[i]);
    }
    put("]}");
}

/* The last part of the output, as bytes in `out`. */
EXPORT(output) void output(void) {
    out_len = 0;
    add((const char *)S.tail, S.tail_len);
}

/* One value in full: the i-th from the top of the stack, the cell i after MP, or
 * the value of the i-th key that view() gives. "digits" is missing if there are
 * too many. */
enum { ON_STACK, IN_CELL, IN_MAP };
EXPORT(full) void full(int where, int64_t i) {
    Rt *rt = &S.in.rt;
    out_len = 0;
    int64_t pos;
    Val v = VAL_ZERO;
    const MapSlot *at[KEYS];
    size_t all;
    if (where == IN_MAP) {
        if (i >= 0 && (uint64_t)i < session_map(&S, NULL, at, KEYS, &all)) v = at[i]->v;
    } else if (where == IN_CELL) {
        if (!__builtin_add_overflow(rt->mp, i, &pos)) v = tape_get(&rt->tape, pos);
    } else if (i >= 0 && (uint64_t)i < rt->sp) {
        v = rt->stack[rt->sp - 1 - (size_t)i];
    }
    put("{\"bits\":");
    put_num(val_bit_len(v));
    put(val_is_neg(v) ? ",\"neg\":true" : ",\"neg\":false");
    if (val_bit_len(v) <= FULL_BITS) {
        put(",\"digits\":\"");
        put_dec(v);
        put("\"");
    }
    put(",\"bytes\":");
    put_num(val_is_neg(v) ? 0 : val_text_len(v));
    put(",\"text\":");
    put_hex_text(v, FULL_BITS / 8);
    put("}");
}
