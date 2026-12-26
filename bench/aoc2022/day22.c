/* A walk on a map that is flat, and then folded into a cube with sides of 50. */
#include "aoc.h"

enum { W = 152, H = 202, S = 50 };
static char field[W * H];
static int jump[W * H][4]; /* where a step over an edge leads, times 4, plus the new way */
static const int ways[] = {1, W, -1, -W};

/* Two edges that meet: where each begins, the way along it, and the way out over it. */
static const struct { int x, y, along, out, u, v, along2, out2; } seams[] = {
    {50, 0, 0, 3, 0, 150, 1, 2}, {50, 0, 1, 2, 0, 149, 3, 2}, {100, 0, 0, 3, 0, 199, 0, 1}, {149, 0, 1, 0, 99, 149, 3, 0},
    {100, 49, 0, 1, 99, 50, 1, 0}, {50, 50, 1, 2, 0, 100, 0, 3}, {50, 149, 0, 1, 49, 150, 1, 0},
};

static int walk(const char *p) {
    int at = W, d = 0;
    while (field[++at] != '.') {}
    while (*p > ' ') {
        int n = 0;
        while (*p >= '0' && *p <= '9') n = n * 10 + *p++ - '0';
        while (n--) {
            int to = at + ways[d], turned = d;
            if (field[to] == ' ') {
                int j = jump[at][d];
                to = j / 4, turned = j % 4;
            }
            if (field[to] == '#') break;
            at = to, d = turned;
        }
        if (*p == 'R') d = (d + 1) % 4, p++;
        else if (*p == 'L') d = (d + 3) % 4, p++;
    }
    return 1000 * (at / W) + 4 * (at % W) + d;
}

int main(void) {
    char *p = input();
    memset(field, ' ', sizeof field);
    for (int y = 1; *p != '\n'; y++, p++)
        for (int x = 1; *p != '\n'; x++) field[y * W + x] = *p++;
    p++;
    for (int at = W; at < W * H - W; at++)
        if (field[at] != ' ')
            for (int d = 0; d < 4; d++)
                if (field[at + ways[d]] == ' ') {
                    int to = at;
                    while (field[to - ways[d]] != ' ') to -= ways[d];
                    jump[at][d] = to * 4 + d;
                }
    printf("%d\n", walk(p));
    for (int i = 0; i < 7; i++) {
        int a = (seams[i].y + 1) * W + seams[i].x + 1, b = (seams[i].v + 1) * W + seams[i].u + 1;
        for (int k = 0; k < S; k++, a += ways[seams[i].along], b += ways[seams[i].along2]) {
            jump[a][seams[i].out] = b * 4 + (seams[i].out2 + 2) % 4;
            jump[b][seams[i].out2] = a * 4 + (seams[i].out + 2) % 4;
        }
    }
    printf("%d\n", walk(p));
}
