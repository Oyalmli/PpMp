/* Valves to open in time, alone and with help. */
#include "aoc.h"

static int id[65536], far[80][80], rate[80], valves, good[16], goods;
static int best[1 << 15];

static int number_of(char *p) {
    int *i = &id[p[0] * 256 + p[1] - 0];
    if (!*i) *i = ++valves;
    return *i;
}

/* Tries every order in which valves can still be opened from here. */
static void open_more(int at, int minutes, int open, int total) {
    if (total > best[open]) best[open] = total;
    for (int k = 0; k < goods; k++) {
        if (open >> k & 1) continue;
        int left = minutes - far[at][good[k]] - 1;
        if (left > 0) open_more(good[k], left, open | 1 << k, total + left * rate[good[k]]);
    }
}

int main(void) {
    for (int i = 0; i < 80; i++) for (int j = 0; j < 80; j++) far[i][j] = i == j ? 0 : 99;
    for (char *p = input(); *p; p++) {
        int v = number_of(p + 6);
        if ((rate[v] = number(&p))) good[goods++] = v;
        p = strstr(p, "valve") + 5;
        p += *p == 's';
        do far[v][number_of(p + 1)] = 1, p += 3; while (*p == ',' && p++);
    }
    for (int k = 1; k <= valves; k++) for (int i = 1; i <= valves; i++) for (int j = 1; j <= valves; j++)
        if (far[i][k] + far[k][j] < far[i][j]) far[i][j] = far[i][k] + far[k][j];
    int start = number_of("AA"), one = 0, two = 0, all = 1 << goods;
    open_more(start, 30, 0, 0);
    for (int i = 0; i < all; i++) { if (best[i] > one) one = best[i]; best[i] = 0; }
    open_more(start, 26, 0, 0);
    for (int k = 0; k < goods; k++) for (int i = 0; i < all; i++) /* the best with these valves or some of them */
        if (i >> k & 1 && best[i ^ 1 << k] > best[i]) best[i] = best[i ^ 1 << k];
    for (int i = 0; i < all; i++) if (best[i] + best[all - 1 - i] > two) two = best[i] + best[all - 1 - i];
    printf("%d\n%d\n", one, two);
}
