/* Memory accounting and the fatal hook. */
#include "ppmp.h"

#include <stdlib.h>
#include <string.h>
#ifndef __wasm__
#include <sys/mman.h>
#endif

/* Programs that work on text and large numbers make and drop many small
 * values, so blocks of up to POOL_MAX bytes are cut from larger ones and are
 * never given back: a freed one waits in a list for the next of its size.
 * The address sanitizer should see every block come and go, so it turns this
 * off. */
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
#define POOL_CHUNK 32768 /* bytes taken from malloc at a time */

/* Blocks a little larger come from malloc one by one, and some freed ones of
 * each size are kept. The sizes are rounded up to 16, as malloc does. */
#define SPARE_MAX (POOL_MAX * 8)
#define SPARE_KEEP 16384 /* bytes kept of each size */

typedef struct Spare {
    struct Spare *next;
} Spare;

/* All of it is used together, so it lies together. */
static struct {
    size_t used, limit;
    Spare *freed[POOL_MAX / 8 + 1]; /* by size / 8, rounded up */
    uint8_t *chunk;                 /* the part of the last chunk not used yet */
    size_t chunk_left;
    struct {
        Spare *first;
        size_t bytes;
    } spare[SPARE_MAX / 16 + 1]; /* by size / 16, rounded up */
} mem = {.limit = SIZE_MAX};

static PpmpFatalFn fatal_fn;

PPMP_FN void ppmp_set_fatal(PpmpFatalFn fn) { fatal_fn = fn; }

PPMP_FN void ppmp_fatal(const char *msg) {
    if (fatal_fn) fatal_fn(msg);
    abort();
}

static volatile int stop_asked;
PPMP_FN void ppmp_interrupt(bool on) { stop_asked = on; }
static uint64_t polls_left;
PPMP_FN void ppmp_poll_most(uint64_t n) { polls_left = n; }
PPMP_FN void ppmp_poll(void) {
#ifdef __wasm__
    /* Nothing can interrupt WebAssembly, so it asks now and then. */
    __attribute__((import_name("late"))) int js_late(void);
    static uint32_t polls;
    if (++polls % 1024 == 0 && js_late()) ppmp_fatal("stopped");
#endif
    if (stop_asked || (polls_left && !--polls_left)) ppmp_fatal("stopped");
}

PPMP_FN size_t ppmp_mem_used(void) { return mem.used; }
PPMP_FN void ppmp_mem_set_limit(size_t bytes) {
    mem.limit = bytes ? bytes : SIZE_MAX;
}

PPMP_RARE void mem_over(size_t more) {
    ppmp_fatal(more > SIZE_MAX - mem.used ? "out of memory" : "over the memory limit");
}
PPMP_HOT void mem_count(size_t more) {
    size_t used;
    if (__builtin_expect(__builtin_add_overflow(mem.used, more, &used) ||
                         used > mem.limit, 0)) {
        mem_over(more);
        used = mem.used + more; /* not reached */
    }
    mem.used = used;
}

PPMP_FN void ppmp_mem_count(size_t old_size, size_t size) {
    if (size > old_size) mem_count(size - old_size);
    else mem.used -= old_size - size;
}

/* Malloc for blocks that are too large for the pool, or for a new chunk. */
PPMP_RARE void *block_malloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) ppmp_fatal("out of memory");
    return p;
}
PPMP_RARE void *block_cut(size_t size) {
    if (size > mem.chunk_left) { /* what is left of the old one is lost */
        mem.chunk = block_malloc(POOL_CHUNK);
        mem.chunk_left = POOL_CHUNK;
    }
    void *p = mem.chunk;
    mem.chunk += size;
    mem.chunk_left -= size;
    return p;
}
/* For all blocks that are not cut from a chunk. */
__attribute__((noinline)) static void *block_large(size_t size) {
    if (size - 1 >= SPARE_MAX) return block_malloc(size); /* 0 too */
    size_t k = (size + 15) / 16;
    Spare *s = mem.spare[k].first;
    if (!s) return block_malloc(k * 16);
    mem.spare[k].first = s->next;
    mem.spare[k].bytes -= k * 16;
    return s;
}
__attribute__((noinline)) static void block_large_free(void *p, size_t size) {
    size_t k = (size + 15) / 16;
    if (size - 1 >= SPARE_MAX || mem.spare[k].bytes >= SPARE_KEEP) {
        free(p);
        return;
    }
    Spare *s = p;
    s->next = mem.spare[k].first;
    mem.spare[k].first = s;
    mem.spare[k].bytes += k * 16;
}
PPMP_HOT void *block_new(size_t size) {
    if (size - 1 >= POOL_MAX) return block_large(size);
    size_t k = (size + 7) / 8;
    Spare *s = mem.freed[k];
    if (__builtin_expect(!s, 0)) return block_cut(k * 8);
    mem.freed[k] = s->next;
    return s;
}
PPMP_HOT void block_free(void *p, size_t size) {
    if (size - 1 >= POOL_MAX) {
        block_large_free(p, size);
        return;
    }
    Spare *s = p;
    s->next = mem.freed[(size + 7) / 8];
    mem.freed[(size + 7) / 8] = s;
}

PPMP_FN void *ppmp_alloc(size_t size) {
    mem_count(size);
    return block_new(size);
}

PPMP_FN void *ppmp_realloc(void *p, size_t old_size, size_t size) {
    ppmp_mem_count(old_size, size);
    if (old_size - 1 >= SPARE_MAX && size - 1 >= SPARE_MAX) {
        void *q = realloc(p, size ? size : 1);
        if (!q) ppmp_fatal("out of memory");
        return q;
    }
    void *q = block_new(size);
    if (p) {
        memcpy(q, p, old_size < size ? old_size : size);
        block_free(p, old_size);
    }
    return q;
}

PPMP_FN void ppmp_free(void *p, size_t size) {
    if (!p) return;
    mem.used -= size;
    block_free(p, size);
}

PPMP_FN bool ppmp_mem_plenty(size_t size) {
    return mem.limit == SIZE_MAX || (mem.used < mem.limit && size <= (mem.limit - mem.used) / 8);
}

#ifdef __wasm__
PPMP_FN void *ppmp_reserve(size_t size) { return (void)size, NULL; }
PPMP_FN void ppmp_unreserve(void *p, size_t size) { (void)p, (void)size; }
PPMP_FN void ppmp_reserve_reset(void *p, size_t size) { (void)p, (void)size; }
#else
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#define RESERVE_FLAGS (MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE)
PPMP_FN void *ppmp_reserve(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, RESERVE_FLAGS, -1, 0);
    if (p == MAP_FAILED) return NULL;
#ifdef MADV_NOHUGEPAGE
    /* Small programs should not get 2 MB for the first cell they use. */
    size_t start = (size_t)4 << 20;
    madvise(p, size < start ? size : start, MADV_NOHUGEPAGE);
#endif
    return p;
}
PPMP_FN void ppmp_unreserve(void *p, size_t size) { munmap(p, size); }
PPMP_FN void ppmp_reserve_reset(void *p, size_t size) {
    /* New memory in the same place. If that fails, clear it by hand. */
    if (mmap(p, size, PROT_READ | PROT_WRITE, RESERVE_FLAGS | MAP_FIXED, -1, 0) == MAP_FAILED)
        memset(p, 0, size);
}
#endif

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
