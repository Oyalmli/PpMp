#!/usr/bin/env python3
"""Checks the map (G S A) against a Python dictionary.

    python3 tests/map_fuzz.py [rounds] [seed]

Each round writes a program that stores, reads and adds to keys, which are small
and large numbers and texts, from the stack, from cells and in loops, and works
out what it must print. Every fourth round also runs as a compiled program and
with a trace, which the plain interpreter does. PPMP names the binary to test.
"""
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.environ.get("PPMP", os.path.join(ROOT, "ppmp"))
WORDS = ["a", "pear", "apple", "seven77", "eight888", "a longer text", "a longer text, with more in it", "a longer texT"]


def lit(n):
    return f"{-n}_" if n < 0 else f"{n} "


def of_text(s):
    return int.from_bytes(s.encode(), "little")


def number(rng):
    sign = rng.choice([1, 1, -1])
    return sign * rng.choice([rng.randrange(40), rng.randrange(3000), rng.randrange(1 << 40) << rng.randrange(40),
                              rng.randrange(3000) << 32, (1 << 62) + rng.randrange(-3, 3), rng.randrange(1 << 200),
                              rng.randrange(1 << 64), (7 << 90) + rng.randrange(200)])


def make(rng):
    have, keys, code, want = {}, [], [], []

    def show(v):
        code.append("p10w")
        want.append(str(v))

    def push(k):
        """Code that pushes the key, in one way or another."""
        way = rng.random()
        if way < 0.6:
            return lit(k)
        if way < 0.75:
            return lit(k - 5) + "5+"  # equal to another one, but not the same
        return lit(k) + "s" + rng.choice(["g", "1+$g", "g:$", "^vg"]).replace("1+$", "")

    for _ in range(rng.randrange(20, 500)):
        k = rng.choice(keys) if keys and rng.random() < 0.6 else of_text(rng.choice(WORDS)) if rng.random() < 0.2 else number(rng)
        keys.append(k)
        kind = rng.random()
        if kind < 0.35:
            v = rng.choice([0, 0, 1, number(rng), of_text(rng.choice(WORDS))])
            code.append(lit(v) + push(k) + "S")
            have[k] = v
        elif kind < 0.6:
            code.append(push(k) + "G")
            show(have.get(k, 0))
        elif kind < 0.85:
            v = rng.choice([1, 1, -have.get(k, 0), number(rng)])
            code.append(lit(v) + push(k) + "A")
            have[k] = have.get(k, 0) + v
            show(have[k])
        elif kind < 0.9:  # a row of keys: k+n .. k+1, each with its number or 0
            n, zero = rng.choice([3, 40, 700]), rng.random() < 0.4
            code.append(f"{n}[{'0 ' if zero else ':'}o{lit(k)}+S1-:]$")
            for i in range(1, n + 1):
                have[k + i] = 0 if zero else i
        elif kind < 0.94:  # the same with adding, and the sum of what there was
            n, step = rng.choice([3, 40, 300]), rng.choice([1, 2, 1 << 20, 10 ** 20])
            code.append(f"0 {n}[zo{step}*{lit(k)}+G+z 3o{step}*{lit(k)}+A$ 1-:]$")
            show(sum(have.get(k + i * step, 0) for i in range(1, n + 1)))
            for i in range(1, n + 1):
                have[k + i * step] = have.get(k + i * step, 0) + 3
        elif kind < 0.97:  # words, a byte and a piece at a time
            text = " ".join(rng.choice(WORDS).replace(",", "") for _ in range(rng.randrange(1, 9)))
            code.append(f'"{text} "[32k1zA$:]$')
            for w in text.split(" "):
                have[of_text(w)] = have.get(of_text(w), 0) + 1
                keys.append(of_text(w))
    for k in rng.sample(keys, min(len(keys), 60)):
        code.append(lit(k) + "G")
        show(have.get(k, 0))
    return code, "".join(w + "\n" for w in want)


def one(seed):
    code, want = make(random.Random(seed))
    with tempfile.TemporaryDirectory() as folder:
        path, exe = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t")
        with open(path, "w") as f:
            f.write("\n".join(code) + "\n")
        cmds = [[PPMP, "run", path]]
        if seed % 4 == 0:
            subprocess.run([PPMP, "build", path, "-o", exe, "--no-memory-warnings"], check=True)
            cmds.append([exe])
            cmds.append([PPMP, "run", path, "--trace", os.devnull])  # the plain interpreter
        for cmd in cmds:
            got = subprocess.run(cmd, capture_output=True, text=True)
            if got.stdout != want or got.returncode:
                bad = next((i for i, (a, b) in enumerate(zip(got.stdout.split("\n"), want.split("\n"))) if a != b), "?")
                return f"seed {seed}: {' '.join(cmd[:2])} differs at line {bad} of the output\n{got.stderr[-300:]}"
    return None


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 400
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // 2)) as pool:
        failed = [f for f in pool.map(one, range(first, first + rounds)) if f]
    print("\n".join(failed[:5]) or f"{rounds} rounds agree")
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
