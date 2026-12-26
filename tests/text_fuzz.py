#!/usr/bin/env python3
"""Checks compiled programs that work on text against interpreted ones.

    python3 tests/text_fuzz.py [rounds] [seed]

Like build_fuzz.py, but the programs know which of their values are texts: they
go through lines byte by byte, split, cut, compare and build texts, keep them on
the stack, in cells and across calls, and read more input while they hold some.
Now and then an operation gets a value of the wrong kind.
"""
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analysis_fuzz import PPMP

QUOTES = ['"a"', '"ab"', '"the "', '", "', '"seven77"', '"eight888"', '"eight88z"', '"a longer text, of 28 bytes"', '""',
          '"x y,z x"', '"-12"', '" 77 "', '"123456789012345678901234"', "256 ", "7 256*256* ", "72057594037927936 "]
NUMBERS = ["0 ", "1 ", "2 ", "3 ", "5 ", "9 ", "17 ", "32 ", "44 ", "97 ", "120 ", "255 ", "256 ", "1_", "l", "300 "]
# What is on top, bottom first; T a text, N a number, C a byte: (code, takes, leaves)
STEPS = [
    ("b", "T", "TC"), ("b", "T", "TC"), ("b", "T", "TC"), ("b$", "T", "T"), ("a", "TC", "T"), ("a", "TC", "T"), (",", "TT", "T"), (",", "TT", "T"),
    ("z,", "TT", "T"), (':"xy",', "T", "TT"), (':98a', "T", "TT"), (':"long enough"z,', "T", "TT"), (':"xy","z",', "T", "TT"), ("32k", "T", "TT"), ("44k", "T", "TT"), ("120k", "T", "TT"), ("0k", "T", "TT"), ("k", "TC", "TT"),
    ("h", "TN", "TT"), ("3h", "T", "TT"), ("8h", "T", "TT"), ("9h", "T", "TT"), ("20h", "T", "TT"), ("l", "T", "N"), (":l", "T", "TN"),
    ("i", "T", "NC"), ("i$", "T", "N"), ("w", "T", ""), (":w", "T", "T"), ("w", "C", ""), ("p32w", "N", ""), (":p32w", "C", "C"),
    ("=", "TT", "N"), ("<", "TT", "N"), (">", "TT", "N"), ('"the "=', "T", "N"), ('"a longer text, of 28 bytes"=', "T", "N"),
    # The same Big twice, after it has grown or got shorter where it is.
    (":98a:4ts4tg=", "T", "N"), (':"long enough",:4ts', "T", "T"), ("b$b$97a:4ts:4tg=", "T", "N"), ('"0123456789abcdefg",b$b$b$b$97a:4ts:4tg', "T", "TT"),
    (':"ab"=', "T", "TN"), ("97=", "C", "N"), ("o=", "TT", "TN"), ("!", "T", "N"), ("!", "N", "N"),
    (":", "T", "TT"), (":", "T", "TT"), (":", "N", "NN"), ("$", "T", ""), ("$", "N", ""), ("z", "TT", "TT"), ("o", "TT", "TTT"),
    ("z", "TN", "NT"), ("z", "NT", "TN"), ("o", "TN", "TNT"), ("r", "TTT", "TTT"), ("r", "NTT", "TTN"), ("r", "TNN", "NNT"),
    ("+", "NN", "N"), ("+", "NC", "N"), ("-", "NN", "N"), ("*", "NN", "N"), ("1+", "N", "N"), ("1000003%", "N", "N"), ("256%", "N", "C"),
    ("48+", "N", "N"), ("~", "NC", "N"), ("&", "NC", "N"), ("|", "NC", "N"), ("31*+1000003%", "NC", "N"), ("z31*+", "NC", "N"),
    ("1ts", "T", ""), ("2ts", "T", ""), ("3ts", "N", ""), ("1tg", "", "T"), ("2tg", "", "T"), ("3tg", "", "N"), ("1tgbzs", "", "C"),
    ('2tg"xy",s', "", ""), ("2tgo,s", "T", "T"), ("1tg32kzs", "", "T"), ("2tW", "", ""), ("3tP", "", ""), ("1tgl", "", "N"),
    ("c", "", "T"), ("c10kz$", "", "T"), ("n", "", "N"), ("1tC", "", ""), ("3tN", "", ""), ("10w", "", ""), ("4ts4tg", "T", "T"),
    ("0z-", "N", "T"), ("4tso$4tg", "TN", "N"), ("tg1+s", "C", ""), ("tg", "C", "N"), ("~", "TT", "N"), ("&", "TT", "N"), ("|", "TT", "N"), ("+", "TN", "N"), ("2*", "T", "N"), ("256*", "T", "T"), ("256/", "T", "T"),
    # What a text has at its start, seen as a number.
    ("256%", "T", "C"), (":256%", "T", "TC"), (":255&", "T", "TC"), (":65536%", "T", "TN"), ("127&", "T", "C"), (":128%", "T", "TC"), (":4294967295&", "T", "TN"), (":4611686018427387904%", "T", "TN"),
    ("1tg256%", "", "C"), ("1tg256%", "", "C"), ("2tg255&", "", "C"), ("1tg65536/1ts", "", ""), (":65536/", "T", "TT"), ("16777216/", "T", "T"), (":72057594037927936/", "T", "TT"), ("72057594037927936/", "T", "T"),
    ("1tgb$1ts1tg256%", "", "C"), ("1tg:256%z256/1ts", "", "C"), ("0 256%", "", "N"), (":0&", "T", "TN"), (":2%", "T", "TN"), (":512/", "T", "TN"), ("7G256%", "", "C"),
    # The map, with numbers for texts and texts for numbers.
    ("1zA", "T", "N"), (":1zA$", "T", "T"), ("G", "T", "N"), ("oG", "TN", "TNT"), ("G", "N", "T"), ("S", "NT", ""), ("A", "NT", "N"), ("S", "TN", ""),
    ("7S", "T", ""), ("7G", "", "T"), ("o7S", "TT", "TT"), ('"a longer text, of 28 bytes"G', "", "N"), ("5zS", "T", ""), ("0zS", "T", ""), ("S", "TT", ""),
    ("1tgG", "", "N"), ("1 1tgA", "", "N"), ("7Gl", "", "N"), ("o7S7G=", "TT", "TN"), (':"xy",1zA', "T", "TN"), (":G!", "T", "TN"),
    # Copies that are soon gone, which are not counted.
    (':3hz$"the"=', "T", "TN"), (':3hz$"the"=', "T", "TN"), (":3h$bz$", "T", "TC"), (":32kz$:lzw", "T", "TN"), (":9hzl zl+", "T", "TN"), (":b$b$l", "T", "TN"),
    (':2hz$:w"ab"=', "T", "TN"), ("o4h$l", "TT", "TTN"), ('o8hz$"eight888"=', "TT", "TTN"), ("o:l1-hz$l", "TT", "TTN"), (":i$", "T", "TN"), (":28hz$i$", "T", "TN"),
    (":9h$i+", "T", "TN"), (":256/3h$l", "T", "TN"), (":3h$:b$b$zl+", "T", "TN"), (":2h$1tgz32kz$=", "T", "TN"), (":3h,", "T", "TT"),
    (":20h$w", "T", "T"), (":5hzwz$l", "T", "N"), (":2hz$256%", "T", "TC"), (":4hz$2*", "T", "TN"), (":44kz$:l1<z$", "T", "TN"),
]

