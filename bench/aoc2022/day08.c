/* Trees: how many can be seen from outside, and the best view from one. */
#include "aoc.h"

int main(void) {
    char *s = input();
    int w = strchr(s, '\n') - s + 2, h = 2;
    for (char *p = s; (p = strchr(p, '\n')); p++) h++;
    /* With an edge around it that is higher than every tree. */
    int *field = malloc(sizeof(int) * w * h);
    for (int i = 0; i < w * h; i++) field[i] = 10;
    for (int y = 1; y < h - 1; y++, s++)
        for (int x = 1; x < w - 1; x++) field[y * w + x] = *s++ - '0';
    long seen = 0, best = 0, ways[] = {1, -1, w, -w};
    for (int i = w; i < w * h - w; i++) {
        int tree = field[i];
        if (tree == 10) continue;
        long view = 1;
        bool out = false;
        for (int k = 0; k < 4; k++) {
            int n = 0, at = i;
            do at += ways[k], n++; while (field[at] < tree);
            if (field[at] == 10) out = true, n--;
            view *= n;
        }
        seen += out;
        if (view > best) best = view;
    }
    printf("%ld\n%ld\n", seen, best);
}
