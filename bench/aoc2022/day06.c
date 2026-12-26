/* The first place after 4, or 14, letters in a row that all differ. */
#include "aoc.h"

static long marker(const char *s, long size) {
    long last[128] = {0}, start = 0, i = 0;
    do {
        int c = s[i++];
        if (last[c] > start) start = last[c];
        last[c] = i;
    } while (i - start < size);
    return i;
}

int main(void) {
    char *s = input();
    printf("%ld\n%ld\n", marker(s, 4), marker(s, 14));
}
