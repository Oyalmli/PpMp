#!/usr/bin/env python3
"""Makes inputs for the days of Advent of Code 2022, in the format of the real ones.

    python3 bench/aoc2022/aoc_inputs.py DAY [--size real|large]

The real inputs belong to Advent of Code and are not here. These are random but
the same every time, and every one of them has an answer to both parts. Most
real ones are done in less than a millisecond, so the large ones have more of
the same. Where more would be another puzzle, or where the real size has enough
to do, both sizes are equal.
"""
import argparse
import random
import string
import sys
from collections import deque

UP, DOWN, LEFT, RIGHT = "^v<>"


def day01(rng, large):
    groups = ([rng.randint(1000, 60000 // k) for _ in range(rng.randint(1, k))] for k in (rng.randint(1, 15) for _ in range(100000 if large else 250)))
    return "\n\n".join("\n".join(map(str, g)) for g in groups) + "\n"


def day02(rng, large):
    return "".join(f"{rng.choice('ABC')} {rng.choice('XYZ')}\n" for _ in range(2000000 if large else 2500))


def day03(rng, large):
    """The halves of a rucksack share one kind of item, and so do three rucksacks."""
    out = []
    for _ in range(20000 if large else 100):
        badge, *rest = rng.sample(string.ascii_letters, 52)
        for i in range(3):
            some = [c for j, c in enumerate(rest) if j % 3 != i]  # what this one leaves out, the others may have
            both = rng.choice(some + [badge])
            if both != badge:
                some[some.index(both)] = badge
            rng.shuffle(some)
            half = rng.randint(8, 24)
            sides = [[both] + rng.choices(some[k::2], k=half - 1) for k in range(2)]
            if badge != both:
                sides[some.index(badge) % 2][1] = badge
            for side in sides:
                rng.shuffle(side)
                out += side
            out.append("\n")
    return "".join(out)


def day04(rng, large):
    def span():
        a, b = sorted((rng.randint(1, 99), rng.randint(1, 99)))
        return f"{a}-{b}"
    return "".join(f"{span()},{span()}\n" for _ in range(400000 if large else 1000))


def day05(rng, large):
    height = [rng.randint(3, 8) for _ in range(9)]
    out = [" ".join(f"[{rng.choice(string.ascii_uppercase)}]" if h >= y else "   " for h in height) for y in range(8, 0, -1)]
    out += ["".join(f" {i}  " for i in range(1, 10))[:-1], ""]
    for _ in range(200000 if large else 500):
        a = rng.choice([i for i in range(9) if height[i]])
        b = rng.choice([i for i in range(9) if i != a])
        n = rng.randint(1, height[a])
        height[a] -= n
        height[b] += n
        out.append(f"move {n} from {a + 1} to {b + 1}")
        if not all(height):  # a real one ends with something on every stack
            i = height.index(0)
            a = height.index(max(height))
            height[a] -= 1
            height[i] += 1
            out.append(f"move 1 from {a + 1} to {i + 1}")
    while not all(height):
        i, a = height.index(0), height.index(max(height))
        height[a] -= 1
        height[i] += 1
        out.append(f"move 1 from {a + 1} to {i + 1}")
    return "\n".join(out) + "\n"


def day06(rng, large):
    """No four in a row differ until near the end."""
    s = list("abca")
    while len(s) < (2000000 if large else 4000):
        c = rng.choice(string.ascii_lowercase)
        s.append(c if len({c, *s[-3:]}) < 4 else rng.choice(s[-3:]))
    return "".join(s) + "".join(rng.sample(string.ascii_lowercase, 26)) + "\n"


def day07(rng, large):
    count, used, out = 30000 if large else 200, 45000000, []
    word = lambda: "".join(rng.choices(string.ascii_lowercase, k=rng.randint(3, 8)))
    size = 2 * used // (count * 4)
    dirs = [0]

    def visit(name, depth):
        out.append(f"$ cd {name}")
        out.append("$ ls")
        names = {word() for _ in range(rng.randint(1, 4) if depth < 9 else 0)}
        inside = [n for n in sorted(names) if dirs[0] < count]
        dirs[0] += len(inside)
        entries = [f"dir {n}" for n in inside] + [f"{rng.randint(1, size)} {word()}.{word()[:3]}" for _ in range(rng.randint(1, 7))]
        rng.shuffle(entries)
        out.extend(entries)
        for n in inside:
            visit(n, depth + 1)
            out.append("$ cd ..")

    out += ["$ cd /", "$ ls"]
    top = 0
    while dirs[0] < count:
        out_before = len(out)
        dirs[0] += 1
        visit(word() + str(top), 1)
        out.append("$ cd ..")
        top += 1
        assert len(out) > out_before
    total = sum(int(l.split()[0]) for l in out if l[0].isdigit())
    out.insert(2, f"{max(1, used - total)} {word()}.txt")
    return "\n".join(out) + "\n"


def day08(rng, large):
    n = 700 if large else 99
    middle = (n - 1) / 2
    def tree(x, y):
        far = max(abs(x - middle), abs(y - middle)) / middle  # lower at the edges, as in the real ones
        return str(max(0, min(9, int(rng.gauss(7 - 5 * far, 1.5)))))
    return "".join("".join(tree(x, y) for x in range(n)) + "\n" for y in range(n))


def day09(rng, large):
    x = y = 0
    out = []
    for _ in range(150000 if large else 2000):
        ways = [d for d, ok in (("R", x < 400), ("L", x > -400), ("U", y < 400), ("D", y > -400)) if ok]
        d, n = rng.choice(ways), rng.randint(1, 19)
        x += n * ((d == "R") - (d == "L"))
        y += n * ((d == "U") - (d == "D"))
        out.append(f"{d} {n}\n")
    return "".join(out)


def day10(rng, large):
    """The same length always, since the screen has 240 dots."""
    out, cycles, x = [], 0, 1
    while cycles < 238:
        if rng.random() < 0.35:
            out.append("noop")
            cycles += 1
        else:
            to = (cycles + 2) % 40 + rng.randint(-3, 3)
            out.append(f"addx {to - x}")
            x = to
            cycles += 2
    return "\n".join(out + ["noop"] * (240 - cycles)) + "\n"


def day11(rng, large):
    """Monkeys that keep the worry of every item below 2^60 in part 1, as the real ones do."""
    while True:
        primes = [2, 3, 5, 7, 11, 13, 17, 19]
        rng.shuffle(primes)
        ops = [("*", rng.choice((7, 11, 13, 17))), ("*", rng.choice((3, 5, 19))), ("*", "old")] + [("+", k) for k in rng.sample(range(1, 9), 5)]
        rng.shuffle(ops)
        to = [rng.sample([j for j in range(8) if j != i], 2) for i in range(8)]

        def small(k, worry):
            left = 20
            while left and worry < 2**60:
                op, n = ops[k]
                n = worry if n == "old" else n
                worry = (worry * n if op == "*" else worry + n) // 3
                new = to[k][worry % primes[k] != 0]
                left -= new < k
                k = new
            return worry < 2**60
        good = [[w for w in range(50, 100) if small(i, w)] for i in range(8)]
        if all(good):
            break
    out = []
    for i in range(8):
        items = [str(rng.choice(good[i])) for _ in range(rng.randint(20, 60) if large else rng.randint(1, 8))]
        out.append(f"Monkey {i}:\n  Starting items: {', '.join(items)}\n  Operation: new = old {ops[i][0]} {ops[i][1]}\n  Test: divisible by {primes[i]}\n"
                   f"    If true: throw to monkey {to[i][0]}\n    If false: throw to monkey {to[i][1]}\n")
    return "\n".join(out)


def day12(rng, large):
    w, h = (900, 500) if large else (101, 41)
    while True:
        field = [[min(25, max(1, x * 27 // w + rng.choice((0, 0, 0, 0, 1)) + (3 if rng.random() < 0.3 else 0))) if x > 1 else 0 for x in range(w)] for _ in range(h)]
        sy, ey, ex = h // 2, h // 2 + 1, w - 3
        field[sy][0], field[ey][ex] = 0, 25
        todo, seen = deque([(0, sy)]), {(0, sy)}
        while todo:
            x, y = todo.popleft()
            for p, q in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                if 0 <= p < w and 0 <= q < h and (p, q) not in seen and field[q][p] <= field[y][x] + 1:
                    seen.add((p, q))
                    todo.append((p, q))
        if (ex, ey) in seen:
            rows = [[chr(97 + v) for v in row] for row in field]
            rows[sy][0], rows[ey][ex] = "S", "E"
            return "".join("".join(r) + "\n" for r in rows)


def day13(rng, large):
    def some(depth):
        if depth and rng.random() < 0.55:
            return rng.randint(0, 10)
        return [some(depth + 1) for _ in range(rng.randint(0, 5) if depth < 5 else 0)]

    def order(a, b):
        if isinstance(a, int) and isinstance(b, int):
            return a - b
        a, b = [[v] if isinstance(v, int) else v for v in (a, b)]
        return next((d for d in map(order, a, b) if d), len(a) - len(b))

    def close(v):  # nearly the same, so that comparing them takes longer
        if isinstance(v, int):
            return v if rng.random() < 0.97 else rng.randint(0, 10) if rng.random() < 0.5 else [v]
        return [close(x) for x in v] + ([] if rng.random() < 0.95 else [some(4)])
    out = []
    while len(out) < (40000 if large else 150):
        a = some(0)
        b = close(a) if rng.random() < 0.7 else some(0)
        if order(a, b):
            out.append("".join(str(v).replace(" ", "") + "\n" for v in (a, b)))
    return "\n".join(out)


def day14(rng, large):
    deep, out = 480 if large else 170, []
    for _ in range(deep * (2 if large else 1) * 2 // 3):
        y = int(deep * max(rng.random(), rng.random())**0.7) * (deep - 6) // deep + 6
        x = 500 + rng.randint(-y, y) * 9 // 10
        points = [(x, y)]
        for _ in range(rng.randint(1, 4)):
            if rng.random() < 0.5:
                x = max(500 - y, min(500 + y, x + rng.choice((-1, 1)) * rng.randint(1, 8)))
            else:
                y = max(6, min(deep, y + rng.choice((-1, 1)) * rng.randint(1, 6)))
            if points[-1] != (x, y):
                points.append((x, y))
        if len(points) > 1:
            out.append(" -> ".join(f"{x},{y}" for x, y in points))
    return "\n".join(out + [f"500,{deep} -> 503,{deep}"]) + "\n"


def day15(rng, large):
    """Sensors that leave out one place only. One is added wherever another place is left."""
    m, reach = 4000000, 420000 if large else 900000
    px, py = rng.randint(m // 4, 3 * m // 4), rng.randint(m // 4, 3 * m // 4)
    sensors = []

    def add(x, y):
        sensors.append((x, y, min(abs(x - px) + abs(y - py) - 1, reach)))

    def covered(x0, y0, x1, y1):
        return any(max(x - x0, x1 - x) + max(y - y0, y1 - y) <= r for x, y, r in reversed(sensors))

    for a, b in ((1, 1), (1, -1), (-1, 1), (-1, -1)):
        add(px + a * rng.randint(100000, 200000), py + b * rng.randint(100000, 200000))
    todo = [(0, 0, m, m)]
    while todo:
        x0, y0, x1, y1 = todo.pop()
        if x0 > x1 or y0 > y1 or covered(x0, y0, x1, y1) or (x0, y0, x1, y1) == (px, py, px, py):
            continue
        x, y = (x0 + x1) // 2, (y0 + y1) // 2
        while x1 - x0 < reach // 8 and (x, y) != (px, py) and not covered(x, y, x, y):
            a, b = [max(0, min(m, v + rng.randint(-reach // 2, reach // 2))) for v in (x, y)]
            if abs(a - x) + abs(b - y) < min(abs(a - px) + abs(b - py), reach):
                add(a, b)
        todo += [(x0, y0, x, y), (x + 1, y0, x1, y), (x0, y + 1, x, y1), (x + 1, y + 1, x1, y1)]
    out = []
    for x, y, r in sensors:
        a = rng.randint(0, r)
        out.append(f"Sensor at x={x}, y={y}: closest beacon is at x={x + rng.choice((-1, 1)) * a}, y={y + rng.choice((-1, 1)) * (r - a)}\n")
    rng.shuffle(out)
    return "".join(out)


def day16(rng, large):
    """15 valves that matter, with short corridors between them."""
    names = [a + b for a in string.ascii_uppercase for b in string.ascii_uppercase if a + b != "AA"]
    rng.shuffle(names)
    good = [names.pop() for _ in range(15)]
    near = {v: [] for v in good + ["AA"]}

    def join(a, b, steps):
        for _ in range(steps):
            c = names.pop()
            near[c] = []
            near[a].append(c)
            near[c].append(a)
            a = c
        near[a].append(b)
        near[b].append(a)
    for i in range(1, 15):
        join(good[i], good[rng.randrange(max(0, i - 3), i)], rng.randint(1, 2))
    for _ in range(5):
        join(*rng.sample(good, 2), rng.randint(1, 2))
    for v in rng.sample(good, 4):
        join("AA", v, rng.randint(1, 2))
    rate = {v: r for v, r in zip(good, rng.sample(range(3, 26), 15))}
    out = [f"Valve {v} has flow rate={rate.get(v, 0)}; " + ("tunnels lead to valves " if len(n) > 1 else "tunnel leads to valve ") + ", ".join(n) for v, n in near.items()]
    rng.shuffle(out)
    return "\n".join(out) + "\n"


def day17(rng, large):
    return "".join(rng.choices("<>", k=300007 if large else 10091)) + "\n"


def day18(rng, large):
    """A ball with holes."""
    n = 80 if large else 22
    c, r = (n - 1) / 2, n / 2 - 1
    cubes = [(x, y, z) for x in range(n) for y in range(n) for z in range(n)
             if ((x - c)**2 + (y - c)**2 + (z - c)**2)**0.5 + rng.uniform(-2, 1) < r and rng.random() < (0.55 if ((x - c)**2 + (y - c)**2 + (z - c)**2)**0.5 < r - 3 else 0.9)]
    rng.shuffle(cubes)
    return "".join(f"{x},{y},{z}\n" for x, y, z in cubes)


def day19(rng, large):
    return "".join(f"Blueprint {i}: Each ore robot costs {rng.randint(2, 4)} ore. Each clay robot costs {rng.randint(2, 4)} ore. "
                   f"Each obsidian robot costs {rng.randint(2, 4)} ore and {rng.randint(5, 20)} clay. "
                   f"Each geode robot costs {rng.randint(2, 4)} ore and {rng.randint(7, 20)} obsidian.\n" for i in range(1, 31))


def day20(rng, large):
    values = [rng.randint(-9999, 9999) or 1 for _ in range(4999)] + [0]
    rng.shuffle(values)
    return "".join(f"{v}\n" for v in values)


def day21(rng, large):
    """A tree of jobs. humn is used once, and every division is exact, whichever answer humn has."""
    letters = string.ascii_lowercase
    names = [a + b + c + d for a in letters for b in letters for c in letters for d in letters]
    names = [n for n in names if n not in ("root", "humn")]
    rng.shuffle(names)
    out, steps = [], 70

    def add(job, name=None):
        name = name or names.pop()
        out.append(f"{name}: {job}")
        return name

    def leaf():
        v = rng.choice((2, 2, 3, 3, 4, 5, 7, rng.randint(1, 20)))
        return add(v), v

    def tree(leaves):
        """Random jobs, with values below a million."""
        pool = [leaf() for _ in range(leaves)]
        while len(pool) > 1:
            i = rng.randrange(len(pool))
            pool[i], pool[-1] = pool[-1], pool[i]
            a, x = pool.pop()
            i = rng.randrange(len(pool))
            b, y = pool[i]
            ops = [("+", x + y), ("-", x - y)]
            if abs(x * y) < 10**6:
                ops += [("*", x * y)] * 3
            if y and x % y == 0:
                ops += [("/", x // y)] * 3
            ops = [o for o in ops if abs(o[1]) < 10**6] or [("-", x - y) if x * y > 0 else ("+", x + y)]
            op, v = rng.choice(ops)
            pool[i] = add(f"{a} {op} {b}"), v
        return pool[0]

    def constant(v):
        """A name that is worth v, made of numbers of at most four digits."""
        if v < 0:
            return add(f"{add(0)} - {constant(-v)}")
        if v < 10000:
            return add(v)
        return add(f"{add(f'{constant(v // 5000)} * {add(5000)}')} + {add(v % 5000)}")

    v1, v2 = rng.randint(1, 5000), rng.randint(10**11, 10**12)  # humn in part 1 and in part 2
    add(v1, "humn")
    path, budget = "humn", ((200000 if large else 2500) - 60) // 2
    cuts = sorted(rng.sample(range(1, budget), steps - 1))
    for size in [b - a for a, b in zip([0] + cuts, cuts + [budget])]:
        b, y = tree(size)
        ops = [("+", 0), ("-", 0), ("-", 1)]
        if y and max(abs(v1 * y), abs(v2 * y)) < 10**15:
            ops += [("*", 0), ("*", 1)]
        if y and v1 % y == 0 and v2 % y == 0:
            ops += [("/", 0)] * 6
        op, swap = rng.choice(ops)
        path = add(f"{b} {op} {path}" if swap else f"{path} {op} {b}")
        v1, v2 = [{"+": v + y, "*": v * y, "/": v // (y or 1), "-": y - v if swap else v - y}[op] for v in (v1, v2)]
    add(f"{path} + {constant(v2)}", "root")
    rng.shuffle(out)
    return "\n".join(out) + "\n"


def day22(rng, large):
    """The net that all real inputs have: .## / .#. / ##. / #.. with sides of 50."""
    tile = lambda n: "".join("#" if rng.random() < 0.1 else "." for _ in range(n))
    rows = [" " * 50 + tile(100) for _ in range(50)] + [" " * 50 + tile(50) for _ in range(50)] + [tile(100) for _ in range(50)] + [tile(50) for _ in range(50)]
    rows[0] = " " * 50 + "." + rows[0][51:]
    path = "".join(f"{rng.randint(1, 50)}{rng.choice('LR')}" for _ in range(300000 if large else 2000))
    return "\n".join(rows) + "\n\n" + path + str(rng.randint(1, 50)) + "\n"


def day23(rng, large):
    return "".join("".join(rng.choice("#.") for _ in range(74)) + "\n" for _ in range(74))


def day24(rng, large):
    w, h = 120, 35 if large else 25
    rows = ["#." + "#" * w]
    for _ in range(h):
        row = [rng.choice("^v<>") if rng.random() < 0.8 else "." for _ in range(w)]
        for x in (0, w - 1):  # nothing blows into the way in or out
            if row[x] in "^v":
                row[x] = rng.choice("<>")
        rows.append("#" + "".join(row) + "#")
    return "\n".join(rows + ["#" * w + ".#"]) + "\n"


def day25(rng, large):
    first = lambda: rng.choice("12")
    return "".join(first() + "".join(rng.choices("=-012", k=rng.randint(0, 18))) + "\n" for _ in range(400000 if large else 120))


DAYS = {i: globals()[f"day{i:02}"] for i in range(1, 26)}


def make(day, large):
    return DAYS[day](random.Random(day), large)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("day", type=int, choices=DAYS)
    ap.add_argument("--size", choices=["real", "large"], default="large")
    args = ap.parse_args()
    sys.setrecursionlimit(100000)
    sys.stdout.write(make(args.day, args.size == "large"))
