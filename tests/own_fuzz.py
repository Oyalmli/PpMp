#!/usr/bin/env python3
"""Checks cells that are C variables in compiled programs, and hold more than small numbers.

    python3 tests/own_fuzz.py [rounds] [seed]

A few cells at fixed positions get numbers of about 64 bits, as in random generators and
hashes, longer ones, negative ones close to -2^127, sums, and texts. All of that is in
loops, ifs, blocks, and threads with cells of their own, and next to a table. The programs
have to do the same as in `ppmp run`. They are built with -DPPMP_CHECK or as usual, and
some with --precompute. The last line says how many cells of each kind there were:
small, a 64-bit word, wide, or any value. PPMP names the ppmp binary to test.
"""
import concurrent.futures
import os
import random
import re
import sys
import subprocess
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ranges_fuzz import FLAGS, PPMP, run

WORD = 2**64 - 1
MASKS = [WORD, WORD, WORD, WORD, 2**63 - 1, 2**62 - 1, 2**62, 2**62 + 5, 2**32 - 1, 2**48 - 1, 255, 1, 0, 2**65 - 1, 2**100 - 1, 2**127 - 1, 2**128 - 1]
MODS = [2**64, 2**64, 2**63, 2**62, 2**61, 2**64 + 1, 2**127, 2**128, 2**61 - 1, 2**64 - 59, 1000003, 7]
FACTORS = [6364136223846793005, 0xBF58476D1CE4E5B9, 0x100000001B3, 5, 1103515245, 2**13, 2**17, 2**23, 2**40, 2**64, 2**63, 3]
EDGES = [2**62 - 1, 2**62, 2**63 - 1, 2**63, 2**64 - 1, 2**64, 2**126, 2**127 - 1, 2**127, 2**127 - 2**64, 2**127 - 2**64 + 1, 2**128, 10**40]
TEXTS = ['"ab"', '"a text of more than 8"', '"12345678"', '"a text of more than sixteen bytes"', '""']


def lit(n):
    return "%d_" % -n if n < 0 else "%d " % n


class Maker:
    def __init__(self, rng):
        self.rng = rng
        self.cells = rng.sample(range(-3, 9), 5)
        # what each of them mostly gets
        self.kind = {c: rng.choice(["word", "word", "word", "wide", "wide", "sum", "text", "low"]) for c in self.cells}
        self.blocks = []
        # A table whose cells may all be 64-bit words, near, far, or on the edge of the window.
        self.mask = rng.choice(["", lit(WORD) + "&", lit(WORD) + "&", lit(2**64) + "%"])
        self.base = rng.choice([100, 100, 100, 4090, 131067, 2**21 - 5, 10**12, -16390])

    def cell(self, kind=None):
        some = [c for c in self.cells if kind is None or self.kind[c] == kind]
        return self.rng.choice(some or self.cells)

    def number(self):
        r = self.rng
        pick = r.random()
        if pick < 0.5:
            return r.randint(-3, 300)
        return r.choice([1, 1, 1, -1]) * (r.choice(EDGES + MASKS + FACTORS) + r.choice([0, 0, 0, 1, -1]))

    def value(self, h, depth):
        """Pushes a number. There are h on the stack."""
        r = self.rng
        pick = r.random()
        if not depth or pick < 0.3:
            pick = r.random()
            if pick < 0.2:
                return self.index(h) + "tg"
            if pick < 0.6:
                return lit(self.cell()) + "tg"
            if h and pick < 0.8:
                return r.choice([":", "o"]) if h > 1 else ":"
            return lit(self.number())
        a = self.value(h, depth - 1)
        if pick < 0.45:
            return a + lit(r.choice(MASKS)) + "&"
        if pick < 0.53:
            return a + lit(r.choice(MODS)) + "%"
        if pick < 0.62:
            return a + lit(r.choice(FACTORS)) + "*" + r.choice(["", lit(WORD) + "&", lit(WORD) + "&", lit(2**64) + "%"])
        if pick < 0.72: # xor with itself moved to the left or right
            return a + ":" + lit(2**r.randint(1, 60)) + r.choice(["/", "/", "*" + lit(WORD) + "&"]) + "~"
        if pick < 0.78:
            return a + lit(2**r.choice([1, 7, 31, 32, 33, 60, 63, 64])) + "/"
        if pick < 0.82:
            return a + r.choice(["_", "!", "7/", "10%", "0<", "1+", "3_*", ":*"])
        return a + self.value(h + 1, depth - 1) + r.choice("+++-*&|~~=<>")

    def index(self, h):
        """Pushes the position of one of the ten cells of the table."""
        i = ":" if h and self.rng.random() < 0.5 else lit(self.rng.randint(0, 9))
        return i + "10%" + lit(self.base) + "+"

    def store(self, h):
        r = self.rng
        c = self.cell()
        kind = self.kind[c] if r.random() < 0.95 else "wide"
        at = lit(c) + "t"
        if kind == "word":
            v = self.value(h, 2) + r.choice([lit(WORD) + "&", lit(WORD) + "&", lit(2**64) + "%", lit(2**32 - 1) + "&", lit(2**62) + "&"])
            if r.random() < 0.4: # an xorshift
                v += ":%s*%s&~:%s/~" % (lit(2**r.randint(1, 30)), lit(WORD), lit(2**r.randint(1, 30)))
        elif kind == "low":
            v = self.value(h, 2) + r.choice([lit(2**62 - 1) + "&", lit(2**48) + "%", "255&"])
        elif kind == "sum":
            v = at + "g" + self.value(h + 1, 1) + "+"
        elif kind == "text":
            v = r.choice(TEXTS + [at + "g" + r.choice(TEXTS) + ",", at + "gb$", at + "g3k$", "65" + at + "ga", at + "gl", self.value(h, 1)])
            if v.endswith("k$"):
                v = r.choice(TEXTS) # cutting a negative one is an error
        else:
            v = self.value(h, 2) + r.choice(["", lit(2**100 - 1) + "&", lit(2**65) + "%", lit(2**63) + "+", lit(2**64 + 1) + "*", lit(2**63) + "~",
                                             lit(2**63) + "-", lit(2**127 - 1) + "&_", lit(2**126) + r.choice("+-*"), lit(2**126) + "_:++"])
        return v + at + "s"

    def statement(self, h, depth):
        """Leaves the stack as it was."""
        r = self.rng
        pick = r.random()
        if pick < 0.55 or not depth:
            return self.store(h)
        if pick < 0.6:
            return self.value(h, 2) + r.choice(["p32w", "255&p32w", "$"])
        if pick < 0.65:
            return lit(self.cell()) + "tg" + r.choice(["p32w", "!p10w"])
        if pick < 0.75: # a table next to the cells
            if r.random() < 0.1:
                return self.index(h) + "t" + r.choice(["x", "P", "^gvs", "g1+%ss" % self.mask, "3s"])
            return self.value(h, 2) + self.mask + self.index(h + 1) + "ts" if r.random() < 0.7 else self.index(h) + "tgp32w"
        if pick < 0.82:
            yes, no = self.body(h, depth - 1), self.body(h, depth - 1)
            test = self.value(h, 1) + r.choice(["", "!", "2%", "0<", lit(2**63) + "<", "%stg=" % lit(self.cell())])
            return test + ("{%s}{%s};" % (yes, no) if r.random() < 0.6 else "{%s}?" % yes)
        if pick < 0.92 and h < 4:
            return "%d[%s1-:]$" % (r.choice([1, 2, 5, 20]), self.body(h + 1, depth - 1).replace("  ", " "))
        if pick < 0.95: # until a cell is 0, which it gets to
            c = lit(self.cell())
            return "%s%s&%sts [%s%stg3/%sts%stg]" % (self.value(h, 1), lit(r.choice([WORD, 2**20])), c, self.store(h), c, c, c)
        if self.blocks:
            return "'%s " % r.choice(self.blocks)
        return self.store(h)

    def body(self, h, depth):
        return " ".join(self.statement(h, depth) for _ in range(self.rng.randint(1, 3)))

    def program(self):
        r = self.rng
        out = ""
        for name in ["one", "two"][: r.randint(0, 2)]:
            out += "'%s{ %s }\n" % (name, self.body(0, 1))
            self.blocks.append(name)
        for _ in range(r.randint(2, 6)):
            out += self.statement(0, 3) + "\n"
        if r.random() < 0.2:
            c, d = lit(self.cells[0]), lit(self.cells[1])
            body = self.body(1, 2).replace("p32w", "$").replace("!p10w", "$")
            out += "%d{ %s %stg %s&o200+K %stg%s&z300+K }T 0[:200+tgp32w:300+tgp10w1+:%d<]$" % ((r.randint(1, 6), body, c, lit(WORD), d, lit(WORD)) + (3,))
        return out + "\n" + "".join("%stgp10w" % lit(c) for c in self.cells) + "0[:%s+tgp32w1+:10<]$" % lit(self.base)


