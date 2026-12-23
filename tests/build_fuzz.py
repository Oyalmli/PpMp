#!/usr/bin/env python3
"""Checks that compiled programs do what interpreted ones do.

    python3 tests/build_fuzz.py [rounds] [seed]

Each round makes a random program full of loops, ifs and calls, runs it with
`ppmp run` and as a compiled program, and compares the output, the error
message and the exit code. Several programs are tested at the same time.
Programs that do not stop by themselves within a number of steps are skipped.
PPMP names the ppmp binary to test.
"""
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analysis_fuzz import PPMP, program

INPUT = b"3\n-1\n0\n12 7\n5\nword and more\n2\n1\n0\n"


CELLS = [("0t", 0, 0), ("2t", 0, 0), ("7_t", 0, 0), ("1j", 0, 0), ("2_j", 0, 0), ("J", 0, 0), ("g1+s", 0, 0),
         ("tg", 1, 0), ("tgz2ts", 1, 0), (":tg1+s", 1, 0), ("^^gvvs", 0, 0), ("g+s", 1, -1), ("2x", 0, 0), ("P", 0, 0),
         ("t", 1, -1), ("j", 1, -1), ("m", 0, 1), ("99999999999999999999 s", 0, 0), ("0s", 0, 0),
         ("4611686018427387903 g+s", 0, 0), ("9223372036854775807 t", 0, 0), ("1_s", 0, 0), ("gp", 0, 0)]
TEXTS = [("l", 1, 0), ("b", 1, 1), ("ba", 1, 0), ("65,", 1, 0), ("66a", 1, 0), (",", 2, -1), ("a", 2, -1), ("w", 1, -1),
         ("10w", 0, 0), (":p", 1, 0), ("2h", 1, 1), ("32k", 1, 1), ("i", 1, 1), ("5u", 0, 1), ("c", 0, 1), ("n", 0, 1),
         ("2/", 1, 0), ("2%", 1, 0), ("7%", 1, 0), ("7/", 1, 0), ("3_/", 1, 0), ("3_%", 1, 0), ("0/", 1, 0),
         ("1099511627776 *", 1, 0), ("1099511627776 /", 1, 0), ("1f", 1, -1)]
MAPS = [("G", 1, 0), ("S", 2, -2), ("A", 2, -1), ("7G", 0, 1), ("7S", 1, -1), ("7A", 1, 0), ("5zS", 1, -1), ("1zA", 1, 0), ("0zS", 1, -1),
        (":G+", 1, 0), (":S", 1, -1), ("gG", 0, 1), ("gA", 1, 0), ("oG", 2, 1), ('"a long key, over 8"G', 0, 1), ('"a long key, over 8"A', 1, 0),
        ("99999999999999999999 S", 1, -1), ("99999999999999999999 G", 0, 1), ("4611686018427387903 7A", 0, 1), ('"a long text, over 8"7S', 0, 0)]


def tidy(rng, height, depth):
    """A run of operations that mostly has the values it needs and leaves one
    value more or less than it found, so that much of it can use registers."""
    out = []
    for _ in range(rng.randint(2, 9)):
        pick = rng.random()
        if pick < 0.14:
            # Cells, texts, output and the map: (operations, values needed, change)
            text, needs, change = rng.choice(rng.choices((CELLS, TEXTS, MAPS), (5, 3, 3))[0])
            if needs <= height:
                out.append(text)
                height += change
                continue
        if height < 1 or pick < 0.22:
            out.append(rng.choice(["1 ", "2 ", "3 ", "0 ", "7_", "g", "m", '"ab cd"', '"a long text, over 8"',
                                   "4611686018427387903 ", "99999999999999999999 "]))
            height += 1
        elif pick < 0.45 and height >= 2:
            out.append(rng.choice("+-*<>=&|~+-<"))
            height -= 1
        elif pick < 0.6:
            op = rng.choice([":", ":", "_", "!", "s", "^", "v", "p", "$"] + (["z", "z", "o"] if height > 1 else [])
                            + (["r", "r"] if height > 2 else []))
            out.append(op)
            height += {":": 1, "o": 1, "s": -1, "p": -1, "$": -1}.get(op, 0)
        elif depth and pick < 0.72:
            out.append("%d[%s1-:]$" % (rng.randint(1, 4), level(rng, 0, depth - 1)))
        elif depth and pick < 0.86:
            change = rng.choice([-1, 0, 1]) if height > 1 else rng.choice([0, 1])
            arms = [level(rng, height - 1, depth - 1, change) for _ in "ab"]
            out.append("{%s}{%s};" % tuple(arms))
            height += change - 1
        elif depth and pick < 0.89:
            # A memory loop. What is in it may change its counter, so there is
            # another one that ends the program.
            out.append("9t%ds(%s8tg1+:s9<{}{0 0%%}; 9tg1-:s$)" % (rng.randint(1, 4), level(rng, 0, depth - 1)))
        elif depth and pick < 0.94:
            out.append("{%s}?" % level(rng, height - 1, depth - 1))
            height -= 1
        elif depth:
            change = rng.choice([0, 1])
            out.append("{%s}@" % level(rng, height, depth - 1, change))
            height += change
    return "".join(out), height


