/* `I`: calls to the functions of the operating system, by name.
 *
 * A text says which function and what it takes, as in "read nb" or "getenv t:t".
 * In PPMP a number and a text are the same thing, so for each value a letter has to
 * say how the function wants it: n is a number, t the place of a text, and b the
 * place of an empty text with room for that many bytes, and after it the number of
 * them. What the function returns is an int, or what comes after the colon. */
#include "ppmp.h"

#include <string.h>

/* Reads the n bytes at s. Returns NULL, or what is wrong with them. */
PPMP_FN const char *ppmp_system_parse(PpmpSystem *f, const uint8_t *s, size_t n) {
    memset(f, 0, sizeof *f);
    size_t i = 0;
    for (; i < n && (s[i] == '_' || (s[i] >= '0' && s[i] <= '9') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z')); i++) {
        if (i == sizeof f->name - 1) return "the name before I is too long";
        f->name[i] = (char)s[i];
    }
    if (!i) return "I needs the name of a system function before it, as in \"close n\"I";
    for (; i < n && s[i] == ' '; i++) {}
    int words = 0;
    for (; i < n && s[i] != ':' && s[i] != ' '; i++) {
        if (s[i] != 'n' && s[i] != 't' && s[i] != 'b') return "what a system function takes can only be n, t or b, as in \"read nb\"I";
        words += s[i] == 'b' ? 2 : 1;
        if (words > PPMP_SYSTEM_MOST) return "a system function can take 8 values at most, and b counts as two";
        f->rooms += s[i] == 'b';
        f->takes[f->count++] = (char)s[i];
    }
    for (; i < n && s[i] == ' '; i++) {}
    f->gives = 'i';
    if (i < n) {
        if (s[i++] != ':' || i + 1 != n || (s[i] != 'n' && s[i] != 't'))
            return "what a system function returns can only be :n or :t, as in \"getenv t:t\"I";
        f->gives = (char)s[i];
    }
    return NULL;
}

#ifndef __wasm__
#include <unistd.h>
#endif

/* A session goes back by running the program again up to there. That must not do
 * anything twice, so it gets the same results as the first time. */
PPMP_FN void ppmp_system_log_cut(PpmpSystemLog *log) {
    ppmp_system_log_close(log, log->at);
    while (log->n > log->at) {
        PpmpSystemCall *c = &log->calls[--log->n];
        for (int i = 0; i < c->takes; i++) val_drop(c->took[i]);
        for (int i = 0; i < c->leaves; i++) val_drop(c->left[i]);
    }
}
PPMP_FN void ppmp_system_log_close(PpmpSystemLog *log, size_t from) {
#ifndef __wasm__
    for (size_t i = from; i < log->n; i++) {
        if (log->calls[i].opened > 2) close(log->calls[i].opened);
        log->calls[i].opened = -1;
    }
#else
    (void)log;
    (void)from;
#endif
}

#ifdef __wasm__
PPMP_FN bool ppmp_system_find(PpmpSystem *f) {
    (void)f;
    return false;
}
PPMP_FN bool ppmp_system_waits(Rt *rt) {
    (void)rt;
    return false;
}
PPMP_FN int ppmp_system(Rt *rt) { return ppmp_fail(rt, "I needs an operating system, and a web page does not have one"); }
#else

#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

/* Finds the function. False if the system has none with that name. */
PPMP_FN bool ppmp_system_find(PpmpSystem *f) {
    static void *all; /* what the program itself can call */
    ppmp_lock();
    if (!all) all = dlopen(NULL, RTLD_LAZY);
    ppmp_unlock();
    f->at = dlsym(all, f->name);
    return f->at;
}

/* The function that this text is about, or NULL after an error. */
static const PpmpSystem *system_of(Rt *rt, Val text, PpmpSystem *found) {
    /* The ones used so far. Reading the text takes less time than any call. */
    static struct { size_t n; uint8_t text[PPMP_SYSTEM_TEXT]; PpmpSystem f; } known[32];
    uint8_t s[PPMP_SYSTEM_TEXT];
    size_t n = val_is_neg(text) ? 0 : val_text_len(text), hash = 0;
    if (n > sizeof s) {
        ppmp_fail(rt, "the text before I is too long");
        return NULL;
    }
    val_text_copy(text, s, 0, n);
    for (size_t i = 0; i < n; i++) hash = hash * 31 + s[i];
    hash = (hash ^ hash >> 7) % (sizeof known / sizeof *known);
    ppmp_lock();
    const bool there = n && known[hash].n == n && !memcmp(known[hash].text, s, n);
    if (there) *found = known[hash].f;
    ppmp_unlock();
    if (there) return found;
    PpmpSystem f;
    const char *wrong = ppmp_system_parse(&f, s, n);
    if (!wrong && !ppmp_system_find(&f)) {
        snprintf(rt->errbuf, sizeof rt->errbuf, "the system has no function '%s'", f.name);
        wrong = rt->errbuf;
    }
    if (wrong) {
        ppmp_fail(rt, wrong);
        return NULL;
    }
    ppmp_lock();
    known[hash].n = n;
    memcpy(known[hash].text, s, n);
    known[hash].f = f;
    ppmp_unlock();
    *found = f;
    return found;
}

PPMP_FN bool ppmp_system_waits(Rt *rt) {
    static const char *const those[] = {
        "accept", "read", "recv", "recvfrom", "recvmsg", "connect", "poll", "select", "kevent", "epoll_wait", "sleep",
        "usleep", "nanosleep", "pause", "wait", "waitpid", "system", "getchar", "flock",
    };
    PpmpSystem found;
    const PpmpSystem *f = rt->sp ? system_of(rt, rt->stack[rt->sp - 1], &found) : NULL;
    for (size_t i = 0; f && i < sizeof those / sizeof *those; i++)
        if (!strcmp(f->name, those[i])) return true;
    return false;
}

#if defined __APPLE__ && defined __aarch64__
/* Here a function with "..." gets what stands for the dots on the stack, and not in
 * registers like the rest. How many others these have: */
static size_t system_fixed(const char *name) {
    static const struct { const char *name; size_t fixed; } those[] = {
        {"open", 2}, {"openat", 3}, {"fcntl", 2}, {"ioctl", 2}, {"sem_open", 2}, {"shm_open", 2}, {"semctl", 3},
        {"printf", 1}, {"dprintf", 2}, {"sprintf", 2}, {"snprintf", 3}, {"syscall", 1}, {"execl", 2}, {"execlp", 2},
    };
    for (size_t i = 0; i < sizeof those / sizeof *those; i++)
        if (!strcmp(name, those[i].name)) return those[i].fixed;
    return PPMP_SYSTEM_MOST;
}
static int64_t system_call(const PpmpSystem *f, const int64_t *v) {
    /* The first eight go in registers and the others on the stack. */
    typedef int64_t Function(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
                             int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
    int64_t rest[PPMP_SYSTEM_MOST] = {0};
    size_t fixed = system_fixed(f->name);
    for (size_t i = fixed; i < PPMP_SYSTEM_MOST; i++) rest[i - fixed] = v[i];
    return ((Function *)f->at)(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
                               rest[0], rest[1], rest[2], rest[3], rest[4], rest[5], rest[6], rest[7]);
}
#else
static int64_t system_call(const PpmpSystem *f, const int64_t *v) {
    typedef int64_t Function(int64_t, ...);
    return ((Function *)f->at)(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
}
#endif

#define SYSTEM_ROOM (INT64_C(1) << 30)
#define SYSTEM_ZEROS 128 /* after a text, so that it can be a part of something longer, such as an address */

/* The texts it left and what it returned go to the stack instead of what it took. */
static int system_leave(Rt *rt, int takes, const Val *left, int leaves) {
    for (int i = 0; i < takes; i++) val_drop(rt->stack[--rt->sp]);
    for (int i = 0; i < leaves; i++) rt->stack[rt->sp++] = left[i];
    return PPMP_OK;
}

static bool system_again(Rt *rt, int takes) {
    PpmpSystemLog *log = rt->log;
    if (log->at == log->n) return false;
    const PpmpSystemCall *c = &log->calls[log->at];
    bool same = c->takes == takes;
    for (int i = 0; same && i < takes; i++) same = val_eq(c->took[i], rt->stack[rt->sp - (size_t)(takes - i)]);
    if (!same) {
        ppmp_system_log_cut(log); /* it goes another way now */
        return false;
    }
    Val left[PPMP_SYSTEM_MOST + 1];
    for (int i = 0; i < c->leaves; i++) left[i] = val_keep(c->left[i]);
    log->at++;
    system_leave(rt, takes, left, c->leaves);
    return true;
}
/* The number of the file or connection that a call opened, or -1. */
static int system_opened(const char *name, int64_t got) {
    static const char *const those[] = {"socket", "accept", "open", "openat", "creat", "dup", "kqueue", "epoll_create1"};
    for (size_t i = 0; i < sizeof those / sizeof *those; i++)
        if (!strcmp(name, those[i]) && got > 2 && got <= INT32_MAX) return (int)got;
    return -1;
}
static void system_note(Rt *rt, const PpmpSystem *f, const Val *left) {
    PpmpSystemLog *log = rt->log;
    const int takes = f->count + 1, leaves = f->rooms + 1;
    const Val got = left[leaves - 1], *in = &rt->stack[rt->sp - (size_t)takes];
    for (size_t i = 0; i < log->n && !strcmp(f->name, "close") && f->count == 1; i++)
        if (val_is_small(in[0]) && log->calls[i].opened == val_small(in[0])) log->calls[i].opened = -1;
    if (log->n == log->cap) {
        log->cap = log->cap ? log->cap * 2 : 64;
        log->calls = realloc(log->calls, log->cap * sizeof *log->calls);
        if (!log->calls) ppmp_fatal("out of memory");
    }
    PpmpSystemCall *c = &log->calls[log->n];
    c->takes = takes;
    c->leaves = leaves;
    c->opened = val_is_small(got) ? system_opened(f->name, val_small(got)) : -1;
    for (int i = 0; i < takes; i++) c->took[i] = val_keep(in[i]);
    for (int i = 0; i < leaves; i++) c->left[i] = val_keep(left[i]);
    log->at = ++log->n;
}

/* Answers for a program that will start over. See src/handover.c. */
#define ANSWERS_MOST ((size_t)64 << 20) /* bytes */

static uint64_t answers_mix(const Rt *rt, int takes) {
    uint64_t mix = 0;
    for (int i = 0; i < takes; i++) {
        const Val v = rt->stack[rt->sp - (size_t)(takes - i)];
        mix = (mix ^ (val_is_small(v) ? v : val_is_neg(v) ? 1 : val_text_len(v))) * UINT64_C(0x9E3779B97F4A7C15);
        mix ^= mix >> 32;
    }
    return mix << 8;
}
static void answers_drop(Rt *rt) {
    PpmpAnswers *a = rt->answers;
    rt->answers = NULL;
    for (size_t i = 0; i < a->n;) {
        if ((a->v[i] & 255) == 255) i += 2;
        else for (size_t k = a->v[i++] & 255; k; k--) val_drop(a->v[i++]);
    }
    free(a->v);
    a->v = NULL;
    a->n = a->cap = 0;
}
/* A pair of numbers before the calls in a `T`, or before those of one thread: which it
 * is, with 255 as the lowest byte, and how many numbers come after the pair, times 256. */
static size_t answers_part(PpmpAnswers *a, uint64_t which) {
    a->v[a->n++] = which << 8 | 255;
    a->v[a->n++] = 0;
    return a->n;
}
static void answers_note(Rt *rt, int takes, const Val *left, int leaves) {
    PpmpAnswers *a = rt->answers;
    if (__atomic_load_n(&a->useless, __ATOMIC_RELAXED)) {
        answers_drop(rt);
        return;
    }
    if (a->n * sizeof *a->v + a->bytes > ANSWERS_MOST && a->give_up()) {
        answers_drop(rt);
        return;
    }
    if (a->cap - a->n < PPMP_SYSTEM_MOST + 6) {
        a->cap = a->cap * 2 + 256;
        a->v = realloc(a->v, a->cap * sizeof *a->v);
        if (!a->v) ppmp_fatal("out of memory");
    }
    const bool thread = ppmp_in_thread(rt);
    if (thread) {
        if (!a->of_round || a->v[a->of_round - 2] != (a->round << 8 | 255)) a->of_round = answers_part(a, a->round), a->of_thread = 0;
        const uint64_t number = (uint64_t)rt->side->thread;
        if (!a->of_thread || a->v[a->of_thread - 2] != (number << 8 | 255)) a->of_thread = answers_part(a, number);
    }
    a->v[a->n++] = answers_mix(rt, takes) | (uint64_t)leaves;
    for (int i = 0; i < leaves; i++) {
        a->v[a->n++] = val_keep(left[i]);
        if (!val_is_small(left[i])) a->bytes += val_is_neg(left[i]) ? 16 : val_text_len(left[i]);
    }
    if (thread) {
        a->v[a->of_round - 1] = (a->n - a->of_round) << 8;
        a->v[a->of_thread - 1] = (a->n - a->of_thread) << 8;
    }
}
/* The next answer. The list keeps its values, which are from the memory of the
 * interpreter, so that the program never frees one. */
static int answers_next(Rt *rt, int takes, int leaves) {
    PpmpAnswers *a = rt->answers;
    if (a->v[a->at++] != (answers_mix(rt, takes) | (uint64_t)leaves)) return ppmp_fail(rt, "the compiled program makes other calls to the system, which is a bug in ppmp");
    Val left[PPMP_SYSTEM_MOST + 1];
    for (int i = 0; i < leaves; i++) left[i] = val_keep(a->v[a->at++]);
    return system_leave(rt, takes, left, leaves);
}

PPMP_FN int ppmp_system(Rt *rt) {
    if (!rt->sp) return ppmp_too_few(rt);
    PpmpSystem found;
    const PpmpSystem *f = system_of(rt, rt->stack[rt->sp - 1], &found);
    if (!f) return PPMP_ERROR;
    const int takes = f->count + 1, leaves = f->rooms + 1;
    if (rt->sp < (size_t)takes) return ppmp_too_few(rt);
    const Val *in = &rt->stack[rt->sp - (size_t)takes];
    if (rt->answers && rt->answers->again) {
        if (rt->answers->at < rt->answers->n) return answers_next(rt, takes, leaves);
        if (rt->answers->goes_on) rt->answers->again = false;
        else rt->answers = NULL;
    }
    if (rt->log && system_again(rt, takes)) return PPMP_OK;
    if (rt->log && rt->log->off) return ppmp_fail(rt, "calls the system");

    int64_t v[PPMP_SYSTEM_MOST] = {0};
    uint8_t *mem[PPMP_SYSTEM_MOST] = {0};
    size_t size[PPMP_SYSTEM_MOST];
    const char *wrong = NULL;
    int words = 0;
    for (int i = 0; i < f->count && !wrong; i++) {
        int64_t n;
        switch (f->takes[i]) {
        case 'n':
            if (val_is_small(in[i]) || val_to_i64(in[i], &n)) {
                v[words++] = val_is_small(in[i]) ? val_small(in[i]) : n;
            } else if (!val_is_neg(in[i]) && val_bit_len(in[i]) <= 64) {
                uint8_t bytes[8] = {0};
                val_text_copy(in[i], bytes, 0, val_text_len(in[i]));
                uint64_t whole = 0;
                for (int k = 8; k-- > 0;) whole = whole << 8 | bytes[k];
                v[words++] = (int64_t)whole;
            } else {
                wrong = "a number for a system function must fit in 64 bits";
            }
            break;
        case 't':
            if (val_is_neg(in[i])) {
                wrong = "negative number used as text";
                break;
            }
            size[i] = val_text_len(in[i]);
            mem[i] = malloc(size[i] + SYSTEM_ZEROS);
            if (!mem[i]) ppmp_fatal("out of memory");
            val_text_copy(in[i], mem[i], 0, size[i]);
            memset(mem[i] + size[i], 0, SYSTEM_ZEROS);
            v[words++] = (int64_t)(intptr_t)mem[i];
            break;
        default:
            if (!val_is_small(in[i]) || val_small(in[i]) < 0 || val_small(in[i]) > SYSTEM_ROOM) {
                wrong = "the room for a text must be from 0 to 1073741824 bytes";
                break;
            }
            size[i] = (size_t)val_small(in[i]);
            mem[i] = calloc(size[i] + 1, 1);
            if (!mem[i]) ppmp_fatal("out of memory");
            v[words++] = (int64_t)(intptr_t)mem[i];
            v[words++] = (int64_t)size[i];
        }
    }

    Val left[PPMP_SYSTEM_MOST + 1];
    if (!wrong) {
        static bool first = true;
        /* Writing to somebody who has left is an error for the program to look at, and
         * not the end of it. */
        if (__atomic_exchange_n(&first, false, __ATOMIC_RELAXED)) signal(SIGPIPE, SIG_IGN);
        ppmp_flush(rt);
#if PPMP_THREADS
        ppmp_adds_end_all(); /* it may tell another thread that this one got so far */
#endif
        /* The clock and the window of the terminal view must not end the call. */
        sigset_t wait, before;
        if (rt->log) {
            sigemptyset(&wait);
            sigaddset(&wait, SIGALRM);
            sigaddset(&wait, SIGWINCH);
            sigprocmask(SIG_BLOCK, &wait, &before);
            rt->log->calling = true;
        }
        const bool forks = ppmp_in_thread(rt) && !strcmp(f->name, "fork");
#if PPMP_THREADS
        if (forks) ppmp_fork(true, false);
#endif
        errno = 0;
        int64_t got = system_call(f, v);
        const int error = errno;
#if PPMP_THREADS
        if (forks) ppmp_fork(false, !got);
#else
        if (forks && !got) rt->side->child = true;
#endif
        if (rt->log) {
            rt->log->calling = false;
            sigprocmask(SIG_SETMASK, &before, NULL);
        }
        if (f->gives == 'i') got = (int32_t)got;
        if (got == -1 && error == EINTR) ppmp_poll(); /* somebody may want it to stop */
        if (got == -1 && error) got = -error;
        int k = 0;
        for (int i = 0; i < f->count; i++)
            if (f->takes[i] == 'b') left[k++] = val_from_bytes(mem[i], size[i]);
        const char *text = f->gives == 't' && got > 0 ? (const char *)(intptr_t)got : "";
        left[k] = f->gives == 't' ? val_from_bytes((const uint8_t *)text, strlen(text)) : val_from_i64(got);
        if (rt->log) system_note(rt, f, left);
        if (rt->answers) answers_note(rt, takes, left, leaves);
        system_leave(rt, takes, left, leaves);
    }
    for (int i = 0; i < f->count; i++) free(mem[i]);
    return wrong ? ppmp_fail(rt, wrong) : PPMP_OK;
}
#endif
