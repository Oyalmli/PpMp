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

/* Programs that work on text make and drop many small values, so freed blocks
 * of up to POOL_MAX bytes are kept for the next time, sorted by size. Such a
 * block is always as large as its size rounded up to 8. The address sanitizer
 * should see every block come and go, so it turns this off. */
#if defined(__SANITIZE_ADDRESS__)
#define POOL_MAX 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define POOL_MAX 0
#endif
#endif
#ifndef POOL_MAX
#define POOL_MAX 128
#endif
#define POOL_KEEP 256 /* blocks kept of each size */

typedef struct Spare {
    struct Spare *next;
} Spare;

static struct {
    Spare *first;
    size_t count;
} pool[POOL_MAX / 8 + 1];

static size_t block_size(size_t size) {
    if (size > POOL_MAX) return size;
    return size ? (size + 7) & ~(size_t)7 : 8;
}

PPMP_FN void *ppmp_alloc(size_t size) {
    mem_count(0, size);
    size = block_size(size);
    if (size <= POOL_MAX && pool[size / 8].first) {
        Spare *s = pool[size / 8].first;
        pool[size / 8].first = s->next;
        pool[size / 8].count--;
        return s;
    }
    void *p = malloc(size);
    if (!p) ppmp_fatal("out of memory");
    return p;
}

PPMP_FN void *ppmp_realloc(void *p, size_t old_size, size_t size) {
    mem_count(old_size, size);
    void *q = realloc(p, block_size(size));
    if (!q) ppmp_fatal("out of memory");
    return q;
}

PPMP_FN void ppmp_free(void *p, size_t size) {
    if (!p) return;
    mem_used -= size;
    size = block_size(size);
    if (size <= POOL_MAX && pool[size / 8].count < POOL_KEEP) {
        Spare *s = p;
        s->next = pool[size / 8].first;
        pool[size / 8].first = s;
        pool[size / 8].count++;
        return;
    }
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
