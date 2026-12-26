/* What the C versions of all days share. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The whole input, with zero bytes after it. */
static char *input(void) {
    size_t n = 0, room = 1 << 20;
    char *s = malloc(room);
    for (ssize_t k; (k = read(0, s + n, room - n - 64)) > 0;)
        if ((n += (size_t)k) + 64 >= room) s = realloc(s, room *= 2);
    memset(s + n, 0, 64);
    return s;
}

/* The next whole number, after skipping whatever comes before it. */
static inline long number(char **p) {
    char *s = *p;
    while (*s && (*s < '0' || *s > '9') && !(*s == '-' && s[1] >= '0' && s[1] <= '9')) s++;
    bool minus = *s == '-';
    long n = 0;
    for (s += minus; *s >= '0' && *s <= '9'; s++) n = n * 10 + *s - '0';
    *p = s;
    return minus ? -n : n;
}
