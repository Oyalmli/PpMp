/* Products of very long numbers, in a time that grows little more than their
 * length: 2 million digits by 2 million take a sixth of what Karatsuba's method in
 * big.c needs.
 *
 * Both numbers are cut into pieces of b bits, which are the coefficients of two
 * polynomials. Their product is easy from the values of both at enough places, and
 * the places are the powers of a root of 1, for which there is a quick way there
 * and back. As in a Fourier transform, but with whole numbers modulo a prime, so
 * nothing gets rounded. With P = 2^64 - 2^32 + 1 a remainder takes a few sums,
 * there are roots of 1 for all lengths up to 2^32, and times 2^48, which is a root of
 * -1, takes a shift. */
#include "ppmp.h"

#include <string.h>

__extension__ typedef unsigned __int128 Wide128;

#define P 0xffffffff00000001u

/* All of these take and give numbers below P. A sum is a difference too, since that
 * takes one comparison instead of two. */
PPMP_HOT uint64_t p_sub(uint64_t a, uint64_t b) {
    uint64_t d;
    const bool below = __builtin_sub_overflow(a, b, &d);
    return d - (below ? 0xffffffffu : 0);
}
PPMP_HOT uint64_t p_add(uint64_t a, uint64_t b) { return p_sub(a, P - b); }
/* What is left of a number of two words: 2^64 is 2^32 - 1 and 2^96 is -1. */
PPMP_HOT uint64_t p_rest(uint64_t lo, uint64_t hi) {
    return p_sub(p_sub(lo, hi >> 32), P - (hi & 0xffffffffu) * 0xffffffffu);
}
PPMP_HOT uint64_t p_mul(uint64_t a, uint64_t b) {
    Wide128 m = (Wide128)a * b;
    return p_rest((uint64_t)m, (uint64_t)(m >> 64));
}
PPMP_HOT uint64_t p_turn(uint64_t a) { return p_rest(a << 48, a >> 16); } /* times 2^48 */
static uint64_t p_power(uint64_t a, uint64_t n) {
    uint64_t r = 1;
    for (; n; n >>= 1, a = p_mul(a, a))
        if (n & 1) r = p_mul(r, a);
    return r;
}
/* A number whose n-th power is the first to be 1. For 4 it is 2^48. */
static uint64_t p_root(uint64_t n) { return p_power(7, (P - 1) / n); }

/* The values of the polynomial x at the n-th roots of 1, in an order that is easy
 * to get and just as easy to undo. Each step takes a polynomial modulo X^4k - z^4 to
 * those modulo X^k minus each fourth root of z^4. `at` is the number of this one among
 * all of its size, and root[at] is its z.
 *
 * A stretch that fits in the cache is finished before the next one begins. */
#define NEAR 4096
static void there(uint64_t *x, size_t n, size_t at, const uint64_t *root) {
    for (size_t many = 1; n >= 4; at *= 4, many *= 4) {
        const size_t k = n / 4;
        for (size_t i = 0; i < many; i++) {
            uint64_t *y = x + i * n;
            const uint64_t w1 = root[at + i], w2 = p_mul(w1, w1), w3 = p_mul(w2, w1);
            for (size_t j = 0; j < k; j++) {
                const uint64_t a = y[j], b = p_mul(y[j + k], w1), c = p_mul(y[j + 2 * k], w2), d = p_mul(y[j + 3 * k], w3);
                const uint64_t ac = p_add(a, c), a_c = p_sub(a, c), bd = p_add(b, d), b_d = p_turn(p_sub(b, d));
                y[j] = p_add(ac, bd);
                y[j + k] = p_sub(ac, bd);
                y[j + 2 * k] = p_add(a_c, b_d);
                y[j + 3 * k] = p_sub(a_c, b_d);
            }
        }
        n = k;
        if (many == 1 && n > NEAR) {
            ppmp_poll();
            for (size_t i = 0; i < 4; i++) there(x + i * n, n, at * 4 + i, root);
            return;
        }
    }
}
/* And back, n times too large. */
static void back(uint64_t *x, size_t n, size_t at, const uint64_t *root) {
    size_t k = 1;
    if (n / 4 > NEAR) {
        ppmp_poll();
        k = n / 4;
        for (size_t i = 0; i < 4; i++) back(x + i * k, k, at * 4 + i, root);
    }
    for (; k < n; k *= 4) {
        const size_t many = n / 4 / k, from = at * many;
        for (size_t i = 0; i < many; i++) {
            uint64_t *y = x + i * k * 4;
            /* The opposite of a root is in the table too, a quarter turn away. */
            const size_t e = from + i, other = e ? e ^ (((size_t)1 << (63 - __builtin_clzll(e))) - 1) : 0;
            const uint64_t w1 = e ? P - p_turn(root[other]) : 1, w2 = p_mul(w1, w1), w3 = p_mul(w2, w1);
            for (size_t j = 0; j < k; j++) {
                const uint64_t a = y[j], b = y[j + k], c = y[j + 2 * k], d = y[j + 3 * k];
                const uint64_t ab = p_add(a, b), a_b = p_sub(a, b), cd = p_add(c, d), d_c = p_turn(p_sub(d, c));
                y[j] = p_add(ab, cd);
                y[j + k] = p_mul(p_add(a_b, d_c), w1);
                y[j + 2 * k] = p_mul(p_sub(ab, cd), w2);
                y[j + 3 * k] = p_mul(p_sub(a_b, d_c), w3);
            }
        }
    }
}

