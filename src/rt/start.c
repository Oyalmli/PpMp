/* How a compiled program starts, gets its input, stops and starts over. Only
 * compiled programs have this part, see src/emit.c. */
#include "host.h"

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const PpmpProgram *program_of;

#if PPMP_THREADS
static Rt *rt_of(const PpmpProgram *p) { return p->rt ? p->rt : &ppmp_threads_main()->rt; }
#else
static Rt *rt_of(const PpmpProgram *p) { return p->rt; }
#endif

PPMP_RARE void ppmp_stop(const char *msg) {
#if PPMP_THREADS
    worker_stop(msg);
#endif
    Rt *rt = rt_of(program_of);
    ppmp_flush(rt);
    ppmp_host_error(program_of->file, program_of->pos[rt->at][0], program_of->pos[rt->at][1], msg);
    exit(1);
}

static void start_fatal(const char *msg) {
    static bool again;
#if PPMP_THREADS
    worker_stop(msg);
#endif
    if (again) _exit(1);
    again = true;
    ppmp_mem_set_limit(0);
    ppmp_stop(msg);
}

/* A compiled program counts on some things, such as that a cell which gets a
 * block still has it when it is called. Where that is wrong, the program starts
 * from the beginning with functions that work for everything. It reads the same
 * input and draws the same random numbers, so it comes to the same place, and
 * what it has already written is not written again.
 *
 * The same happens where it takes over from the interpreter, see
 * src/handover.c. */
static jmp_buf start_again;
static bool start_last;        /* this start counts on nothing, so there is no other after it */
static uint64_t start_seed;
static size_t start_base;      /* memory in use at the start */
static uint64_t start_written; /* bytes of output since the start */
static uint64_t start_shown;   /* and those that were really written, from any start */
static PpmpTakeover start_input; /* all input so far */
static size_t start_at;          /* how much of it this start has read */

/* What calls to the system gave, since they are not made again. There are not many in a
 * program that can start over, see src/emit.c. */
static bool start_keep(void) { return false; }
static PpmpAnswers start_answers;

PPMP_RARE void ppmp_start_over(void) {
#ifdef PPMP_TELL /* for tests */
    fputs("starting over\n", stderr);
#endif
    longjmp(start_again, 1);
}

static void start_write(void *ctx, const uint8_t *p, size_t n) {
    uint64_t known = start_shown - start_written;
    start_written += n;
    if (known >= n) return;
    ppmp_host_write(ctx, p + known, n - (size_t)known);
    start_shown = start_written;
}

PPMP_FN void ppmp_read_more(void) {
    Rt *rt = rt_of(program_of);
    static uint8_t buf[65536];
    ssize_t k;
    if (start_at < start_input.len) {
        size_t n = start_input.len - start_at;
        n = n < sizeof buf ? n : sizeof buf;
        ppmp_feed(rt, start_input.input + start_at, n);
        start_at += n;
        return;
    }
    ppmp_flush(rt);
    if (start_input.eof) {
        ppmp_feed_eof(rt);
        return;
    }
    do k = read(0, buf, sizeof buf);
    while (k < 0 && errno == EINTR);
    if (k <= 0) {
        start_input.eof = true;
        ppmp_feed_eof(rt);
        return;
    }
    ppmp_feed(rt, buf, (size_t)k);
    if (start_last) return;
    if (start_input.cap - start_input.len < (size_t)k) {
        start_input.cap = start_input.cap * 2 + sizeof buf;
        start_input.input = realloc(start_input.input, start_input.cap);
        if (!start_input.input) ppmp_fatal("out of memory");
    }
    memcpy(start_input.input + start_input.len, buf, (size_t)k);
    start_at = start_input.len += (size_t)k;
}

PPMP_FN void ppmp_start_stack(Rt *rt, const Val *v, size_t n) {
    for (size_t i = 0; i < n; i++) ppmp_push(rt, v[i]);
}
PPMP_FN void ppmp_start_cells(Rt *rt, int64_t first, const void *cells, size_t n) {
    Tape *t = &rt->tape;
    const int kind = CELLS_OF(t);
    const size_t size = (size_t)1 << CELLS_SHIFT(kind);
    /* In pieces, since the window grows with what is in it. */
    for (size_t k; n; n -= k, cells = (const char *)cells + k * size, first += (int64_t)k) {
        k = n < 4096 ? n : 4096;
        tape_put(t, first + (int64_t)k - 1, near_val(cell_load(cells, (int64_t)k - 1, kind)));
        if (tape_in_window(t, first) && tape_in_window(t, first + (int64_t)k - 1))
            memcpy((char *)t->cell0 + first * (int64_t)size, cells, k * size);
        else
            for (size_t i = 0; i < k; i++) tape_put(t, first + (int64_t)i, near_val(cell_load(cells, (int64_t)i, kind)));
    }
}
PPMP_FN void ppmp_start_key(Rt *rt, Val key, Val v) {
    map_set_any(&rt->map, key, v);
    val_drop(key);
}

