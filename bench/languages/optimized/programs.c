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
static void sort(void) { /* counts each value, and stores it 4 times whatever its count is, as few need more */
    enum { N = 3000000, VALUES = 2147484 };
    static unsigned char count[VALUES]; u32 *a = malloc((N + 4) * 4), *p = a, s = 42;
    for (int i = 0; i < N; i++) { s = rnd(s); count[s / 1000]++; }
    for (u32 v = 0; v < VALUES; v++) {
        u32 n = count[v]; p[0] = p[1] = p[2] = p[3] = v;
        if (__builtin_expect(n > 4, 0)) { u32 i = 4; do p[i] = v; while (++i < n); }
        p += n;
    }
    u32 w[56]; for (int j = 0; j < 56; j++) w[j] = j % 7;
    u64 t = 0; int i = 0;
    for (; i + 56 <= N; i += 56) { u32 x = 0; for (int j = 0; j < 56; j++) x += a[i + j] * w[j]; t += x; }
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
static inline short least(short a, short b) { return a < b ? a : b; }
static void relax4(short *restrict a, const short (*restrict b)[400], const short *d) {
    short p = d[0], q = d[1], r = d[2], s = d[3];
    for (int j = 0; j < 400; j++) a[j] = least(a[j], least(least(p + b[0][j], q + b[1][j]), least(r + b[2][j], s + b[3][j])));
}
static void floyd(void) { /* by way of 4 towns at once, after the rows of these 4 */
    static short d[400][400];
    for (int i = 0; i < 160000; i++) d[0][i] = i * 7919u % 1009 + 1;
    for (int k = 0; k < 400; k += 4) {
        for (int m = k; m < k + 4; m++) for (int i = k; i < k + 4; i++) if (i != m) relax(d[i], d[m], d[i][m]);
        for (int i = 0; i < 400; i++) if (i / 4 != k / 4) relax4(d[i], (const short (*)[400])d[k], d[i] + k);
    }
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
static void collatz(void) { /* two numbers at a time: 2j is one step from j */
    static uint16_t L[600000]; L[1] = 1; int best = 1;
    for (u32 j = 1; j < 300000; j++) {
        int k = L[j] + 1; L[2 * j] = k; if (k > best) best = k;
        u64 i = 2 * j + 1, n = i; k = 0;
        do { n = 3 * n + 1; int z = __builtin_ctzll(n); n >>= z; k += z + 1; } while (n >= i);
        k += L[n]; L[i] = k; if (k > best) best = k;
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
static void pi(void) { /* four random numbers at a time, each from the one four before it */
    static u64 T[1024]; u64 s = 42;
#define STEP(s) ((s) * 6364136223846793005u + 1442695040888963407u)
#define FOUR(s) ((s) * 18108194425815612945u + 7401132627792533940u)
    for (int i = 0; i < 1024; i++) T[i] = s = STEP(s);
    u64 a = STEP(s), b = STEP(a), c = STEP(b), d = STEP(c); int n = 0;
#define TAKE(s) ({ u64 *p = T + (s >> 32 & 1023), old = *p; *p = s; old >> 34; })
    for (int i = 0; i < 1500000; i++) {
        u64 x = TAKE(a), y = TAKE(b); n += x * x + y * y < 1ull << 60;
        x = TAKE(c), y = TAKE(d); n += x * x + y * y < 1ull << 60;
        a = FOUR(a), b = FOUR(b), c = FOUR(c), d = FOUR(d);
    }
    printf("%d\n", n);
}
int main(int argc, char **argv) {
    char *n = argv[1];
#define R(x) if (!strcmp(n, #x)) { x(); return 0; }
    R(words) R(sort) R(queens) R(floyd) R(life) R(lcs) R(collatz) R(sieve) R(pi) puts("0");
}
