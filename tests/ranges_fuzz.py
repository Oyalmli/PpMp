#!/usr/bin/env python3
"""Checks what src/ranges.c proves about compiled programs.

    python3 tests/ranges_fuzz.py [rounds] [seed]

The programs have loops with counters on the stack and in cells, tables, ifs
that keep an index inside its table, sums, loops that multiply or divide until
they end, conditions put together with & and |, and blocks that call themselves
and each other, some of them up to the 100000 calls that may wait. All have
numbers close to 2^62 and positions close to the ends of the window. Most run
without an error. They are built with -DPPMP_CHECK, with which every place
that leaves out a test looks whether that was right, and once as usual, and have
to do the same as in `ppmp run`. The last line also says how many of the tests
in the C code were left out. PPMP names the ppmp binary to test.
"""
import concurrent.futures
import os
import random
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PPMP = os.environ.get("PPMP", os.path.join(HERE, "..", "ppmp"))
FLAGS = os.environ.get("PPMP_CFLAGS", "-O1")
INPUT = b"3\n-1\n0\n12 7\n5\nword and more\n2\n1\n0\n" * 20

SMALL_MAX = 4611686018427387903
EDGES = [SMALL_MAX, SMALL_MAX - 1, SMALL_MAX // 2, SMALL_MAX // 2 + 1, SMALL_MAX // 3, 2**31, 2**31 - 1, 2**32, 2**40,
         2**51, 2**52, 2**61, 1103515245, 12345, 1000003]
BASES = [0, 0, 100, 1000, 40000, 131072 - 6, 131072, 2**20 - 5, 2**20, 2**21 - 17, 2**21 - 3, 2**21, 2**21 + 5, 2**30 - 4,
         -5, -16384, -16390, -16380, 10**12, 511, 512, 505]


def lit(n):
    return "%d_" % -n if n < 0 else "%d " % n


