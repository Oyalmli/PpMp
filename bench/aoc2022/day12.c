/* The shortest way up a hill: to E from S, and from any lowest place. */
#include "aoc.h"

int main(void) {
    char *s = input();
    int w = strchr(s, '\n') - s + 1, n = strlen(s), start = 0;
    char *height = malloc(n + 2 * w); /* with a line that is too low to go to above and below, and at the line ends */
    int *steps = calloc(n + 2 * w, sizeof(int)), *queue = malloc(n * sizeof(int)), head = 0, tail = 0;
    memset(height, 0, n + 2 * w);
    for (int i = 0; i < n; i++) {
        int c = s[i], at = i + w;
        if (c == 'S') start = at, c = 'a';
        if (c == 'E') queue[tail++] = at, steps[at] = 1, c = 'z';
        height[at] = c == '\n' ? 0 : c;
    }
    int lowest = 0, ways[] = {1, -1, w, -w};
    while (!steps[start]) {
        int at = queue[head++], next = steps[at] + 1, low = height[at] - 1;
        for (int k = 0; k < 4; k++) {
            int to = at + ways[k];
            if (steps[to] || height[to] < low) continue;
            steps[to] = next;
            queue[tail++] = to;
            if (height[to] == 'a' && !lowest) lowest = next - 1;
        }
    }
    printf("%d\n%d\n", steps[start] - 1, lowest);
}
