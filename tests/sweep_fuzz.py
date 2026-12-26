#!/usr/bin/env python3
"""Checks the sweeps of compiled programs, see src/sweep.c.

    python3 tests/sweep_fuzz.py [rounds] [seed]

Each round makes a program with several loops that go along the tape in steps:
they add up, copy, compare and set cells, in rows that may overlap, meet a large
number or leave the window. Some loops take positions from cells, need what the
pass before has stored, end where a value says so, or have a short loop inside,
which are done in order. The last line says how often each kind of sweep did
some passes, since programs that never get there prove nothing. After each loop the program prints what is on the
stack, MP and all cells near those it used. In a third of the programs a thread runs the
loops, and some of the rows are on the main tape. One in six has loops that hardly store
anything and read near cells with a name, where the compiler counts on finding 0. The
interpreter, which has no sweeps, must print the same. PPMP names the ppmp binary to test.
"""
import concurrent.futures
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile

PPMP = os.path.abspath(os.environ.get("PPMP", "./ppmp"))
LOOPS = 14
LESS = "\0"


class Loop:
    """One loop. Its counter i is on top of the stack and a sum below it."""

    def __init__(self, rng, plain=False, thread=False):
        self.rng = rng
        self.thread = thread  # it runs in a thread, and R and K are for the main tape
        self.plain = plain  # only rows and small numbers, for lanes of 8 and 16 bits
        self.wilder = not plain and rng.random() < 0.7
        # Most of what is unusual makes a sweep give up, so not always all of it.
        self.tame = plain or rng.random() < (0.7 if self.wilder else 0.2)
        # Rows start near this cell: anywhere, or where the window ends.
        self.base = rng.choice([0, 0, 0, 0, 1000, -16384, -16500, 131072 - 700, 131584 - 700, 262144 - 900, 10**12])
        if self.tame:
            self.base = rng.choice([0, 0, 1000])
        # Cells that all passes use: beside the rows or in the middle of them.
        self.cells = [5000 + self.base, 5001 + self.base]
        if rng.random() < 0.5:
            self.cells = [self.base + rng.randint(0, 1500) for _ in "ab"]
        self.offsets = [rng.choice([0, 0, 1, -1, 2, 40, 300, 700, 1500, rng.randint(-50, 2000)]) for _ in range(3)]
        self.scale = rng.choice([1, 1, 1, 1, 1, 2, 3, -1])
        self.wrap = rng.choice([0, 0, 0, 0, 500, 64, 1000, 7])

    def num(self, n):
        return f"{n} " if n >= 0 else f"{-n}_"

    def place(self):
        """Goes to the position that the i on top stands for."""
        return self.where() + "t" + self.rng.choice(["", "", "", "", "^", "v", "^^", "3j"])

    def load(self):
        """Turns the i on top into what is in a row."""
        if self.thread and self.rng.random() < 0.6:
            return self.where() + "R"
        return self.place() + "g"

    def store(self):
        """Stores the value on top in a row. The i is below it. LESS is where program() makes it small."""
        if self.thread and self.rng.random() < 0.5:
            return LESS + "o" + self.where() + "K"
        return "o" + self.place() + "s"

    def where(self):
        """Turns the i on top into a position."""
        rng, out = self.rng, ""
        scale = self.scale if rng.random() < 0.85 else rng.choice([1, 2, 5])
        off = rng.choice(self.offsets)
        if scale != 1:
            out += self.num(scale) + "*"
        if self.wrap and rng.random() < 0.8:
            out += f"{off} +{self.wrap}%" if off >= 0 else f"{-off} -{self.wrap}%"
            off = 0
        if self.base or off:
            out += self.num(self.base + off) + "+"
        return out

    def wild(self):
        """Goes to a position that depends on the value on top, and can be any in a row."""
        return self.anywhere() + "t"

    def wild_load(self):
        """Turns the value on top into what is there."""
        if self.thread and self.rng.random() < 0.5:
            return self.anywhere() + "R"
        return self.wild() + self.rng.choice(["g", "g", "g", "^g", "J1_jg"])

    def anywhere(self):
        rng = self.rng
        n = rng.choice([1, 2, 5, 16, 64, 100, 300, 700, 1000])
        off = self.base + rng.choice(self.offsets) + rng.choice([0, 0, 0, 0, 0, 0, 0, 0, 0, 100000])
        return f"{n} %{self.num(off)}+"

    def leaf(self, i):
        """Pushes a value. `i` is the operation that gets a copy of i."""
        rng = self.rng
        pick = rng.random()
        if self.plain and pick < 0.8:
            return i + self.load()
        if self.plain:
            return self.num(rng.choice(self.cells)) + "tg" if pick < 0.9 else self.num(rng.choice([0, 1, 2, 3, -1, 7]))
        if self.wilder and pick < 0.25:
            return i + self.load() + self.wild_load()
        if pick < 0.6:
            return i + self.load()
        if pick < 0.7:
            return i
        if pick < 0.8:
            return self.num(rng.choice(self.cells)) + "tg"
        if pick < 0.85:
            return rng.choice(["g", "^g", "m" if rng.random() < 0.3 else "g"])
        return self.num(rng.choice([0, 1, 2, 3, -1, 7, 1000, 123456789, 2**61, 2**59, 2**40]))

    def value(self):
        rng = self.rng
        out = self.leaf(":")
        for _ in range(rng.choice([0, 0, 1, 1, 2, 3])):
            out += self.leaf("o") + rng.choice("+++--*<>=~&|")
            if self.wilder and rng.random() < 0.15:
                out += self.leaf("o") + rng.choice(["100%:*1+"] * 6 + ["7%:3<{_1-}{1+};"] * 3 + ["100%99-"]) + rng.choice("/%")
        if not self.plain and rng.random() < 0.12: # only the low bits of the product count
            out += rng.choice(["7919*", "1103515245*12345+", "2654435761*", "3432918353*2/", "99999999999*7-"])
            out += rng.choice(["2147483648%", "4294967296%", "65535&", "4294967295&", "1431655765&", "4294967296%65536/", "1099511627776%7/"])
        for _ in range(rng.choice([0, 0, 0, 1, 2])):
            out += rng.choice(["4%", "8%", "2/", "_", "!", "3*", "1+", "5<"]) if self.plain else rng.choice(["3%", "8%", "7*", "2/", "10/", "_", "!", ":*", "100<", "1+", "!!", "1000003%"])
        return out

    def step(self, depth=1):
        """Some operations that leave i on top."""
        rng = self.rng
        if self.wilder and rng.random() < 0.5:
            return self.wild_step()
        pick = rng.random()
        if pick < 0.38:
            return self.value() + self.store()
        if pick < 0.55:
            return self.value() + rng.choice(["r+z", "r+z", "r+z", "rz-z", "r~z", "r&z", "r|z", "roo<{$}{z$};z", "roo>{$}{z$};z", "rz$z"])
        if pick < 0.63:
            return self.value() + self.num(rng.choice(self.cells)) + rng.choice(["tg+s", "tg+s", "ts", "tgoo<{z}?$s", "t{gs}?"])
        if pick < 0.66:
            return rng.choice(["z1103515245*12345+2147483648%z", "z1103515245*12345+2147483648%z", "zo~16777619*4294967296%z",
                               "z3432918353*4294967296%:32768*z131072/|4294967296%461845907*4294967296%o~z", "z31*o+16777215&z"])
        if pick < 0.7:
            return rng.choice(["^", "v", "^1s", "g1+s"])
        if depth:
            a, b = (self.steps(depth - 1) for _ in "ab")
            return self.value() + (f"{{{a}}}?" if rng.random() < 0.6 else f"{{{a}}}{{{b}}};")
        if self.thread and rng.random() < 0.5:
            at = self.where()
            return f":{at}R1+{LESS}o{at}K"
        return ":" + self.place() + "g1+s"

    def wild_step(self):
        """The same with positions from cells, short loops and so on."""
        rng, num = self.rng, self.num
        cell = num(rng.choice(self.cells))
        k = rng.choice([1, 2, 3, 5, 9])
        near, far = self.place(), num(self.base + rng.choice(self.offsets))
        # A row that has the cell in it, so that now and then a pass finds it there.
        n = rng.choice([3, 20, 100, 300])
        around = f"{n} %{num(rng.choice(self.cells) - rng.randrange(n))}+t"
        if self.thread and rng.random() < 0.4:
            fixed = num(rng.choice(self.cells))
            return rng.choice([
                f"{self.value()}{LESS}o{self.load()}{self.anywhere()}K",
                f":{self.load()}{self.anywhere()}:R1+{LESS}rK" .replace("rK", "zK"),
                f"{fixed}R1+{LESS}{fixed}K:{self.load()}r+z",
                f":{self.load()}{fixed}R+{LESS}{fixed}K",
                f"{self.value()}{LESS}{fixed}K",
                f"0[oo+{self.where()}R{cell}tg+s1+:{k}<]$",
                f"o{self.wild_load()}r+z",
                f"{self.value()}{{o{self.load()}{LESS}o{self.where()}K}}?",
            ])
        return rng.choice([
            f":{near}g{self.wild()}g1+s",
            f":{near}g{around}g1+s{cell}tg{rng.choice(['3+s', 'r+z', '2*1000%s'])}",
            f"{cell}tg1+s:{near}g{around}gr+z",
            f"{self.value()}o{near}g{self.wild()}s",
            f"o{self.wild()}gr+z",
            f"o{self.wild()}grz$z",
            f"{self.value()}zz$oo{self.wild()}s" if rng.random() < 0.1 else f"{self.value()}ro{self.wild()}rrs" if rng.random() < 0.1 else f"o{self.wild()}1s",
            f":{near}g1_jgoo>{{s^s}}{{$$}};",
            f":{near}g:3%{{o{self.wild()}g o{near}s o{self.wild()}s}}{{$}};" if rng.random() < 0.5 else f":{near}m^mgztgoo<{{s^s}}{{$$}};",
            f":{far}+:1-tgztgo+1000003%s",
            f":{far}+:1-tgzo1_jgoo<{{$}}{{z$}};zt{{gs}}{{1s}};",
            f"0[oo+{near}g{cell}tg+s1+:{k}<]$",
            f"0[oo+{near}{rng.choice(['g1+s', '7s', '^2x', 'vg^s'])}1+:{k}<]$",
            f"{k} {num(self.cells[0] + 7)}ts({num(self.cells[0] + 7)}tg1-s:{near}g{cell}tg+s{num(self.cells[0] + 7)}t)",
            f"{self.leaf(':')}{self.leaf('o')}{rng.choice(['100%:*1+', '100%:*1+', '7%:3<{_1-}{1+};'])}{rng.choice('/%')}r+z",
        ])

    def steps(self, depth=1):
        return "".join(self.step(depth) for _ in range(self.rng.choice([1, 1, 1, 2, 2, 3])))

    def text(self):
        rng, num = self.rng, self.num
        n = rng.choice([rng.randint(1, 60), rng.randint(60, 1500), 256, 257, 300])
        out = "0t"
        # Something in the cells first, and now and then a number that is large
        # or nearly so.
        fill = rng.choice([f"{rng.randint(1, 9999)} *{rng.choice([2, 100, 1009, 99999])} %", ":*", "0*", "100-", f"{2**50}*", f"{2**59}+",
                           f"{rng.randint(10**15, 10**16)} *{2**rng.choice([31, 45, 59, 61])} %"])
        if self.tame:
            fill = rng.choice([f"{rng.randint(1, 9999)} *{rng.choice([2, 10, 100, 1009, 5000])} %", "0*", "7%", "", "100-"])
        if rng.random() < 0.9:
            out += f"0[:{num(self.base - 60)}+t:{fill}s1+:{rng.choice([900, 2300])} <]$"
        for _ in range(rng.choice([0, 0, 1]) if self.tame else rng.choice([0, 0, 1, 3])):
            big = rng.choice(["99999999999999999999 ", "4611686018427387903 ", "4611686018427387904_", '"a long text"',
                              "1152921504606846976 ", "2305843009213693952 ", "99999999999999 "])
            out += f"{big}{num(self.base + rng.choice([rng.randint(-60, 2200), rng.randint(0, 60)]))}ts"
        if self.thread:
            # The main tape gets something else, and maybe sums that still wait when the loop starts.
            main = out.replace(f":{fill}s", f":3*{fill}s")
            for _ in range(rng.choice([0, 0, 1, 3])):
                out += f"{rng.randint(0, 9)} {num(self.base + rng.randint(-60, 2200))}D"
        out += num(self.base + rng.randint(0, 1000)) + "t"
        body = self.steps()
        if self.wilder:
            n = rng.choice([n, rng.randint(1, 40)])
        total = rng.choice(["0 "] * 6 + ["5 ", "1000000 ", "4611686018427380000 ", "1152921504606846000 ", "99999999999999999999 "])
        if self.tame:
            total = rng.choice(["0 ", "1 ", "100 "])
        first = rng.choice([0, 0, 1, 2, rng.randint(0, 400)])
        kind = rng.random()
        if self.wilder and kind < 0.35:
            # The end depends on a value.
            test = self.leaf(":") + rng.choice(["1000=!", "1000=!", "7=!", "0=!", "7%6=!", "50%49<", f"{rng.randint(-50, 5000)} <".replace("-", "0 1-"), "5>", "!"])
            both = [f":{first + n} <{{{test}}}{{0}};", f":{first + n} <:{{$ {test}}}?", f"{test}{{:{first + n} <}}{{0}};"]
            out += f"{total}{first} [{body}1+{rng.choice(both)}]"
        elif kind < 0.45:
            by = rng.choice([1, 1, 1, 2, 7])
            out += f"{total}{first} [{body}{by}+:{first + n * by} <]"
        elif kind < 0.65:
            out += f"{total}{n} [{body}1-{rng.choice([':', ':0>', ':0=!', ':1<!'])}]"
        elif kind < 0.72:
            out += f"{total}{first} [{body}1+:{rng.choice([n, 100, 400])} %]"
        elif kind < 0.79:
            out += f"{total}{first} [{body}1+:{first + n} =!]"
        elif kind < 0.86:
            # The end is in a cell.
            out += f"{first + n} {num(self.cells[1])}ts{total}{first} [{body}1+:{num(self.cells[1])}tg<]"
            out = out.replace("1500 ", "1501 ")
        elif kind < 0.93:
            c = num(self.cells[0] + 9)
            out += f"{total}{n} {c}ts({c}tg{body}$ {c}tg1-s)0 "
        else:
            out += f"{total}{first} {rng.choice([1, 3])}zz$[{body}1+:{first + n} <]"
            out = out.replace(" 1zz$", " ").replace(" 3zz$", " ")
        out += "p32wp32wmp10w"
        out += f"0[:{num(self.base - 70)}+tgp32w1+:2400<]$"
        out += "".join(num(c) + "tgp32w" for c in self.cells) + "10w"
        if self.thread:
            out += f"0[:{num(self.base - 70)}+Rp32w1+:2400<]$" + "".join(num(c) + "Rp32w" for c in self.cells) + "10w"
            out = main + "1{$" + out + "}T"
        return out


