/* Sensors that cover squares on their tips, and the one place that they leave out. */
#include "aoc.h"

enum { ROW = 2000000, SIDE = 4000000, MOST = 1000 };
static long x[MOST], y[MOST], reach[MOST];
static int n;

/* The place that is not covered in a square, as its number, or -1. */
static long left_out(long x0, long y0, long size) {
    if (x0 > SIDE || y0 > SIDE) return -1;
    long mx = 2 * x0 + size - 1, my = 2 * y0 + size - 1, need = 2 * size - 3;
    for (int i = 0; i < n; i++) /* is its furthest corner within reach? */
        if (labs(2 * x[i] - mx) + labs(2 * y[i] - my) < 2 * reach[i] - need) return -1;
    if (size == 1) return x0 * SIDE + y0;
    size /= 2;
    long found = left_out(x0, y0, size);
    if (found < 0) found = left_out(x0 + size, y0, size);
    if (found < 0) found = left_out(x0, y0 + size, size);
    if (found < 0) found = left_out(x0 + size, y0 + size, size);
    return found;
}

int main(void) {
    static long from[MOST], to[MOST], beacons[MOST];
    int k = 0, m = 0;
    for (char *p = input(); *p; p++, n++) {
        x[n] = number(&p);
        y[n] = number(&p);
        long bx = number(&p), by = number(&p);
        reach[n] = labs(bx - x[n]) + labs(by - y[n]);
        long half = reach[n] - labs(y[n] - ROW);
        if (half >= 0) from[k] = x[n] - half, to[k++] = x[n] + half;
        if (by == ROW) {
            int i = 0;
            while (i < m && beacons[i] != bx) i++;
            if (i == m) beacons[m++] = bx;
        }
    }
    long at = -1000000000, covered = -m;
    while (true) { /* at is a place in the row, and all before it are counted */
        long next = 1000000000, end = at;
        for (int i = 0; i < k; i++)
            if (to[i] >= at) {
                if (from[i] > at) { if (from[i] < next) next = from[i]; }
                else if (to[i] >= end) end = to[i] + 1;
            }
        covered += end - at;
        if (end == at && next == 1000000000) break;
        at = end > at ? end : next;
    }
    printf("%ld\n%ld\n", covered, left_out(0, 0, 1 << 22));
}
