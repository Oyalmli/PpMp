/* Shows output in a terminal soon after it is written.
 *
 * The buffer goes out when it is full, before the program waits and at its end. A
 * program that runs for long and writes little would show nothing until then. So if
 * the output is a terminal, a thread looks at the buffer now and then, and writes
 * what is there.
 *
 * The program does nothing for that when it writes, since that would cost time. All
 * it ever does to the buffer is to put bytes after the others and then to raise
 * out_len. What is below out_len stays as it is until the buffer is emptied, and only
 * that takes a lock. Another thread could see the new out_len before the bytes, so this
 * one only writes what was there already when it looked the last time. */
#include "host.h"

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#ifndef RTLD_DEFAULT /* Linux only has it for those who ask */
#define RTLD_DEFAULT ((void *)0)
#endif

#define SHOW_MS 100 /* between two looks, so output is seen after two of them at most */

/* `used` keeps clang from putting this together with other variables of the runtime,
 * which made each use of theirs an instruction longer, also in ppmp_alloc. */
__attribute__((used)) static struct {
    pthread_mutex_t mutex; /* for the rest, for emptying the buffer and for all writing */
    Rt *rt;                /* whose output it is, or NULL */
    void (*fn)(void *ctx, const uint8_t *p, size_t n); /* what writes it */
    size_t seen;           /* out_len when the thread last looked */
    size_t shown;          /* so many bytes of the buffer are written already */
    bool on;               /* there is a thread */
    pid_t pid;             /* in this process */

    /* Each function that a program has from the system takes 4 microseconds when it
     * starts, which is much for a short one. So these are only looked up in a terminal. */
    __typeof__(&pthread_mutex_lock) lock, unlock;
    __typeof__(&pthread_sigmask) block;
    __typeof__(&nanosleep) sleep;
    __typeof__(&getpid) getpid;
} show = {.mutex = PTHREAD_MUTEX_INITIALIZER};

static bool show_find(void) {
    show.lock = (__typeof__(show.lock))dlsym(RTLD_DEFAULT, "pthread_mutex_lock");
    show.unlock = (__typeof__(show.unlock))dlsym(RTLD_DEFAULT, "pthread_mutex_unlock");
    show.block = (__typeof__(show.block))dlsym(RTLD_DEFAULT, "pthread_sigmask");
    show.sleep = (__typeof__(show.sleep))dlsym(RTLD_DEFAULT, "nanosleep");
    show.getpid = (__typeof__(show.getpid))dlsym(RTLD_DEFAULT, "getpid");
    return show.lock && show.unlock && show.block && show.sleep && show.getpid;
}

static void *show_thread(void *arg) {
    const struct timespec wait = {0, SHOW_MS * 1000000};
    (void)arg;
    for (bool on = true; on;) {
        show.sleep(&wait, NULL);
        show.lock(&show.mutex);
        const Rt *rt = show.rt;
        if (rt) {
            if (show.seen > show.shown) show.fn(rt->out_ctx, rt->out + show.shown, show.seen - show.shown);
            show.shown = show.seen;
            show.seen = __atomic_load_n(&rt->out_len, __ATOMIC_RELAXED);
        } else {
            on = show.on = false;
        }
        show.unlock(&show.mutex);
    }
    return NULL;
}

/* The program's own way to write, from ppmp_flush or with bytes from elsewhere. */
static void show_write(void *ctx, const uint8_t *p, size_t n) {
    if (show.getpid() != show.pid) {
        /* The program has called fork with `I`, and this is the new process. It has no
         * such thread, and that may have held the lock. The buffer was empty then. */
        show.rt->out_fn = show.fn;
        show.fn(ctx, p, n);
        return;
    }
    show.lock(&show.mutex);
    size_t known = 0;
    if (p == show.rt->out) {
        known = show.shown;
        show.seen = show.shown = show.rt->out_len = 0;
    }
    if (n > known) show.fn(ctx, p + known, n - known);
    show.unlock(&show.mutex);
}

PPMP_FN void ppmp_show(Rt *rt) {
    if (!isatty(1) || !show_find()) return;
    show.lock(&show.mutex);
    show.rt = rt;
    show.fn = rt->out_fn;
    show.seen = show.shown = 0;
    show.pid = show.getpid();
    rt->out_fn = show_write;
    if (!show.on) {
        /* Signals are for the program's own threads. This one only stops the process if
         * the terminal does not let it write in the background. */
        sigset_t all, old;
        pthread_t thread;
        sigfillset(&all);
        sigdelset(&all, SIGTTOU);
        show.block(SIG_SETMASK, &all, &old);
        show.on = pthread_create(&thread, NULL, show_thread, NULL) == 0;
        show.block(SIG_SETMASK, &old, NULL);
    }
    show.unlock(&show.mutex);
}

PPMP_FN void ppmp_show_end(void) {
    if (!show.rt) return;
    show.lock(&show.mutex);
    show.rt = NULL;
    show.unlock(&show.mutex);
}