class Maker:
    """Writes operations that leave the stack as high as it should be."""

    def __init__(self, rng):
        self.rng = rng
        self.names = rng.sample(range(-3, 12), 4) + rng.sample(BASES, 2)  # cells used as variables
        self.tables = [(rng.choice(BASES) + 20, rng.choice([3, 8, 10, 16])) for _ in range(rng.randint(1, 3))]
        self.blocks = 0
        self.loops = 0

    def number(self):
        r = self.rng
        pick = r.random()
        if pick < 0.6:
            return r.randint(-3, 12)
        if pick < 0.75:
            return r.choice([20, 64, 100, 255, 256, 257, 512, 1000, 1009])
        return r.choice([1, 1, 1, -1]) * (r.choice(EDGES) + r.choice([0, 0, 0, 1, -1]))

    def value(self, h, depth=2):
        """Pushes one value. h are on the stack."""
        r = self.rng
        pick = r.random()
        if depth and pick < 0.45:
            a = self.value(h, depth - 1)
            b = self.value(h + 1, depth - 1)
            return a + b + r.choice("+++---**&|~=<>")
        if depth and pick < 0.5:
            return self.value(h, depth - 1) + self.low_bits(h + 1)
        if depth and pick < 0.62:
            a = self.value(h, depth - 1)
            return a + r.choice(["2/", "7%", "3%", "16%", "1000003%", "2147483648%", "10/", "_", "!", "1+", "1-", "256%b$",
                                 "65536/", "0 9g$z$=", "3_%", "3_/", "1+2/", "0 z-", ":*", "u" if r.random() < 0 else "2*"]).replace("0 9g$z$=", "0=")
        if h and pick < 0.8:
            return ":" if h == 1 or r.random() < 0.6 else "o"
        if pick < 0.9:
            return lit(r.choice(self.names)) + "tg"
        if pick < 0.95:
            base, size = r.choice(self.tables)
            return self.index(h, base, size) + "tg"
        return lit(self.number())

    def low_bits(self, h):
        """Changes the value on top in a way that only needs its low bits, as in a
        generator of random numbers or a hash. What comes before that may be large."""
        r = self.rng
        out = lit(r.choice([1, 1, 1, 1, -1]) * r.choice([1103515245, 16843009, 3432918353, 2654435761, 7919, 2**40 + 1, SMALL_MAX, 2**61, 3])) + "*"
        for _ in range(r.choice([0, 1, 1, 2])):
            out += r.choice([lit(12345) + "+", lit(r.choice(EDGES)) + "+", lit(r.choice(EDGES)) + "-", "_", lit(2**15) + "*", "2/", "65536/", "1+3*",
                             lit(r.choice(self.names)) + "tg+", lit(r.choice(self.names)) + "tg*", lit(r.choice(self.names)) + "tg&",
                             lit(r.choice(EDGES)) + "&", lit(r.choice(EDGES)) + "|", ("o" if h > 1 else "3 ") + "+", "~".join([lit(255), ""])])
        k = r.choice([1, 8, 16, 31, 32, 32, 33, 48, 60, 61, 62, 63, 64, 70])
        out += r.choice([lit(2**k) + "%", lit(2**k) + "%", lit(2**k - 1) + "&", lit(2**k - 1) + "&", lit(2**k - 2**(k // 2)) + "&",
                         lit(1431655765) + "&", lit(1000) + "%", lit(2**k) + "/", ":" + lit(2**k) + "%$"])
        return out + r.choice(["", "", "", lit(2**r.choice([1, 8, 16, 24])) + "/", "1000/", "1000%", lit(1023) + "&"])

    def index(self, h, base, size):
        """Pushes a position in a table."""
        r = self.rng
        pick = r.random()
        if h and pick < 0.5:
            return (":" if r.random() < 0.7 or h == 1 else "o") + lit(base + r.choice([0, 0, 0, 1, -1])) + "+"
        if pick < 0.7:
            return self.value(h, 1) + lit(size) + "%" + lit(base) + "+"
        if pick < 0.8:
            return self.value(h, 1) + lit(size) + "%" + lit(r.choice([2, 7, 100, 4096])) + "*" + lit(base) + "+"
        return lit(base + r.randint(0, size))

    def test(self, h):
        """Pushes a flag about a value on the stack or in a cell."""
        r = self.rng
        what = r.choice([":", ":", "o"] if h > 1 else [":"]) if h and r.random() < 0.7 else lit(r.choice(self.names)) + "tg"
        size = r.choice(self.tables)[1]
        other = lit(r.choice([size, size - 1, 0, 1, 5, 10, self.number()])) if r.random() < 0.8 or not h else "o"
        flag = what + other + r.choice("<<<>>=") + r.choice(["", "", "", "!", "!!"])
        return flag if r.random() < 0.9 else what + "0<" + what.replace(":", "o") + other + ">" + "+"

    def statement(self, h, depth):
        """Leaves the stack as it was, though the top value can change."""
        r = self.rng
        pick = r.random()
        if pick < 0.12:
            return self.value(h) + lit(r.choice(self.names)) + "ts"
        if pick < 0.2:
            c = lit(r.choice(self.names))
            return c + "tg" + self.value(h + 1, 1) + r.choice("+++-*") + r.choice(["", "", "%s%%" % lit(1000003)]) + "s"
        if pick < 0.28:
            base, size = r.choice(self.tables)
            return self.value(h, 1) + self.index(h + 1, base, size) + "ts"
        if pick < 0.31:
            # a table of positions or of numbers close to an edge, and its use
            base, size = r.choice(self.tables)
            other, most = r.choice(self.tables)
            put, get = self.index(h, base, size), self.index(h, base, size) + "tg"
            if r.random() < 0.5:
                return put + "t" + lit(r.choice(EDGES + [2**61, SMALL_MAX - 3])) + r.choice(["", "_"]) + "s" + get + \
                    r.choice([lit(r.choice([1, 3, 5, 2**61, SMALL_MAX // 2])) + r.choice("+-*"), ":+", "_", "3*", ":*"]) + lit(self.names[0]) + "ts"
            return put + "t" + lit(other + r.randint(0, most) if r.random() < 0.5 else r.choice(BASES)) + "s" + get + "t" + r.choice(["g1+s", "7s", "g$", "^gvs"])
        if pick < 0.34:
            # a flag whose value changes before it is used, or that is about a cell
            size, c = r.choice(self.tables)[1], lit(r.choice(self.names))
            return self.value(h, 1) + ":%s<z%s%s{%s+t7s}{$};" % (lit(size), r.choice(["", "1+", "5+", "2*"]), r.choice(["z", "z", "o$z"]), lit(self.tables[0][0])) \
                if r.random() < 0.5 else c + "tg%s<%s%s{%stg%s+t7s}?" % (lit(size), r.choice(["", c + "tg3+s", c + "tg2*s"]),
                                                                       r.choice(["", "!", "!!"]), c, lit(self.tables[0][0]))
        if h and pick < 0.42:
            return self.value(h, 1) + r.choice("+++-*") + r.choice(["", "", "1000003%", "2147483648%", "2/"])
        if h > 1 and pick < 0.46:
            return "z" + self.value(h, 1) + r.choice("++-") + "z"
        if depth and pick < 0.62:
            yes, no = self.block(h, depth - 1), self.block(h, depth - 1)
            return self.test(h) + ("{%s}{%s};" % (yes, no) if r.random() < 0.6 else "{%s}?" % yes)
        if depth and self.loops < 5 and pick < 0.86:
            return self.loop(h, depth - 1)
        if pick < 0.88:
            return r.choice(["g1+s", "^g$v", "gv s^", "^^1svv", "2x", "3 100x", "g+s" if h else "", "gJ$" if r.random() < 0.1 else "",
                             "m$", "1jg$1_j", "g:s$" if r.random() < 0.1 else ""]).replace("3 100x", "30x")
        if pick < 0.9:
            return r.choice(['"some long text"%dts' % r.choice([2, 5]), "99999999999999999999 %dts" % r.choice([2, 5]), "n1ts", "cl2ts",
                             '"abc"bz$l2ts', '"abc"65a2ts', '"abc"2h$2ts', "5u3ts"])
        return ""

    def block(self, h, depth):
        return "".join(self.statement(h, depth) for _ in range(self.rng.randint(0, 3)))

    def loop(self, h, depth):
        r = self.rng
        self.loops += 1
        size = r.choice([r.choice(self.tables)[1], r.randint(1, 12), 40])
        kind = r.random()
        first, step = r.choice([0, 0, 1, -2]), r.choice([1, 1, 1, 2, 3])
        # `safe` keeps the counter, which the body can see and also change
        safe = r.random() < 0.8
        body = self.block(h + 1, depth)
        if safe:
            body = ":" + self.block(h + 2, depth) + "$"
        guard = "" if safe else "8%s:900_>{}{$900};" % ""
        if kind < 0.35:
            return "%s[%s%s%d+:%s%s]$" % (lit(first), body, guard, step, lit(size), r.choice(["<", "<", "<", "=!" if step == 1 and safe and size > first else "<"])) \
                if safe else "%d[%s$1-:0>]$" % (size, ":" + body)
        if kind < 0.5:
            return "%d[%s1-:]$" % (size, ":" + self.block(h + 2, depth) + "$")
        if kind < 0.6:
            return "%d[%s1-:0>]$" % (size, ":" + self.block(h + 2, depth) + "$")
        if kind < 0.8:
            # the counter is in a cell that only loops use
            c = lit(30 + self.loops)
            return "%s%sts[%s%stg1+:s%d<]" % (lit(first), c, self.block(h, depth).replace("m$", "") + c + "tg" + self.block(h + 1, depth) + "$", c, size)
        if kind < 0.9:
            c = lit(30 + self.loops)
            return "%d %sts(%s%stg1-s)" % (size, c, self.block(h, depth), c)
        # two of them, of which one sometimes stays behind
        return "0 0[%so%s{z1+z}?1+:%d<]$$" % (self.block(h + 2, depth), "3%" if r.random() < 0.5 else ":1<z$", size)


def recursive(rng):
    m = Maker(rng)
    n, base = rng.randint(1, 9), rng.choice(BASES)
    body = m.block(1, 1)
    return rng.choice([
        "{:%d={$}{:%s:%s+ts%s1+1@};}$0 1@" % (n, "%s" % "", lit(base), ":" + body + "$"),
        "{:%d<{:%s$:%s+tg1+s1+1@}{$};}$%d 1@" % (n, body, lit(base), rng.randint(-2, 3)),
        "{:{:%s$:1-1@+}?}$%d 1@p" % (body, n),
        "{oo<{o%s+tgo%s+tg>{o1+o1@}{oo1-1@};$$}{$$};}$0 %d 1@" % (lit(base), lit(base), n),
        "{:{1-:%s$1@%s*}{$1};}$%d 1@p" % (body, lit(m.number()), n),
        "{:2<{}{:1-1@z2-1@+};}$%d 1@p" % rng.randint(3, 12),
        "{%s}7ts0[:7tg@1+:%d<]$" % (body + "$", n + 2),
        "{%s$1}{%s$2}$$0[:2%%1+@$1+:%d<]$" % (body, m.block(1, 1), n + 2),
    ]) + show(m)


def show(m):
    """Prints what is in the cells."""
    out = "".join("%stgp10w" % lit(c) for c in m.names[:4] + [m.names[4], m.names[5]])
    for base, size in m.tables:
        out += "0[:%s+tgp32w1+:%d<]$10w" % (lit(base - 1), size + 2)
    return out


def sort(rng):
    """Quicksort, whose indexes need more than one range each."""
    n, base = rng.randint(3, 40), rng.choice([0, 100, 2**21 - 45, 2**20 - 30, -20])
    text = ("{oo<{:9000ts:B+tg9001tso:[:B+tg9001tg<{oB+tgoB+tgrB+tsoB+tsz1+z}?1+:9000tg<]$oB+tgoB+tgrB+tsoB+tso1-1@1+z1@}{$$};}$"
            if rng.random() < 0.3 else
            "{oo<{:9000ts:tg9001tso:[:tg9001tg<{ootgotgrtzsotsz1+z}?1+:9000tg<]$ootgotgrtzsotsro1-1@1+z1@}{$$};}$")
    start = "0" if "B" in text else str(max(base, 0))
    text = text.replace("B", lit(base).strip())
    return "%s42 0[z1103515245*12345+2147483648%%zo1000/%d%%o%s+ts1+:%d<]$$%s %d 1@0[:%s+tgp32w1+:%d<]$" % (
        text, rng.choice([5, 1000, 4611686018427387903]), lit(base if "9001ts" in text and start == "0" and base < 0 else int(start)), n,
        start, int(start) + n - 1, lit(int(start)), n)


def k_or_edge(r):
    return r.choice([0, 3, 9, 1000, 2**20, 2**40, 2**50, SMALL_MAX // 100])


class Edges:
    """Values whose ends are known, used where the end just fits or just does not."""

    def __init__(self, rng):
        self.rng = rng
        self.cell = 50
        self.blocks = 0

    def inside(self, end, other):
        """The end, or a value that is not as far, so that the end itself does not fit."""
        r, step = self.rng, 1 if other > end else -1 if other < end else 0
        return end + r.choice([0, 0, step, step, step * r.randint(0, abs(other - end)), -step])

    def use(self, lo, hi):
        """Uses the value on top, which is lo..hi, and leaves it."""
        r = self.rng
        lo, hi, pick = self.inside(lo, hi), self.inside(hi, lo), r.random()
        if pick < 0.2:
            return ":" + lit(SMALL_MAX - hi) + "+600ts"
        if pick < 0.35:
            return ":" + lit(lo + 1) + "-" + lit(SMALL_MAX) + "-" + r.choice(["", "", "_"]) + "600ts"
        if pick < 0.45:
            return ":" + lit(SMALL_MAX // max(hi, 1) + r.choice([0, 0, 1])) + "*600ts"
        if pick < 0.55:
            return lit(-SMALL_MAX + hi) + "o-600ts"
        what, off = r.choice([("tg600ts", 0), ("t7s", 0), ("tg1+s", 0), ("tg_600ts", 0), ("t^g600ts", 1), ("tv7s", -1), ("t3jg600ts", 3), ("t2_j7s", -2)])
        base = r.choice([-16384 - lo, -16384 - lo, 2**21 - 1 - hi, 2**21 - 1 - hi, 2**21 - hi - 9, 2**25 - 1 - hi, 131071 - hi, 131071 - hi, 10**6])
        return ":" + lit(base - off) + "+" + what

    def uses(self, lo, hi):
        return "".join(self.use(lo, hi) for _ in range(self.rng.randint(1, 2)))

    def rounded(self, c):
        """The first multiple of p from b on, or a number close to that, as in a sieve."""
        r = self.rng
        b0, step, many = r.choice([0, 1, 5, 1000, 125000, 2**40, -20]), r.choice([1, 7, 1000]), r.randint(1, 6)
        p0, p1 = r.choice([1, 1, 2, 9]), r.choice([10, 33, 70])
        plus, other = r.choice([-1, -1, -1, -1, 0, -2, 1]), r.choice([0, 0, 0, 0, 1])
        last = r.random() < 0.7
        values = set()
        for i in range(many):
            for p in range(p0, p1):
                x = b0 + i * step + p + plus
                q = x // p if x >= 0 else -(-x // p)
                values.add(q * (p + other) - (b0 + i * step if last else 0))
        first = {0: "", 1: "1+", -1: "1-", -2: "2-"}[plus]
        cell = c + "tg"
        text = r.choice([cell + "o+", ":" + cell + "+"]) + first + "o/" + r.choice(["o%s*", "o%sz*"]) % ("1+" if other else "")
        return "%s[:%sts%s[%s%s%s$1+:%d<]$%s:%s<]$" % (
            lit(b0), c, lit(p0), text, cell + "-" if last else "", self.uses(min(values), max(values)), p1,
            lit(step) + "+", lit(b0 + step * many))

    def source(self):
        """A piece of program that goes through all values from one to another."""
        r = self.rng
        n, step, k = r.choice([3, 5, 8, 16, 33]), r.choice([1, 1, 2, 3]), r.randint(0, 9)
        self.cell += 3
        c, top = lit(self.cell), (n - 1) // step * step
        kind = r.randrange(38)
        if r.random() < 0.06:
            return self.rounded(c)
        if r.random() < 0.2:
            return self.by_factors(c)
        if r.random() < 0.2:
            return self.by_calls(c)
        if r.random() < 0.1:
            return self.by_conditions()
        u = self.uses
        if kind == 0:
            return "%d[%s1-:]$" % (n, u(1, n))
        if kind == 1:
            return "0[%s%d+:%d<]$" % (u(0, top), step, n)
        if kind == 2:
            return "%d[%s1-:%d_>]$" % (k, u(-k, k), k + 1)
        if kind == 3:
            return "%d_[:%d%%%s$1+:%d<]$" % (k, n, u(0, n - 1), 2 * n)
        if kind == 4:
            return "0 %sts[%stg%s1+:%sts%d<]" % (c, c, u(0, n - 1), c, n)
        if kind == 5:
            return "0[:%d%s{%s}?1+:40<]$" % ((n, "<", u(0, n - 1)) if r.random() < 0.5 else (n, ">", u(n + 1, 39)))
        if kind == 6:
            return "0[:%d%s{}{%s};1+:40<]$" % ((n, "<", u(n, 39)) if r.random() < 0.5 else (n, ">", u(0, n)))
        if kind == 7:
            m = r.choice([1, 5, 8, 9, 16, 21])
            values = [x ^ m for x in range(n)]
            return "0[:%d~%s$1+:%d<]$" % (m, u(min(values), r.choice([max(values), 15, 31])), n)
        if kind == 8:
            return "0[:_%s$1+:%d<]$" % (u(-(n - 1), 0), n)
        if kind == 9:
            d = r.choice([2, 3, -2, -3])
            values = [int(x / d) if r.random() < 0.5 else x // d for x in range(-k, n)]
            return "%d_[:%s/%s$1+:%d<]$" % (k, lit(d), u(min(values), max(values)), n)
        if kind == 10:
            d = r.choice([3, 5, -3, -5])
            return "%d_[:%s%%%s$1+:%d<]$" % (k, lit(d), u(r.choice([0, d + 1, d]), r.choice([0, d - 1, -d])), n)
        if kind == 11:
            # through a table
            return "0[:%d+o%s+ts1+:%d<]$0[:%s+tg%s$1+:%d<]$" % (k, c, n, c, u(k, k + n - 1), n)
        if kind == 12:
            # a cell of the table is changed later through another number
            other = r.choice([n + 3, k + n])
            return "0[:o%s+ts1+:3<]$%d %d%%%s+%d zts0[:%s+tg%s$1+:3<]$" % (c, r.randint(0, 9), 3, c, other, c, u(0, other))
        if kind == 13:
            return "{:%s$:%d<{1+%stg@}?}%sts0 %stg@$" % (u(0, n), n, c, c, c)
        if kind == 14:
            return "{%s}%sts0[%stg@1+:%d<]$" % (u(0, n - 1), c, c, n)
        if kind == 15:
            return "%d %d[o%s$z1+z1-:]$$" % (k, n, u(k, k + n - 1))
        if kind == 16:
            # the flag is from before the change
            return "0[::%d<z%d+z{%s}?$1+:40<]$" % (n, step, u(step, n - 1 + step))
        if kind == 17:
            # deeper on the stack than the analysis looks, and back
            deep = r.choice([3, 12, 15, 16, 17, 20])
            return "0[:%s%s%s$1+:%d<]$" % ("1 " * deep, "+" * deep, u(deep, deep + n - 1), n)
        if kind == 18:
            return "0 %sts%d[%stg%d+s%stg%s$1-:]$" % (c, n, c, step, c, u(step, n * step))
        if kind == 19:
            # a cell with a name that is also written through a computed position
            v = r.choice([n + k, k + 1, -n])
            return "%d %sts0[%s:3%%%s+ts1+:3<]$%stg%s$" % (k, c, lit(v), c, c, u(min(v, k), max(v, k)) if r.random() < 0.5 else u(v, v))
        if kind == 20:
            # and one that a block changes
            return "{%d %sts}%d %sts%stg%s$@%stg%s$" % (n, c, k, c, c, u(k, k), c, u(n, n))
        if kind == 23:
            return "%st%s%stg%s$" % (c, r.choice(["N", "N", "C"]), c, u(0, 3))
        if kind == 24:
            # what a block that calls itself leaves
            return "{:{1-%stg@%d+}?}%sts%d %stg@%s$" % (c, step, c, n, c, u(step * n, step * n))
        if kind == 25:
            # a stack whose height is not known
            return "0[:1+:%d<]%d %sts(%s$%stg1-s)" % (n, n + 1, c, u(0, n), c)
        if kind == 26:
            return "30[%du%s$1-:]$" % (n, u(0, n - 1))
        if kind == 27:
            # a counter in the cell of a loop on the tape
            return "%d %sts(%stg%s$%stg1-s)" % (n, c, c, u(1, n), c)
        if kind == 28:
            # MP itself is the counter
            return "%st[m:%s$t%djm%d<]" % (c, u(self.cell, self.cell + top), step, self.cell + n)
        if kind == 29:
            # one of two blocks
            return "{%d}{%d}$0[oo+@%s$1+:2<]$$" % (k, n, u(min(k, n), max(k, n)))
        if kind == 30:
            # a block that moves MP
            at = self.cell + r.choice([-9, 9, 40])
            move = r.choice(["%dt" % at, "%sj" % lit(at - self.cell).strip()])
            if r.random() < 0.7: # called from another block
                return "{%s}72ts{%st72tg@m%s$}@" % (move, c, u(at, at))
            return "{%s}%st@m%s$" % (move, c, u(at, at))
        if kind == 31:
            return "8[%stC%stg%s+600ts1-:]$" % (c, c, lit(SMALL_MAX - 2**20))
        if kind == 32:
            # blocks that call each other, so that a value takes a while to get through
            chain = "{%d+}%sts" % (step, c)
            for i in range(4):
                chain += "{%stg@%d+}%dts" % (lit(self.cell + 100 * i).strip() + " ", step, self.cell + 100 * i + 100)
            return chain + "0[:%dtg@%s$1+:%d<]$" % (self.cell + 400, u(5 * step, 5 * step + n - 1), n)
        if kind == 36:
            # a cell that gets one value on top of another, and at the end of the pass maybe a large one
            return "0[%st1s%ss%stg%s$:3+%s z*%sts1+:%d<]$" % (c, k, c, u(k, k), r.choice(["99999999999999999999", "3"]), c, n)
        if kind == 33:
            return "%d %sts3[%st1x%stg%s$%d %sts1-:]$" % (k, c, c, c, u(0, 0), k, c) if r.random() < 0.5 else \
                "%d %sts3[%stg%s$%st1x1-:]$" % (k, c, c, u(0, k), c)
        if kind == 22:
            # a flag about a cell that has changed since
            if r.random() < 0.6:
                return "0 %sts[%stg%d<%stg%d+s{%stg%s$}?%stg40<]" % (c, c, n, c, step, c, u(step, top + step), c)
            return "0[:%sts%stg%d<%stg%d+s{%stg%s$}?1+:40<]$" % (c, c, n, c, step, c, u(step, n - 1 + step))
        if kind == 37:
            # a flag about a cell that changes places with another one in a loop
            a, b, k = c, lit(self.cell + 1), r.randint(1, 8)
            swap = b + "tg" + a + "tg" + b + "ts" + a + "ts"
            return "%du%sts%du%sts%s%stg%d%s[:{%stg%s$}?%s%s]$" % (
                r.randint(9, 12), a, r.randint(9, 12), b, swap, a, k, "<", a, u(0, k - 1), swap, r.choice(["10u", "10u", "3u"]))
        if kind == 21:
            # two numbers that keep their distance
            return "%d 0[oo-%s$z%d+z%d+:%d<]$$" % (k, u(k, k), step, step, n * step)
        # a cell that is cleared or set to another value in some passes
        return "%d %sts%d[%stg%s$:2%%{%st%s}?1-:]$" % (k, c, n, c, u(0, k), c, r.choice(["1x", "%d_s" % step, "%d s" % (k + 1), "g1+s", "0s"]))

    def by_calls(self, c):
        """Blocks that call themselves, or each other, with all that they get and leave."""
        r, u = self.rng, self.uses
        self.cell += 3
        other, call, call_other = lit(self.cell), c + "tg@", lit(self.cell) + "tg@"
        got, left, kind = set(), set(), r.randrange(8)
        few = lambda values: u(min(values), max(values))
        if kind < 2:
            # two calls, such as for Fibonacci numbers
            end, op, n = r.randint(1, 4), r.choice("+++-*"), r.randint(1, 15)
            i, j, base = r.randint(1, end), r.randint(1, end), r.choice([None, 1, 2, k_or_edge(r)])

            def f(n):
                got.add(n)
                if n < end:
                    return n if base is None else base
                a, b = f(n - i), f(n - j)
                left.add(a + b if op == "+" else a - b if op == "-" else a * b)
                if max(left) > 2**70:
                    raise OverflowError
                return a + b if op == "+" else a - b if op == "-" else a * b

            while True:
                got.clear(), left.clear()
                try:
                    result = f(n)
                    break
                except OverflowError:
                    n -= 1
            return "{:%s$:%d<{%s}{:%d-%sz%d-%s%s%s};}%sts%d %s%s$" % (
                few(got), end, "" if base is None else "$" + lit(base), i, call, j, call, op, few(left) if left else "", c, n, call, u(result, result))
        if kind == 2:
            # two numbers, whose difference counts too
            n, k, apart = r.randint(2, 9), r.randint(0, 9), set()

            def g(n, k):
                got.add(n), apart.add(n - k)
                left.add(1 if n == k or not k else g(n - 1, k) + g(n - 1, k - 1))
                return 1 if n == k or not k else g(n - 1, k) + g(n - 1, k - 1)

            result = g(n, min(n, k))
            return "{oo-%s$o%s$oo=o!%s{$$1}{z1-zoo%srr1-%s+};}%sts%d %d %s%s$" % (
                few(apart), few(got), r.choice("+|"), call, call, c, n, min(n, k), call, few(left))
        if kind == 3:
            # a circle of two
            n, i, j, a, b, end = r.randint(0, 20), r.randint(1, 3), r.randint(1, 3), r.randint(0, 9), r.randint(0, 9), r.randint(0, 3)
            seen, x, turn = (set(), set()), n, 0
            while True:
                seen[turn].add(x)
                if x < end:
                    break
                x, turn = x - (j if turn else i), 1 - turn
            seen[1].add(seen[1].pop() if seen[1] else 0)
            return "{:%s$:%d<{$%d}{%d-%s1+};}%sts{:%s$:%d<{$%d}{%d-%s2+};}%sts%d %sp" % (
                few(seen[0]), end, a, i, call_other, c, few(seen[1]), end, b, j, call, other, n, call)
        if kind == 4:
            # a cell that counts how deep it is
            n = r.randint(0, 12)
            return "{%stg1+s%stg%s$:{1-%s}{$};%stg%s1-%sts}%sts0 %sts%d %s" % (
                other, other, u(1, n + 1), call, other, u(1, n + 1) if r.random() < 0.7 else "", other, c, other, n, call)
        if kind == 5:
            # by a factor, with something to do after each call
            n, d = r.choice([1, 9, 100, 1023, 1024, 99999, SMALL_MAX]), r.choice([2, 3, 10])
            x, digits = n, []
            while x:
                digits.append(x % d)
                x //= d
            sums = [sum(digits[i:]) for i in range(len(digits))]
            return "{:%s$:{:%d%%z%d/%s+%s}?}%sts%d %s%s$" % (u(0, n), d, d, call, u(min(sums), max(sums)), c, n, call, u(sum(digits), sum(digits)))
        if kind == 6:
            # a call for each pass of a loop, which adds up in a cell
            n, m = r.randint(1, 4), r.randint(1, 4)
            return "{:%s$:%d={$%stg1+s}{0[o1+%s1+:%d<]$$};}%sts0 %sts0 %s%stg%s$" % (
                u(0, n), n, other, call, m, c, other, call, other, u(m ** n, m ** n))
        # the last thing it does, so that they do not wait for each other
        n, step = r.choice([5, 40, 63, 64, 65, 66, 200, 150000]), r.randint(1, 3)
        use = u(-step + 1, n) if n <= 200 else "" # with more it would get to the cell of the block
        return "{:%s$:0>{%d-%s}{$};}%sts%d %s" % (use, step, call, c, n, call)

    def by_conditions(self):
        """Conditions put together, and numbers that depend on two others."""
        r, u = self.rng, self.uses
        lo, hi, n = r.randint(-5, 5), r.randint(5, 12), 20
        if r.random() < 0.3:
            # n / b + b
            k, first, last = r.choice([1, 2, 3, 7, 12, 20, 99, 1000, 2**40]), r.randint(1, 4), r.choice([5, 12, 100, 300])
            values = [k // b + b for b in range(first, last)]
            if r.random() < 0.5:
                return "%d[%do/o+%s$1+:%d<]$" % (first, k, u(min(values), max(values)), last)
            x, seen = k // 2 + 1, []
            while True:
                seen.append(x)
                y = (x + k // x) // 2
                if y >= x:
                    break
                x = y
            return "%d[%s%do/o+2/oo>{z$1}{$0};]%s$" % (k // 2 + 1, u(min(seen), max(seen)), k, u(x, x))
        other = r.randint(0, 9)
        below, over = ":%s<" % lit(lo), "o%s>" % lit(hi)
        inside = [":%s<!" % lit(lo) + "o%s>!" % lit(hi) + r.choice("&*"), ":%s>" % lit(lo - 1) + "o%s<" % lit(hi + 1) + r.choice("&*"),
                  below + over + r.choice("|+") + "!", below + "!" + over + "!" + r.choice("&*") + "!!",
                  below + over + r.choice("|+") + "o%d=" % other + r.choice("|+") + "!",
                  ":%d=" % other + "o%s<" % lit(lo) + "|" + over + "o%s=" % lit(hi + 1) + "||!",
                  below + "!" + over + "!&" + "o%d=&" % other]
        test, both = r.choice(inside), None
        if test.endswith("=&"):
            both = (other, other) if lo <= other <= hi else (0, 0)
        yes, no = u(*(both or (lo, hi))), u(-n, n)
        turned = r.random() < 0.5
        return "%d_[%s{%s}{%s};1+:%d<]$" % (n, test + ("!" if turned else ""), no if turned else yes, yes if turned else no, n + 1)

    def by_factors(self, c):
        """Loops that end since a number gets smaller or larger by a factor, or after a few passes."""
        r, u = self.rng, self.uses
        d, start = r.choice([2, 2, 3, 7, 10, 10, 16]), r.choice([1, 9, 10, 99, 100, 255, 1023, 1024, 99999, 2**31, 10**18, SMALL_MAX])
        left, digits = start, []
        while True:
            digits.append(left % d)
            left //= d
            if not left:
                break
        many, kind = len(digits), r.randrange(10)
        if kind == 0:
            # what is left of the number, before and after the division
            return "%d[%s%d/%s:]$" % (start, u(1, start), d, u(0, start // d))
        if kind == 1:
            # the number backwards
            values, back = [], 0
            for x in digits:
                back = back * d + x
                values.append(back)
            if back > SMALL_MAX // 2:
                return "0 %d[zo%d%%1+z$%sz%d/:]$$" % (start, d, u(1, d), d)
            return "0 %d[zo%d%%z%d*+%sz%d/:]$%s$" % (start, d, d, u(min(values), max(values)), d, u(back, back))
        if kind == 2:
            # how many digits there are, and their sum
            total = sum(digits)
            return "0 %d[z%d+%sz%d/:]$%s$0 %d[zo%d%%+%sz%d/:]$%s$" % (start, 3, u(3, 3 * many), d, u(3 * many, 3 * many), start, d, u(0, total), d, u(total, total))
        if kind == 3:
            # the number is in a cell
            return "%d %sts[%stg%s%d/%s%sts%stg]" % (start, c, c, u(1, start), d, u(0, start // d), c, c)
        if kind == 4:
            # doubling until it is large enough
            x, values = 1, [1]
            while x * d < start:
                x *= d
                values.append(x)
            return "1[%s%d*%s:%d<]%s$" % (u(1, values[-1]), d, u(d, values[-1] * d), start, u(values[-1] * d, values[-1] * d))  \
                if values[-1] * d <= SMALL_MAX else "1[%s:%d<{%d*}?:%d<]$" % (u(1, 1), 1, d, 1)
        if kind == 5:
            # a power with a counter
            n = r.randint(1, 60 if d == 2 else 38 if d == 3 else 21 if d == 7 else 18 if d == 10 else 15)
            return "1 %d[z%s%d*%sz1-:]$%s$" % (n, u(1, d ** (n - 1)), d, u(d, d ** n), u(d ** n, d ** n))
        if kind == 6:
            # every number up to one, with its digits
            n = r.choice([9, 10, 11, 40])
            most = max(sum(int(x) for x in str(v)) for v in range(n + 1))
            return "0[0o[zo10%%+%sz10/:]$%s$1+:%d>!]$" % (u(0, most), u(0, most), n)
        if kind == 7:
            # it may leave in the middle
            stop = r.randint(0, d - 1)
            return "%d[%s:%d%%%d={$0}{%d/};:]$" % (start, u(0, start), d, stop, d)
        if kind == 8:
            # numbers below 0 never get to 0 this way, so a counter ends it
            return "%d_ 0[z%d/%sz1+:%d<]$$" % (start, d, u(-((start + d - 1) // d), -1), r.randint(1, 70))
        # two loops, the inner one with what is left in the outer one
        return "%d[:[%s%d/:]$%d/:]$" % (start, u(1, start), d, r.choice([2, 5, 10]))

    def program(self):
        out = "".join(self.source() + "600tgp10w" for _ in range(self.rng.randint(3, 9)))
        if self.rng.random() < 0.15: # the last calls are to numbers below, which may be no blocks
            out += "{1p}70ts%d[70tg@70tg1-s1-:]$" % self.rng.randint(1, 9)
        if self.rng.random() < 0.25: # a block that turns up where another one was, so the program starts over
            half = out.index("600tgp10w") + 9
            out = "{1}73ts" + out[:half] + '{2}"73"i$ts73tg@p10w' + out[half:]
        return out


def make(rng):
    pick = rng.random()
    if pick > 0.6:
        return Edges(rng).program()
    pick /= 0.6
    if pick < 0.2:
        return recursive(rng)
    if pick < 0.27:
        return sort(rng)
    m = Maker(rng)
    out = ""
    for _ in range(rng.randint(2, 6)):
        out += m.statement(0, 3)
    out += "1 " + m.block(1, 2) + "p10w"
    return out + show(m)


def run(cmd, limit=5):
    try:
        done = subprocess.run(cmd, input=INPUT, capture_output=True, timeout=limit)
    except subprocess.TimeoutExpired:
        return None
    return done.stdout, done.stderr, done.returncode


def exits(c):
    return len(re.findall(r"^w\d+:;", c, re.M))


def one(seed):
    text = make(random.Random(seed))
    with tempfile.TemporaryDirectory() as folder:
        path, exe = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t")
        with open(path, "w") as f:
            f.write(text)
        args = ["--seed", "1"]
        want = run([PPMP, "run", path] + args)
        if want is None:
            return "skipped", 0, 0
        for flags in (FLAGS + " -DPPMP_CHECK", FLAGS):
            env = dict(os.environ, PPMP_CFLAGS=flags)
            try:
                built = subprocess.run([PPMP, "build", path, "-o", exe, "--emit-c", exe + ".c", "--no-memory-warnings"],
                                       capture_output=True, env=env, timeout=60)
            except subprocess.TimeoutExpired:
                return "seed %d takes too long to build\n%s" % (seed, text), 0, 0
            if built.returncode:
                return "seed %d does not build\n%s\n%s" % (seed, text, built.stderr.decode()[-2000:]), 0, 0
            got = run([exe] + args)
            if got != want:
                return "seed %d differs with %s\n%s\n  run:   %s\n  build: %s" % (
                    seed, flags, text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got]), 0, 0
        with open(exe + ".c") as f:
            c = f.read()
    sure = len(re.findall(r"\bu_\w+\(", c[c.index("---- the program"):]))
    return "error" if want[2] else "ok", sure, exits(c)


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts, sure, left = {}, 0, 0
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) // 2)) as pool:
        for result, a, b in pool.map(one, range(first, first + rounds)):
            if result not in ("ok", "error", "skipped"):
                print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
            sure, left = sure + a, left + b
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())) + "; %d proofs, %d ways out" % (sure, left))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