def level(rng, height, depth, change=0):
    """The same, ending `change` values higher than it began."""
    text, h = tidy(rng, height, depth)
    more = height + change - h
    return text + "1 " * more + "$" * -more


def recursive(rng):
    """Blocks that call themselves or each other, in last place or not."""
    n, first = rng.randint(0, 9), level(rng, 1, 1)
    return rng.choice([
        "{%s:1<{}{:1-1@z2-1@+};}%d 1@p" % (level(rng, 1, 1), n),
        "{:{1-%s1@}?}%d 1@p" % (first, n),
        "{:{1-%sz1+z1@}{$};}0 %d 1@p" % (level(rng, 2, 1), n),
        "{:{1-%s3@}?}{:{1-1@}?}%d 1@p" % (first, n),
        "{:0>{:1-1@*}{$1};%s}%d 1@p" % (first, n),
        "{:{1-%s1@%s}?}%d 1@p" % (first, level(rng, 1, 1), n),
        "{:{1-1@1@}{$};}%d 1 2 3 4 3o1@ppp" % rng.randint(0, 3),
        "%d{1-%s:1o?}:r z@p" % (n, first),
    ])


def crossing(rng):
    """Loops whose values pass 62 bits and come back, held at different depths."""
    big = ["*", "::**", "3*", "4611686018427387904+", "2305843009213693951*", "9223372036854775807~", "4611686018427387905_&", "9223372036854775807|", "_", "7919*1+"]
    small = ["1000003%", "4611686018427387904/", "4611686018427387904-", ":0<{_}?", "97%", ":4611686018427387903>{$5}?"]

    def body(depth, height):
        out = []
        for _ in range(rng.randint(2, 6)):
            pick = rng.random()
            if pick < 0.3:
                out.append(rng.choice(big[1:]))
            elif pick < 0.55:
                out.append(rng.choice(small))
            elif pick < 0.65 and height > 1:
                out.append("o" + rng.choice("+-*&|~<>="))
            elif pick < 0.75 and height > 1:
                out.append(rng.choice(["z", "oz$", "o+z", "z7+z"]))
            elif pick < 0.85:
                out.append(rng.choice(["g+", ":s", ":p32w", "^", "v", "g~", "g&", "g|", ":l$" if rng.random() < 0.3 else "!", '"a long text here"l+']))
            elif depth:
                inner = body(depth - 1, height + 1)
                out.append(rng.choice(["%d[z%sz1-:]$" % (rng.randint(1, 6), inner), "%d 1[%sz1-zo]$$" % (rng.randint(1, 6), inner),
                                       ":2%%{%s}{%s};" % (body(depth - 1, height), inner), "1@"]))
        return "".join(out)

    return "{%s}$%s %s 1@%s[p32w%s]" % (body(1, 1).replace("1@", ""), rng.choice(["1", "4611686018427387903", "3 5"]),
                                        rng.choice(["7", "99999999999999999999"]), body(3, 1), "1" if rng.random() < 0.7 else "g")