def make(rng):
    return Maker(rng).program()


KINDS = {"tapes of words": r"^#define PPMP_CELL_BITS 64\n#define PPMP_CELL_SIGN 1$", "small": r"^static Val cell_\w+;", "word": r"^static uint64_t cell_\w+;", "wide": r"^static Wide cell_\w+_w;"}


def one(seed):
    rng = random.Random(seed)
    text = make(rng)
    with tempfile.TemporaryDirectory() as folder:
        path, exe = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t")
        with open(path, "w") as f:
            f.write(text)
        limit = ["--seed", "1", "--max-memory", "200M"]
        want = run([PPMP, "run", path] + limit)
        if want is None or b"memory" in want[1]:
            return "skipped", {}
        flags = FLAGS + rng.choice([" -DPPMP_CHECK", " -DPPMP_CHECK", ""])
        more = ["--precompute", str(rng.choice([5, 50, 300, 2000]))] if rng.random() < 0.2 else []
        try:
            built = subprocess.run([PPMP, "build", path, "-o", exe, "--emit-c", exe + ".c", "--no-memory-warnings"] + more,
                                   capture_output=True, env=dict(os.environ, PPMP_CFLAGS=flags), timeout=60)
        except subprocess.TimeoutExpired:
            return "seed %d takes too long to build\n%s" % (seed, text), {}
        if built.returncode:
            return "seed %d does not build\n%s\n%s" % (seed, text, built.stderr.decode()[-2000:]), {}
        got = run([exe] + limit)
        if got != want:
            return "seed %d differs with %s %s\n%s\n  run:   %s\n  build: %s" % (
                seed, flags, more, text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got]), {}
        with open(exe + ".c") as f:
            c = f.read()
    return "error" if want[2] else "ok", {k: len(re.findall(v, c, re.M)) for k, v in KINDS.items()}


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts, kinds = {}, dict.fromkeys(KINDS, 0)
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) // 2)) as pool:
        for result, some in pool.map(one, range(first, first + rounds)):
            if result not in ("ok", "error", "skipped"):
                if counts.get("failed", 0) < 5:
                    print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
            for k in some:
                kinds[k] += some[k]
    kinds["small"] -= kinds["wide"] # one that is wide has a Val as well
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())) + "; cells: " +
          ", ".join("%d %s" % (n, name.replace("small", "small or any")) for name, n in kinds.items()))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
