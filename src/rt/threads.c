/* `T` in compiled programs, where threads run at the same time. A program that uses
 * T, R, K or D is compiled with PPMP_THREADS, and only that has this part. The
 * interpreters run one thread after another, see ops.c, and that must look the same.
 *
 * Workers are threads of the system, one for each core. The main program is one of
 * them while a `T` runs. The numbers are in parts, which the workers take one after the
 * other: many in each as long as there are many, and one by one at the end, so that all
 * of them end at about the same time.
 *
 * It takes several microseconds to wake a thread that sleeps, and a program may have a `T`
 * in each round of a loop. So for a moment they wait for the next one without sleeping,
 * and nothing in the usual way of a `T` needs a lock. If the last time shows that it is
 * over before anyone could help, the main program does it alone.
 *
 * Every worker has an Rt and memory of its own, see PpmpHere. So values never go from
 * one to another as they are: large ones are copied on the way to the main tape and
 * from it. The cells of the main tape in its window are used with single instructions,
 * see f_main_get and the others in regs.h, as long as all is small. A cell with a
 * large value, one outside the window and a longer window need the lock. */
#include "host.h"

#if PPMP_THREADS
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const PpmpProgram *program_of;

typedef struct Worker {
    HereAll all; /* first, since HERE points to it */
    pthread_t id;
    int index;
    jmp_buf stopped; /* for errors */
    bool begun;      /* it has a tape and all else that threads need */
    bool locked;     /* it has the lock */
    bool child;      /* it made another process, and this is that one */

    uint64_t part;   /* the part it works on, */
    int64_t first, end;
    uint8_t *kept;   /* and this is their output, while others before them still run */
    size_t nkept, cap;
    char error[128];

    PpmpAnswers answers;
    size_t at; /* the answers of threads before this are not needed any more */

    pthread_mutex_t bed; /* to sleep until there is something to do */
    pthread_cond_t up;
    bool sleeps;
} Worker;

/* A part that is done and has output or an error, but others before it are not. */
typedef struct Part {
    struct Part *next;
    uint64_t part;
    uint8_t *out;
    size_t n;
    bool failed;
    uint32_t at;
    char error[128];
} Part;

static HereAll here_main = {.m = {.limit = SIZE_MAX}};
static PpmpSide in_worker = {.on = true}; /* see ppmp_in_thread */
/* The one that works on what the main program has. Only that one sets it, with the lock,
 * but others look if they are the one without it. */
static Worker *visitor;
static bool visits(const Worker *w) { return __atomic_load_n(&visitor, __ATOMIC_RELAXED) == w; }
static void visitor_set(Worker *w) { __atomic_store_n(&visitor, w, __ATOMIC_RELAXED); }
static Worker *workers[PPMP_WORKERS];
static int nworkers, most_workers;

static pthread_mutex_t few = PTHREAD_MUTEX_INITIALIZER; /* for ppmp_lock */
#define APART _Alignas(128) /* so that cores that change it do not disturb others */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t done, turned;

    /* These stay the same while it runs. */
    int64_t n;
    uint32_t block, parts;
    int64_t *starts; /* the first number of each part, and n */
    int64_t low, high; /* no thread stores in other cells of its tape */
    uint64_t seed;
    uint64_t opens; /* from this time on the others may help */
    bool answers;
    size_t from, to; /* where those of its threads are */

    uint64_t turn;  /* parts before it have written all of their output */
    int waiting;    /* workers that wait for their turn */
    Part *over;     /* by number */
    uint8_t *quiet; /* 1 for each part that is done without any */
    int64_t starts_of; /* what `starts` is for */
    size_t cap;

    APART uint64_t number; /* of the `T` */
    bool open;             /* it may have parts left */
    APART uint64_t next;   /* part */
    APART int busy;        /* workers besides the main program */
    uint64_t spent;        /* by all of them, in ticks */
    bool talks;            /* a part has output, so all have to look whose turn it is */
    bool main_sleeps;
    APART int sleeping;
} job = {.lock = PTHREAD_MUTEX_INITIALIZER, .done = PTHREAD_COND_INITIALIZER, .turned = PTHREAD_COND_INITIALIZER};
/* What two threads tell each other this way comes in the same order for both. */
#define SAY(x, v) __atomic_store_n(&(x), v, __ATOMIC_SEQ_CST)
#define LOOK(x) __atomic_load_n(&(x), __ATOMIC_SEQ_CST)

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

