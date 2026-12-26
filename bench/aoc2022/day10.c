/* A small processor that draws on a screen of 40 by 6. */
#include "aoc.h"

static int cycle = 0;
static long x = 1, sum = 0;
static char screen[6][41];

static void tick(void) {
    int column = cycle % 40;
    screen[cycle / 40][column] = labs(x - column) < 2 ? '#' : '.';
    if (++cycle % 40 == 20) sum += cycle * x;
}

int main(void) {
    for (char *p = input(); *p; p++) {
        tick();
        if (*p == 'a') {
            tick();
            x += number(&p);
        } else p += 4;
    }
    printf("%ld\n", sum);
    for (int y = 0; y < 6; y++) printf("%.40s\n", screen[y]);
}
