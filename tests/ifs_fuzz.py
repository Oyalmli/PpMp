#!/usr/bin/env python3
"""Checks ifs inside ifs that only work with a few numbers in compiled programs.

    python3 tests/ifs_fuzz.py [rounds] [seed]

An if-else with others inside, as in `:"-"={$1_}{ :"="={$2_}{48-}; };`, is worked out for
all cases at once in a compiled program, where nothing can go wrong in them. This makes
such ifs that take and leave up to four numbers, in loops and functions, and next to some
that use cells, texts, or numbers that get too large. The programs have to do the same as
in `ppmp run`. The last line says how many ifs were written that way. PPMP names the ppmp
binary to test, and PPMP_CFLAGS is for the C compiler.
"""
import concurrent.futures
import os
import random
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ranges_fuzz import FLAGS, PPMP, run

EDGES = [2**62 - 1, 2**62, -2**62, 2**61, 2**63, 2**31, 10**12]


def lit(n):
    return "%d_" % -n if n < 0 else "%d " % n


class Maker:
    def __init__(self, rng):
        self.rng = rng
        self.odd = rng.choice([0, 0, 0, 0.03, 0.1])  # how often something is not simple
        self.edge = rng.choice([0, 0, 0, 0.05])
        self.functions = []

    def number(self):
        rng = self.rng
        if rng.random() < self.edge:
            return lit(rng.choice(EDGES) + rng.randint(-2, 2))
        return rng.choice([lit(rng.randint(-9, 9)), lit(rng.randint(0, 100)), '"%s"' % rng.choice("-=+a0")])

    def block(self, have, leave, depth):
        """Code that may use `have` numbers and turns them into `leave`."""
        rng, out, n = self.rng, "", have
        for _ in range(rng.choice([0, 1, 1, 2, 3, 4])):
            pick = rng.random()
            if pick < self.odd:
                code, takes, change = rng.choice([("5tg", 0, 1), (":6ts", 1, 0), ("7%", 1, 0), ("3/", 1, 0), ('$"a text of more than 8"', 1, 0),
                                                  ("$5tg", 1, 0), ("'odd ", 1, 0), (":p32w", 1, 0), ("5tg+", 1, 0), ("1 5t+s", 0, 0)])
            elif pick < 0.3 and depth:
                self.nested = True
                takes = rng.randint(1, 3)
                leaves = rng.randint(0, 4)
                if n < takes + 1:
                    continue
                if rng.random() < 0.7:
                    code = self.test() + "{" + self.block(takes, leaves, depth - 1) + "}{" + self.block(takes, leaves, depth - 1) + "};"
                    change = leaves - takes
                else:
                    code, change = self.test() + "{" + self.block(takes, takes, depth - 1) + "}?", 0
                takes += 1
            else:
                code, takes, change = rng.choice([
                    (self.number(), 0, 1), (self.number(), 0, 1), (":", 1, 1), ("o", 2, 1), ("z", 2, 0), ("r", 3, 0), ("$", 1, -1),
                    ("+", 2, -1), ("-", 2, -1), ("_", 1, 0), (self.number() + "+", 1, 0), (self.number() + "-", 1, 0),
                    (self.number() + "z-", 1, 0), (lit(rng.randint(-3, 5)) + "*", 1, 0), ("<", 2, -1), (">", 2, -1), ("=", 2, -1), ("!", 1, 0),
                    ("$" + self.number(), 1, 0)])
            if n < takes or n + change > 6:
                continue
            out += code
            n += change
        while n > leave:
            out, n = out + rng.choice(["$", "+", "z$"] if n > 1 else ["$"]), n - 1
        while n < leave:
            out, n = out + (rng.choice([":", self.number()]) if n else self.number()), n + 1
        return out

    def test(self):
        """Leaves the top number as it is, and a flag above it."""
        rng = self.rng
        return ":" + rng.choice([self.number() + rng.choice("<>=="), self.number() + rng.choice("<>=="), "", "!", "oz>", "3%"])

    def choice(self, have, leave):
        rng = self.rng
        inner = lambda: self.test() + "{" + self.block(have, leave, rng.randint(0, 1)) + "}{" + (
            inner() if rng.random() < 0.4 else self.block(have, leave, rng.randint(0, 2))) + "};"
        return inner()

    def program(self):
        rng = self.rng
        out = "'odd{ " + rng.choice(["2*", ":0<{_}?", "5tg-", "1+"]) + " }\n"
        body = "2tg1103515245*12345+2147483648%2ts "
        for k in range(rng.randint(1, 4)):
            have, leave = rng.randint(1, 4), rng.randint(1, 4)
            below = rng.randint(0, 2)
            code = self.choice(have, leave)
            if rng.random() < 0.3:
                out += f"'f{'abcd'[k]}{{ {code} }}\n"
                code = f"'f{'abcd'[k]} "
            for i in range(below + have):
                body += rng.choice([f"2tg{2 ** rng.randint(3, 18)}/{rng.choice([2, 5, 10, 100])}%", "3tg", f"2tg{2 ** rng.randint(3, 18)}/3%1-", "2tg", "4tg"])
            body += code
            for i in range(below + leave):
                body += f"{rng.choice([1, 2, 3])}*3tg+1000000007%3ts "
            body += rng.choice(["", "3tg:50%z20%-4ts "])
        times = rng.choice([1, 7, 300, 300])
        return out + f"{rng.randrange(2**31)} 2ts 3 5ts\n{times}[ {body}\n1-:]$\n" + "".join(f"{k}tgp10w " for k in range(2, 7))


def check(seed):
    code = Maker(random.Random(seed)).program()
    with tempfile.TemporaryDirectory() as tmp:
        file = os.path.join(tmp, "t.ppmp")
        with open(file, "w") as f:
            f.write(code)
        a = run([PPMP, "run", file], 20)
        env = f"PPMP_CFLAGS={FLAGS}"
        built = run(["env", env, PPMP, "build", file, "-o", file + ".x", "--emit-c", file + ".c", "--no-memory-warnings"], 60)
        if built is None or built[2]:
            same = built is not None and a is not None and a[2] == built[2] and a[0] == built[0]
            return seed, None if same else code, a, built, 0
        b = run([file + ".x"], 20)
        ways = open(file + ".c").read().count("const bool way =")
    # An error says where it was, but may come before or after what was written.
    same = a is not None and b is not None and a[2] == b[2] and (a[0] == b[0])
    return seed, None if same else code, a, b, ways


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    bad = ways = ok = 0
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for seed, code, a, b, found in pool.map(check, range(first, first + rounds)):
            ways += found
            ok += a is not None and a[2] == 0
            if code is not None:
                bad += 1
                if bad < 4:
                    print(f"seed {seed} differs\n{code}\n  run:   {a and (a[2], a[0][-200:], a[1][-300:])}\n  build: {b and (b[2], b[0][-200:], b[1][-300:])}")
    print(f"{rounds - bad} the same, {bad} not; {ok} without an error; {ways} ifs worked out for all cases")
    sys.exit(bad > 0)


if __name__ == "__main__":
    main()
