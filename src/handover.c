/* From the interpreter to compiled code, while the program runs. See handover.h.
 *
 * A compiled program knows nothing of the interpreter's state, and it does not
 * have to. What a program does follows from its input and its seed, so it can
 * start over and will come to the same place, mostly in a small part of the time.
 * Compiled programs do the same when they have guessed wrong, see src/emit.c. */
#include "handover.h"

#include "compile.h"
#include "fast.h"
#include "load.h"
#include "rt/host.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Most programs are done in less, and then nothing gets compiled. */
#define WAIT_MS 10
/* The C compiler takes very long for more operations than this. */
#define OPS_MOST 20000

static Interp *running;
static PpmpTakeover state; /* the thread that compiles does not use it */
static void (*compiled)(const PpmpTakeover *);
static bool tell;

void handover_write(void *ctx, const uint8_t *p, size_t n) {
    ppmp_host_write(ctx, p, n);
    state.written += n;
}

void handover_read(Rt *rt) {
    static uint8_t buf[65536];
    ssize_t k;
    ppmp_flush(rt);
    do k = read(0, buf, sizeof buf);
    while (k < 0 && errno == EINTR);
    if (k <= 0) {
        state.eof = true;
        ppmp_feed_eof(rt);
        return;
    }
    ppmp_feed(rt, buf, (size_t)k);
    if (state.cap - state.len < (size_t)k) {
        state.cap = state.cap * 2 + sizeof buf;
        state.input = realloc(state.input, state.cap);
        if (!state.input) ppmp_fatal("out of memory");
    }
    memcpy(state.input + state.len, buf, (size_t)k);
    state.len += (size_t)k;
}

/* The compiler is another process, and while it runs a program that makes or waits for its
 * own could come across it. */
static bool worth_it(const Program *p) { return CAN_LOAD && p->nops <= OPS_MOST && !program_forks(p); }

/* Calls to the system are not made once more, so it is noted what they gave. */
static PpmpAnswers answers = {.give_up = fast_never_replace};
void handover_watch(Interp *in) {
    if (program_uses(in->prog, OP_SYSTEM) && worth_it(in->prog)) in->rt.answers = &answers;
}

void handover_threads(int n) { state.threads = n; }

/* On the thread that runs the program, between two of its instructions. */
static void take_over(void) {
    state.seed = running->seed;
    if (tell) fputs("taking over\n", stderr);
    if (running->rt.answers) answers.again = true, state.answers = &answers;
    /* What the interpreter has not written yet is written by the other. */
    ppmp_show_end();
    ppmp_destroy(&running->rt);
    compiled(&state);
}

static void *compile_thread(void *arg) {
    (void)arg;
    const struct timespec wait = {0, WAIT_MS * 1000000};
    nanosleep(&wait, NULL);
    compiled = compile_in_memory(running->prog);
    if (compiled) fast_replace(take_over);
    else __atomic_store_n(&answers.useless, true, __ATOMIC_RELAXED);
    return NULL;
}

void handover_start(Interp *in, bool say) {
    pthread_t thread;
    pthread_attr_t attr;
    running = in;
    tell = say;
    if (!worth_it(in->prog) || pthread_attr_init(&attr)) return;
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, (size_t)8 << 20);
    pthread_create(&thread, &attr, compile_thread, NULL);
    pthread_attr_destroy(&attr);
}

void handover_now(Interp *in) {
    running = in;
    if (program_uses(in->prog, OP_SYSTEM) && !in->rt.answers) return;
    if (worth_it(in->prog) && (compiled = compile_in_memory(in->prog))) take_over();
}