# The same for numbers that pass 63, 64 and 127 bits and mostly come back.
LARGE = ["18446744073709551616", "18446744073709551557", "9223372036854775808", "4611686018427387904", "4611686018427387903", "281474976710656",
         "6364136223846793005", "1099511628211", "1000000007", "2305843009213693951", "13787848793156543929", "340282366920938463463374607431768211456",
         "170141183460469231731687303715884105727", "170141183460469231731687303715884105728", "85070591730234615865843651857942052864", "3", "8", "1"]
WIDE = [(n + " " + op, "N", "N") for n in LARGE for op in "*%%%/+-&|~<>="] + [(n + " " + op, "NN", "NN") for n in LARGE[:12] for op in ("z", "$z")]
WIDE += [("*" + n + "%", "NN", "N") for n in LARGE] + [("*" + n + "/", "NN", "N") for n in LARGE] + [("*o" + op, "NNN", "NN") for op in "%/"]
WIDE += [("_", "N", "N"), ("_", "N", "N"), ("!", "N", "N"), ("-", "NN", "N"), ("-", "NN", "N"), ("&", "NN", "N"), ("|", "NN", "N"), ("~", "NN", "N"), ("*", "NN", "N"), ("*+", "NNN", "N"),
         ("6364136223846793005*1442695040888963407+18446744073709551616%", "N", "N"), ("25214903917*11+281474976710656%", "N", "N"),
         ("3tg*7+18446744073709551616%:3ts", "N", "N"), ("3tg6364136223846793005*12345+18446744073709551616%3ts", "", ""),
         ("*o-1000000007%", "NNN", "NN"), ("*z-4294967296%", "NNN", "N"), (":p32w", "N", "N"), (":p32w", "N", "N"), ("o~18446744073709551616%", "NN", "NN"),
         ("3tgo+3ts", "N", "N"), ("=", "NN", "N"), ("<", "NN", "N"), (">", "NN", "N"), ("1000003%", "N", "N"), ("%", "NN", "N"), ("/", "NN", "N"),
         ("l", "N", "N"), ("tg", "N", "N"), ("_l", "N", "N")]
