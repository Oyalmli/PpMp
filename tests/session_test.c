/* Checks going back and undo in a session (src/session.c).
 *
 * Random lines, steps, edits and input are given to a session, and the whole
 * state is written down after every step. Going back or undoing must then
 * give exactly the state that was written down.
 *
 *   session_test [rounds] [seed]
 */
#include "../src/session.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct Entry {
    char *state;
    uint64_t steps;
    enum { STEP, EVENT, RESET, START } kind;
} Entry;

static Entry *past;
static size_t npast, past_cap;
static uint64_t rng;
static Session s;
static char *log_text; /* what was done, for the message when a check fails */
static size_t log_len;

static uint32_t rnd(uint32_t n) {
    rng = rng * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)((rng >> 33) % n);
}

static void note(const char *what) {
    size_t n = strlen(what);
    log_text = realloc(log_text, log_len + n + 2);
    memcpy(log_text + log_len, what, n);
    memcpy(log_text + log_len + n, "\n", 2);
    log_len += n + 1;
}

static unsigned in_threads; /* states that were in a thread */

/* The state as text. Everything a program or the screen can see is in it. */
static char *dump(void) {
    char *p;
    size_t n;
    FILE *f = open_memstream(&p, &n);
    const Rt *rt = &s.in.rt;
    fprintf(f, "pc %u end %u line %u mp %lld rng %llu depth %u in %zu steps %llu base %llu nret %zu nctx %u units %u calls %zu functions %u\n",
            s.in.pc, s.in.end, s.line, (long long)rt->mp, (unsigned long long)rt->rng,
            rt->depth, rt->in_pos, (unsigned long long)s.in.steps,
            (unsigned long long)s.base_steps, s.in.nret, s.nctx, s.nunits, s.log.at, s.image.nnames);
    for (size_t i = 0; i < s.in.nret; i++) fprintf(f, "ret %u\n", s.in.ret[i]);
    for (size_t i = 0; i < rt->sp; i++) {
        size_t len, cap;
        char *h = val_to_hex(rt->stack[i], &len, &cap);
        fprintf(f, "stack %.*s\n", (int)len, h);
        ppmp_free(h, cap);
    }
    int64_t pos = INT64_MIN;
    if (!val_is_zero(tape_get(&s.in.rt.tape, pos))) fprintf(f, "first cell in use\n");
    while (session_find_cell(&s, pos, 1, &pos)) {
        size_t len, cap;
        char *h = val_to_hex(tape_get(&s.in.rt.tape, pos), &len, &cap);
        fprintf(f, "cell %lld %.*s\n", (long long)pos, (int)len, h);
        ppmp_free(h, cap);
    }
    const MapSlot *keys[1000];
    const Val lowest = val_neg(val_from_bytes((const uint8_t *)"\xff\xff\xff\xff\xff\xff\xff\xff\xff", 9));
    size_t all, nkeys = session_map(&s, &lowest, keys, 1000, &all);
    fprintf(f, "map %zu, key %llx\n", all, (unsigned long long)s.in.key);
    for (size_t i = 0; i < nkeys; i++)
        for (int k = 0; k < 2; k++) {
            size_t len, cap;
            char *h = val_to_hex(k ? keys[i]->v : keys[i]->key, &len, &cap);
            fprintf(f, k ? " %.*s\n" : "key %.*s", (int)len, h);
            ppmp_free(h, cap);
        }
    val_drop(lowest);
    if (rt->side && rt->side->on) { /* what waits in the main program */
        PpmpSide *w = rt->side;
        in_threads++;
        fprintf(f, "thread %lld of %lld, seed %llu, mp %lld rng %llu depth %u at %u calls %zu\n", (long long)w->thread, (long long)w->threads,
                (unsigned long long)w->seed, (long long)w->mp, (unsigned long long)w->rng, w->depth, w->at, w->calls);
        for (size_t i = 0; i < w->sp + 16; i++) {
            size_t len, cap;
            char *h = val_to_hex(i < w->sp ? w->stack[i] : i < w->sp + 8 ? tape_get(&w->tape, (int64_t)(i - w->sp)) : map_get_any(&w->map, val_from_i64((int64_t)(i - w->sp - 8))), &len, &cap);
            fprintf(f, "%s %.*s\n", i < w->sp ? "waits" : i < w->sp + 8 ? "main cell" : "main key", (int)len, h);
            ppmp_free(h, cap);
        }
    }
    fprintf(f, "out %.*s\n", (int)s.tail_len, s.tail);
    fclose(f);
    return p;
}

