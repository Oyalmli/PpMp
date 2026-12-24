#!/usr/bin/env python3
"""Checks that threads do the same everywhere, on random programs.

    python3 tests/threads_fuzz.py [rounds] [seed]

The step-by-step interpreter runs the threads of a `T` one after another. The fast one
has to do the same, and so has a compiled program that runs them on 1, 3 or all cores,
or takes over somewhere on the way. In these programs no thread uses a cell of the main
tape that another one changes, other than with D, so there is only one right output.
PPMP names the ppmp binary to test, and PPMP_CFLAGS=-O1 -DPPMP_CHECK also checks what
the compiler has proven.
"""
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from build_fuzz import tidy

PPMP = os.environ.get("PPMP", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ppmp"))

ROW = 900  # cells
LARGE = ["9223372036854775807", "4611686018427387904", "99999999999999999999999", '"a rather long text"']


def number(rng):
    return rng.choice(["0", "1", "2", "3", "7", "8", "255", "256", "1000", "70000", "3000000000", "4611686018427387903"])


def value(rng, large=0.15):
    pick = rng.random()
    if pick < large:
        return rng.choice(LARGE) + ("_" if rng.random() < 0.3 else "")
    if pick < 0.3:
        return number(rng) + "_"
    return number(rng) + " "


class Places:
    """Where the program has what: cells that nobody changes, cells that are added to, and
    some for each thread."""

    def __init__(self, rng):
        self.pick(rng)
        while self.overlap():
            self.pick(rng)

    def overlap(self):
        """With 3000 threads some reach far, and then a result depends on who is first."""
        all = sorted([(self.fixed, 8), (self.sums, 6), (self.own, 3000 * self.wide), (self.mine, 3008 * 8),
                      (self.row, ROW)])
        return any(a + n > b for (a, n), (b, _) in zip(all, all[1:]))

    def pick(self, rng):
        self.fixed = rng.choice([0, 100, 100, 5000, 200000, 1 << 40, -300])
        self.sums = rng.choice([64, 1000, 1000, 131000, 3000000, 1 << 41, -20])
        self.own = rng.choice([2000, 2000, 40000, 131072 - 16384, 400000, 1 << 42, -4000])
        self.wide = rng.choice([1, 4, 4, 32])
        self.mine = rng.choice([15000, 15000, 60000, 230000, 1 << 43])
        self.row = rng.choice([100000, 500000, 131072 - 900, 1 << 44])
        self.large = rng.choice([0, 0, 0, 0.1, 0.4])
        self.small = rng.random() < 0.3  # all numbers fit in a small cell


def at(n):
    return "%d_" % -n if n < 0 else "%d " % n


def amount(rng, places):
    if places.small:
        return "%d " % rng.randint(0, 50)
    return value(rng, places.large)


def back_and_forth(rng, places):
    """Adds to some cells that only this thread uses, stores in them and reads them, in any
    order. What is added waits in the worker, with one place for all cells 64 apart, so
    most of these are 3008 = 47 * 64 apart."""
    out = ""
    for _ in range(rng.randint(2, 6)):
        cell = "9000tg%s+" % at(places.mine + 3008 * rng.choice([0, 0, 0, 1, 2, 3]) + rng.choice([0, 0, 0, 3008 * 4]))
        pick = rng.random()
        if pick < 0.55:
            out += "%s %sD " % (amount(rng, places), cell)
        elif pick < 0.7:
            out += "%s %sK " % (amount(rng, places), cell)
        elif pick < 0.8:
            out += "%d[%s %sD 1-:]$" % (rng.randint(1, 9), "1 " if places.small else amount(rng, places), cell)
        else:
            out += "%sRp" % cell
    return out + "%sRp0t" % cell


def side_by_side(rng, places, times=0):
    """The first 24 threads go along the same row at the same time. Each cell belongs to one
    of them, and only that one changes it, so no other may write there: not even what it has
    just found, since that can be old by then."""
    row, n = at(places.row), rng.choice([100, 600, ROW, ROW])
    add = lambda: "%d " % rng.randint(0, 20) if places.small or rng.random() < 0.8 else amount(rng, places)
    change = rng.choice([":%s+R%s+o%s+K" % (row, add(), row), "%so%s+K" % (add(), row), ":%s+Rr:rz+o%s+K" % (row, row),
                         ":%s+R%s+1000%%o%s+K 1o%s+K" % (row, add(), row, row)])
    other = rng.choice(["", "", "", ":%s+R$" % row, "1 5D", "5tg1+5ts"])
    whose = rng.choice([":24%9000tg=", "9000tgo24%=", ":24%9000tg-!"])
    if rng.random() < 0.2:
        loop = "9000tg[%s 24+:%d<]$" % (change, n)
    elif rng.random() < 0.5 or other:
        loop = "0[%s{%s}{%s};1+:%d<]$" % (whose, change, other, n)
    else:
        loop = "0[%s{%s}?1+:%d<]$" % (whose, change, n)
    loop = "%d[%s1-:]$" % (times, loop) if times else loop * rng.choice([1, 1, 2, 4])
    return "9000tg24<{%s}?0t" % loop


def piece(rng, places, depth=1):
    """One thing that a thread does. Its number is in cell 0, and it may use cells 1 to 9."""
    if rng.random() < 0.12:
        return back_and_forth(rng, places)
    if rng.random() < 0.08:
        return side_by_side(rng, places)
    kind = rng.random()
    if kind < 0.16:
        return "%s %d 0tg*%s+%d+K " % (
            amount(rng, places), places.wide, at(places.own), rng.randrange(places.wide))
    if kind < 0.30:
        return "%s %sD " % (amount(rng, places), at(places.sums + rng.randrange(4)))
    if kind < 0.42:
        return "%s%d%s+R%s" % (rng.choice(["0tg", "5tg", "0tg3*", "13 "]), 8, "%" + at(places.fixed),
                              rng.choice(["$", "$", "p ", ":p$", "%s D " % at(places.sums).strip() if not places.small else "$"]))
    if kind < 0.50:
        return rng.choice(['"%s"w ' % rng.choice("abcdef"), "0tgp ", '" "w', "%du %sD " % (rng.randint(1, 50), at(places.sums + 5)), "100u p "])
    if kind < 0.58:
        c = rng.randint(1, 9)
        return rng.choice(["%dtg1+s" % c, "0tg%dts" % c, "%dtgp" % c, "%s %dts%dtg$" % (amount(rng, places), c, c)])
    if kind < 0.66:
        return "%d[%s1-:]$" % (
            rng.randint(1, 30), rng.choice(["", "%d 3tg+3ts" % rng.randint(0, 3), "1 %sD " % at(places.sums + 1), ":%d+t1sg$" % rng.choice([20, 3000, 200000])]))
    if kind < 0.72:
        return rng.choice(["0tg:SG$", "5 7A$", '1"key"A$', '"key"Gp', "7Gp"])
    if kind < 0.80 and depth:
        a, b = "".join(piece(rng, places, 0) for _ in range(2)), piece(rng, places, 0)
        return rng.choice(["0tg2%%{%s}?" % a, "0tg3%%{%s}{%s};" % (a, b), "{%s}@" % a, "{%s}5ts5tg@0 5ts" % a, "0tg4<{%s}?" % b])
    if kind < 0.84:
        return rng.choice(["{:{1-1@1+}?}$", "0tg{:{1-%s}?}%s" % ("", "@$"), '5_"abs n"I$'])
    if kind < 0.86:
        return "8t%d x" % rng.randint(1, 5)
    if kind < 0.93:
        return tidy(rng, rng.randint(0, 2), 1)[0]
    return rng.choice(["", " ", "m$", "0tg", "0tg$"])


def body(rng, places):
    text = "0ts" + "".join(piece(rng, places) for _ in range(rng.randint(1, 7)))
    pick = rng.random()
    if pick < 0.12:
        text += rng.choice(["0tg%d={1 0/}?", "0tg%d={+}?", '"x"w0tg%d={n$}?', "0tg%d>{1 1{}T}?", "0tg%d={1_w}?"]) % rng.randint(0, 20)
        if rng.random() < 0.3:  # those after it would never end
            text += "0tg%d>{[1]}?" % rng.randint(20, 25)
    if rng.random() < 0.2:
        text = "0ts" + text[3:] * 2
    if rng.random() < 0.25:
        text += "0tgp" + rng.choice(["", '" "w'])
    return ":9000ts" + text  # back_and_forth needs the number even if something has changed cell 0


def make(rng):
    places = Places(rng)
    out = []
    for i in range(8):
        if rng.random() < 0.8:
            out.append("%s%sts" % (amount(rng, places) if not places.large else value(rng, 0.3), " " + at(places.fixed + i)))
    for i in range(4):
        if rng.random() < 0.3:
            out.append("%s %s%s" % (amount(rng, places), at(places.sums + i), rng.choice(["ts", "K ", "D "])))
    if rng.random() < 0.3:
        out.append("0t")
    if rng.random() < 0.2:
        out.append("7 8 ")
    names = 0
    for _ in range(rng.randint(1, 3)):
        n = rng.choice([0, 1, 2, 3, 5, 8, 13, 24, 40, 100, 1000]) if rng.random() < 0.9 else 3000
        count = rng.choice(["%d" % n] * 6 + ["%d_" % n, "%du" % max(n, 1)])
        text = body(rng, places)
        if rng.random() < 0.05:  # long enough for the threads to meet
            count, text = "24", ":9000ts0ts" + side_by_side(rng, places, 40)
        kind = rng.random()
        if kind < 0.7:
            out.append("%s{%s}T " % (count, text))
        elif kind < 0.85:
            names += 1
            out.append("'f%d{%s}%s{'f%d}T " % (names, text, count, names))
        else:
            out.append("0[%s{%s}T 1+:%d<]$" % (count, text, rng.randint(1, 4)))
        if rng.random() < 0.3:
            out.append(rng.choice(["0t", "gp", "mp", '"-"w', "%sgp" % at(places.sums), "9u p", "%s" % tidy(rng, 0, 1)[0]]))
    for first, count in ((places.sums, 6), (places.own, 24 * places.wide), (places.fixed, 8)):
        way = rng.choice(["R", "tg"])
        out.append('0[:%s+%sp" "w1+:%d<]$' % (at(first), way, min(count, 100)))
    out.append('0[:%s+Rp" "w1+:%d<]$' % (at(places.row), ROW))
    out.append(rng.choice(["mp", "9u p", '"key"Gp', "5tgp", ""]))
    return "\n".join(out) + "\n"


def run(cmd, env=None, limit=20):
    try:
        r = subprocess.run(cmd, input=b"5 6\n", capture_output=True, timeout=limit, env=dict(os.environ, **(env or {})))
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
        args = ["run", path, "--seed", str(seed)]
        want = run([PPMP] + args + ["--trace", os.devnull], limit=10)
        if want is None:
            return "skipped"
        ways = [("fast", [PPMP] + args, {"PPMP_SWITCH": "off"})]
        built = run([PPMP, "build", path, "-o", program, "--no-memory-warnings"], limit=120)
        if built is None or built[2] or built[1]:
            return "seed %d was not built\n%s\n%s" % (seed, text, built)
        for threads in ("1", "3", "12"):
            ways.append((threads + " threads", [program, "--seed", str(seed), "--threads", threads], None))
        ways.append(("take-over", [PPMP] + args, {"PPMP_SWITCH": str(rng.randint(0, 3000))}))
        for name, cmd, env in ways:
            got = run(cmd, env)
            if got != want:
                return "seed %d differs with %s\n%s\n  steps: %s\n  %s: %s" % (
                    seed, name, text, [str(x)[-300:] for x in want], name, got and [str(x)[-300:] for x in got])
    return "error" if want[2] else "ok"


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 100
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts = {}
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for result in pool.map(one, range(first, first + rounds)):
            if result not in ("ok", "error", "skipped"):
                if counts.get("failed", 0) < 5:
                    print(result, flush=True)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
