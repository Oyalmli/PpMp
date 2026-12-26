/* The letter that both halves of a line have, and the one that three lines have. */
#include "aoc.h"

static int worth(int c) { return c > 'Z' ? c - 'a' + 1 : c - 'A' + 27; }

int main(void) {
    static int half[128], group[128]; /* the last line that had the letter first, and how far its group has come */
    long one = 0, two = 0;
    int line = 0;
    for (char *p = input(); *p; p++) {
        char *end = strchr(p, '\n'), *middle = p + (end - p) / 2;
        for (; p < end; p++) {
            int c = *p;
            if (line % 3 == 0 || group[c] == line) {
                if (line % 3 == 2) two += worth(c);
                group[c] = line + 1;
            }
            if (p < middle) half[c] = line + 1;
            else if (half[c] == line + 1) one += worth(c), half[c] = 0;
        }
        line++;
    }
    printf("%ld\n%ld\n", one, two);
}