static void past_add(int kind) {
    if (npast == past_cap) past = realloc(past, (past_cap = past_cap ? past_cap * 2 : 256) * sizeof *past);
    past[npast++] = (Entry){dump(), s.in.steps, kind};
}

static void past_cut(size_t n) {
    while (npast > n) free(past[--npast].state);
}

static void check(const char *what) {
    char *now = dump();
    if (strcmp(now, past[npast - 1].state)) {
        printf("FAIL after %s\n--- done\n%s--- expected\n%s--- got\n%s", what,
               log_text, past[npast - 1].state, now);
        exit(1);
    }
    free(now);
}

/* A random piece of code with matching brackets. */
static uint32_t nfunctions; /* made so far, some of them on lines that are gone */
static void code(FILE *f, int depth) {
    static const char *const simple[] = {
        "1", "2", "3", "7", "0", "12345678901234567890", "\"ab\"", ":", ":", ":", "$",
        "z", "o", "r", "+", "-", "*", "*", "_", "&", "|", "~", "=", "<", "!", "9u", "g", "s", "1s",
        "2s", "\"text that is long\"s", "3x", "5_x", "m", "^", "v", "^", "2j", "3_j",
        "600j", "G", "S", "A", "1S", "2 3A", "7G", "\"a key that is long\"A", ":S", "0 3S", "l", "p", "w", "\"x\"w", "c", "n", "C", ",", "/", "%", "1@", "2@",
        "1R", "R", "2K", "5 1K", "\"text on the main tape\"3K", "1D", "3 2D", "12345678901234567890 2D"};
    int n = (int)rnd(8) + 1;
    for (int i = 0; i < n; i++) {
        uint32_t k = rnd(32);
        if (depth && k == 0) { fputs("{", f); code(f, depth - 1); fputs("}@", f); }
        else if (depth && k == 1) { fputs("1{", f); code(f, depth - 1); fputs("}?", f); }
        else if (depth && k == 2) { fprintf(f, "%u[", rnd(5) + 1); fputs(":p ", f); fputs("1-:]", f); }
        else if (depth && k == 3) { fprintf(f, "%u[", rnd(4) + 1); code(f, depth - 1); fputs(" 1-:]", f); }
        else if (depth && k == 4) { fputs("{", f); code(f, depth - 1); fputs("}", f); }
        else if (depth && k == 5) { fprintf(f, "'f%u{", nfunctions++); code(f, depth - 1); fputs("}", f); }
        else if (k == 6 && nfunctions) fprintf(f, "'f%u ", rnd(nfunctions));
        else if (depth && k == 8) { fprintf(f, "%u{", rnd(4)); code(f, depth - 1); fputs("}T ", f); }
        else if (depth && k == 9) { fprintf(f, "%u{ $4 5 6 ", rnd(3) + 1); code(f, depth - 1); fputs("}T ", f); }
        else if (k == 7) fputs(rnd(2) ? "\"rand\"I " : "0 \"dup n\"I $ 99 \"abs n\"I ", f); /* not the same twice */
        else fprintf(f, "%s ", simple[rnd(sizeof simple / sizeof *simple)]);
    }
}

static char *make_code(int depth) {
    char *p;
    size_t n;
    FILE *f = open_memstream(&p, &n);
    code(f, depth);
    fclose(f);
    return p;
}

static int over_limit; /* how often a program ran into --max-memory */

/* Multiplying numbers this long would take the rest of the day. */
static bool too_long(void) {
    const Rt *rt = &s.in.rt;
    for (size_t i = rt->sp > 3 ? rt->sp - 3 : 0; i < rt->sp; i++)
        if (val_bit_len(rt->stack[i]) > 400000) return true;
    return false;
}

static void steps(uint32_t n) {
    bool broke = false;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t line = s.line;
        uint64_t before = s.in.steps;
        if (too_long()) return;
        int st = session_go(&s, 1, NULL, false);
        if (st == GO_ERROR) {
            over_limit += !strcmp(s.error.msg, "over the memory limit");
            if (s.error.taken_back) {
                /* Back to right before the line that failed: the first
                 * state with this line running is the one it began with. */
                char want[32];
                snprintf(want, sizeof want, " line %u ", line);
                size_t k = 0;
                while (!strstr(past[k].state, want)) k++;
                past_cut(k);
            }
            check("an error");
            return;
        }
        if (st == GO_WAIT) { check("waiting"); return; }
        if (s.in.steps == before) { /* an empty line ended */
            char *now = dump();
            if (strcmp(now, past[npast - 1].state)) past_add(STEP);
            free(now);
            broke = true;
        } else {
            past_add(STEP);
        }
        if (broke || session_ended(&s)) return;
    }
}