/* The same for any power of two. */
static void all_there(uint64_t *x, size_t n, const uint64_t *root) {
    if (!(__builtin_ctzll(n) & 1)) {
        there(x, n, 0, root);
        return;
    }
    n /= 2;
    for (size_t j = 0; j < n; j++) {
        const uint64_t a = x[j], b = x[j + n];
        x[j] = p_add(a, b);
        x[j + n] = p_sub(a, b);
    }
    there(x, n, 0, root);
    there(x + n, n, 1, root);
}
static void all_back(uint64_t *x, size_t n, const uint64_t *root) {
    if (!(__builtin_ctzll(n) & 1)) {
        back(x, n, 0, root);
        return;
    }
    n /= 2;
    back(x, n, 0, root);
    back(x + n, n, 1, root);
    for (size_t j = 0; j < n; j++) {
        const uint64_t a = x[j], b = x[j + n];
        x[j] = p_add(a, b);
        x[j + n] = p_sub(a, b);
    }
}

/* A length of three times a power of two becomes three of those. Coefficient j of
 * the second gets the factor r^j, and that of the third r^2j. */
#define FEW 64
static void in_three(uint64_t *x, size_t n, bool forth) {
    const uint64_t r = p_power(p_root(n * 3), forth ? 1 : 3 * n - 1), third = p_power(r, n), step = p_power(r, FEW);
    uint64_t few[FEW], far = 1;
    few[0] = 1;
    for (int i = 1; i < FEW; i++) few[i] = p_mul(few[i - 1], r);
    for (size_t from = 0; from < n; from += FEW, far = p_mul(far, step))
        for (size_t j = from; j < from + FEW; j++) {
            const uint64_t w = p_mul(far, few[j - from]), w2 = p_mul(w, w);
            uint64_t a = x[j], b = x[j + n], c = x[j + 2 * n];
            if (!forth) b = p_mul(b, w), c = p_mul(c, w2);
            const uint64_t t = p_mul(p_sub(b, c), third);
            x[j] = p_add(p_add(a, b), c);
            a = p_sub(a, b), b = p_add(p_add(a, p_sub(b, c)), t), c = p_sub(a, t);
            if (forth) {
                x[j + n] = p_mul(b, w);
                x[j + 2 * n] = p_mul(c, w2);
            } else {
                x[j + n] = b;
                x[j + 2 * n] = c;
            }
        }
}

/* Cuts the n limbs at d into pieces of b bits, and adds zeros up to `size`. */
static void cut(uint64_t *x, size_t size, const uint8_t *d, size_t n, int b) {
    const uint64_t mask = ((uint64_t)1 << b) - 1, bits = (uint64_t)n * 64;
    size_t i = 0;
    for (uint64_t at = 0; at < bits; at += (uint64_t)b, i++) {
        uint64_t w = 0;
        size_t byte = (size_t)(at >> 3), left = n * 8 - byte;
        if (left >= 8) memcpy(&w, d + byte, 8);
        else memcpy(&w, d + byte, left);
        x[i] = w >> (at & 7) & mask;
    }
    memset(x + i, 0, (size - i) * sizeof *x);
}

PPMP_FN void ntt_mul(void *r, const void *a, uint32_t an, const void *b, uint32_t bn) {
    /* Pieces as large as possible. Each sum of products has to stay below P. */
    const uint64_t shorter = (uint64_t)(an < bn ? an : bn) * 64, bits = ((uint64_t)an + bn) * 64;
    int piece = 28;
    while ((Wide128)(shorter / (uint64_t)piece + 1) << 2 * piece >= P) piece--;
    const uint64_t pieces = shorter / (uint64_t)piece + (bits - shorter) / (uint64_t)piece + 2;
    size_t n = FEW * 4;
    while (n < pieces) n *= 2;
    const bool three = n / 4 * 3 >= pieces;
    const size_t size = three ? n / 4 * 3 : n, part = three ? n / 4 : n;

    const bool square = a == b && an == bn;
    const size_t memory = (size * (square ? 1 : 2) + part / 4) * sizeof(uint64_t);
    uint64_t *root = ppmp_alloc(memory), *x = root + part / 4, *y = square ? x : x + size;
    root[0] = 1;
    for (size_t k = 1; k < part / 4; k *= 2) {
        const uint64_t w = p_root(k * 8);
        for (size_t i = 0; i < k; i++) root[k + i] = p_mul(root[i], w);
    }
    for (int turn = 0; turn < (square ? 1 : 2); turn++) {
        uint64_t *z = turn ? y : x;
        cut(z, size, turn ? b : a, turn ? bn : an, piece);
        if (three) in_three(z, part, true);
        for (size_t i = 0; i < size; i += part) all_there(z + i, part, root);
    }
    const uint64_t shrink = p_power(size, P - 2);
    for (size_t i = 0; i < size; i++) x[i] = p_mul(p_mul(x[i], y[i]), shrink);
    for (size_t i = 0; i < size; i += part) all_back(x + i, part, root);
    if (three) in_three(x, part, false);

    /* Put the pieces together again. Now each is longer than its place. */
    const uint64_t mask = ((uint64_t)1 << piece) - 1;
    uint8_t *to = r;
    Wide128 sum = 0;
    uint64_t word = 0;
    int have = 0;
    for (size_t i = 0, left = (size_t)an + bn; left; i++) {
        if (i < size) sum += x[i];
        const uint64_t low = (uint64_t)sum & mask;
        sum >>= piece;
        word |= low << have;
        have += piece;
        if (have < 64) continue;
        memcpy(to, &word, 8);
        to += 8;
        left--;
        have -= 64;
        word = low >> (piece - have);
    }
    ppmp_free(root, memory);
}
#undef P
#undef NEAR
#undef FEW
