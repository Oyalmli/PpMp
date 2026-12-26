/* Sand that falls on ledges: until the first grain misses them all, and until it is full. */
#include "aoc.h"

enum { WIDE = 1000 };
static char field[WIDE * 1000];
static int bottom, missed = -1, count;

/* Fills the empty place and all that is reached from there. */
static void fill(int at) {
    if (at > bottom && missed < 0) missed = count;
    if (!field[at + WIDE]) fill(at + WIDE);
    if (!field[at + WIDE - 1]) fill(at + WIDE - 1);
    if (!field[at + WIDE + 1]) fill(at + WIDE + 1);
    field[at] = 1;
    count++;
}

int main(void) {
    for (char *p = input(); *p; p++) {
        int x = number(&p), y = number(&p);
        while (true) {
            field[y * WIDE + x] = 1;
            if (y * WIDE + WIDE > bottom) bottom = y * WIDE + WIDE;
            if (*p != ' ') break;
            p += 4;
            int u = number(&p), v = number(&p);
            while (x != u || y != v) {
                x += (u > x) - (u < x);
                y += (v > y) - (v < y);
                field[y * WIDE + x] = 1;
            }
        }
    }
    memset(field + bottom + WIDE, 1, WIDE); /* the floor */
    fill(500);
    printf("%d\n%d\n", missed, count);
}
