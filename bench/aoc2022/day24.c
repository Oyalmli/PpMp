/* A way through blizzards: there, and there, back and there again. */
#include "aoc.h"

static char *field; /* with its walls, and a newline at the end of each row */
static int line, w, h, minute;

/* The minute at which one can be at the goal, when one is at the start now. */
static void go(int start, int goal) {
    int size = line * (h + 2);
    char *now = calloc(size + 2 * line, 1), *next = calloc(size + 2 * line, 1); /* with a row above it and one below it */
    now += line, next += line;
    now[start] = 1;
    while (!now[goal]) {
        minute++;
        int a = minute % w, b = minute % h;
        next[start] = now[start];
        next[goal] = now[goal - line] | now[goal + line];
        for (int y = 0; y < h; y++) {
            int row = y * line + line + 1;
            char *down = field + (y - b + (y < b ? h : 0)) * line + line + 1, *up = field + (y + b - (y + b >= h ? h : 0)) * line + line + 1;
            for (int x = 0; x < w; x++) {
                int p = row + x;
                next[p] = (now[p] | now[p - 1] | now[p + 1] | now[p - line] | now[p + line])
                    && field[row + x - a + (x < a ? w : 0)] != '>' && field[row + x + a - (x + a >= w ? w : 0)] != '<'
                    && down[x] != 'v' && up[x] != '^';
            }
        }
        char *t = now; now = next; next = t;
    }
}

int main(void) {
    field = input();
    line = strchr(field, '\n') - field + 1;
    w = line - 3;
    h = strlen(field) / line - 2;
    int start = 1, goal = line * (h + 1) + w;
    go(start, goal);
    printf("%d\n", minute);
    go(goal, start);
    go(start, goal);
    printf("%d\n", minute);
}
