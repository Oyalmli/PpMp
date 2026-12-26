#!/usr/bin/env python3
"""Checks how large the cells of compiled programs are, on random programs.

    python3 tests/cells_fuzz.py [rounds] [seed]

The main tape and the tapes of threads each have cells of 8, 16, 32 or 64 bits, by what
src/ranges.c can show about the numbers in them. These programs store numbers right at
those limits, count up to them and past them, and take numbers from one tape to the other.
The output has to be that of the interpreter. PPMP names the ppmp binary to test. With
PPMP_CFLAGS="-O1 -DPPMP_CHECK" a program stops if a number does not fit in its cell.
"""
import collections
import concurrent.futures
import os
import random
import re
import subprocess
import sys
import tempfile

PPMP = os.environ.get("PPMP", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ppmp"))
LIMITS = [1 << 6, 1 << 7, 1 << 14, 1 << 15, 1 << 30, 1 << 31, 1 << 62]
OWN = 60000   # each thread has cells of its own on the main tape from here on, this many:
WIDE = 800  # more than any loop reaches, since no other thread may change them meanwhile


def at(n):
    return "%d_" % -n if n < 0 else "%d " % n


class Tape:
    """What the program does with the cells of one of the tapes."""

    def __init__(self, rng, thread):
        self.rng, self.thread = rng, thread
        self.limit = rng.choice([LIMITS[0], LIMITS[1], LIMITS[1], *LIMITS])
        self.below = rng.random() < 0.25
        self.cells = [rng.choice([3, 5, 7, 70, 150, 150, 3000, 20000, -5, 1 << 41]) for _ in range(3)]

    def number(self):
        rng = self.rng
        n = rng.choice([1, 2, 50, self.limit - 1, self.limit - 1, self.limit - 2, rng.randrange(self.limit)])
        if rng.random() < 0.04:
            n = self.limit
        return at(-n if self.below and rng.random() < 0.4 else n)

    def cell(self):
        return at(self.rng.choice(self.cells))

    def main(self):
        """A cell of the main tape, where no other thread is."""
        n = self.rng.choice([0, 1, 1, 2, 77, 399])
        return "9tg%d*%d+" % (WIDE, OWN + n) if self.thread else at(OWN + n)

    def times(self):
        """How often a loop counts: up to the limit, or a few times."""
        rng = self.rng
        return rng.choice([3, 10, 100, 126, 127, 128, 200]) if self.limit <= 128 or rng.random() < 0.3 else 3

    def piece(self, depth=1):
        rng, p, q = self.rng, self.cell(), self.cell()
        step = rng.choice(["1+", "1+", "1+", "2+", "%s+" % self.number(), "1-", "3+1-", "1-2+"])
        kind = rng.randrange(17 if depth else 14)
        if kind < 3:
            return "%s%sts" % (self.number(), p)
        if kind < 5:
            return "%stg%s%sts" % (p, step, p) if rng.random() < 0.3 else "%stg%ss" % (p, step)
        if kind == 5:
            return "%d[%stg%ss1-:]$" % (self.times(), p, step)
        if kind == 6:
            return "%d[%stg:%ss$1-:]$" % (self.times(), p, step)
        if kind == 7:  # from one cell to another and back
            return "%d[%stg%sts %stg%s%sts1-:]$" % (self.times(), p, q, q, step, p)
        if kind == 8:
            return "%sR%s%sts" % (self.main(), rng.choice(["", step, "%d%%" % self.limit]), p)
        if kind == 9:
            return "%stg%s%sK" % (p, rng.choice(["", step]), self.main())
        if kind == 10:
            return "%s%sD" % (rng.choice([self.number(), "%stg" % p]), self.main())
        if kind == 11:  # around both tapes
            m = self.main()
            return "%d[%sR%s%sts%stg%sK1-:]$" % (self.times(), m, step, p, p, m)
        if kind == 12:
            return "'both "
        if kind == 13:
            return "%stg%d%%%sts" % (p, self.limit, q)
        row, n = rng.choice([100, 100, 500]), rng.choice([30, 100, 300])
        if kind == 14:
            return "0[:%d*%d%%%so%d+ts1+:%d<]$" % (rng.choice([1, 7, 1000003]), max(2, self.limit - rng.choice([0, 0, 1])),
                                                   "%d-" % (self.limit // 2) if self.below else "", row, n)
        if kind == 15:
            return "0[:%d+%s%so%d+ts1+:%d<]$" % (row, "tg", rng.choice(["1+", "%d~" % rng.randrange(self.limit), "2/"]), rng.choice([row, row + 300]), n)
        return rng.choice(["0[:%d+tgo%s+K1+:%d<]$", "0[:%d+o%s+Rzts1+:%d<]$"]) % (row, self.main(), n)

    def look(self):
        """What is in its cells now."""
        out = '0 0[:100+tgr31*+1000003%z1+:800<]$p" "w' + "".join('%stgp" "w' % at(c) for c in sorted(set(self.cells)))
        return out


def make(rng):
    out, both = [], rng.choice([5, 70, 150])
    out.append("'both{ %dtg%ss }\n" % (both, rng.choice(["1+", "1+", "5+", "1-", "%d%%1+" % rng.choice(LIMITS)])))
    main = Tape(rng, False)
    pieces = lambda tape, n: "".join(tape.piece() for _ in range(rng.randint(0, n)))
    out.append(pieces(main, 4))
    for _ in range(rng.randint(1, 2)):
        thread = Tape(rng, True)
        out.append("\n%d{9ts%s%s}T\n" % (rng.choice([1, 2, 5, 40]), pieces(thread, 6), thread.look()))
        out.append(pieces(main, 3))
    out.append("\n" + main.look())
    out.append('0[:%d+Rp" "w1+:%d<]$ 0[:%d+Rp" "w%d+:%d<]$\n' % (OWN, WIDE, OWN, WIDE + 1, 5 * WIDE))
    text = "".join(out)
    if "'both" not in "".join(out[1:]):
        text = "".join(out[1:])
    return text


def run(cmd, env=None, limit=20):
    try:
        r = subprocess.run(cmd, input=b"", capture_output=True, timeout=limit, env=dict(os.environ, **(env or {})))
    except subprocess.TimeoutExpired:
        return None
    err = b"\n".join(l for l in r.stderr.split(b"\n") if b"warning" not in l)
    return r.stdout, err, r.returncode


def one(seed):
    rng = random.Random(seed)
    text = make(rng)
    with tempfile.TemporaryDirectory() as folder:
        path, program = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t")
        with open(path, "w") as f:
            f.write(text)
        want = run([PPMP, "run", path], {"PPMP_SWITCH": "off"}, limit=10)
        if want is None or want[2]:
            return "error: %s" % (want[1].decode()[-80:] if want else "time"), ""
        built = run([PPMP, "build", path, "-o", program, "--no-memory-warnings", "--emit-c", program + ".c"], limit=120)
        if built is None or built[2] or built[1]:
            return "seed %d was not built\n%s\n%s" % (seed, text, built), "failed"
        with open(program + ".c") as f:
            sizes = re.findall(r"^#define CELLS_(?:MAIN|THREAD) CELLS_KIND\((\d+), (\d)\)", f.read(), re.M)
        for threads in ("1", "4"):
            got = run([program, "--threads", threads])
            if got != want:
                return "seed %d differs with %s threads, cells %s\n%s\n  steps: %s\n  built: %s" % (
                    seed, threads, sizes, text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got]), "failed"
    return "ok", " ".join(bits + ("s" if sign == "1" else "") for bits, sign in sizes)


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 100
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts, sizes = collections.Counter(), collections.Counter()
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for result, kind in pool.map(one, range(first, first + rounds)):
            if kind == "failed":
                if counts["failed"] < 5:
                    print(result, flush=True)
                result = "failed"
            counts[result.split(":")[0]] += 1
            sizes[kind] += kind not in ("", "failed")
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    print("main and thread cells: " + ", ".join("%s %d times" % x for x in sizes.most_common() if x[1]))
    return 1 if counts["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
