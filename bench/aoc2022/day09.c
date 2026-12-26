/* A rope of ten knots, where each follows the one before it. */
#include "aoc.h"

enum { SIDE = 1024 };
static bool one[SIDE * SIDE], two[SIDE * SIDE];
static int sign(int v) { return (v > 0) - (v < 0); }

int main(void) {
    int x[10], y[10];
    long a = 1, b = 1;
    for (int k = 0; k < 10; k++) x[k] = y[k] = SIDE / 2;
    one[y[1] * SIDE + x[1]] = two[y[9] * SIDE + x[9]] = true;
    for (char *p = input(); *p;) {
        char way = *p;
        long n = number(&p);
        p++;
        while (n--) {
            x[0] += (way == 'R') - (way == 'L');
            y[0] += (way == 'D') - (way == 'U');
            int k = 0;
            while (++k < 10) {
                int dx = x[k - 1] - x[k], dy = y[k - 1] - y[k];
                if (dx * dx + dy * dy <= 2) break;
                x[k] += sign(dx);
                y[k] += sign(dy);
            }
            int at = y[1] * SIDE + x[1];
            if (!one[at]) one[at] = true, a++;
            at = y[9] * SIDE + x[9];
            if (!two[at]) two[at] = true, b++;
        }
    }
    printf("%ld\n%ld\n", a, b);
}
