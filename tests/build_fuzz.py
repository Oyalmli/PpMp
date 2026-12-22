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


def tidy(rng, height, depth):
    """A run of operations that mostly has the values it needs and leaves one
    value more or less than it found, so that much of it can use registers."""
    out = []
    for _ in range(rng.randint(2, 9)):
        pick = rng.random()
        if height < 1 or pick < 0.2:
            out.append(rng.choice(["1 ", "2 ", "3 ", "0 ", "7_", "g", "m", '"ab cd"', '"a long text, over 8"',
                                   "4611686018427387903 ", "99999999999999999999 "]))
            height += 1
        elif pick < 0.45 and height >= 2:
            out.append(rng.choice("+-*<>=~+-<"))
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


def make(rng):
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
