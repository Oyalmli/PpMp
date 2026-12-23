/* Checks the method for very long products in src/rt/ntt.c against the one for
 * shorter ones in src/rt/big.c, which `make test` does. */
#include <stdint.h>
static uint32_t limbs_least = UINT32_MAX, limbs_both = UINT32_MAX;
#define NTT_LIMBS limbs_least
#define NTT_BOTH_LIMBS limbs_both
#include "../src/rt/mem.c"
#include "../src/rt/ntt.c"
#include "../src/rt/big.c"

#include <stdio.h>
#include <stdlib.h>

static uint64_t state = 88172645463325252u;
static uint64_t next(void) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

/* Limbs that are random, all ones, nearly all zeros, or one bit. */
static Limb *number(uint32_t n) {
    Limb *d = malloc((size_t)n * 8);
    const uint64_t kind = next() % 6;
    if (!d) exit(2);
    for (uint32_t i = 0; i < n; i++) d[i] = kind == 0 ? ~(uint64_t)0 : kind == 1 ? (next() % 8 ? 0 : ~(uint64_t)0) : kind == 2 ? 0 : next();
    if (kind == 2) d[next() % n] = (uint64_t)1 << next() % 64;
    return d;
}

static int check(uint32_t an, uint32_t bn, bool square, bool direct) {
    Limb *a = number(an), *b = square ? a : number(bn);
    if (square) bn = an;
    const size_t size = ((size_t)an + bn) * 8;
    Limb *want = malloc(size), *got = malloc(size);
    if (!want || !got) exit(2);
    limbs_least = limbs_both = UINT32_MAX;
    mag_mul(want, a, an, b, bn);
    limbs_least = limbs_both = 1;
    if (direct) ntt_mul(got, a, an, b, bn);
    else mag_mul(got, a, an, b, bn);
    const bool same = memcmp(want, got, size) == 0;
    if (!same) printf("FAIL: %u by %u limbs%s\n", (unsigned)an, (unsigned)bn, square ? ", a square" : "");
    if (!square) free(b);
    free(a), free(want), free(got);
    return !same;
}

int main(void) {
    int failed = 0, done = 0;
    for (uint32_t n = 1; n <= 140; n++, done += 2) failed += check(n, 1 + (uint32_t)(next() % 140), n % 3 == 0, true) + check(n, n, false, true);
    for (int i = 0; i < 500; i++, done++) failed += check(1 + (uint32_t)(next() % 2500), 1 + (uint32_t)(next() % 2500), i % 4 == 0, true);
    /* Among them the large pieces that a much longer number is cut into. */
    for (int i = 0; i < 200; i++, done++) failed += check(32 + (uint32_t)(next() % 200), 32 + (uint32_t)(next() % 6000), false, false);
    /* Long enough for the part that works on one stretch at a time. */
    for (uint32_t n = 6000; n < 60000; n = n * 5 / 3, done += 2) failed += check(n, n + 77, false, true) + check(n, n, true, true);
    printf("long products: %d passed, %d failed\n", done - failed, failed);
    return failed != 0;
}
