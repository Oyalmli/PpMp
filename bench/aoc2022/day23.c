/* Elves that spread out until nobody has to move. */
#include "aoc.h"

enum { W = 256 };
static char field[W * W];
static int claims[W * W], places[W * W], wishes[W * W], n;

int main(void) {
    int at = 90 * W + 90;
    for (char *p = input(); *p; p++, at++) {
        if (*p == '\n') at = (at / W + 1) * W + 89;
        else if (*p == '#') field[at] = 1, places[n++] = at;
    }
    /* North, south, west and east, each with a step to the side of it. */
    static const int ahead[] = {-W, W, -1, 1}, side[] = {1, 1, W, W};
    bool moved = true;
    int round = 0;
    while (moved) {
        moved = false;
        round++;
        for (int i = 0; i < n; i++) {
            int at = places[i];
            char *f = field + at;
            wishes[i] = 0;
            if (!(f[-W - 1] | f[-W] | f[-W + 1] | f[-1] | f[1] | f[W - 1] | f[W] | f[W + 1])) continue;
            for (int k = 0; k < 4; k++) {
                int d = (round - 1 + k) % 4, to = at + ahead[d];
                if (field[to] | field[to + side[d]] | field[to - side[d]]) continue;
                wishes[i] = to;
                claims[to] = claims[to] >= 2 * round ? 2 * round + 1 : 2 * round;
                break;
            }
        }
        for (int i = 0; i < n; i++) {
            int to = wishes[i];
            if (!to || claims[to] != 2 * round) continue;
            field[places[i]] = 0;
            field[to] = 1;
            places[i] = to;
            moved = true;
        }
        if (round == 10) {
            int x0 = W, x1 = 0, y0 = W, y1 = 0;
            for (int i = 0; i < n; i++) {
                int x = places[i] % W, y = places[i] / W;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
            printf("%d\n", (x1 - x0 + 1) * (y1 - y0 + 1) - n);
        }
    }
    printf("%d\n", round);
}
