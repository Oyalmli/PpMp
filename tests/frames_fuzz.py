#!/usr/bin/env python3
"""Checks functions that use cells around MP, and ifs around ifs, in compiled
programs against interpreted ones.

    python3 tests/frames_fuzz.py [rounds] [seed]

A compiled function looks once whether all the cells it uses around MP are in the
window (src/emit_mp.h). So the functions here call themselves with MP further up
or down, close to where the window ends, and some store long numbers and texts.
"""
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import calls_fuzz

# Cell 0, both ends of what the window always may have, and what it may get to.
PLACES = [0, 0, 3, 100, 100, 1000, 131072, 131072, 200000, 2097152, 2097152, 5000000, -16384, -16384, -20000]


def number(n):
    return "%d_" % -n if n < 0 else "%d " % n


def goto(rng, at, to):
    """Moves MP by a number that the compiler can see, most of the time."""
    by = to - at
    if not by:
        return rng.choice(["", "", "", "^v"])
    if abs(by) < 4 and rng.random() < 0.5:
        return ("^" if by > 0 else "v") * abs(by)
    if rng.random() < 0.06:
        return "m%s+t" % number(by)
    return number(by) + "j"


def function(rng, n, known):
    """Block n, which takes a count, leaves a number, and has MP where it was."""
    size, up = rng.randint(1, 7), rng.random() < 0.7
    low = 0 if up else 1 - size
    cell = lambda: low + rng.randrange(size)
    frame = rng.choice([size, size, size, size + 2, max(1, size - 1)]) * (1 if up else -1)
    out, at = "", 0

    def go(to):
        nonlocal at
        text, at = goto(rng, at, to), to
        return text

    def step(calls):
        nonlocal at
        pick = rng.random()
        if pick < 0.45:
            text = go(cell()) + "g" + go(cell()) + "g" + rng.choice(["+", "-", "*1000003%", "o<", "+3/", "~"])
            return text + go(cell()) + "s"
        if pick < 0.55:
            return go(cell()) + rng.choice(["5s", "0s", "g1+s", "mg+s", '"a text over 8"s', "99999999999999999999s", "g:*s"][:7 if rng.random() < 0.2 else 4])
        if pick < 0.65:
            # a loop that comes back to where it begins
            here, text = at, "%d[" % rng.randint(1, 4)
            text += go(cell()) + "g" + go(cell()) + "s" + go(here)
            return text + "1-:]$"
        if pick < 0.75:
            here = at
            text = go(cell()) + "g%d<{" % rng.randint(0, 9)
            back = at
            text += go(cell()) + "g1+s" + go(back if rng.random() < 0.9 else here)
            text += "}?" if at == back else "}{%s};" % goto(rng, back, at)
            return text
        if not calls:
            return go(cell()) + "g" + go(cell()) + "s"
        text = go(0) + "g1-" + go(frame) + "%d@" % rng.choice(known + [n, n])
        return text + go(cell()) + "s"

    out = "s"
    for _ in range(rng.randint(1, 5)):
        out += step(False)
    again = ""
    keep = at
    # the count must be there for the calls, so nothing stores in cell 0 before
    at = 0
    for _ in range(rng.randint(1, 2)):
        again += step(True)
    again += go(cell()) + "g" + go(0)
    at = keep
    # The count goes on in a cell of its own below or above the others.
    first = ":0>{:"
    own = -1 if up else 1
    save = number(own) + "js" + number(-own) + "j"
    again = again.replace("g1-", number(own) + "jg1-" + number(-own) + "j")
    return "{" + first + save + out + goto(rng, keep, 0) + again + "}{" + rng.choice(["1+", "", "7*3+"]) + "};}$"


def ifs(rng):
    """Blocks that only have an if around another one."""
    out = "%d %d[" % (rng.randint(0, 9), rng.randint(0, 3))
    for _ in range(rng.randint(1, 4)):
        first = rng.choice([":3%", ":7%3=", ":5%!", "o2%", "ggz$!" if rng.random() < 0.2 else ":11%4<", "2"])
        test = rng.choice([":%d<", ":%d>", ":%d=", ":%d<!", "o%d<", "o%d>!", "%d o<", ":%d<!!", "oo>$:%d<"]) % rng.randint(0, 90)
        inside = rng.choice(["z1+z", "z3*1000003%z", "z", "g1+s", ":ts", "z:p32wz", "z9999999999*z"])
        rest = rng.choice(["", "", "", "z2+z", "$1"]) if rng.random() < 0.3 else ""
        wrap = rng.choice(["{%s{%s}?%s}?", "{%s{%s}?%s}?", "{%s{%s}{z1-z};%s}?", "{%s{%s}?%s}{z5+z};"])
        out += first + wrap % (test, inside, rest)
    if rng.random() < 0.2:
        out += "z+1z"
    return out + "1+:%d<]$p" % rng.randint(20, 90)


def deep(rng):
    """A function that calls itself inside an if around another one, now and then
    just as deep as it may, or one deeper."""
    end = lambda: rng.choice(["", "", "0$", "1+", "0$"])
    self = "1@" + rng.choice(["", "", "1+", "0p32w", ":p32w", "2*7%"][:6 if rng.random() < 0.5 else 3])
    inner = ":%s{%s1-%s%s}?%s" % (rng.choice(["1>", "0>", "5>", "3=!", "0<!"]), rng.choice(["", "", "1+1-"]), self, end(), end())
    text = ":0>{%s}?%s" % (inner, end())
    if rng.random() < 0.3:
        text = ":0>{%s}{3+};%s" % (inner, end())
    if "p" in self:
        n = rng.randint(3, 40)
    else:
        # one, two or three calls deep for each time around
        n = rng.choice([100000, 50000, 33333, 25000]) + rng.randint(-3, 3)
    return "{%s}$%d 1@p" % (text, n)


def make(rng):
    if rng.random() < 0.3:
        return ifs(rng)
    if rng.random() < 0.2:
        return deep(rng)
    count = rng.choice([1, 1, 2, 3])
    out = "".join(function(rng, n, list(range(1, n))) for n in range(1, count + 1))
    if rng.random() < 0.1:
        out += "%d6xt" % rng.randint(0, 2)
        out = out.replace("6xt", " 6xt") if rng.random() < 0.5 else out.replace("6xt", "t6x")
    for _ in range(rng.randint(1, 4)):
        base = rng.choice(PLACES) + rng.randint(-12, 12)
        depth = rng.choice([3, 5, 8, 8, 40 if count == 1 else 6])
        out += number(base) + "t" + number(depth) + "%d@p32w" % rng.randint(1, count)
        out += rng.choice(["", "gp32w", "3jgp32w", "mp32w"])
    return out


if __name__ == "__main__":
    sys.exit(calls_fuzz.main(make))