#if defined __aarch64__
static uint64_t ticks(void) {
    uint64_t t;
    __asm__ volatile("mrs %0, CNTVCT_EL0" : "=r"(t));
    return t;
}
static uint64_t ticks_in(uint64_t microseconds) {
    uint64_t hz;
    __asm__("mrs %0, CNTFRQ_EL0" : "=r"(hz));
    return microseconds * hz / 1000000;
}
static void breathe(void) { __asm__ volatile("yield"); }
#else
static uint64_t ticks(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}
static uint64_t ticks_in(uint64_t microseconds) { return microseconds * 1000; }
#if defined __x86_64__
static void breathe(void) { __builtin_ia32_pause(); }
#else
static void breathe(void) {}
#endif
#endif
#define STAYS_AWAKE 50 /* microseconds, before it sleeps */
#define TINY 4         /* so long the main program works alone if that may be all */

/* ------------------------------------------------------------------ */
/* Who is here                                                         */
/* ------------------------------------------------------------------ */

#if PPMP_HERE_SLOT
static pthread_key_t here_key;
static void here_set(HereAll *h) { pthread_setspecific(here_key, h); }
PPMP_FN unsigned long ppmp_threads_begin(void) {
    if (!ppmp_here_slot) {
        if (pthread_key_create(&here_key, NULL)) abort();
        ppmp_here_slot = here_key * sizeof(void *);
    }
    here_set(&here_main);
    if (HERE != &here_main.here) {
        fputs("this version of macOS keeps what belongs to a thread in another place\n", stderr);
        abort();
    }
    return ppmp_here_slot;
}
#else
_Thread_local PpmpHere *ppmp_here_at;
static void here_set(HereAll *h) { ppmp_here_at = &h->here; }
PPMP_FN unsigned long ppmp_threads_begin(void) {
    here_set(&here_main);
    return 0;
}
#endif
PPMP_FN void ppmp_threads_most(int n) { most_workers = n; }
#ifdef PPMP_OWNED
PPMP_FN bool ppmp_is_worker(void) { return HERE->worker; }
#endif
PPMP_FN PpmpHere *ppmp_threads_main(void) { return &here_main.here; }

PPMP_FN void ppmp_lock(void) { pthread_mutex_lock(&few); }
PPMP_FN void ppmp_unlock(void) { pthread_mutex_unlock(&few); }

/* A worker goes to what the main program has, or that is NULL for the main program
 * itself, which is alone when it does this. */
static Worker *visit(void) {
    if (HERE == &here_main.here) return NULL;
    Worker *w = (Worker *)HERE;
    pthread_mutex_lock(&job.lock);
    w->locked = true;
    visitor_set(w);
    here_set(&here_main);
    return w;
}
static void go_home(Worker *w) {
    visitor_set(NULL);
    here_set(&w->all);
}
static void leave(Worker *w) {
    w->locked = false;
    pthread_mutex_unlock(&job.lock);
}

/* ------------------------------------------------------------------ */
/* Output and errors                                                   */
/* ------------------------------------------------------------------ */

static void keep(Worker *w, const uint8_t *p, size_t n) {
    if (n > w->cap - w->nkept) {
        w->cap = (w->nkept + n) * 2;
        w->kept = realloc(w->kept, w->cap);
        if (!w->kept) abort();
    }
    memcpy(w->kept + w->nkept, p, n);
    w->nkept += n;
}

static void next_turn(void);

/* What a worker has written so far, when its buffer is full or before it calls the
 * system. It goes out if all the threads before it are done. If that is much, it waits
 * until they are. */
#define KEPT_MOST ((size_t)16 << 20)
static void worker_write(void *ctx, const uint8_t *p, size_t n) {
    Worker *w = ctx;
    Rt *rt = &here_main.here.rt;
    if (w->child) {
        ppmp_host_write(NULL, p, n);
        return;
    }
    pthread_mutex_lock(&job.lock);
    SAY(job.talks, true);
    next_turn();
    while (job.turn != w->part && w->nkept + n > KEPT_MOST) {
        job.waiting++;
        pthread_cond_wait(&job.turned, &job.lock);
        job.waiting--;
    }
    if (job.turn == w->part) {
        ppmp_flush(rt);
        if (w->nkept) rt->out_fn(rt->out_ctx, w->kept, w->nkept);
        rt->out_fn(rt->out_ctx, p, n);
        w->nkept = 0;
    } else {
        keep(w, p, n);
    }
    pthread_mutex_unlock(&job.lock);
}

