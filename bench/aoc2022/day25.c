/* A sum of numbers whose digits go from -2 to 2. */
#include "aoc.h"

int main(void) {
    long sum = 0;
    for (char *p = input(); *p; p++) {
        long v = 0;
        for (; *p != '\n'; p++) v = v * 5 + (*p == '-' ? -1 : *p == '=' ? -2 : *p - '0');
        sum += v;
    }
    char out[32], *p = out + 31;
    *p = 0;
    while (sum) {
        int d = (sum + 2) % 5;
        *--p = "=-012"[d];
        sum = (sum + 2) / 5;
    }
    puts(p);
}
