#!/usr/bin/env python3
"""Checks programs that count modulo a number, see ranges_near in src/ranges.h.

    python3 tests/modulo_fuzz.py [rounds] [seed]

Sums, differences and the like of numbers that are below a limit, with % and that limit, or
one that is a little smaller or larger, right after them. The numbers are in rows of cells,
in cells that are variables and on the stack, so that all ways to write a loop get their
share. A compiled program must print the same as the interpreter. PPMP names the ppmp binary
to test, and PPMP_CFLAGS=-DPPMP_CHECK makes the program itself look at each proof.
"""
import concurrent.futures
import os
import random
import re
import subprocess
import sys
import tempfile

PPMP = os.path.abspath(os.environ.get("PPMP", "./ppmp"))
LIMITS = [1, 2, 3, 7, 10, 60, 64, 97, 100, 127, 128, 129, 251, 256, 1000, 16381, 32749, 65521, 1000003, 1000000007, 2**31 - 1, 2**31, 2**32 - 5, 2**61 - 1, 2**62 - 57]


class Maker:
    def __init__(self, rng):
        self.rng = rng
        self.limit = rng.choice(LIMITS)
        self.length = rng.choice([1, 3, 20, 90, 200])
        self.rows = [1000 + 300 * k for k in range(rng.randint(1, 3))]

    def by(self):
        """A limit to take the rest by. It is mostly the one of all numbers."""
        rng = self.rng
        n = self.limit if rng.random() < 0.8 else max(1, self.limit + rng.choice([-1, 1, 2, -2, self.limit, -(self.limit // 2)]))
        return f"{min(n, 2**62 - 1)}%"

    def leaf(self, over):
        """Pushes a number. The i is under `over` values."""
        rng = self.rng
        i = {0: ":", 1: "o"}.get(over)
        pick = rng.random()
        if i and pick < 0.65:
            at = rng.choice(self.rows) + rng.choice([0, 0, 0, 1, -1, 2])
            return f"{i}{at}+tg" if rng.random() < 0.9 else f"{i}7*{self.length}%{at}+tg"
        if pick < 0.8:
            return rng.choice(["1tg", "2tg"])
        if i and pick < 0.9:
            return i + self.by()
        return f"{rng.choice([0, 1, 1, 2, self.limit - 1, self.limit])} "

    def value(self):
        rng = self.rng
        out = self.leaf(0)
        for _ in range(rng.choice([1, 1, 1, 2, 3])):
            pick = rng.random()
            if pick < 0.45:
                out += self.leaf(1) + "+"
            elif pick < 0.7:
                out += self.leaf(1) + "-"
            else:
                out += rng.choice(["_", "2*", "1+", "1-", f"{self.limit}+", f"{self.limit}-", f"{self.limit}z-", "2/", "3*", "1&", ":0<{_}?", ":5>{1-}?"])
            if rng.random() < 0.75:
                out += self.by()
        return out + (self.by() if rng.random() < 0.9 else "")

    def body(self):
        rng, out = self.rng, ""
        for _ in range(rng.choice([1, 1, 2])):
            pick = rng.random()
            if pick < 0.55:
                out += self.value() + f"o{rng.choice(self.rows)}+ts"
            elif pick < 0.75:
                out += self.value() + rng.choice(["1ts", "2ts"])
            elif pick < 0.85:
                out += self.leaf(0) + rng.choice(["", f"{self.limit // 2}>"]) + "{" + self.value() + f"o{rng.choice(self.rows)}+ts" + "}?"
            else:  # the sum under the i
                out += "z" + rng.choice(["1tg", "2tg", "1 "]) + rng.choice("+-") + self.by() + "z"
        return out

    def program(self):
        rng, n = self.rng, self.length
        out = f"{rng.randrange(self.limit)} 1ts{rng.randrange(self.limit)} 2ts\n"
        for row in self.rows:
            out += f"0[:{rng.choice([1, 7919, 104729])}*{rng.randint(0, 9)}+{self.limit}%o{row}+ts1+:{n}<]$\n"
        for _ in range(rng.randint(1, 5)):
            times = rng.choice([1, 1, 3])
            loop = f"0 0[{self.body()}1+:{n}<]$p32w" if rng.random() < 0.7 else f"0 {n}[{self.body()}1-:]$p32w"
            out += (f"{times}[{loop}1-:]$" if times > 1 else loop) + "1tgp32w2tgp10w\n"
        for row in self.rows:
            out += f"0 0[:{row}+tgr31*+1000000007%z1+:{n}<]$p10w\n"
        return out


def check(seed):
    code = Maker(random.Random(seed)).program()
    with tempfile.TemporaryDirectory() as tmp:
        file = os.path.join(tmp, "t.ppmp")
        with open(file, "w") as f:
            f.write(code)
        run = subprocess.run([PPMP, "run", file], capture_output=True, timeout=60)
        subprocess.run([PPMP, "build", file, "-o", file + ".x", "--no-memory-warnings"], check=True, capture_output=True, timeout=120)
        built = subprocess.run([file + ".x"], capture_output=True, timeout=60)
        subprocess.run([PPMP, "build", file, "-o", os.devnull, "--emit-c", file + ".c", "--no-memory-warnings"], capture_output=True, timeout=120)
        near = len(re.findall(r"[fbw]_mod_(?:below|above|both)\(|>= \d+ \? \(WLane\)|< 0 \? \(WLane\)", open(file + ".c").read().split("ppmp_file[]", 1)[1])) if os.path.exists(file + ".c") else 0
    same = (run.returncode, run.stdout) == (built.returncode, built.stdout)
    return seed, same, near, run.returncode == 0, code, run, built


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 100
    first = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(10**6)
    bad = near = ok = 0
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for seed, same, found, fine, code, run, built in pool.map(check, range(first, first + rounds)):
            near += found
            ok += fine
            if not same:
                bad += 1
                print(f"seed {seed} differs\n{code}\n  run:   {run.returncode} {run.stdout[-300:]} {run.stderr[-300:]}\n  build: {built.returncode} {built.stdout[-300:]} {built.stderr[-300:]}")
    print(f"{rounds - bad} the same, {bad} not; {ok} without an error; {near} remainders without a division")
    sys.exit(bad > 0)


if __name__ == "__main__":
    main()
