/* The surface of a drop of lava made of cubes, with and without the air inside it. */
#include "aoc.h"

enum { SIDE = 84, SIZE = SIDE * SIDE * SIDE, AIR = 0, LAVA, SEEN };
static char grid[SIZE];
static int todo[SIZE];

int main(void) {
    static const int ways[] = {1, -1, SIDE, -SIDE, SIDE * SIDE, -SIDE * SIDE};
    for (char *p = input(); *p; p++) {
        long x = number(&p), y = number(&p), z = number(&p);
        grid[((x + 2) * SIDE + y + 2) * SIDE + z + 2] = LAVA;
    }
    int all = 0, outside = 0;
    for (int i = SIDE * SIDE; i < SIZE - SIDE * SIDE; i++)
        if (grid[i] == LAVA)
            for (int k = 0; k < 6; k++) all += grid[i + ways[k]] != LAVA;
    for (int a = 0; a < SIDE; a++) for (int b = 0; b < SIDE; b++) { /* nothing goes past the edges */
        int i = a * SIDE + b;
        grid[i] = grid[i + SIZE - SIDE * SIDE] = SEEN;
        grid[a * SIDE * SIDE + b] = grid[a * SIDE * SIDE + SIDE * (SIDE - 1) + b] = SEEN;
        grid[(a * SIDE + b) * SIDE] = grid[(a * SIDE + b) * SIDE + SIDE - 1] = SEEN;
    }
    int n = 0;
    grid[todo[n++] = SIDE * SIDE + SIDE + 1] = SEEN;
    while (n) {
        int at = todo[--n];
        for (int k = 0; k < 6; k++) {
            int to = at + ways[k];
            if (grid[to] == LAVA) outside++;
            else if (grid[to] == AIR) grid[to] = SEEN, todo[n++] = to;
        }
    }
    printf("%d\n%d\n", all, outside);
}
