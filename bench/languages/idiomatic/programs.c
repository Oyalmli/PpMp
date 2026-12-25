#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long rnd(long s) { return (s * 1103515245 + 12345) % 2147483648; }

typedef struct Word { struct Word *next; long count; char text[]; } Word;

static void words(void) {
    enum { BUCKETS = 65536 };
    static Word *table[BUCKETS];
    char w[256];
    long distinct = 0, most = 0;
    while (scanf("%255s", w) == 1) {
        unsigned h = 5381;
        for (char *c = w; *c; c++) h = h * 33 + (unsigned char)*c;
        Word **p = &table[h % BUCKETS];
        while (*p && strcmp((*p)->text, w) != 0) p = &(*p)->next;
        if (!*p) {
            *p = calloc(1, sizeof(Word) + strlen(w) + 1);
            strcpy((*p)->text, w);
            distinct++;
        }
        if (++(*p)->count > most) most = (*p)->count;
    }
    printf("%ld\n%ld\n", distinct, most);
}

static int compare(const void *a, const void *b) {
    long x = *(const long *)a, y = *(const long *)b;
    return (x > y) - (x < y);
}

static void sort(void) {
    int n = 3000000;
    long *a = malloc(n * sizeof *a), s = 42, t = 0;
    for (int i = 0; i < n; i++) { s = rnd(s); a[i] = s / 1000; }
    qsort(a, n, sizeof *a, compare);
    for (int i = 0; i < n; i++) t += a[i] * (i % 7);
    printf("%ld\n", t);
    free(a);
}

#define N 12
static bool cols[N], up[2 * N], down[2 * N];
static long place(int r) {
    if (r == N) return 1;
    long n = 0;
    for (int c = 0; c < N; c++) {
        if (cols[c] || up[r + c] || down[r - c + N]) continue;
        cols[c] = up[r + c] = down[r - c + N] = true;
        n += place(r + 1);
        cols[c] = up[r + c] = down[r - c + N] = false;
    }
    return n;
}
static void queens(void) { printf("%ld\n", place(0)); }

static void floyd(void) {
    enum { SIZE = 400 };
    static int d[SIZE][SIZE];
    for (int i = 0; i < SIZE; i++)
        for (int j = 0; j < SIZE; j++) d[i][j] = (long)(i * SIZE + j) * 7919 % 1009 + 1;
    for (int k = 0; k < SIZE; k++)
        for (int i = 0; i < SIZE; i++) {
            int first = d[i][k];
            for (int j = 0; j < SIZE; j++)
                if (first + d[k][j] < d[i][j]) d[i][j] = first + d[k][j];
        }
    long t = 0;
    for (int i = 0; i < SIZE; i++)
        for (int j = 0; j < SIZE; j++) t += d[i][j];
    printf("%ld\n", t);
}

static void life(void) {
    enum { SIZE = 16384 };
    static int a[SIZE], b[SIZE];
    long s = 42, t = 0;
    for (int i = 0; i < SIZE; i++) { s = rnd(s); a[i] = s / 1000 % 3 == 0; }
    for (int k = 0; k < 400; k++) {
        for (int i = 0; i < SIZE; i++) {
            int up = i + SIZE - 128, down = i + 128;
            int n = a[(up - 1) % SIZE] + a[up % SIZE] + a[(up + 1) % SIZE] + a[(i + SIZE - 1) % SIZE]
                  + a[(i + 1) % SIZE] + a[(down - 1) % SIZE] + a[down % SIZE] + a[(down + 1) % SIZE];
            b[i] = n == 3 || (n == 2 && a[i]);
        }
        memcpy(a, b, sizeof a);
    }
    for (int i = 0; i < SIZE; i++) t += a[i];
    printf("%ld\n", t);
}

static void lcs(void) {
    enum { LEN = 3000 };
    static int x[LEN], y[LEN], d[LEN + 1][LEN + 1];
    long s = 42;
    for (int i = 0; i < LEN; i++) { s = rnd(s); x[i] = s / 1000 % 4; }
    for (int i = 0; i < LEN; i++) { s = rnd(s); y[i] = s / 1000 % 4; }
    for (int i = 1; i <= LEN; i++)
        for (int j = 1; j <= LEN; j++) {
            if (x[i - 1] == y[j - 1]) d[i][j] = d[i - 1][j - 1] + 1;
            else d[i][j] = d[i - 1][j] > d[i][j - 1] ? d[i - 1][j] : d[i][j - 1];
        }
    printf("%d\n", d[LEN][LEN]);
}

#define LIMIT 600000
static int lengths[LIMIT];
static int chain(long n) {
    if (n == 1) return 1;
    if (n < LIMIT && lengths[n]) return lengths[n];
    int len = 1 + chain(n % 2 ? 3 * n + 1 : n / 2);
    if (n < LIMIT) lengths[n] = len;
    return len;
}
static void collatz(void) {
    int best = 0;
    for (long i = 1; i < LIMIT; i++) { int n = chain(i); if (n > best) best = n; }
    printf("%d\n", best);
}

static void sieve(void) {
    int n = 10000000;
    bool *composite = calloc(n, sizeof *composite);
    long t = 0;
    for (long i = 2; i < n; i++) {
        if (composite[i]) continue;
        t += i;
        for (long j = i * i; j < n; j += i) composite[j] = true;
    }
    printf("%ld\n", t);
    free(composite);
}

/* Random numbers of 64 bits. Each new one takes the place of one that waits, which comes out. */
static uint64_t state = 42, waiting[1024];
static uint64_t step(void) { return state = state * 6364136223846793005u + 1442695040888963407u; }
static uint64_t number(void) {
    uint64_t new = step(), *place = &waiting[(new >> 32) % 1024], old = *place;
    *place = new;
    return old;
}
static void pi(void) {
    for (int i = 0; i < 1024; i++) waiting[i] = step();
    int inside = 0;
    for (int i = 0; i < 3000000; i++) {
        uint64_t x = number() >> 34, y = number() >> 34;
        if (x * x + y * y < 1ull << 60) inside++;
    }
    printf("%d\n", inside);
}
static void startup(void) { puts("0"); }

int main(int argc, char **argv) {
    struct { char *name; void (*run)(void); } all[] = {{"words", words}, {"sort", sort}, {"queens", queens}, {"floyd", floyd}, {"life", life}, {"lcs", lcs}, {"collatz", collatz}, {"sieve", sieve}, {"pi", pi}, {"startup", startup}};
    for (int i = 0; i < 10; i++) if (!strcmp(argv[1], all[i].name)) all[i].run();
}
