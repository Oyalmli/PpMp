/* What the core needs from the C library, for WebAssembly, where there is
 * none. The allocator also builds natively, so that it can be tested
 * (tests/alloc_test.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __wasm__

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* With -mbulk-memory the builtins become single instructions. */
void *memcpy(void *restrict to, const void *restrict from, size_t n) { return __builtin_memcpy(to, from, n); }
void *memmove(void *to, const void *from, size_t n) { return __builtin_memmove(to, from, n); }
void *memset(void *p, int c, size_t n) { return __builtin_memset(p, c, n); }

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y) return *x < *y ? -1 : 1;
    return 0;
}

void *memchr(const void *p, int c, size_t n) {
    const unsigned char *x = p;
    for (; n; n--, x++)
        if (*x == (unsigned char)c) return (void *)(uintptr_t)x;
    return NULL;
}

size_t strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (; n && *a && *a == *b; a++, b++) n--;
    return n ? (unsigned char)*a - (unsigned char)*b : 0;
}

/* The compiler calls this to multiply 128-bit numbers. */
__int128 __multi3(__int128 a, __int128 b);
__int128 __multi3(__int128 a, __int128 b) {
    uint64_t x = (uint64_t)a, y = (uint64_t)b;
    uint64_t x0 = x & 0xffffffff, x1 = x >> 32, y0 = y & 0xffffffff, y1 = y >> 32;
    uint64_t low = x0 * y0, mid = x1 * y0 + (low >> 32), mid2 = x0 * y1 + (mid & 0xffffffff);
    uint64_t high = x1 * y1 + (mid >> 32) + (mid2 >> 32);
    high += x * (uint64_t)((unsigned __int128)b >> 64) + (uint64_t)((unsigned __int128)a >> 64) * y;
    return (__int128)((unsigned __int128)high << 64 | (mid2 << 32 | (low & 0xffffffff)));
}

/* And these to shift them. */
__int128 __ashlti3(__int128 a, int s);
__int128 __ashlti3(__int128 a, int s) {
    uint64_t lo = (uint64_t)a, hi = (uint64_t)((unsigned __int128)a >> 64);
    if (s >= 64) hi = lo << (s - 64), lo = 0;
    else if (s) hi = hi << s | lo >> (64 - s), lo <<= s;
    return (__int128)((unsigned __int128)hi << 64 | lo);
}
__int128 __lshrti3(__int128 a, int s);
__int128 __lshrti3(__int128 a, int s) {
    uint64_t lo = (uint64_t)a, hi = (uint64_t)((unsigned __int128)a >> 64);
    if (s >= 64) lo = hi >> (s - 64), hi = 0;
    else if (s) lo = lo >> s | hi << (64 - s), hi >>= s;
    return (__int128)((unsigned __int128)hi << 64 | lo);
}

_Noreturn void abort(void) { __builtin_trap(); }

int snprintf(char *out, size_t cap, const char *fmt, ...) {
    size_t n = 0;
    va_list ap;
    va_start(ap, fmt);
#define PUT(c) do { if (n + 1 < cap) out[n] = (c); n++; } while (0)
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            PUT(*fmt);
            continue;
        }
        fmt++;
        if (*fmt == 's') {
            for (const char *s = va_arg(ap, const char *); *s; s++) PUT(*s);
        } else if (*fmt == 'u' || *fmt == 'd') {
            unsigned v = va_arg(ap, unsigned);
            if (*fmt == 'd' && (int)v < 0) {
                PUT('-');
                v = 0 - v;
            }
            char digits[12];
            int k = 0;
            do digits[k++] = (char)('0' + v % 10); while (v /= 10);
            while (k) PUT(digits[--k]);
        } else {
            PUT(*fmt);
        }
    }
#undef PUT
    va_end(ap);
    if (cap) out[n < cap ? n : cap - 1] = 0;
    return (int)n;
}

#define ALLOC(name) name
extern unsigned char __heap_base;

/* Makes the heap at least n bytes longer. Returns where the new part starts,
 * or NULL. *got is its length. */
static void *more_memory(size_t n, size_t *got) {
    static bool started;
    if (!started) {
        started = true;
        uintptr_t start = ((uintptr_t)&__heap_base + 15) & ~(uintptr_t)15;
        uintptr_t end = (uintptr_t)__builtin_wasm_memory_size(0) << 16;
        if (end > start && end - start >= n) {
            *got = end - start;
            return (void *)start;
        }
    }
    size_t pages = (n + 65535) >> 16;
    size_t old = __builtin_wasm_memory_grow(0, pages);
    if (old == SIZE_MAX) return NULL;
    *got = pages << 16;
    return (void *)(old << 16);
}

#else
#include <string.h>
#define ALLOC(name) test_##name
void *test_more_memory(size_t n, size_t *got);
#define more_memory test_more_memory
#endif

/* ------------------------------------------------------------------ */
/* The allocator                                                       */
/* ------------------------------------------------------------------ */

/* Memory is a row of chunks. Each starts with its size and the size of the
 * chunk before it, so that a freed chunk can join free neighbours. Free
 * chunks are in lists by size: four lists for every power of two, and a bit
 * for each list that is not empty. */
typedef struct Chunk {
    size_t before;  /* the size of the chunk before this one, or 0 */
    size_t size;    /* with the header; the lowest bit is set while in use */
#if SIZE_MAX == UINT32_MAX
    size_t pad[2];  /* keeps what is handed out at multiples of 16 */
#endif
    struct Chunk *next, *prev; /* only while free */
} Chunk;