WIDE += [("A", "NN", "N"), ("G", "N", "N"), ("7A", "N", "N"), ("7S", "N", ""), ("7G", "", "N"), ("o7S", "NN", "NN"), ("oG", "NN", "NNN"), ("1zA", "N", "N"), ("S", "NN", "")]


class Maker:
    def __init__(self, rng):
        self.rng, self.blocks, self.names = rng, 0, []
        self.steps = WIDE + STEPS if rng.random() < 0.4 else STEPS

    def value(self, kind):
        rng = self.rng
        if kind == "T" or (kind == "N" and rng.random() < 0.03):
            return rng.choice(QUOTES) if rng.random() < 0.8 else rng.choice(["1tg", "2tg", "c", "c10kz$"])
        if kind == "N" and self.steps is not STEPS and rng.random() < 0.4:
            return rng.choice(LARGE) + rng.choice([" ", " ", "_"])
        return rng.choice(NUMBERS[2:12] if kind == "C" else NUMBERS).replace("l", "7 ")

    def fits(self, stack, takes):
        if len(stack) < len(takes):
            return False
        return all(a == b or (b == "N" and a == "C") for a, b in zip(stack[len(stack) - len(takes):], takes))

    def to(self, stack, goal):
        """Code that makes the kinds of the values on the stack those in goal."""
        same = 0
        while same < min(len(stack), len(goal)) and (stack[same] == goal[same] or stack[same] + goal[same] == "CN"):
            same += 1
        return "$" * (len(stack) - same) + "".join(self.value(k) for k in goal[same:])

    def body(self, stack, depth, steps):
        rng, out = self.rng, []
        for _ in range(steps):
            pick = rng.random()
            if pick < 0.1 or not stack:
                kind = rng.choice("TTN" if self.steps is STEPS else "NNNNT")
                out.append(self.value(kind))
                stack += kind
            elif pick < 0.7 or not depth:
                code, takes, leaves = rng.choice(self.steps)
                if not self.fits(stack, takes) and not (rng.random() < 0.01 and len(stack) >= len(takes)):
                    continue
                out.append(code)
                stack = stack[:len(stack) - len(takes)] + leaves
            elif pick < 0.8 and stack[-1] == "T":  # through a text, a byte or a piece at a time
                take, kind = rng.choice([("b", "C"), ("b", "C"), ("b", "C"), ("32k", "T"), ("44k", "T"), ("2h", "T"), ("9h", "T")])
                inner, now = self.body(stack + kind, depth - 1, rng.randint(1, 5))
                back = self.to(now, stack[:-1] + "T") if rng.random() < 0.3 else None
                if back is None:  # keep the text under what is done with the piece
                    under = stack[:-1]
                    inner, now = self.body(under + kind, depth - 1, rng.randint(1, 5))
                    out.append("[" + take + "z4_ts" + inner + self.to(now, under) + "4_tg:]")
                else:
                    out.append("9 5_ts[" + take + inner + back + ":!!5_tg1-:s*]")
            elif pick < 0.86:  # a counted loop
                cell = rng.randint(6, 9)
                inner, now = self.body(stack, depth - 1, rng.randint(1, 5))
                out.append("%d %d_ts[%s%s%d_tg1-:s]" % (rng.randint(1, 6), cell + 10 * depth, inner, self.to(now, stack), cell + 10 * depth))
            elif pick < 0.95:
                flag = rng.choice([":", ":", ":l3<", "o!", "1", "0", "3tg2%"]) if len(stack) > 1 else ":"
                goal = stack[:rng.randint(max(0, len(stack) - 2), len(stack))] + rng.choice(["", "", "T", "N"])
                arms = []
                for _ in "ab":
                    inner, now = self.body(stack, depth - 1, rng.randint(0, 4))
                    arms.append(inner + self.to(now, goal))
                if rng.random() < 0.3:
                    out.append("%s{%s}?" % (flag, arms[0][:0] + self.body_back(stack, depth)))
                else:
                    out.append("%s{%s}{%s};" % (flag, arms[0], arms[1]))
                    stack = goal
            elif self.names:
                name, takes, leaves = rng.choice(self.names)
                if self.fits(stack, takes):
                    out.append("%d_tg@" % name)
                    stack = stack[:len(stack) - len(takes)] + leaves
            if len(stack) > 9:
                out.append("$" * 4)
                stack = stack[:-4]
        return "".join(out), stack

    def body_back(self, stack, depth):
        inner, now = self.body(stack, depth - 1, self.rng.randint(0, 4))
        return inner + self.to(now, stack)

    def program(self):
        rng, out = self.rng, []
        for k in range(rng.randint(0, 3)):
            takes, leaves = rng.choice(["T", "T", "TT", "NT", "TN", "N"]), rng.choice(["T", "N", "", "TT", "TN"])
            inner, now = self.body(takes, 2, rng.randint(1, 6))
            code = inner + self.to(now, leaves)
            if rng.random() < 0.3 and takes[-1] == "T":  # again for the rest of the text
                code = "b$:{%d_tg@}{%s};" % (100 + k, code)
            out.append("{%s}%d_ts" % (code, 100 + k))
            self.names.append((100 + k, takes, leaves))
        if rng.random() < 0.15:  # pieces of unknown number on the stack
            return "".join(out) + "0%s[%s:]$[%s:]" % (
                rng.choice(['"a few words, then more"', "c10kz$", "c10kz$1ts1tg"]),
                rng.choice(["32kz", "bz", "2hz", '32k"x"&z', "32kz", ":32kz$z b$"]),
                rng.choice(["w32w", ":lpw", "bp$", ",", ":w10wl+", "3h$w"]))
        if rng.random() < 0.5:
            start = "".join(rng.choice("TN") for _ in range(rng.randint(0, 2)))
            inner, now = self.body(start + "T", 3, rng.randint(2, 9))
            line = rng.choice(["c10kz$", "c"])
            stop = "{%s1}{$0};" % (inner + self.to(now, start))
            out.append(self.to("", start) + "[%s:%s]" % (line, stop))
            stack = start
        else:
            stack = ""
        code, stack = self.body(stack, 3, rng.randint(2, 12))
        return "".join(out) + code + "".join({"T": "w10w", "N": "p10w", "C": "p10w"}[k] for k in reversed(stack))


