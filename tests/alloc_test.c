/* Checks the allocator the WebAssembly build uses, natively: random sizes,
 * every byte written and read back, and joined free memory at the end. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *test_malloc(size_t n);
void test_free(void *p);
void *test_realloc(void *p, size_t n);

static char *arena;
static size_t used, arena_size = (size_t)512 << 20;
static int grown;

void *test_more_memory(size_t n, size_t *got) {
    size_t size = (n + 65535) & ~(size_t)65535;
    if (used + size > arena_size) return NULL;
    char *p = arena + used;
    used += size;
    if (++grown % 7 == 0 && used + 65536 < arena_size) used += 65536; /* a gap */
    *got = size;
    return p;
}

static uint64_t rng = 1;
static uint32_t rnd(uint32_t n) {
    rng = rng * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)((rng >> 33) % n);
}

static size_t some_size(void) {
    uint32_t k = rnd(100);
    return k < 60 ? rnd(200) : k < 90 ? rnd(9000) : k < 99 ? rnd(300000) : rnd(8000000);
}

enum { SLOTS = 400 };
static unsigned char *p[SLOTS];
static size_t len[SLOTS];

static unsigned char mark(int i, size_t k) { return (unsigned char)(i * 31 + k * 7 + (k >> 8)); }
static void fill(int i, size_t from) { for (size_t k = from; k < len[i]; k++) p[i][k] = mark(i, k); }
static void check(int i, size_t n) {
    for (size_t k = 0; k < n; k++)
        if (p[i][k] != mark(i, k)) { printf("FAIL: byte %zu of slot %d changed\n", k, i); exit(1); }
}

int main(void) {
    arena = aligned_alloc(65536, arena_size);
    for (int step = 0; step < 60000; step++) {
        int i = (int)rnd(SLOTS);
        if (!p[i]) {
            len[i] = some_size();
            if (!(p[i] = test_malloc(len[i]))) { puts("FAIL: no memory"); return 1; }
            if ((uintptr_t)p[i] % 16) { puts("FAIL: not aligned"); return 1; }
            fill(i, 0);
        } else if (rnd(3)) {
            check(i, len[i]);
            test_free(p[i]);
            p[i] = NULL;
        } else {
            size_t was = len[i];
            len[i] = some_size();
            if (!(p[i] = test_realloc(p[i], len[i]))) { puts("FAIL: no memory"); return 1; }
            check(i, was < len[i] ? was : len[i]);
            fill(i, was < len[i] ? was : len[i]);
        }
    }
    for (int i = 0; i < SLOTS; i++) if (p[i]) { check(i, len[i]); test_free(p[i]); }
    /* Everything is free again, so nothing new is needed to do it twice. */
    size_t before = used;
    void *big = test_malloc(8000000);
    test_free(big);
    if (used != before) { puts("FAIL: freed memory was not joined"); return 1; }
    if (test_malloc(arena_size)) { puts("FAIL: gave memory it does not have"); return 1; }
    printf("allocator passed, %zu MB used\n", used >> 20);
    return 0;
}
