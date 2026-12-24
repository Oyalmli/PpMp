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
typedef struct {
    size_t used, limit;
    Spare *freed[POOL_MAX / 8 + 1]; /* by size / 8, rounded up */
    uint8_t *chunk;                 /* the part of the last chunk not used yet */
    size_t chunk_left;
    struct {
        Spare *first;
        size_t bytes;
    } spare[SPARE_MAX / 16 + 1]; /* by size / 16, rounded up */
} Mem;
#if PPMP_THREADS
typedef struct {
    PpmpHere here;
    Mem m;
} HereAll;
#define MEM (((HereAll *)HERE)->m)
#else
static Mem mem = {.limit = SIZE_MAX};
#define MEM mem
#endif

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

PPMP_FN size_t ppmp_mem_used(void) { return MEM.used; }
PPMP_FN void ppmp_mem_set_limit(size_t bytes) {
    MEM.limit = bytes ? bytes : SIZE_MAX;
}

#if PPMP_THREADS
/* While threads run, the limit is what this one got of the memory that is left, and
 * it takes more when it needs that. */
static size_t mem_left;
#define MEM_STEP ((size_t)1 << 20)
static bool mem_take(size_t more) {
    size_t used, left = __atomic_load_n(&mem_left, __ATOMIC_RELAXED), take;
    if (MEM.limit == SIZE_MAX || __builtin_add_overflow(MEM.used, more, &used)) return false;
    do {
        const size_t need = used - MEM.limit;
        if (need > left) return false;
        take = left - need < MEM_STEP ? left : need + MEM_STEP;
    } while (!__atomic_compare_exchange_n(&mem_left, &left, left - take, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    MEM.limit += take;
    return true;
}
PPMP_FN void ppmp_mem_give_back(void) {
    if (MEM.limit == SIZE_MAX) return;
    __atomic_fetch_add(&mem_left, MEM.limit - MEM.used, __ATOMIC_RELAXED);
    MEM.limit = MEM.used;
}
/* For one that ends before it has done anything. */
PPMP_FN void ppmp_mem_drop(void) {
    MEM.used = 0;
    ppmp_mem_give_back();
}
/* For the main program, before and after them. */
PPMP_FN void ppmp_mem_share(void) { ppmp_mem_give_back(); }
PPMP_FN void ppmp_mem_unshare(void) {
    if (MEM.limit != SIZE_MAX) MEM.limit += __atomic_exchange_n(&mem_left, 0, __ATOMIC_RELAXED);
}
#endif

PPMP_RARE void mem_over(size_t more) {
#if PPMP_THREADS
    if (mem_take(more)) return;
#endif
    ppmp_fatal(more > SIZE_MAX - MEM.used ? "out of memory" : "over the memory limit");
}
PPMP_HOT void mem_count(size_t more) {
    size_t used;
    if (__builtin_expect(__builtin_add_overflow(MEM.used, more, &used) ||
                         used > MEM.limit, 0)) {
        mem_over(more);
        used = MEM.used + more; /* only reached if there are threads */
    }
    MEM.used = used;
}

PPMP_FN void ppmp_mem_count(size_t old_size, size_t size) {
    if (size > old_size) mem_count(size - old_size);
    else MEM.used -= old_size - size;
}

/* Malloc for blocks that are too large for the pool, or for a new chunk. */
PPMP_RARE void *block_malloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) ppmp_fatal("out of memory");
    return p;
}
PPMP_RARE void *block_cut(size_t size) {
    if (size > MEM.chunk_left) { /* what is left of the old one is lost */
        MEM.chunk = block_malloc(POOL_CHUNK);
        MEM.chunk_left = POOL_CHUNK;
    }
    void *p = MEM.chunk;
    MEM.chunk += size;
    MEM.chunk_left -= size;
    return p;
}
/* For all blocks that are not cut from a chunk. */
__attribute__((noinline)) static void *block_large(size_t size) {
    if (size - 1 >= SPARE_MAX) return block_malloc(size); /* 0 too */
    size_t k = (size + 15) / 16;
    Spare *s = MEM.spare[k].first;
    if (!s) return block_malloc(k * 16);
    MEM.spare[k].first = s->next;
    MEM.spare[k].bytes -= k * 16;
    return s;
}
__attribute__((noinline)) static void block_large_free(void *p, size_t size) {
    size_t k = (size + 15) / 16;
    if (size - 1 >= SPARE_MAX || MEM.spare[k].bytes >= SPARE_KEEP) {
        free(p);
        return;
    }
    Spare *s = p;
    s->next = MEM.spare[k].first;
    MEM.spare[k].first = s;
    MEM.spare[k].bytes += k * 16;
}
PPMP_HOT void *block_new(size_t size) {
    if (size - 1 >= POOL_MAX) return block_large(size);
    size_t k = (size + 7) / 8;
    Spare *s = MEM.freed[k];
    if (__builtin_expect(!s, 0)) return block_cut(k * 8);
    MEM.freed[k] = s->next;
    return s;
}
PPMP_HOT void block_free(void *p, size_t size) {
    if (size - 1 >= POOL_MAX) {
        block_large_free(p, size);
        return;
    }
    Spare *s = p;
    s->next = MEM.freed[(size + 7) / 8];
    MEM.freed[(size + 7) / 8] = s;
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
    MEM.used -= size;
    block_free(p, size);
}

PPMP_FN bool ppmp_mem_plenty(size_t size) {
#if PPMP_THREADS
    if (MEM.limit != SIZE_MAX) return size <= (MEM.limit - MEM.used + __atomic_load_n(&mem_left, __ATOMIC_RELAXED)) / 8;
#endif
    return MEM.limit == SIZE_MAX || (MEM.used < MEM.limit && size <= (MEM.limit - MEM.used) / 8);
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