#define HEAD offsetof(Chunk, next)
#define SMALLEST ((HEAD + 2 * sizeof(void *) + 15) & ~(size_t)15)
#define LISTS (sizeof(size_t) * 8 * 4)
#define USED ((size_t)1)

static Chunk *lists[LISTS];
static uint64_t filled[(LISTS + 63) / 64];

static size_t size_of(const Chunk *c) { return c->size & ~USED; }
static Chunk *after(Chunk *c) { return (Chunk *)(void *)((char *)c + size_of(c)); }

/* The list for chunks of this size. */
static unsigned list_of(size_t n) {
    unsigned top = 63 - (unsigned)__builtin_clzll((unsigned long long)n);
    return top * 4 + (unsigned)(n >> (top - 2) & 3);
}

static void list_add(Chunk *c) {
    unsigned i = list_of(c->size);
    c->prev = NULL;
    c->next = lists[i];
    if (c->next) c->next->prev = c;
    lists[i] = c;
    filled[i / 64] |= (uint64_t)1 << i % 64;
}

static void list_remove(Chunk *c) {
    unsigned i = list_of(c->size);
    if (c->prev) c->prev->next = c->next;
    else lists[i] = c->next;
    if (c->next) c->next->prev = c->prev;
    if (!lists[i]) filled[i / 64] &= ~((uint64_t)1 << i % 64);
}

/* Puts a chunk that is in no list into one, joined with free neighbours. */
static void give_back(Chunk *c) {
    c->size &= ~USED;
    Chunk *n = after(c);
    if (!(n->size & USED)) {
        list_remove(n);
        c->size += n->size;
    }
    if (c->before) {
        Chunk *p = (Chunk *)(void *)((char *)c - c->before);
        if (!(p->size & USED)) {
            list_remove(p);
            p->size += c->size;
            c = p;
        }
    }
    after(c)->before = c->size;
    list_add(c);
}

/* Cuts a chunk in use down to n bytes if the rest is worth keeping. */
static void trim(Chunk *c, size_t n) {
    size_t size = size_of(c);
    if (size - n < SMALLEST) return;
    c->size = n | USED;
    Chunk *rest = after(c);
    rest->before = n;
    rest->size = (size - n) | USED;
    after(rest)->before = size - n;
    give_back(rest);
}

/* Adds new memory. The end of each part is a header that is always in use. */
static bool grow_heap(size_t n) {
    static Chunk *end; /* the last end marker */
    size_t want = n + 2 * SMALLEST, got;
    if (want < 1u << 20) want = 1u << 20;
    char *p = more_memory(want, &got);
    if (!p && want > n + 2 * SMALLEST) p = more_memory(n + 2 * SMALLEST, &got);
    if (!p) return false;
    Chunk *c;
    if (end && (char *)end + SMALLEST == p) {
        /* It goes on where the heap ended. */
        c = end;
        c->size = (got + SMALLEST - SMALLEST) | USED;
    } else {
        c = (Chunk *)(void *)p;
        c->before = 0;
        c->size = (got - SMALLEST) | USED;
    }
    end = after(c);
    end->before = size_of(c);
    end->size = SMALLEST | USED;
    give_back(c);
    return true;
}

static size_t chunk_size(size_t n) {
    if (n > SIZE_MAX / 2) return 0;
    n = (n + HEAD + 15) & ~(size_t)15;
    return n < SMALLEST ? SMALLEST : n;
}

static Chunk *find(size_t n) {
    unsigned i = list_of(n);
    /* In its own list some chunks may be too small, in later ones none. */
    int tries = 32;
    for (Chunk *c = lists[i]; c && tries; c = c->next, tries--)
        if (c->size >= n) return c;
    i++;
    for (unsigned w = i / 64; w < sizeof filled / sizeof *filled; w++) {
        uint64_t bits = filled[w];
        if (w == i / 64) bits &= ~(uint64_t)0 << i % 64;
        if (bits) return lists[w * 64 + (unsigned)__builtin_ctzll(bits)];
    }
    return NULL;
}

void *ALLOC(malloc)(size_t n) {
    n = chunk_size(n);
    if (!n) return NULL;
    Chunk *c = find(n);
    if (!c) {
        if (!grow_heap(n) || !(c = find(n))) return NULL;
    }
    list_remove(c);
    c->size |= USED;
    trim(c, n);
    return (char *)c + HEAD;
}

void ALLOC(free)(void *p) {
    if (p) give_back((Chunk *)(void *)((char *)p - HEAD));
}

void *ALLOC(realloc)(void *p, size_t n) {
    if (!p) return ALLOC(malloc)(n);
    Chunk *c = (Chunk *)(void *)((char *)p - HEAD);
    size_t want = chunk_size(n), size = size_of(c);
    if (!want) return NULL;
    if (size < want) {
        Chunk *next = after(c);
        if ((next->size & USED) || size + next->size < want) {
            void *q = ALLOC(malloc)(n);
            if (!q) return NULL;
            memcpy(q, p, size - HEAD);
            ALLOC(free)(p);
            return q;
        }
        list_remove(next);
        c->size += next->size;
        after(c)->before = size_of(c);
    }
    trim(c, want);
    return p;
}