def computed(rng):
    """Blocks called through cells or as arguments. Most do the same to the
    stack, and now and then one does not, or is not a block at all."""
    n, change = rng.randint(2, 4), rng.choice([0, 0, 0, -1, 1])
    out = ""
    for k in range(n):
        odd = rng.random() < 0.1
        block = level(rng, rng.randint(1, 2), 1, rng.choice([-1, 0, 1]) if odd else change)
        out += "9 " if rng.random() < 0.02 else "{%s}" % block
        out += "%d1ts" % (k + 1)
    start = rng.choice(["5 ", "4611686018427387900 ", '"some long text"', "3_"])
    turns = rng.randint(1, 12)
    pick = "%d%%10*11+tg" % n if rng.random() < 0.7 else "%d%%1+z$1+" % n
    use = rng.choice(["@", "o1>{@}{$};", ":0>{{3$}$}{}; @", "{@}1z@$", "z:z$@"])
    pad = "7 " * 14
    return pad + start + rng.choice([
        "%d[1_ts:%s%s1_tg1-:]$" % (turns, pick, use),
        "%d[8ts:%s%s8tg1-:]$" % (turns, pick, use),
        "%d[z:%s%sz1-:]$" % (turns, pick, use),
        "{o@}z11tgz%d@" % (n + 1),
        "{3[1_ts:@1_tg1-:]$}$11tg%d@" % (n + 1),
    ]) + tidy(rng, 3, 1)[0] + "ppp"


def named(rng):
    """Blocks with names: each is put in a cell and called through it, also by
    the others. Now and then a cell gets another block or number later on."""
    n, out = rng.randint(2, 5), "7 " * 8
    for k in range(1, n + 1):
        calls = "".join("%dtg@" % rng.randint(1, k - 1) for _ in range(rng.randint(0, 2))) if k > 1 else ""
        out += "{%s%s}%dts" % (level(rng, 2, 1, rng.choice([0, 0, 0, -1, 1])), calls, k)
    for _ in range(rng.randint(1, 3)):
        out += "%d[8ts%dtg@8tg1-:]$" % (rng.randint(1, 6), rng.randint(1, n))
        if rng.random() < 0.3:
            out += rng.choice(["{1+}%dts", "2 %dts", "0 %dts", '"some long text"%dts', "3%dts", "1tg%dts"]) % rng.randint(1, n)
        if rng.random() < 0.2:
            out += rng.choice(['"some long text"', "4611686018427387900 "])
    return out + "ppp"


def make(rng):
    kind = rng.random()
    if kind < 0.15:
        return named(rng)
    kind = rng.random()
    if kind < 0.2:
        return computed(rng)
    if kind < 0.35:
        return crossing(rng)
    kind = rng.random()
    if kind < 0.35:
        return program(rng)
    if kind < 0.6:
        return recursive(rng) + tidy(rng, 0, 2)[0] + "[p1]"
    return tidy(rng, 0, 3)[0] + rng.choice(["", "[:p32w]"]) + "p" * rng.randint(0, 3)


def run(cmd):
    try:
        done = subprocess.run(cmd, input=INPUT, capture_output=True, timeout=4)
    except subprocess.TimeoutExpired:
        return None
    return done.stdout, done.stderr, done.returncode


def one(seed):
    text = make(random.Random(seed))
    with tempfile.TemporaryDirectory() as folder:
        path, exe = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t")
        with open(path, "w") as f:
            f.write(text)
        args = ["--seed", "1", "--max-memory", "64M"]
        want = run([PPMP, "run", path] + args)
        if want is None or b"memory" in want[1]:
            return "skipped"  # where memory runs out is up to each
        built = subprocess.run([PPMP, "build", path, "-o", exe], capture_output=True)
        if built.returncode:
            return "seed %d does not build\n%s\n%s" % (seed, text, built.stderr.decode()[-2000:])
        got = run([exe] + args)
    if got != want:
        return "seed %d differs\n%s\n  run:   %s\n  build: %s" % (
            seed, text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got])
    return "error" if want[2] else "ok"


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 300
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts = {}
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) - 2)) as pool:
        for result in pool.map(one, range(first, first + rounds)):
            if result not in ("ok", "error", "skipped"):
                print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
