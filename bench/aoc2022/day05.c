/* Moves crates between stacks, one by one or many at once. */
#include "aoc.h"

typedef struct { int n; char at[128]; } Stack; /* the top is last */

int main(void) {
    static Stack one[10], two[10];
    char *p = input(), *end = p;
    int rows = 0;
    while (end[1] != '1') end = strchr(end, '\n') + 1, rows++;
    for (int y = rows - 1; y >= 0; y--)
        for (int i = 1; i <= 9; i++) {
            char c = p[y * 36 + i * 4 - 3];
            if (c != ' ') one[i].at[one[i].n++] = two[i].at[two[i].n++] = c;
        }
    p = strstr(end, "move");
    while (p && *p) {
        long n = number(&p), a = number(&p), b = number(&p);
        p++;
        for (long i = 0; i < n; i++) one[b].at[one[b].n++] = one[a].at[--one[a].n];
        two[a].n -= n;
        memcpy(two[b].at + two[b].n, two[a].at + two[a].n, n);
        two[b].n += n;
    }
    for (int i = 1; i <= 9; i++) putchar(one[i].at[one[i].n - 1]);
    putchar('\n');
    for (int i = 1; i <= 9; i++) putchar(two[i].at[two[i].n - 1]);
    putchar('\n');
}
