/* The sizes of folders, from a list of commands and what they printed. */
#include "aoc.h"

int main(void) {
    static long open[64];
    size_t n = 0, room = 1024;
    long *all = malloc(room * sizeof *all), one = 0, best = 70000000;
    int depth = 0;
    for (char *p = input(); depth || *p;) {
        if (!*p || !memcmp(p, "$ cd ..", 7)) { /* leave a folder */
            long size = open[depth--];
            open[depth] += size;
            if (size <= 100000) one += size;
            if (n == room) all = realloc(all, (room *= 2) * sizeof *all);
            all[n++] = size;
        } else if (!memcmp(p, "$ cd", 4)) open[++depth] = 0;
        else if (*p >= '0' && *p <= '9') open[depth] += number(&p);
        while (*p && *p++ != '\n') {}
    }
    long need = open[0] - 40000000;
    for (size_t i = 0; i < n; i++)
        if (all[i] >= need && all[i] < best) best = all[i];
    printf("%ld\n%ld\n", one, best);
}
