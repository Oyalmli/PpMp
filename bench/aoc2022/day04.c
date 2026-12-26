/* Pairs of ranges: where one holds the other, and where they overlap. */
#include "aoc.h"

int main(void) {
    char *p = input();
    long one = 0, two = 0;
    while (*p) {
        long a = number(&p); p++;
        long b = number(&p); p++;
        long c = number(&p); p++;
        long d = number(&p); p++;
        one += (a - c) * (b - d) <= 0;
        two += a <= d && c <= b;
    }
    printf("%ld\n%ld\n", one, two);
}