def quiet_program(rng):
    """Loops that read near cells with a name: compiled programs keep these in variables, and
    count on it that what is around them is still 0."""
    def num(n):
        return f"{n} " if n >= 0 else f"{-n}_"

    first = rng.choice([5000, 3000, 2300, -500, 70000])
    cells = [first, first + rng.choice([1, 1, 2, 7]), first + rng.choice([-1, 50, 300])]
    fill = rng.choice(["1329*1009%", "7*31%", ":3%", "7919*100%50-"])
    out = f"0t0[:60_+t:{fill}s1+:{rng.choice([900, 2300])} <]$\n" + "".join(f"{rng.randint(1, 200)} {num(c)}ts" for c in cells) + "\n"

    def somewhere(passes):
        """Turns the i on top into a position that comes to a cell with a name now and then."""
        cell, n = rng.choice(cells), rng.choice([3, 20, 100, 300])
        near = f"{n} %{num(cell - rng.randrange(n))}+"
        pick = rng.random()
        if pick < 0.5:
            return f"{num(rng.choice([1, 1, 2, -1]))}*{num(rng.choice([0, 5, 400]))}+tg{near}"
        if pick < 0.7:
            return near
        at = cell + rng.randint(-20, passes)
        return f"{num(-at)}+_" if rng.random() < 0.3 else f"{num(cell - rng.randint(-20, passes))}+"

    def step(passes, depth=1):
        cell = num(rng.choice(cells))
        read = f":{somewhere(passes)}t" + rng.choice(["g", "g", "g", "^g", "2_jg"])
        if depth and rng.random() < 0.25:
            return f":{rng.choice([2, 3, 7])} %{{{step(passes, 0)}}}?"
        return rng.choice([
            read + "r+z", read + "r+z", read + "r+z", read + "$", read + "0>r+z", read + "5+rz-z",
            read + f"{cell}tg+{rng.choice(['', '1009%'])}{cell}ts",
            read + f"{cell}tg=r+z", f"{cell}tgr+z", f"{cell}tg1+s", f"{cell}tg3*1009%s",
            f":{somewhere(passes)}t0s" if rng.random() < 0.1 else read + "!!r+z",
        ])

    for _ in range(rng.choice([1, 2, 3])):
        passes = rng.choice([20, 130, 257, 1240])
        out += rng.choice(["0 ", "1 ", "99999999999999999999 1000003%"])
        out += f"0[{''.join(step(passes) for _ in range(rng.choice([1, 2, 2, 3, 4])))}1+:{passes} <]$p10w\n"
    return out + "".join(f"{num(c)}tgp32w" for c in cells) + "10w\n"


