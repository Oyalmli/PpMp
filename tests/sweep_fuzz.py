#!/usr/bin/env python3
"""Checks the sweeps of compiled programs, see src/sweep.c.

    python3 tests/sweep_fuzz.py [rounds] [seed]

Each round makes a program with several loops that go along the tape in steps:
they add up, copy, compare and set cells, in rows that may overlap, meet a large
number or leave the window. After each loop the program prints what is on the
stack, MP and all cells near those it used. The interpreter, which has no
sweeps, must print the same. PPMP names the ppmp binary to test.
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


class Loop:
    """One loop. Its counter i is on top of the stack and a sum below it."""

    def __init__(self, rng):
        self.rng = rng
        # Rows start near this cell: anywhere, or where the window ends.
        self.base = rng.choice([0, 0, 0, 0, 1000, -16384, -16500, 131072 - 700, 131584 - 700, 262144 - 900, 10**12])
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
        return out + "t" + rng.choice(["", "", "", "", "^", "v", "^^", "3j"])

    def leaf(self, i):
        """Pushes a value. `i` is the operation that gets a copy of i."""
        rng = self.rng
        pick = rng.random()
        if pick < 0.6:
            return i + self.place() + "g"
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
            out += self.leaf("o") + rng.choice("+++--*<>=~")
        for _ in range(rng.choice([0, 0, 0, 1, 2])):
            out += rng.choice(["3%", "8%", "7*", "2/", "10/", "_", "!", ":*", "100<", "1+", "!!", "1000003%"])
        return out

    def step(self, depth=1):
        """Some operations that leave i on top."""
        rng = self.rng
        pick = rng.random()
        if pick < 0.38:
            return self.value() + "o" + self.place() + "s"
        if pick < 0.55:
            return self.value() + rng.choice(["r+z", "r+z", "r+z", "rz-z", "r~z", "roo<{$}{z$};z", "roo>{$}{z$};z", "rz$z"])
        if pick < 0.63:
            return self.value() + self.num(rng.choice(self.cells)) + rng.choice(["tg+s", "tg+s", "ts", "tgoo<{z}?$s", "t{gs}?"])
        if pick < 0.66:
            return "z1103515245*12345+2147483648%z"
        if pick < 0.7:
            return rng.choice(["^", "v", "^1s", "g1+s"])
        if depth:
            a, b = (self.steps(depth - 1) for _ in "ab")
            return self.value() + (f"{{{a}}}?" if rng.random() < 0.6 else f"{{{a}}}{{{b}}};")
        return ":" + self.place() + "g1+s"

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
        if rng.random() < 0.9:
            out += f"0[:{num(self.base - 60)}+t:{fill}s1+:{rng.choice([900, 2300])} <]$"
        for _ in range(rng.choice([0, 0, 1, 3])):
            big = rng.choice(["99999999999999999999 ", "4611686018427387903 ", "4611686018427387904_", '"a long text"',
                              "1152921504606846976 ", "2305843009213693952 ", "99999999999999 "])
            out += f"{big}{num(self.base + rng.randint(-60, 2200))}ts"
        out += num(self.base + rng.randint(0, 1000)) + "t"
        body = self.steps()
        total = rng.choice(["0 "] * 6 + ["5 ", "1000000 ", "4611686018427380000 ", "1152921504606846000 ", "99999999999999999999 "])
        first = rng.choice([0, 0, 1, 2, rng.randint(0, 400)])
        kind = rng.random()
        if kind < 0.45:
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
        return out


def program(rng):
    return "\n".join(Loop(rng).text() for _ in range(LOOPS)) + "\n"


def run(command, seconds):
    try:
        r = subprocess.run(command, capture_output=True, timeout=seconds, stdin=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        return None
    return r.returncode, r.stdout, r.stderr.replace(b"ppmp: ", b"")


def check(seed, tmp):
    source = program(random.Random(seed))
    # Each loop that never ends would hide those after it.
    lines = []
    for i, text in enumerate(source.splitlines()):
        name = os.path.join(tmp, f"{seed}_{i}.ppmp")
        with open(name, "w") as f:
            f.write(text)
        if run([PPMP, "run", name], 0.5) is not None:
            lines.append(text)
        os.unlink(name)
    name = os.path.join(tmp, f"{seed}.ppmp")
    with open(name, "w") as f:
        f.write("\n".join(lines) + "\n")
    want = run([PPMP, "run", name], 20)
    build = subprocess.run([PPMP, "build", name, "-o", name[:-5], "--emit-c", name + ".c", "--no-memory-warnings"],
                           capture_output=True)
    if build.returncode:
        return seed, "does not build\n" + build.stderr.decode(errors="replace")[:500], 0, name
    with open(name + ".c") as f:
        sweeps = len(re.findall(r"^SWEEP sweep", f.read(), re.M))
    got = run([name[:-5]], 20)
    wrong = None
    if want is not None and got != want:
        wrong = "never ends" if got is None else f"exit {got[0]}, not {want[0]}"
        if got is not None:
            a, b = want[1].split(b"\n"), got[1].split(b"\n")
            k = next((k for k in range(min(len(a), len(b))) if a[k] != b[k]), min(len(a), len(b)))
            wrong += f", first in line {k + 1} of the output\n{want[2].decode()}{got[2].decode()}"
            wrong += lines[min(k // 2, len(lines) - 1)] if lines else ""
    if wrong is None:
        for end in ("", ".c"):
            os.unlink(name + end)
        os.unlink(name[:-5])
    return seed, wrong, sweeps, name


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(10**9)
    tmp = tempfile.mkdtemp(prefix="sweep-fuzz-")
    wrong = sweeps = 0
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) - 2)) as pool:
        for seed, what, n, name in pool.map(lambda k: check(first + k, tmp), range(rounds)):
            sweeps += n
            if what:
                wrong += 1
                if wrong <= 5:
                    print(f"seed {seed}: {what}\n  {name}\n")
    print(f"{rounds} programs from seed {first}, {sweeps} sweeps, {wrong} wrong")
    if not wrong:
        shutil.rmtree(tmp)
    sys.exit(wrong > 0)


if __name__ == "__main__":
    main()
