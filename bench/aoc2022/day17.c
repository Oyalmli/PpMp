/* Rocks that fall into a chamber of width 7, which repeats itself after a while. */
#include "aoc.h"

/* Four rows of a rock, or of the chamber, are one number, with the lowest row in the lowest byte. */
static const uint32_t rocks[] = {0x1e, 0x081c08, 0x04041c, 0x10101010, 0x1818};
static uint8_t tower[4000000] = {255}; /* with the floor */

int main(void) {
    char *jets = input();
    long n = strcspn(jets, "\n"), top = 1, jet = 0, one = 0;
    struct { long count, top; } *seen = calloc(n * 5, sizeof *seen);
    long goal = 1000000000000, skipped = 0;
    bool wrapped = false;
    for (long count = 0; count < goal; count++) {
        if (count == 2022) one = top - 1;
        int kind = count % 5;
        if (wrapped && !skipped) { /* the same rock and jet as before? */
            long key = jet * 5 + kind;
            if (seen[key].count && count > 2022) {
                long cycle = count - seen[key].count, times = (goal - count) / cycle;
                skipped = times * (top - seen[key].top);
                goal -= times * cycle;
                if (count >= goal) break;
            }
            seen[key].count = count;
            seen[key].top = top;
        }
        wrapped = false;
        uint32_t rock = rocks[kind], rows = 0;
        long y = top + 3;
        while (true) {
            uint32_t moved = rock;
            if (jets[jet] == '<') { if (!(rock & 0x40404040)) moved = rock << 1; }
            else if (!(rock & 0x01010101)) moved = rock >> 1;
            if (!(moved & rows)) rock = moved;
            if (++jet == n) jet = 0, wrapped = true;
            uint32_t below = rows << 8 | tower[y - 1];
            if (rock & below) break;
            rows = below;
            y--;
        }
        for (; rock; rock >>= 8, y++) tower[y] |= rock & 255;
        if (y > top) top = y;
    }
    printf("%ld\n%ld\n", one, top - 1 + skipped);
}
