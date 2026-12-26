/* Monkeys that throw items. Each item goes its own way, so they take turns one by one. */
#include "aoc.h"

typedef struct { long times, plus, divisor, yes, no, count; } Monkey; /* times is 0 for a square */
static Monkey all[8];
static int monkeys, items, holder[1000];
static long worry[1000], common = 1;

static long play(int rounds, bool relief) {
    for (int i = 0; i < monkeys; i++) all[i].count = 0;
    for (int i = 0; i < items; i++) {
        long w = worry[i];
        for (int round = 0, k = holder[i]; round < rounds;) {
            Monkey *m = &all[k];
            m->count++;
            w = m->times ? w * m->times + m->plus : w * w;
            w = relief ? w / 3 : w % common;
            int to = w % m->divisor ? m->no : m->yes;
            round += to < k;
            k = to;
        }
    }
    long a = 0, b = 0;
    for (int i = 0; i < monkeys; i++) {
        long n = all[i].count;
        if (n > a) b = a, a = n;
        else if (n > b) b = n;
    }
    return a * b;
}

int main(void) {
    char *p = input();
    while (*p) {
        Monkey *m = &all[number(&p)];
        p += 2;
        do holder[items] = monkeys, worry[items++] = number(&p); while (*p == ',');
        monkeys++;
        p = strstr(p, "old ") + 4;
        char op = *p;
        if (p[2] != 'o') {
            long n = number(&p);
            if (op == '*') m->times = n;
            else m->times = 1, m->plus = n;
        }
        common *= m->divisor = number(&p);
        m->yes = number(&p);
        m->no = number(&p);
        while (*p == '\n') p++;
    }
    printf("%ld\n", play(20, true));
    printf("%ld\n", play(10000, false));
}
