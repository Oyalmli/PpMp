#!/usr/bin/env python3
"""Tests which way `ppmp build` takes.

    python3 tests/build_test.py [PPMP]

Mostly it links a program with the runtime that ppmp has in compiled form. If
that fails it compiles all of it, and nobody would notice but by the time it
takes. So this puts a `cc` in front of the real one that writes down each call.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from server import ask, server

PPMP = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "ppmp"))
# Each stores numbers that fit in cells of so many bits, some below 0.
CELLS = {"64 0": "0[:1099511627776*o1000+ts1+:9<]$1008tgp", "64 1": "0[:0x7FFFFFFFFFFFFFFF+0xFFFFFFFFFFFFFFFF&o1000+ts1+:9<]$1008tgp",
         "32 0": "0[:100000*o1000+ts1+:9<]$1008tgp", "32 1": "0[:100000_*o1000+ts1+:9<]$1008tgp",
         "16 0": "0[:1000*o1000+ts1+:9<]$1008tgp", "16 1": "0[:1000_*o1000+ts1+:9<]$1008tgp", "8 0": "0[:o1000+ts1+:9<]$1008tgp",
         "8 1": "0[:_o1000+ts1+:9<]$1008tgp"}
# There is not a runtime for each of them in programs with threads. These get a larger one.
LARGER = {"64 1": "64 0", "32 0": "32 1", "8 1": "16 1"}
# How often a loop runs that counts down, which must be known however many numbers
# the program compares with.
DOWN = "0 3000000[z7*1+1000%:tg1+sz1-:]$$" + "0 100[%s1-:]$p" % "".join(":%d>{z1+z}?" % n for n in (4, 9, 20, 50, 77))
WANT = {"64 0": 8 * 2**40, "64 1": 2**63 + 7, "32 0": 800000, "32 1": -800000, "16 0": 8000, "16 1": -8000, "8 0": 8, "8 1": -8}
# Something of everything that only the runtime does.
ALL = ('"text"G$7 5S5Gp10w2 5A5Gpp10w' "99999999999999999999:*:p10w12345678901234567*7919%p10w" "314 2f10w"
       "7 1000000000000ts 1000000000005t8s1000000000000tgp1000000000005tgP10w1000000000000t9xgp10w"
       'c:l"!",p10ww10wnp10w"abc""abd"<p"x5"b1+pi$p"12"ip$"a-b"45kww10w"long enough to be large"5hw10ww')

# What --precompute does with a program, and part of what it says about it.
EARLY = [
    ("all of it", "0[1+:1000<]p", "1M", "ran all of it"),
    ("not enough steps", "0[1+:9999999<]p", "1000", "ran the start of it"),
    ("input after a while", "0[::*1+z100+ts1+:300<]$250tgp32w,p", "1M", "ran the start of it"),
    ("input at once", ",p", "1M", "could not run any of it"),
    ("an error", '"before "w 1 0/p', "1M", "ran the start of it"),
    ("output before the input", '"a question? "w ,p32w "and an answer"w', "1M", "ran the start of it"),
    ("a system call", '1 2+p1"x"1"write ntn"Ip', "1M", "ran the start of it"),
    ("random numbers", "3 4+p10w 10r10<p", "1M", "ran the start of it"),
]

# Draws random bytes from the system before, around and after the place where it starts
# over with some seeds, and writes each draw to a file as well.
DRAWS = ("\"%s\"521 420\"open tnn\"I 9ts 'draw{8\"getentropy b\"I$:9tgz8\"write ntn\"I$}'draw 20ts"
         "{8+}2ts3t{1+}1ts{2+}2ts2u{{5-:}1ts3t}?5 1tg@p32w'draw 21ts2u{{3-:}1ts}?1 2tg@p32w"
         "{8+}2ts3t3 1tg@p32w{5*}1ts3t6 1tg@p32w'draw 22ts20tgp32w21tgp32w22tgp")


def main():
    failed = 0

    def check(name, good, about=""):
        nonlocal failed
        if not good:
            failed += 1
            print(f"FAIL {name}: {about}")

    with tempfile.TemporaryDirectory() as tmp:
        log, source, exe = (os.path.join(tmp, x) for x in ("log", "p.ppmp", "p"))
        real = shutil.which("cc")
        for name, start in (("good", ""), ("bad", 'case "$*" in *"-x none"*) echo no >&2; exit 1;; esac\n')):
            os.mkdir(os.path.join(tmp, name))
            with open(os.path.join(tmp, name, "cc"), "w") as f:
                f.write(f'#!/bin/sh\necho "$*" >> "{log}"\n{start}exec "{real}" "$@"\n')
            os.chmod(f.name, 0o755)

        def build(text, compiler, *args, **env):
            """Builds a program and runs it. Returns what it writes, the calls and what ppmp says."""
            open(log, "w").close()
            with open(source, "w") as f:
                f.write(text)
            env = {**{k: v for k, v in os.environ.items() if k not in ("PPMP_CC", "PPMP_CFLAGS")}, "TMPDIR": tmp, **env,
                   "PATH": os.path.join(tmp, compiler) + os.pathsep + os.environ["PATH"]}
            r = subprocess.run([PPMP, "build", source, "-o", exe, "--no-memory-warnings", *args], capture_output=True, text=True, env=env)
            with open(log) as f:
                calls = ["apart" if "-x none" in line else "whole" for line in f]
            done = subprocess.run([exe], capture_output=True, text=True, input="a line\n12\n")
            return done.stdout + done.stderr, calls, r.stderr

        for kind, text in CELLS.items():
            kept = os.path.join(tmp, "kept.c")
            out, calls, _ = build(text, "good", "--emit-c", kept)
            with open(kept) as f:
                bits, sign = re.search(r"#define PPMP_CELL_BITS (\d+)\n#define PPMP_CELL_SIGN (\d)", f.read()).groups()
            check(f"cells of {kind} with --emit-c", (out, calls) == (str(WANT[kind]), ["whole"]), (out, calls))
            check(f"cells of {kind}", f"{bits} {sign}" == kind, f"has {bits} {sign}")
            out, calls, said = build(text, "good")
            check(f"cells of {kind}, linked", (out, calls, said) == (str(WANT[kind]), ["apart"], ""), (out, calls, said))

            in_threads = "3{" + text + "32w7oK$}T2Rp"
            want = f"{WANT[kind]} " * 3 + "7"
            out, calls, _ = build(in_threads, "good", "--emit-c", kept)
            with open(kept) as f:
                has = " ".join(re.search(r"#define PPMP_CELL_BITS (\d+)\n#define PPMP_CELL_SIGN (\d)", f.read()).groups())
            check(f"cells of {kind} in threads", (out, has) == (want, LARGER.get(kind, kind)), (out, has))
            out, calls, said = build(in_threads, "good")
            check(f"cells of {kind} in threads, linked", (out, calls, said) == (want, ["apart"], ""), (out, calls, said))

        out, _, _ = build(DOWN, "good", "--emit-c", kept)
        with open(kept) as f:
            bits = re.search(r"#define PPMP_CELL_BITS (\d+)", f.read())[1]
        check("a loop that counts down", (out, bits) == ("340", "32"), (out, bits))

        text = CELLS["8 1"]
        with open(source, "w") as f:
            f.write(text)
        want = subprocess.run([PPMP, "run", source], capture_output=True, text=True).stdout
        out, calls, said = build(text, "bad")
        check("a compiler that cannot link it", (out, calls, said) == (want, ["apart", "whole"], ""), (out, calls, said))
        for name, value in (("PPMP_CC", os.path.join(tmp, "good", "cc")), ("PPMP_CFLAGS", "-O1")):
            out, calls, said = build(text, "good", **{name: value})
            check(name, (out, calls, said) == (want, ["whole"], ""), (out, calls, said))

        with open(source, "w") as f:
            f.write(ALL)
        r = subprocess.run([PPMP, "run", source], capture_output=True, text=True, input="a line\n12\n")
        out, calls, said = build(ALL, "good")
        check("a bit of everything", (out, calls, said) == (r.stdout + r.stderr, ["apart"], ""), (r.stdout + r.stderr, out, calls, said))
        check("a bit of everything has no error", not r.returncode, r.stderr)

        if sys.platform == "darwin":  # the numbers for open are others elsewhere
            drawn, over = os.path.join(tmp, "drawn"), 0
            with open(source, "w") as f:
                f.write(DRAWS % drawn)
            subprocess.run([PPMP, "build", source, "-o", exe, "--no-memory-warnings"], check=True, env=dict(os.environ, PPMP_CFLAGS="-O1 -DPPMP_TELL"))
            for seed in range(1, 9):
                r = subprocess.run([exe, "--seed", str(seed)], capture_output=True, text=True)
                with open(drawn, "rb") as f:
                    got = f.read()
                os.remove(drawn)
                want = [str(int.from_bytes(got[i:i + 8], "little")) for i in range(0, len(got), 8)]
                check(f"calls are not made twice, seed {seed}", len(want) == 3 and r.stdout.split()[-3:] == want, (r, want))
                over += "starting over" in r.stderr
            check("a program with calls starts over", over, "it never did")

        text, port = server()
        with open(source, "w") as f:
            f.write(text)
        subprocess.run([PPMP, "build", source, "-o", exe], check=True)
        for cmd in ([PPMP, "run", source], [exe]):
            with subprocess.Popen(cmd, stdout=subprocess.PIPE) as child:
                try:
                    child.stdout.readline()
                    got = [ask(port) for _ in range(20)]
                    check("a server: " + cmd[0], got == [b"Pong\n"] * 20, got)
                    second = subprocess.run(cmd, capture_output=True, text=True, timeout=10)
                    check("a second server", (second.returncode, second.stdout) == (1, "Port %d is taken\n" % port), second)
                finally:
                    child.kill()

        for about, text, steps, said_part in EARLY:
            with open(source, "w") as f:
                f.write(text)
            r = subprocess.run([PPMP, "run", source], capture_output=True, text=True, input="a line\n12\n")
            out, _, said = build(text, "good", "--precompute", steps)
            check(f"--precompute {steps}, {about}", out == r.stdout + r.stderr, (r.stdout + r.stderr, out))
            check(f"--precompute {steps}, {about}: what it says", said_part in said, said)
        for bad in ("", "x", "-1", "3x"):
            r = subprocess.run([PPMP, "build", source, "-o", exe, "--precompute", bad], capture_output=True, text=True)
            check(f"--precompute '{bad}'", r.returncode and "needs a number of steps" in r.stderr, r.stderr)
        left = [x for x in os.listdir(tmp) if x.startswith("ppmp-build")]
        check("temporary files", not left, left)
    print("build test: " + (f"{failed} failed" if failed else "all passed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