/* One after the other, all that is done gives its output to the main program. The
 * first error ends it, and with the lock, so that nobody writes anything after that. */
static void hand_over(const uint8_t *out, size_t n, const char *error, uint32_t at) {
    Rt *rt = &here_main.here.rt;
    if (n) ppmp_out(rt, out, n);
    job.turn++;
    if (!error) return;
    ppmp_flush(rt);
    ppmp_host_error(program_of->file, program_of->pos[at][0], program_of->pos[at][1], error);
    exit(1);
}
/* Goes on to the first part that is not done yet. With the lock, and after it said
 * that there is output. */
static void next_turn(void) {
    for (;;) {
        Part *p = job.over;
        if (job.turn < job.parts && LOOK(job.quiet[job.turn])) {
            job.turn++;
        } else if (p && p->part == job.turn) {
            job.over = p->next;
            hand_over(p->out, p->n, p->failed ? p->error : NULL, p->at);
            free(p->out);
            free(p);
        } else {
            break;
        }
    }
    if (job.waiting) pthread_cond_broadcast(&job.turned);
}
static void part_over(Worker *w, bool failed) {
    Rt *rt = &w->all.here.rt;
    if (!failed && !w->nkept && !rt->out_len) {
        SAY(job.quiet[w->part], 1);
        if (!LOOK(job.talks)) return;
        pthread_mutex_lock(&job.lock);
        next_turn();
        pthread_mutex_unlock(&job.lock);
        return;
    }
    /* Its buffer is written by hand, since worker_write needs the lock too. */
    if (w->nkept) keep(w, rt->out, rt->out_len), rt->out_len = 0;
    pthread_mutex_lock(&job.lock);
    SAY(job.talks, true);
    if (failed) SAY(job.next, job.parts);
    next_turn();
    if (job.turn == w->part) {
        hand_over(w->nkept ? w->kept : rt->out, w->nkept ? w->nkept : rt->out_len, failed ? w->error : NULL, rt->at);
        next_turn();
    } else {
        Part *p = malloc(sizeof *p), **at = &job.over;
        if (!p) abort();
        if (!w->nkept && rt->out_len) keep(w, rt->out, rt->out_len);
        *p = (Part){.part = w->part, .n = w->nkept, .failed = failed, .at = rt->at};
        memcpy(p->error, w->error, sizeof p->error);
        if (w->nkept) {
            p->out = w->kept;
            w->kept = NULL;
            w->cap = 0;
        }
        while (*at && (*at)->part < p->part) at = &(*at)->next;
        p->next = *at;
        *at = p;
    }
    rt->out_len = w->nkept = 0;
    pthread_mutex_unlock(&job.lock);
}

/* An error in a thread. It returns if it is in the main program. */
static void worker_stop(const char *msg) {
    Worker *w = HERE == &here_main.here ? __atomic_load_n(&visitor, __ATOMIC_RELAXED) : (Worker *)HERE;
    if (!w) return;
    snprintf(w->error, sizeof w->error, "%s", msg);
    if (visits(w)) go_home(w);
    if (w->locked) leave(w);
    if (w->child) {
        const uint32_t *pos = program_of->pos[w->all.here.rt.at];
        ppmp_flush(&w->all.here.rt);
        ppmp_host_error(program_of->file, pos[0], pos[1], msg);
        exit(1);
    }
    _longjmp(w->stopped, 1);
}

/* Around a call to fork, since the new process has no thread but this one. */
PPMP_FN void ppmp_fork(bool before, bool child) {
    if (HERE == &here_main.here) return;
    if (before) {
        pthread_mutex_lock(&job.lock);
        ppmp_lock();
        return;
    }
    ppmp_unlock();
    pthread_mutex_unlock(&job.lock);
    if (!child) return;
    ((Worker *)HERE)->child = true;
    ((Worker *)HERE)->nkept = 0;
}

