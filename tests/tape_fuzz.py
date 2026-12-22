#!/usr/bin/env python3
"""Checks the tape against a Python dictionary.

    python3 tests/tape_fuzz.py [rounds] [seed]

Each round writes a program that stores, reads and clears cells, alone and in
long runs, close to cell 0, far away and at the ends of the tape, and works
out what it must print. PPMP names the ppmp binary to test.
"""
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.environ.get("PPMP", os.path.join(ROOT, "ppmp"))
LOW, HIGH = -(1 << 63), (1 << 63) - 1


def lit(n):
    return f"{-n}_" if n < 0 else f"{n} "


def position(rng, spots, stretches):
    if stretches and rng.random() < 0.95:
        return rng.choice(stretches) + rng.randrange(32)
    kind = rng.randrange(6)
    if kind == 0 and spots:
        p = rng.choice(spots) + rng.randrange(-40, 41)
    elif kind == 1:
        p = rng.randrange(-300, 300)
    elif kind == 2:  # the edges of a page and of the tables, for any size
        p = rng.choice([1, -1]) * (1 << rng.randrange(3, 21)) + rng.randrange(-2, 3)
    elif kind == 3:
        p = rng.randrange(-5000, 100000)
    elif kind == 4:
        p = rng.choice([1, -1]) * rng.randrange(1 << 40)
    else:
        p = rng.choice([LOW + rng.randrange(100), HIGH - rng.randrange(100)])
    p = max(LOW, min(HIGH, p))
    spots.append(p)
    return p


def make(rng):
    cells, spots, code, want = {}, [], [], []
    # Some programs keep to a few stretches of 32 cells far away, so that those
    # are filled, emptied and used again many times.
    stretches = [rng.randrange(1 << 40) << 5 for _ in range(rng.randrange(2, 8))] if rng.random() < 0.4 else []

    def read(p):
        code.append(f"{lit(p)}tgp 10w")
        want.append(str(cells.get(p, 0)))

    for _ in range(rng.randrange(20, 200) * (4 if stretches else 1)):
        p, kind = position(rng, spots, stretches), rng.random()
        if kind < 0.4:
            v = rng.choice([0, 0, 1, -7, 1 << 62, 1 << 70, rng.randrange(1000)])
            code.append(f"{lit(v)}{lit(p)}ts")
            cells[p] = v
        elif kind < 0.6:
            read(p)
        elif kind < 0.75:  # store n, n-1 .. 1 (or 0 in all) in a row of cells
            n = rng.choice([3, 3, 9, 32] if stretches else [3, 40, 700, 6000, 6000, 90000])
            if p + n > HIGH:
                continue
            zero = rng.random() < 0.3
            code.append(f"{lit(p)}t {n}[{'0' if zero else ':'}s^1-:]$")
            for i in range(n):
                cells[p + i] = 0 if zero else n - i
            spots.append(p + n)
        else:
            n = rng.choice([1, -1]) * rng.choice([1, 5, 32, 64] if stretches else [0, 1, 5, 64, 1000, 50000, 300000, 1 << 45, 1 << 80])
            code.append(f"{lit(p)}t {lit(n)}x")
            first, last = (p, p + n - 1) if n > 0 else (p + n + 1, p)
            if n:
                for q in [q for q in cells if first <= q <= last]:
                    del cells[q]
    for p in rng.sample(sorted(cells), min(len(cells), 300)) + spots[-50:]:
        read(p)
    return "\n".join(code) + "\n", "".join(w + "\n" for w in want)


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 300
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "t.ppmp")
        for seed in range(first, first + rounds):
            text, want = make(random.Random(seed))
            with open(path, "w") as f:
                f.write(text)
            done = subprocess.run([PPMP, "run", path], capture_output=True, timeout=60)
            if done.returncode or done.stdout.decode() != want:
                keep = os.path.join(tempfile.gettempdir(), "tape_fuzz.ppmp")
                with open(keep, "w") as f:
                    f.write(text)
                sys.exit(f"seed {seed} failed, see {keep}\n{done.stderr.decode()}")
    print(f"{rounds} rounds passed")


if __name__ == "__main__":
    main()
