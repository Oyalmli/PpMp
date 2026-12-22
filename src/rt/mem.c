/* Memory accounting and the fatal hook. */
#include "ppmp.h"

#include <stdlib.h>
#include <string.h>

static size_t mem_used;
static size_t mem_limit;
static PpmpFatalFn fatal_fn;

PPMP_FN void ppmp_set_fatal(PpmpFatalFn fn) { fatal_fn = fn; }

PPMP_FN void ppmp_fatal(const char *msg) {
    if (fatal_fn) fatal_fn(msg);
    abort();
}

static volatile int stop_asked;
PPMP_FN void ppmp_interrupt(bool on) { stop_asked = on; }
PPMP_FN void ppmp_poll(void) {
#ifdef __wasm__
    /* Nothing can interrupt WebAssembly, so it asks now and then. */
    __attribute__((import_name("late"))) int js_late(void);
    static uint32_t polls;
    if (++polls % 1024 == 0 && js_late()) ppmp_fatal("stopped");
#endif
    if (stop_asked) ppmp_fatal("stopped");
}

PPMP_FN size_t ppmp_mem_used(void) { return mem_used; }
PPMP_FN void ppmp_mem_set_limit(size_t bytes) { mem_limit = bytes; }

static void mem_count(size_t old_size, size_t size) {
    if (size > old_size) {
        size_t more = size - old_size;
        if (more > SIZE_MAX - mem_used) ppmp_fatal("out of memory");
        if (mem_limit && mem_used + more > mem_limit)
            ppmp_fatal("over the memory limit");
        mem_used += more;
    } else {
        mem_used -= old_size - size;
    }
}

PPMP_FN void *ppmp_alloc(size_t size) {
    mem_count(0, size);
    void *p = malloc(size ? size : 1);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

PPMP_FN void *ppmp_realloc(void *p, size_t old_size, size_t size) {
    mem_count(old_size, size);
    void *q = realloc(p, size ? size : 1);
    if (!q) ppmp_fatal("out of memory");
    return q;
}

PPMP_FN void ppmp_free(void *p, size_t size) {
    if (!p) return;
    mem_used -= size;
    free(p);
}

PPMP_FN void ppmp_buf_add(PpmpBuf *b, const void *p, size_t n) {
    if (n > b->cap - b->len) {
        size_t cap = b->cap ? b->cap : 256;
        while (n > cap - b->len) {
            if (cap > SIZE_MAX / 2) ppmp_fatal("out of memory");
            cap *= 2;
        }
        b->p = ppmp_realloc(b->p, b->cap, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->len, p, n);
    b->len += n;
}

PPMP_FN void ppmp_buf_free(PpmpBuf *b) {
    ppmp_free(b->p, b->cap);
    b->p = NULL;
    b->len = b->cap = 0;
}