def some_input(rng):
    words = ["the", "ab", "a", "x", "", "-12", "77", "1234567", "12345678", "eight888", "123456789012345678901", "\0", "a\0b", "\xff\xfe", "ab\0\0", "\0\0c", "seven\0\0", "eleven nuls\0\0\0\0\0\0\0\0\0\0\0",
             "wordsofsomelength", "x,y,z", "a longer text, of 28 bytes"]
    lines = rng.choice([0, 1, 3, 8, 20]) if rng.random() < 0.9 else 6000
    text = "".join(rng.choice([" ", ",", " "]).join(rng.choices(words, k=rng.randint(0, 7))) + "\n" for _ in range(lines))
    return (text + rng.choice(["", "", "last", " 5"])).encode("latin-1")


def sums(rng):
    """Many calculations with cells whose values are around the limits, some below 0, in a loop."""
    def value():
        n = rng.choice([rng.getrandbits(rng.choice([8, 31, 61, 62, 63, 64, 65, 100, 126, 127, 128])), int(rng.choice(LARGE)) + rng.randint(-2, 2)])
        return "%d%s" % (n, rng.choice([" ", "_"]))

    def constant():
        return rng.choice([rng.choice(LARGE), str(rng.getrandbits(rng.choice([4, 16, 32, 62, 63, 64, 90])) + 1), str(1 << rng.randint(0, 127))]) + " "

    out = ["%s%dts" % (value(), cell) for cell in (1, 2, 4)] + ["%s3ts6[" % constant()]
    for _ in range(rng.randint(4, 12)):
        if rng.random() < 0.4:  # long constants that a loop or an if starts with
            a, b = ["%d%s" % (rng.getrandbits(rng.randint(60, 128)), rng.choice([" ", " ", "_"])) for _ in "ab"]
            out.append(a + rng.choice(["3[z:p10w%s%sz1-:]$p10w" % (constant(), rng.choice("+*%-~")), "1tg0>{1 }{2 };p10wp10w", b + "1tg0<{%s+}{z};p10wp10w" % constant(),
                                       b + "2[r%s%srrz1-:]$p10wp10w" % (constant(), rng.choice("+-~%")), "1tg0>{%s}{%s};*p10w" % (constant(), b), "2[zo+z1-:]$p10w"]))
        depth = 1
        out.append(rng.choice("124") + "tg")
        for _ in range(rng.randint(1, 7)):
            kind = rng.randint(0, 9)
            if kind < 3:
                out.append(rng.choice("124") + "tg")
                depth += 1
            elif kind == 3:
                out.append(rng.choice(["_", ":!+", ":", ":0<+"]))
                depth += out[-1] == ":"
            elif depth > 1 and kind < 7:
                out.append(rng.choice(["*", "*", "+", "-", "&", "|", "~", "z-", "<", ">", "="]))
                depth -= 1
            else:
                out.append(rng.choice([constant(), constant(), constant(), "3tg"]) + rng.choice("***%%%%//+-&|~<>="))
        out += [rng.choice("+-*~") for _ in range(depth - 1)] + ["p10w"]
    out.append("1tg%s+1ts2tg%s-2ts4tg_4ts1-:]$" % (constant(), constant()))
    return "".join(out)


