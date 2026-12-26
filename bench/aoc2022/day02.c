/* Rock, paper, scissors: the second letter is what to play, or how it must end. */
#include "aoc.h"

int main(void) {
    long one = 0, two = 0;
    for (char *p = input(); *p; p += 4) {
        int a = p[0] - 'A', x = p[2] - 'X';
        one += x + 1 + (x - a + 4) % 3 * 3;
        two += x * 3 + (a + x + 2) % 3 + 1;
    }
    printf("%ld\n%ld\n", one, two);
}
