/* Compares lists of lists, without taking them apart first. */
#include "aoc.h"

static char *a, *b;

/* Below 0 if the value at a comes before the one at b. If they are the same, both are passed. */
static int order(void) {
    if (*a == '[' && *b == '[') {
        a++, b++;
        while (*a != ']' && *b != ']') {
            int o = order();
            if (o) return o;
            a += *a == ',';
            b += *b == ',';
        }
        if (*a != *b) return *a == ']' ? -1 : 1;
        a++, b++;
        return 0;
    }
    if (*a == '[') { /* b is a number, and like a list of one */
        if (*++a == ']') return -1;
        int o = order();
        if (o) return o;
        return *a++ == ']' ? 0 : 1;
    }
    if (*b == '[') {
        if (*++b == ']') return 1;
        int o = order();
        if (o) return o;
        return *b++ == ']' ? 0 : -1;
    }
    int x = 0, y = 0;
    while (*a >= '0' && *a <= '9') x = x * 10 + *a++ - '0';
    while (*b >= '0' && *b <= '9') y = y * 10 + *b++ - '0';
    return x - y;
}

static bool before(char *p, char *q) { a = p, b = q; return order() < 0; }

int main(void) {
    long sum = 0, two = 1, six = 2;
    int pair = 1;
    for (char *p = input(); *p; pair++) {
        char *q = strchr(p, '\n') + 1;
        if (before(p, q)) sum += pair;
        two += before(p, "[[2]]") + before(q, "[[2]]");
        six += before(p, "[[6]]") + before(q, "[[6]]");
        p = strchr(q, '\n') + 1;
        p += *p == '\n';
    }
    printf("%ld\n%ld\n", sum, two * six);
}
