#!/usr/bin/env python3
"""Checks that `ppmp run` does the same with and without --trace.

    python3 tests/run_fuzz.py [rounds] [seed]

With --trace the step-by-step interpreter in src/interp.c runs the program, and
without it the fast one in src/fast.c does. Each round compares the output, the
error message and the exit code for a random program. The trace itself takes
memory, so the place where a memory limit is reached can only be compared with
a ppmp binary that always runs step by step. PPMP_STEPS names one, and then
each program also runs under several memory limits.
With PPMP_BUILD=1 the program is compiled too, and must also do the same. PPMP_CFLAGS
names other options for the C compiler. PPMP names the ppmp binary to test.
"""
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analysis_fuzz import PPMP
from build_fuzz import level, make, run, tidy

STEPS = os.environ.get("PPMP_STEPS")
BUILD = os.environ.get("PPMP_BUILD") == "1"


def deep(rng):
    """Programs near the limits: of nested calls, of the stack and of the tape."""
    n, body = rng.choice([90000, 99980, 99990, 99999, 100000, 100001]), level(rng, 1, 1)
    return rng.choice([
        "{:{1-1@1+}{%s};}%d 1@p" % (body, n),
        "{:{1-{1@}@1+}{%s};}%d 1@p" % (body, n - rng.randint(0, 30)),
        "{:{1-:3%%{1@}{1@};1+}{{%s}@};}%d 1@p" % (body, n),
        "0 %d[:1-:%s]p" % (rng.choice([200, 253, 254, 255, 256, 5000]), level(rng, 2, 1)),
        "%s[%s$]" % ("1 " * rng.randint(0, 9), tidy(rng, 1, 1)[0]),
        "%s%s" % (rng.choice(["9223372036854775805t", "9223372036854775806_t", "9223372036854775800 1 1 1 1ttttt"]),
                  "".join(rng.choice(["^", "^", "^^", "v", "g", "1s", ":t", "2j", "m", "3_j", "J"]) for _ in range(12))),
        "{%s}{%s}:%s@pp" % (tidy(rng, 0, 1)[0], tidy(rng, 0, 1)[0], rng.choice(["1?1", "", "0 zo;", "1zo;1"])),
        "3[%s]p" % "".join(rng.choice(["{%s}" % tidy(rng, 0, 1)[0], "1", "2", "?", ";", "@", ":", "1-"]) for _ in range(8)),
    ])


def soup(rng, depth=2):
    """Operations in any order, mostly on values that are there."""
    out = []
    for _ in range(rng.randint(3, 25)):
        pick = rng.random()
        if depth and pick < 0.2:
            a, b = soup(rng, depth - 1), soup(rng, depth - 1)
            out.append(rng.choice(["{%s}?" % a, "{%s}@" % a, "{%s}{%s};" % (a, b), "{%s}{};" % a, "{}{%s};" % a,
                                   "{%s}" % a, "3{%s}T" % a, "2{$4 5 6%s}T" % a, "3[%s1_tg1-:s]$" % a, "3s([%s0]1_tg1-s)" % a, "{%s}z@" % a]))
        elif pick < 0.45:
            out.append(rng.choice(["0 ", "1 ", "2 ", "3 ", "7 ", "8 ", "1_", "2_", "256 ", "4611686018427387903 ",
                                   "4611686018427387904_", "9223372036854775807 ", "99999999999999999999 ", '"text"']))
        else:
            out.append(rng.choice("+-*/%_&|~=<>!:$zorgsxmt^vj:zorgs+-*/%<=>!:zorgst^vgstgs1+@?;J,lbakhuwpGGSAARKD"))
    return "".join(out)


def one(seed):
    rng = random.Random(seed)
    kind = rng.random()
    text = deep(rng) if kind < 0.2 else "5 6 7 8 9 " * rng.randint(0, 3) + soup(rng) + "ppp" if kind < 0.7 else make(rng)
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "t.ppmp")
        with open(path, "w") as f:
            f.write(text)
        options = [[]]
        if STEPS:
            options += [["--max-memory", str(k)] for k in
                        [2 ** 26, 2 ** 20] + [rng.randint(67000, 72000) for _ in range(4)] + [rng.randint(72000, 200000)]]
        errors = 0
        for option in options:
            args = ["run", path, "--seed", "1"] + option
            want = run([STEPS] + args) if STEPS else run([PPMP] + args + ["--trace", os.devnull])
            if want is None:
                return "skipped"
            got = run([PPMP] + args)
            if got != want:
                return "seed %d differs with %s\n%s\n  steps: %s\n  fast:  %s" % (
                    seed, option, text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got])
            errors += want[2] != 0
        wrong = built(path, seed, text) if BUILD else None
        if wrong:
            return wrong
    return "error" if errors == len(options) else "error at some limit" if errors else "ok"


def built(path, seed, text):
    """The same for `ppmp build`. Where memory runs out is up to each, but it must."""
    limit = ["--seed", "1", "--max-memory", "60M"]
    want = run([PPMP, "run", path, "--trace", os.devnull] + limit)
    if want is None or b"memory" in want[1]:
        return None
    exe = path[:-len(".ppmp")]
    done = subprocess.run([PPMP, "build", path, "-o", exe, "--no-memory-warnings"], capture_output=True)
    if done.returncode:
        return "seed %d does not build\n%s\n%s" % (seed, text, done.stderr.decode()[-2000:])
    got = run([exe] + limit)
    if got is not None and got != want:
        return "seed %d differs\n%s\n  run:   %s\n  build: %s" % (seed, text, list(map(repr, want)), list(map(repr, got)))
    return None


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 300
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts = {}
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for result in pool.map(one, range(first, first + rounds)):
            if result not in ("ok", "error", "error at some limit", "skipped"):
                if counts.get("failed", 0) < 5:
                    print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