static uint32_t refused;
static void check_refused(const Diag *err) {
    /* The only mistake that these programs have. */
    if (strncmp(err->msg, "there is no function", 20)) { printf("FAIL: %s\n%s", err->msg, log_text); exit(1); }
    refused++;
}

static void round_of(uint64_t seed) {
    nfunctions = 0;
    int was_over = over_limit;
    size_t lost = ppmp_mem_used();
    rng = seed * 0x9e3779b97f4a7c15u + 1;
    log_len = 0;
    note("start");
    size_t limit = rnd(2) ? (size_t)5 << 10 : 0;
    session_snap_every = rnd(3) ? 0 : 0.1;
    session_init(&s, seed, limit);
    Diag err;
    if (rnd(4)) {
        char *src = make_code(2);
        note(src);
        if (!session_load(&s, "t.ppmp", src, strlen(src), false, false, &err)) check_refused(&err);
        free(src);
    }
    past_add(START);
    for (int i = 0; i < 60; i++) {
        char what[80];
        switch (rnd(12)) {
        case 0: case 1: case 2: {
            char *src = make_code(1);
            note("line:");
            note(src);
            if (!session_enter(&s, src, strlen(src), &err)) {
                check_refused(&err);
                check("a line with an error");
                free(src);
                break;
            }
            free(src);
            past_add(EVENT);
            break;
        }
        case 3: case 4: case 5: case 6: {
            uint32_t n = rnd(40) + 1;
            snprintf(what, sizeof what, "step %u", n);
            note(what);
            steps(n);
            break;
        }
        case 7: {
            int64_t pos = (int64_t)rnd(8) - 3;
            snprintf(what, sizeof what, "edit %d", (int)pos);
            note(what);
            session_edit(&s, pos, rnd(2) ? val_of_small(rnd(3))
                                         : val_from_bytes((const uint8_t *)"a long text here", 16));
            past_add(EVENT);
            break;
        }
        case 8:
            note("input");
            session_input(&s, (const uint8_t *)"12\n", 3, false);
            past_add(EVENT);
            break;
        case 9:
            if (rnd(4)) break;
            note("reset");
            session_reset(&s, rnd(3));
            past_add(RESET);
            break;
        case 10: {
            uint32_t n = rnd(2) ? rnd(3) + 1 : rnd(100) + 1;
            snprintf(what, sizeof what, "back %u", n);
            note(what);
            size_t first = npast - 1;
            while (past[first].kind != RESET && past[first].kind != START) first--;
            uint64_t most = past[npast - 1].steps - past[first].steps;
            uint64_t want = n < most ? n : most, target = past[npast - 1].steps - want;
            uint64_t went = session_back(&s, n);
            if (went != want) { printf("FAIL: went %d back, not %d\n%s", (int)went, (int)want, log_text); exit(1); }
            if (want) while (past[npast - 1].steps > target) past_cut(npast - 1);
            check(what);
            break;
        }
        case 11: {
            note("undo");
            size_t k = npast - 1;
            while (past[k].kind == STEP) k--;
            SnapKind got = session_undo(&s);
            if ((past[k].kind == START) != (got == SNAP_TIME)) { printf("FAIL: undo gave %d\n%s", got, log_text); exit(1); }
            if (past[k].kind != START) past_cut(k);
            check("undo");
            break;
        }
        }
        if (s.overhead > ppmp_mem_used()) { printf("FAIL: memory accounts\n%s", log_text); exit(1); }
    }
    past_cut(0);
    session_free(&s);
    /* An operation that runs out of memory halfway loses what it was making. */
    if (ppmp_mem_used() != lost && over_limit == was_over) { printf("FAIL: %zu bytes left\n%s", ppmp_mem_used(), log_text); exit(1); }
}

/* How many files are open, without the three that every program has. */
static int open_files(void) {
    int n = 0;
    for (int fd = 3; fd < 256; fd++) n += fcntl(fd, F_GETFD) != -1;
    return n;
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 2000;
    const int open_before = open_files();
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : 1;
    for (int i = 0; i < rounds; i++) round_of(seed + (uint64_t)i);
    if (rounds >= 1000 && !over_limit) { printf("FAIL: no program went over the memory limit\n"); return 1; }
    if (rounds >= 1000 && in_threads < 1000) { printf("FAIL: only %u states in threads\n", in_threads); return 1; }
    if (open_files() != open_before) { printf("FAIL: some of what I opened is still open\n"); return 1; }
    printf("%d sessions passed, %u lines called a function that is gone\n", rounds, refused);
    free(past);
    free(log_text);
    return 0;
}