def run(cmd, data):
    try:
        done = subprocess.run(cmd, input=data, capture_output=True, timeout=5)
    except subprocess.TimeoutExpired:
        return None
    return done.stdout, done.stderr, done.returncode


def one(seed):
    rng = random.Random(seed)
    text, data = sums(rng) if seed % 4 == 0 else Maker(rng).program(), some_input(rng)
    with tempfile.TemporaryDirectory() as folder:
        path, exe = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t")
        with open(path, "w") as f:
            f.write(text)
        args = ["--seed", "1", "--max-memory", "256M"]
        want = run([PPMP, "run", path] + args, data)
        if want is None or b"memory" in want[1]:
            return "skipped"
        built = subprocess.run([PPMP, "build", path, "-o", exe, "--no-memory-warnings"], capture_output=True)
        if built.returncode:
            return "seed %d does not build\n%s\n%s" % (seed, text, built.stderr.decode()[-2000:])
        got = run([exe] + args, data)
    if got != want:
        return "seed %d differs\n%s\n  run:   %s\n  build: %s" % (
            seed, text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got])
    return "error" if want[2] else "ok"


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts = {}
    with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("JOBS", (os.cpu_count() or 4) - 2))) as pool:
        for result in pool.map(one, range(first, first + rounds)):
            if result not in ("ok", "error", "skipped"):
                print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
