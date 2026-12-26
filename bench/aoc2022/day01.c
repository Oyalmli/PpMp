/* The largest sum of a group of numbers, and the sum of the three largest. */
#include "aoc.h"

int main(void) {
    char *p = input();
    long top[3] = {0};
    while (*p) {
        long sum = 0;
        while (*p && *p != '\n') sum += number(&p), p++;
        if (*p) p++;
        for (int i = 0; i < 3; i++)
            if (sum > top[i]) { long t = top[i]; top[i] = sum; sum = t; }
    }
    printf("%ld\n%ld\n", top[0], top[0] + top[1] + top[2]);
}
