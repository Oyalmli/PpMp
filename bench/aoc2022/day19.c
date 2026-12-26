/* Robots that make robots: how many geodes each blueprint can open. */
#include "aoc.h"

/* What the robots cost: ore for ore, for clay and for obsidian, clay for obsidian, ore and obsidian for geode. */
static int ore_ore, clay_ore, obsidian_ore, obsidian_clay, geode_ore, geode_obsidian, most_ore, best;

static int max(int a, int b) { return a > b ? a : b; }

/* How long it takes to get what is needed and make the robot. */
static int ready(int need, int have, int rate) { return need > have ? (need - have + rate - 1) / rate + 1 : 1; }

/* Tries every robot as the next one. A geode robot counts at once for all it will open. */
static void search(int left, int ore, int clay, int obsidian, int ores, int clays, int obsidians, int geodes) {
    if (geodes > best) best = geodes;
    if (geodes + left * (left - 1) / 2 <= best) return;
    if (obsidians) {
        int t = max(ready(geode_ore, ore, ores), ready(geode_obsidian, obsidian, obsidians));
        if (t < left)
            search(left - t, ore + t * ores - geode_ore, clay + t * clays, obsidian + t * obsidians - geode_obsidian,
                   ores, clays, obsidians, geodes + left - t);
    }
    if (clays && obsidians < geode_obsidian) {
        int t = max(ready(obsidian_ore, ore, ores), ready(obsidian_clay, clay, clays));
        if (t < left)
            search(left - t, ore + t * ores - obsidian_ore, clay + t * clays - obsidian_clay, obsidian + t * obsidians,
                   ores, clays, obsidians + 1, geodes);
    }
    if (clays < obsidian_clay) {
        int t = ready(clay_ore, ore, ores);
        if (t < left)
            search(left - t, ore + t * ores - clay_ore, clay + t * clays, obsidian + t * obsidians, ores, clays + 1, obsidians, geodes);
    }
    if (ores < most_ore) {
        int t = ready(ore_ore, ore, ores);
        if (t < left)
            search(left - t, ore + t * ores - ore_ore, clay + t * clays, obsidian + t * obsidians, ores + 1, clays, obsidians, geodes);
    }
}

static int geodes(int minutes) {
    best = 0;
    search(minutes, 0, 0, 0, 1, 0, 0, 0);
    return best;
}

int main(void) {
    long one = 0, two = 1;
    for (char *p = input(); *p; p = strchr(p, '\n') + 1) {
        int id = number(&p);
        ore_ore = number(&p), clay_ore = number(&p), obsidian_ore = number(&p), obsidian_clay = number(&p);
        geode_ore = number(&p), geode_obsidian = number(&p);
        most_ore = max(max(clay_ore, obsidian_ore), geode_ore);
        one += id * geodes(24);
        if (id <= 3) two *= geodes(32);
    }
    printf("%ld\n%ld\n", one, two);
}
