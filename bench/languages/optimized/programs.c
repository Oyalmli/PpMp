#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
typedef uint64_t u64; typedef uint32_t u32;
static inline u32 rnd(u32 s) { return (s * 1103515245u + 12345u) & 0x7fffffff; }

static void words(void) {
    enum { SLOTS = 1 << 16 };
    static struct { u64 key; long n; } T[SLOTS];
    struct stat st; fstat(0, &st);
    size_t cap = st.st_size > 0 ? st.st_size + 1 : 1 << 26, len = 0; ssize_t r;
    unsigned char *b = malloc(cap + 1);
    while ((r = read(0, b + len, cap - len)) > 0) len += r;
    b[len] = '\n';
    long distinct = 0, most = 0; u64 key = 0;
    for (size_t i = 0; i <= len; i++) {
        if (b[i] > ' ') { key = key << 8 | b[i]; continue; }
        if (!key) continue;
        u32 h = key * 0x9e3779b97f4a7c15ull >> 48;
        while (T[h].key != key) { if (!T[h].key) { T[h].key = key; distinct++; break; } h = (h + 1) & (SLOTS - 1); }
        long n = ++T[h].n; if (n > most) most = n;
        key = 0;
    }
    printf("%ld\n%ld\n", distinct, most);
}
static void sort(void) { /* two passes of 11 bits */
    enum { N = 3000000 };
    u32 *a = malloc(N * 4), *b = malloc(N * 4), s = 42; static u32 lo[2048], hi[2048];
    for (int i = 0; i < N; i++) { s = rnd(s); u32 v = s / 1000; a[i] = v; lo[v & 2047]++; hi[v >> 11]++; }
    u32 x = 0, y = 0;
    for (int i = 0; i < 2048; i++) { u32 c = lo[i]; lo[i] = x; x += c; c = hi[i]; hi[i] = y; y += c; }
    for (int i = 0; i < N; i++) b[lo[a[i] & 2047]++] = a[i];
    for (int i = 0; i < N; i++) a[hi[b[i] >> 11]++] = b[i];
    u64 t = 0; int i = 0;
    for (; i + 7 <= N; i += 7) t += (u64)a[i + 1] + 2ull * a[i + 2] + 3ull * a[i + 3] + 4ull * a[i + 4] + 5ull * a[i + 5] + 6ull * a[i + 6];
    for (; i < N; i++) t += (u64)a[i] * (i % 7);
    printf("%llu\n", t);
}
static long go(u32 c, u32 l, u32 r) {
    if (c == 4095) return 1;
    long n = 0;
    for (u32 f = ~(c | l | r) & 4095; f; f &= f - 1) { u32 b = f & -f; n += go(c | b, (l | b) << 1, (r | b) >> 1); }
    return n;
}
static void queens(void) { printf("%ld\n", go(0, 0, 0)); }
static void relax(short *restrict a, const short *restrict b, short d) {
    for (int j = 0; j < 400; j++) { short c = d + b[j]; a[j] = a[j] < c ? a[j] : c; }
}
static void floyd(void) {
    static short d[400][400];
    for (int i = 0; i < 160000; i++) d[0][i] = i * 7919u % 1009 + 1;
    for (int k = 0; k < 400; k++) for (int i = 0; i < 400; i++) if (i != k) relax(d[i], d[k], d[i][k]);
    long t = 0; for (int i = 0; i < 160000; i++) t += d[0][i];
    printf("%ld\n", t);
}
static void step(const u64 *restrict w, u64 *restrict o) {
    for (int i = 3; i < 259; i++) {
        u64 a = w[i] >> 1 | w[i + 1] << 63, b = w[i] << 1 | w[i - 1] >> 63, c = w[i + 2], d = w[i - 2];
        u64 e = w[i + 2] << 1 | w[i + 1] >> 63, f = w[i + 2] >> 1 | w[i + 3] << 63, g = w[i - 2] >> 1 | w[i - 1] << 63, h = w[i - 2] << 1 | w[i - 3] >> 63;
        u64 x = a ^ b, s1 = x ^ c, c1 = (a & b) | (x & c), y = d ^ e, s2 = y ^ f, c2 = (d & e) | (y & f), s3 = g ^ h, c3 = g & h;
        u64 z = s1 ^ s2, ones = z ^ s3, c4 = (s1 & s2) | (z & s3);
        o[i] = (c1 ^ c2 ^ c3 ^ c4) & ~((c1 & c2) | (c3 & c4)) & (ones | w[i]);
    }
    for (int i = 0; i < 3; i++) { o[i] = o[256 + i]; o[259 + i] = o[3 + i]; }
}
static void life(void) {
    static u64 a[262], b[262]; u32 s = 42;
    for (int i = 0; i < 16384; i++) { s = rnd(s); a[3 + i / 64] |= (u64)(s / 1000 % 3 == 0) << i % 64; }
    for (int i = 0; i < 3; i++) { a[i] = a[256 + i]; a[259 + i] = a[3 + i]; }
    for (int k = 0; k < 200; k++) { step(a, b); step(b, a); }
    long t = 0; for (int i = 3; i < 259; i++) t += __builtin_popcountll(a[i]);
    printf("%ld\n", t);
}
static void lcs(void) { /* a whole row of the table as bits */
    enum { W = 47 }; u64 M[4][W] = {0}, V[W]; u32 s = 42;
    for (int i = 0; i < 3000; i++) { s = rnd(s); M[s / 1000 % 4][i / 64] |= 1ull << i % 64; }
    memset(V, 255, sizeof V);
    for (int i = 0; i < 3000; i++) {
        s = rnd(s); const u64 *m = M[s / 1000 % 4]; unsigned long long c = 0;
        for (int j = 0; j < W; j++) { u64 v = V[j], u = v & m[j]; V[j] = __builtin_addcll(v, u, c, &c) | (v & ~u); }
    }
    int n = 0; for (int j = 0; j < W; j++) n += __builtin_popcountll(~V[j]);
    printf("%d\n", n);
}
static void collatz(void) {
    static uint16_t L[600000]; L[1] = 1; int best = 1;
    for (u32 i = 2; i < 600000; i++) {
        int k = 0;
        if (i & 1) { u64 n = i; do { n = 3 * n + 1; int z = __builtin_ctzll(n); n >>= z; k += z + 1; } while (n >= i); k += L[n]; }
        else k = L[i / 2] + 1;
        L[i] = k; if (k > best) best = k;
    }
    printf("%d\n", best);
}
static void sieve(void) { /* odd numbers only, in pieces that fit the cache */
    enum { N = 5000000, S = 65536 }; static unsigned char c[S], small[1600]; static int p[500], at[500]; int np = 0; u64 t = 2;
    for (int i = 1; i < 1581; i++) if (!small[i]) { int q = 2 * i + 1; p[np] = q; at[np++] = 2 * i * (i + 1); for (int j = 2 * i * (i + 1); j < 1600; j += q) small[j] = 1; }
    for (int lo = 0; lo < N; lo += S) {
        int n = N - lo < S ? N - lo : S; memset(c, 0, n);
        for (int k = 0; k < np; k++) { int j = at[k] - lo, q = p[k]; for (; j < n; j += q) c[j] = 1; at[k] = j + lo; }
        if (!lo) c[0] = 1;
        u64 cnt = 0, sum = 0; for (int i = 0; i < n; i++) { u32 y = !c[i]; cnt += y; sum += y * (u32)i; }
        t += 2 * sum + cnt * (2ull * lo + 1);
    }
    printf("%llu\n", t);
}
int main(int argc, char **argv) {
    char *n = argv[1];
#define R(x) if (!strcmp(n, #x)) { x(); return 0; }
    R(words) R(sort) R(queens) R(floyd) R(life) R(lcs) R(collatz) R(sieve) puts("0");
}