/* ------------------------------------------------------------------ */
/* The main tape                                                       */
/* ------------------------------------------------------------------ */

static const char err_cell[] = "the number of a cell must fit in 64 bits";

static void main_change(Tape *t, int64_t pos, Val v, bool add);

/* Puts what was kept for a cell there. The cell is in the window. */
PPMP_FN void ppmp_adds_end(PpmpAdd *a) {
    const int64_t pos = (int64_t)a->cell >> 1;
    const Val v = (Val)a->sum;
    Near *cell = &here_main.here.rt.tape.cell0[pos];
    a->cell = 0;
#if PPMP_CELL_BITS < 64
    __atomic_fetch_add(cell, (Near)v, __ATOMIC_RELAXED);
#else
    int64_t sum;
    Val old = __atomic_load_n(cell, __ATOMIC_RELAXED);
    do {
        if (val_is_small(old) && !__builtin_add_overflow((int64_t)old, (int64_t)v, &sum)) continue;
        Worker *w = visit();
        main_change(&here_main.here.rt.tape, pos, v, true);
        go_home(w);
        leave(w);
        return;
    } while (!__atomic_compare_exchange_n(cell, &old, (Val)sum, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
#endif
}
PPMP_FN void ppmp_adds_begin(PpmpAdd *a, Val v, Val n) {
    if (a->cell) ppmp_adds_end(a);
    *a = (PpmpAdd){n | 1, (int64_t)v};
}
PPMP_FN void ppmp_adds_end_all(void) {
    for (PpmpAdd *a = HERE->adds; a < HERE->adds + PPMP_ADDS; a++)
        if (a->cell) ppmp_adds_end(a);
}
static void adds_end_of(int64_t pos) {
    PpmpAdd *a = &HERE->adds[pos & (PPMP_ADDS - 1)];
    if (a->cell && (int64_t)a->cell >> 1 == pos) ppmp_adds_end(a);
}

/* The same value in memory of its own. */
static Val val_apart(Val v) {
    if (val_is_small(v)) return v;
    const Big *b = val_big(v);
    const size_t used = b->start + b->len * sizeof *b->d, cap = (used + 2 * sizeof *b->d - 1) / (2 * sizeof *b->d) * 2; /* as big_new does */
    Big *copy = ppmp_alloc(sizeof *copy + cap * sizeof *b->d);
    memcpy(copy->d, b->d, used);
    copy->refs = 1;
    copy->len = b->len;
    copy->cap = (uint32_t)cap & 0x7fffffff;
    copy->neg = b->neg;
    copy->start = b->start;
    return val_of_big(copy);
}

PPMP_FN int ppmp_main_get(Rt *rt) {
    int64_t pos;
    if (!rt->sp) return ppmp_too_few(rt);
    const Val n = rt->stack[rt->sp - 1];
    if (!val_to_i64(n, &pos)) return ppmp_fail(rt, err_cell);
    val_drop(n);
    adds_end_of(pos);
    Tape *t = &here_main.here.rt.tape;
    Worker *w = visit();
    if (!w) {
        rt->stack[rt->sp - 1] = val_keep(tape_get(t, pos));
        return PPMP_OK;
    }
    rt->stack[rt->sp - 1] = VAL_ZERO;
    const Val v = tape_in_window(t, pos) ? near_val(__atomic_load_n(&t->cell0[pos], __ATOMIC_RELAXED)) : tape_look(t, pos);
    go_home(w);
    rt->stack[rt->sp - 1] = val_apart(v);
    leave(w);
    return PPMP_OK;
}

/* Puts v there or adds it, and takes it. Other threads can change a cell of the window
 * at any time, but not one with a large value in it. */
static void main_change(Tape *t, int64_t pos, Val v, bool add) {
    /* Cells that go from far to the window would not be seen by all at once. */
    if (!tape_in_window(t, pos) && !val_is_zero(v) && !t->far.nslots) tape_reach(t, pos);
    if (!tape_in_window(t, pos)) {
        if (add) v = val_add(val_keep(far_get(&t->far, pos)), v);
        far_set(&t->far, pos, v);
        return;
    }
    Near *cell = &t->cell0[pos];
#if PPMP_CELL_BITS < 64
    if (add) __atomic_fetch_add(cell, (Near)v, __ATOMIC_RELAXED);
    else __atomic_store_n(cell, near_of(v), __ATOMIC_RELAXED);
#else
    Val old = __atomic_load_n(cell, __ATOMIC_RELAXED);
    for (;;) {
        const Val new = add ? val_add(val_keep(old), val_keep(v)) : v;
        if (!val_is_small(new)) t->big = true;
        if (__atomic_compare_exchange_n(cell, &old, new, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
        if (add) val_drop(new);
    }
    val_drop(old);
    if (add) val_drop(v);
#endif
}
static int main_op(Rt *rt, bool add) {
    int64_t pos;
    if (rt->sp < 2) return ppmp_too_few(rt);
    const Val n = rt->stack[rt->sp - 1], v = rt->stack[rt->sp - 2];
    if (!val_to_i64(n, &pos)) return ppmp_fail(rt, err_cell);
    if (!add) adds_end_of(pos);
    Tape *t = &here_main.here.rt.tape;
    Worker *w = visit();
    if (w) {
        main_change(t, pos, val_apart(v), add);
        go_home(w);
        leave(w);
        val_drop(v);
    } else if (add) {
        const Val was = tape_take(t, pos);
        tape_set(t, pos, val_add(was, v));
    } else {
        tape_set(t, pos, v);
    }
    val_drop(n);
    rt->sp -= 2;
    return PPMP_OK;
}
PPMP_FN int ppmp_main_set(Rt *rt) { return main_op(rt, false); }
PPMP_FN int ppmp_main_add(Rt *rt) { return main_op(rt, true); }

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

/* The answers that this thread of the interpreter got from the system, see system.c. */
static void find_answers(Worker *w, int64_t thread) {
    const PpmpAnswers *a = here_main.here.rt.answers;
    Rt *rt = &w->all.here.rt;
    rt->answers = NULL;
    while (w->at < job.to && (int64_t)(a->v[w->at] >> 8) < thread) w->at += 2 + (size_t)(a->v[w->at + 1] >> 8);
    if (w->at == job.to || (int64_t)(a->v[w->at] >> 8) != thread) return;
    w->answers = (PpmpAnswers){.v = a->v, .at = w->at + 2, .n = w->at + 2 + (size_t)(a->v[w->at + 1] >> 8), .again = true};
    rt->answers = &w->answers;
}

static void run_thread(Worker *w, int64_t thread) {
    Rt *rt = &w->all.here.rt;
    rt->mp = 0;
    rt->depth = 1;
    rt->at = here_main.here.rt.at; /* for errors before it knows better */
    rt->rng = ppmp_thread_rng(job.seed, thread);
    rt->stack[rt->sp++] = val_of_small(thread);
    if (job.answers) find_answers(w, thread);
    program_of->thread(job.block);
    if (w->child) {
        ppmp_flush(rt);
        exit(0);
    }
    while (rt->sp) val_drop(rt->stack[--rt->sp]);
    tape_restart(&rt->tape, job.low, job.high);
    if (rt->map.nslots) map_free(&rt->map);
#ifdef PPMP_CHECK
    for (uint32_t i = 0; rt->tape.cell0 && i < rt->tape.nheld; i++)
        if (rt->tape.cell0[(int64_t)i - PPMP_BELOW]) __builtin_trap();
#endif
}

static void wake(int from, int n);

/* Takes parts until there are none left. */
static void work(Worker *w, int helpers) {
    const uint64_t began = ticks();
    here_set(&w->all);
    w->at = job.from;
    for (;;) {
        const uint64_t part = __atomic_fetch_add(&job.next, 1, __ATOMIC_RELAXED);
        if (part >= job.parts) break;
        w->part = part;
        w->first = job.starts[part];
        w->end = job.starts[part + 1];
        const bool failed = _setjmp(w->stopped);
        if (!failed) {
            while (w->first < w->end) run_thread(w, w->first++);
            ppmp_adds_end_all();
        }
        part_over(w, failed);
        if (failed) break;
        if (helpers && ticks() >= job.opens) {
            wake(1, helpers);
            helpers = 0;
        }
    }
    SAY(job.open, false);
    ppmp_mem_give_back();
    __atomic_fetch_add(&job.spent, ticks() - began, __ATOMIC_RELAXED);
}

static void worker_begin(Worker *w) {
    here_set(&w->all);
    w->all.m.limit = here_main.m.limit == SIZE_MAX ? SIZE_MAX : 0;
    Rt *rt = &w->all.here.rt;
    ppmp_init(rt, 0);
    w->all.here.worker = true;
    rt->side = &in_worker;
    rt->out_fn = worker_write;
    rt->out_ctx = w;
    tape_use_window(&rt->tape);
    program_of->begin();
}
/* Wakes n workers from the given one on, if they sleep. */
static void wake(int from, int n) {
    for (int i = from; i < nworkers && n > 0; i++, n--) {
        Worker *w = workers[i];
        if (!LOOK(w->sleeps)) continue;
        pthread_mutex_lock(&w->bed);
        pthread_cond_signal(&w->up);
        pthread_mutex_unlock(&w->bed);
    }
}
/* Waits for another `T` than the last one. */
static uint64_t wait_for_work(Worker *w, uint64_t last) {
    const uint64_t began = ticks(), most = ticks_in(STAYS_AWAKE);
    uint64_t number;
    do {
        for (int i = 0; i < 50; i++) {
            if ((number = LOOK(job.number)) != last) return number;
            breathe();
        }
    } while (ticks() - began < most);
    pthread_mutex_lock(&w->bed);
    SAY(w->sleeps, true);
    while ((number = LOOK(job.number)) == last) pthread_cond_wait(&w->up, &w->bed);
    SAY(w->sleeps, false);
    pthread_mutex_unlock(&w->bed);
    return number;
}
static void *worker_main(void *arg) {
    Worker *w = arg;
    here_set(&w->all);
    for (uint64_t number = 0;;) {
        number = wait_for_work(w, number);
        /* The main program may well be done before this one could help. */
        while (LOOK(job.open) && ticks() < __atomic_load_n(&job.opens, __ATOMIC_RELAXED)) breathe();
        if (!LOOK(job.open)) continue;
        __atomic_fetch_add(&job.busy, 1, __ATOMIC_SEQ_CST);
        /* From here on it is the same `T` until this one is done, if it is still open. */
        if (LOOK(job.open)) {
            number = LOOK(job.number);
            /* It takes its memory only now, since what is left of that is shared only while
             * threads run. If there is none, the others can do without this one. */
            if (!w->begun) {
                if (_setjmp(w->stopped)) ppmp_mem_drop();
                else worker_begin(w), w->begun = true;
            }
            if (w->begun) work(w, 0);
        }
        if (!__atomic_sub_fetch(&job.busy, 1, __ATOMIC_SEQ_CST) && LOOK(job.main_sleeps)) {
            pthread_mutex_lock(&job.lock);
            pthread_cond_signal(&job.done);
            pthread_mutex_unlock(&job.lock);
        }
    }
    return NULL;
}

static Worker *worker_new(void) {
    void *p;
    if (posix_memalign(&p, 128, (sizeof(Worker) + 127) & ~(size_t)127)) return NULL;
    Worker *w = memset(p, 0, sizeof(Worker));
    w->index = nworkers;
    if (pthread_mutex_init(&w->bed, NULL) || pthread_cond_init(&w->up, NULL)) return NULL;
    return w;
}
/* Makes sure that there are n of them, or as many as the system wants to give. */
static void workers_begin(int n) {
    if (!most_workers) {
        const long cores = sysconf(_SC_NPROCESSORS_ONLN);
        most_workers = cores < 1 ? 1 : cores > PPMP_WORKERS ? PPMP_WORKERS : (int)cores;
    }
    if (n > most_workers) n = most_workers;
    if (!nworkers) {
        if (!(workers[0] = worker_new())) ppmp_fatal("out of memory");
        if (_setjmp(workers[0]->stopped)) {
            here_set(&here_main);
            ppmp_stop(workers[0]->error);
        }
        worker_begin(workers[0]);
        here_set(&here_main);
        nworkers = 1;
    }
    pthread_attr_t attr;
    if (nworkers >= n || pthread_attr_init(&attr)) return;
    pthread_attr_setstacksize(&attr, (size_t)256 << 20);
    for (; nworkers < n; nworkers++) {
        Worker *w = workers[nworkers] = worker_new();
        if (!w || pthread_create(&w->id, &attr, worker_main, w)) break;
    }
    pthread_attr_destroy(&attr);
}

/* How long a thread took on average the last time, for some of the blocks. */
#define KNOWN 64
static struct {
    uint32_t block;
    double ticks;
} known[KNOWN];

/* Cuts the numbers in parts. */
static void parts_begin(int64_t n) {
    if (job.starts_of != n) {
        int64_t at = 0;
        for (job.parts = 0; at < n; job.parts++) {
            if (job.parts + 1 >= job.cap) {
                job.cap = job.cap ? 2 * job.cap : 512;
                job.starts = realloc(job.starts, job.cap * sizeof *job.starts);
                job.quiet = realloc(job.quiet, job.cap);
                if (!job.starts || !job.quiet) ppmp_fatal("out of memory");
            }
            const int64_t many = (n - at) / (4 * most_workers);
            job.starts[job.parts] = at;
            at += many ? many : 1;
        }
        job.starts[job.parts] = n;
        job.starts_of = n;
    }
    memset(job.quiet, 0, job.parts);
}

PPMP_FN int ppmp_run(Rt *rt, uint32_t block, int64_t low, int64_t high) {
    if (rt->sp < 2) return ppmp_too_few(rt);
    const Val n = rt->stack[rt->sp - 2];
    if (HERE != &here_main.here) return ppmp_fail(rt, "a thread cannot start threads");
    if (!val_is_small(n) && !val_is_neg(n)) return ppmp_fail(rt, "too many threads");
    const int64_t threads = val_is_small(n) ? val_small(n) : 0;
    const uint64_t seed = ppmp_threads_seed(&rt->rng);
    val_drop(n);
    rt->sp -= 2;

    PpmpAnswers *a = rt->answers;
    bool answers = false;
    if (a) {
        a->round++;
        answers = a->at < a->n && a->v[a->at] == (a->round << 8 | 255);
    }
    if (threads <= 0) return PPMP_OK;
    ppmp_mem_share();
    workers_begin(threads < PPMP_WORKERS ? (int)threads : PPMP_WORKERS);

    parts_begin(threads);
    job.n = threads;
    job.block = block;
    job.low = low;
    job.high = high;
    job.seed = seed;
    job.turn = 0;
    job.answers = answers;
    job.from = answers ? a->at + 2 : 0;
    job.to = answers ? job.from + (size_t)(a->v[a->at + 1] >> 8) : 0;
    job.spent = 0;
    job.talks = false;
    __atomic_store_n(&job.next, 0, __ATOMIC_RELAXED);
    int helpers = threads < nworkers ? (int)threads - 1 : nworkers - 1;
    const uint64_t tiny = ticks_in(TINY);
    const bool alone = known[block % KNOWN].block == block + 1 && known[block % KNOWN].ticks * (double)threads < (double)tiny;
    __atomic_store_n(&job.opens, alone ? ticks() + tiny : 0, __ATOMIC_RELAXED);
    SAY(job.open, true);
    __atomic_fetch_add(&job.number, 1, __ATOMIC_SEQ_CST);
    if (!alone) wake(1, helpers), helpers = 0;

    work(workers[0], helpers);
    here_set(&here_main);
    for (int i = 0; i < 2000 && LOOK(job.busy); i++) breathe();
    if (LOOK(job.busy)) {
        pthread_mutex_lock(&job.lock);
        SAY(job.main_sleeps, true);
        while (LOOK(job.busy)) pthread_cond_wait(&job.done, &job.lock);
        SAY(job.main_sleeps, false);
        pthread_mutex_unlock(&job.lock);
    }
    if (job.talks) {
        pthread_mutex_lock(&job.lock);
        next_turn();
        pthread_mutex_unlock(&job.lock);
    }
    known[block % KNOWN].block = block + 1;
    known[block % KNOWN].ticks = (double)__atomic_load_n(&job.spent, __ATOMIC_RELAXED) / (double)threads;
    if (answers) a->at = job.to;
    ppmp_mem_unshare();
    return PPMP_OK;
}
#endif