static void *start_thread(void *arg) {
#if PPMP_THREADS
    ppmp_threads_begin();
#endif
    const PpmpProgram *p = program_of;
    Rt *rt = rt_of(p);
    (void)arg;
    if (start_last) {
        p->program();
        return NULL;
    }
    if (!setjmp(start_again)) {
        p->program();
        return NULL;
    }
    ppmp_show_end();
    /* Large values that were in use are lost, but no longer counted. */
    rt->sp = 0;
    ppmp_destroy(rt);
    ppmp_init(rt, start_seed);
    ppmp_mem_count(ppmp_mem_used(), start_base);
    rt->out_fn = start_write;
    rt->answers = start_input.answers;
    rt->answers->at = 0;
    rt->answers->again = true;
    rt->answers->goes_on = false;
    tape_use_window(&rt->tape, p->cells);
    start_last = true;
    start_at = 0;
    start_written = 0;
    ppmp_show(rt);
    p->fresh();
    p->plain();
    return NULL;
}

/* The same on a thread of its own. If the program became two, the thread that waits for
 * this one is only in the first. */
static void *start_apart(void *arg) {
    const pid_t first = getpid();
    start_thread(arg);
    if (getpid() != first) {
        ppmp_flush(rt_of(program_of));
        exit(0);
    }
    return NULL;
}

/* For the main program, which is one of the workers of its own threads, with as many calls
 * again. A program with checks has far more variables. */
#ifdef PPMP_CHECK
#define START_STACK ((size_t)(PPMP_THREADS ? 2048 : 1024) << 20)
#else
#define START_STACK ((size_t)(PPMP_THREADS ? 512 : 256) << 20)
#endif

static void start_program(const PpmpProgram *p, uint64_t seed, size_t limit) {
#if PPMP_THREADS
    ppmp_threads_begin();
    ppmp_threads_most(start_input.threads);
#endif
    Rt *rt = rt_of(p);
    program_of = p;
    start_last = !p->plain;
    ppmp_set_fatal(start_fatal);
    ppmp_init(rt, seed);
    rt->out_fn = start_last && !start_shown ? ppmp_host_write : start_write;
    if (!start_last) {
        if (!start_input.answers) start_input.answers = &start_answers;
        start_input.answers->goes_on = true;
        start_input.answers->give_up = start_keep;
    }
    rt->answers = start_input.answers;
    if (rt->answers) rt->answers->round = 0;
    ppmp_show(rt);
    tape_use_window(&rt->tape, p->cells);
    p->literals();
    ppmp_mem_set_limit(limit);
    start_seed = rt->rng;
    start_base = ppmp_mem_used();
    p->fresh();

    /* Nested calls use the C stack, so the program runs on a thread with a stack
     * large enough for PPMP_MAX_DEPTH of them. */
    pthread_attr_t attr;
    pthread_t thread;
    if (p->calls && pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, START_STACK) == 0 &&
        pthread_create(&thread, &attr, start_apart, NULL) == 0)
        pthread_join(thread, NULL);
    else
        start_thread(NULL);
    ppmp_flush(rt);
}

PPMP_FN int ppmp_main(const PpmpProgram *p, int argc, char **argv) {
    uint64_t seed = 0;
    bool have_seed = false;
    size_t limit = 0;
    for (int i = 1; i < argc; i++) {
        int known = ppmp_host_option(argc, argv, &i, argv[0], &seed, &have_seed, &limit);
        if (PPMP_THREADS && !known) known = ppmp_host_threads(argc, argv, &i, argv[0], &start_input.threads);
        if (known < 0) return 2;
        if (!known) {
            fprintf(stderr, "%s: unknown argument %s\nusage: %s [--seed N] [--max-memory SIZE]%s\n", argv[0], argv[i], argv[0],
                    PPMP_THREADS ? " [--threads N]" : "");
            return 2;
        }
    }
    /* Asking the system for a seed takes a while. */
    if (p->random && !have_seed) seed = ppmp_host_seed();
    start_program(p, seed, limit);
    return 0;
}

PPMP_FN void ppmp_main_from(const PpmpProgram *p, const PpmpTakeover *from) {
    start_input = *from;
    start_shown = from->written;
    start_program(p, from->seed, 0);
    exit(0);
}
