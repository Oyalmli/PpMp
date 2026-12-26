/* Monkeys that calculate, and the number that one of them must shout. */
#include "aoc.h"

typedef struct { long value; int left, right, parent; char op; } Monkey;
static Monkey all[26 * 26 * 26 * 26];

static int id(const char *p) { return (((p[0] - 'a') * 26 + p[1] - 'a') * 26 + p[2] - 'a') * 26 + p[3] - 'a'; }

static long value(int k) {
    Monkey *m = &all[k];
    if (!m->op) return m->value;
    all[m->left].parent = all[m->right].parent = k;
    long a = value(m->left), b = value(m->right);
    return m->value = m->op == '+' ? a + b : m->op == '-' ? a - b : m->op == '*' ? a * b : a / b;
}

int main(void) {
    for (char *p = input(); *p; p++) {
        Monkey *m = &all[id(p)];
        p += 6;
        if (*p >= 'a') m->left = id(p), m->op = p[5], m->right = id(p + 7), p += 11;
        else m->value = number(&p);
    }
    int root = id("root"), human = id("humn");
    printf("%ld\n", value(root));
    for (int k = human; k != root;) { /* those that need the human have no parent from here on */
        int parent = all[k].parent;
        all[k].parent = -1;
        k = parent;
    }
    long want = 0;
    all[root].op = '-';
    for (int k = root; k != human;) {
        Monkey *m = &all[k];
        long a = all[m->left].value, b = all[m->right].value;
        if (all[m->left].parent < 0) {
            k = m->left;
            want = m->op == '+' ? want - b : m->op == '-' ? want + b : m->op == '*' ? want / b : want * b;
        } else {
            k = m->right;
            want = m->op == '+' ? want - a : m->op == '-' ? a - want : m->op == '*' ? want / a : a / want;
        }
    }
    printf("%ld\n", want);
}
