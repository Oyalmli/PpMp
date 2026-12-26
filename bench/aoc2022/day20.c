/* Moves each number in a circle as far as it says, in a list that is kept in order. */
#include "aoc.h"

enum { MOST = 10000 };
static long value[MOST];
static int list[MOST], n;

static long mixed(int rounds) {
    for (int i = 0; i < n; i++) list[i] = i;
    while (rounds--)
        for (int i = 0; i < n; i++) {
            int p = 0;
            while (list[p] != i) p++;
            long to = (p + value[i]) % (n - 1);
            if (to < 0) to += n - 1;
            if (to > p) memmove(list + p, list + p + 1, (to - p) * sizeof *list);
            else memmove(list + to + 1, list + to, (p - to) * sizeof *list);
            list[to] = i;
        }
    int zero = 0;
    while (value[list[zero]]) zero++;
    return value[list[(zero + 1000) % n]] + value[list[(zero + 2000) % n]] + value[list[(zero + 3000) % n]];
}

int main(void) {
    for (char *p = input(); *p; p++) value[n++] = number(&p);
    printf("%ld\n", mixed(1));
    for (int i = 0; i < n; i++) value[i] *= 811589153;
    printf("%ld\n", mixed(10));
}