def program(rng):
    """In most of them all that is stored is small, so that cells take less room."""
    if rng.random() < 1 / 6:
        return quiet_program(rng)
    small = rng.random() < 0.8
    plain = small and rng.random() < 0.5
    thread = rng.random() < 0.35
    texts = [Loop(rng, plain, thread).text() for _ in range(LOOPS // 3 if small else LOOPS)]
    if small:
        # Cells of 8, 16 and 32 bits go up to 127, 32767 and 2^31 - 1, or half of
        # that if some are below 0. With a power of two there can be SIMD.
        n = rng.choice([2, 4, 16, 64, 64, 128, 128, 1024, 2**13, 2**14, 2**15, 2**15, 2**20, 2**29, 2**30, 2**31] +
                       [3, 10, 63, 65, 127, 129, 1000, 16385, 32767, 32769, 10**6, 2**30 + 2, 2**31 - 1, 2**31 + 1])
        low = rng.choice([0, 0, 0, 1, n // 2, n - 1])
        less = f" {n}%{low}-s" if low else f" {n}%s"
        if plain and rng.random() < 0.8:
            # SIMD cannot do a % either way, but this it can.
            n = rng.choice([1, 5, 15, 20, 31, 62, 63, 64, 126, 127, 128, 500, 5000, 8191, 16383, 16384, 32767, 32768,
                            10**6, 2**29, 2**30 - 1, 2**30, 2**31 - 1, 2**31])
            low = f"{n}_" if rng.random() < 0.3 else "0 "
            less = f":{n}>{{${n} }}?:{low}<{{${low}}}?s"
        for i, text in enumerate(texts):
            # Counting up may end higher, though not by more than there are passes.
            free = rng.random() < 0.4
            text = re.sub(r"1\+s|s", lambda m: "1+s" if free and m[0] != "s" else m[0][:-1] + less, text)
            texts[i] = text.replace(LESS, less[:-1])
    return "\n".join(texts).replace(LESS, "") + "\n"


def run(command, seconds):
    try:
        r = subprocess.run(command, capture_output=True, timeout=seconds, stdin=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        return None
    return r.returncode, r.stdout, r.stderr.replace(b"ppmp: ", b"")


def check(seed, tmp):
    source = program(random.Random(seed))
    # Each loop that never ends, or ends in an error, would hide those after it.
    lines, fails = [], []
    for i, text in enumerate(source.splitlines()):
        name = os.path.join(tmp, f"{seed}_{i}.ppmp")
        with open(name, "w") as f:
            f.write(text)
        alone = run([PPMP, "run", name], 0.5)
        if alone is not None:
            (fails if alone[0] else lines).append(text)
        os.unlink(name)
    lines += fails[:1]
    name = os.path.join(tmp, f"{seed}.ppmp")
    with open(name, "w") as f:
        f.write("\n".join(lines) + "\n")
    want = run([PPMP, "run", name], 20)
    env = dict(os.environ, PPMP_CFLAGS=os.environ.get("PPMP_CFLAGS", "-O2") + " -DSWEEP_COUNT")
    if seed % 3 == 0:
        env["PPMP_SWEEP"] = "in-order"
    build = subprocess.run([PPMP, "build", name, "-o", name[:-5], "--emit-c", name + ".c", "--no-memory-warnings"],
                           capture_output=True, env=env)
    if build.returncode:
        return seed, "does not build\n" + build.stderr.decode(errors="replace")[:500], [0] * 6, name, [0] * 7
    with open(name + ".c") as f:
        text = f.read()
    sweeps = [len(re.findall(kind, text)) for kind in (", many passes at once", ", in order")]
    size = int(re.search(r"#define PPMP_CELL_BITS (\d+)", text)[1])
    lanes = [int(n) for n in re.findall(r"^    const uint64_t slim = .*?W_LANE\((\d+)", text, re.M | re.S)]
    kinds = [size == n for n in (8, 16, 32, 64)] + [lanes.count(n) for n in (8, 16, 32)]
    got = run([name[:-5]], 20)
    # The program says how many of its sweeps did something, and all their passes.
    said = re.search(rb"sweeps: (\d+) (\d+) (\d+) (\d+)\n", got[2]) if got else None
    if said:
        got = got[0], got[1], got[2].replace(said[0], b"")
    sweeps += [int(x) for x in said.groups()] if said else [0] * 4
    wrong = None
    if want is not None and got != want:
        wrong = "never ends" if got is None else f"exit {got[0]}, not {want[0]}"
        if got is not None:
            a, b = want[1].split(b"\n"), got[1].split(b"\n")
            k = next((k for k in range(min(len(a), len(b))) if a[k] != b[k]), min(len(a), len(b)))
            wrong += f", first in line {k + 1} of the output\n{want[2].decode()}{got[2].decode()}"
            wrong += lines[min(k // (3 if "}T" in source else 2), len(lines) - 1)] if lines else ""
    if wrong is None:
        for end in ("", ".c"):
            os.unlink(name + end)
        os.unlink(name[:-5])
    return seed, wrong, sweeps, name, kinds


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(10**9)
    tmp = tempfile.mkdtemp(prefix="sweep-fuzz-")
    wrong, sweeps, kinds = 0, [0] * 6, [0] * 7
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) - 2)) as pool:
        for seed, what, n, name, of in pool.map(lambda k: check(first + k, tmp), range(rounds)):
            sweeps = [a + b for a, b in zip(sweeps, n)]
            kinds = [a + b for a, b in zip(kinds, of)]
            if what:
                wrong += 1
                if wrong <= 5:
                    print(f"seed {seed}: {what}\n  {name}\n")
    print(f"{rounds} programs from seed {first}, {wrong} wrong")
    for i, kind in enumerate(["many at once", "in order"]):
        print(f"  {kind}: {sweeps[i]} loops, {sweeps[2 + i]} sweeps that did {sweeps[4 + i]} passes")
    print("  programs with cells of 8, 16, 32 and 64 bits: {}, {}, {}, {}; sweeps with lanes of 8, 16 and 32: {}, {}, {}".format(*kinds))
    if not wrong:
        shutil.rmtree(tmp)
    sys.exit(wrong > 0)


if __name__ == "__main__":
    main()
