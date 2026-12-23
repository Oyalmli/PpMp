#!/usr/bin/env python3
"""Checks that `ppmp run` does the same when compiled code takes over.

    python3 tests/handover_test.py [rounds] [seed]

First come programs that run for long enough, so that it happens as it does for
everyone, wherever the program is by then. Then come random programs. They are
short, so with PPMP_SWITCH=N the hand-over happens after N steps, and ppmp waits
for the compiler. PPMP_SWITCH=off is the interpreter alone, and with
PPMP_SWITCH=tell ppmp says when it happens.
PPMP names the ppmp binary to test.
"""
import concurrent.futures
import os
import platform
import random
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_fuzz
import calls_fuzz
import text_fuzz
from analysis_fuzz import PPMP

TELL = b"taking over\n"
# Each takes the interpreter about half a second.
LONG = {
    "calls": "{:2<{}{:1-1@z2-1@+};}$ 37 1@p10w",
    "a line for each pass": "1[:p32w:3000%!{0 90000[:r+z1-:]$p10w}?1+:3000000<]$",
    "random numbers": "0 30000000[z10u+z1-:]$p10w 5[100up32w1-:]$",
    "an error at the end": '"start"w10w0 200000000[z1+z1-:]$p10w 1 0/',
    "too few values": "0 200000000[z1+z1-:]$p10w $",
    "deep calls": "{:{1-1@1+}{};}$ 0 600[90000 1@r+z1-:]$p10w",
    "too many calls": "0 200000000[z1+z1-:]$p10w{1@1+}1@",
    "large numbers": '12345678901234567890123 0 200000000[z1+z1-:]$+p10w "a longer text than eight bytes"w10w',
    "a guess that is wrong": "{1}5ts0 60000000[z5tg@+z1-:]$p10w{2 3}5ts0 9[z5tg@++z1-:]$p10w",
    "the end of the input twice": "c$c$clp10w0 200000000[z1+z1-:]$p10wclp10w",
    "far cells and the map": "0 6000000[:1000003*t:szg+z1-:]$p10w 1000000[::77*S1-:]$ 0 1000000[:77*Gr+z1-:]$p10w",
}


def run(path, when, data=b"1 2\nthree\n", timeout=10):
    r = subprocess.run([PPMP, "run", path, "--seed", "3"], input=data, capture_output=True, timeout=timeout, env={**os.environ, "PPMP_SWITCH": when})
    return r.stdout, r.stderr, r.returncode


def write(folder, text):
    path = os.path.join(folder, "t.ppmp")
    with open(path, "w") as f:
        f.write(text)
    return path


def long_one(name):
    with tempfile.TemporaryDirectory() as folder:
        path = write(folder, LONG[name])
        try:
            want, got = run(path, "off"), run(path, "tell")
        except subprocess.TimeoutExpired:
            return f"{name}: it goes on"
    if TELL not in got[1]:
        return f"{name}: nothing took over: {got[1][-300:]}"
    got = got[0], got[1].replace(TELL, b""), got[2]
    return "" if got == want else f"{name}: {[str(x)[-200:] for x in got]}, not {[str(x)[-200:] for x in want]}"


def answers():
    """Each line gets its answer at once, also around the time of the hand-over."""
    with tempfile.TemporaryDirectory() as folder:
        path = write(folder, "[c:{:w1000[1-:]$}?]")
        with subprocess.Popen([PPMP, "run", path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              env={**os.environ, "PPMP_SWITCH": "tell"}) as p:
            for i in range(40):
                line = b"line %d\n" % i
                p.stdin.write(line)
                p.stdin.flush()
                if (got := p.stdout.readline()) != line:
                    p.kill()
                    return f"answers: {got}, not {line}"
                time.sleep(0.01)
            rest, errors = p.communicate(timeout=10)
    return "" if (rest, errors, p.returncode) == (b"", TELL, 0) else f"answers: {rest}, {errors}, {p.returncode}"


def nobody_reads():
    """A program whose output goes nowhere ends."""
    with tempfile.TemporaryDirectory() as folder:
        path = write(folder, "1[:p10w1+1]")
        with subprocess.Popen([PPMP, "run", path], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as p:
            start = time.monotonic()
            while time.monotonic() - start < 0.4:
                p.stdout.readline()
            p.stdout.close()
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()
                return "nobody reads: it goes on"
    return ""


def short_one(seed):
    rng = random.Random(seed)
    pick, data = seed % 3, build_fuzz.INPUT
    if pick == 2:
        text, data = text_fuzz.sums(rng) if rng.random() < 0.2 else text_fuzz.Maker(rng).program(), text_fuzz.some_input(rng)
    else:
        text = (build_fuzz, calls_fuzz)[pick].make(rng)
    if rng.random() < 0.1:
        text = "20000[:p32w1-:]$" + text  # more output than the buffer holds
    steps = rng.choice([1, 3, 10, 30, 100, 300, 1000, 10000, 100000])
    with tempfile.TemporaryDirectory() as folder:
        path = write(folder, text)
        try:
            want = run(path, "off", data, 3)
        except subprocess.TimeoutExpired:
            return "skipped"
        if b"memory" in want[1]:
            return "skipped"
        try:
            got = run(path, str(steps), data)
        except subprocess.TimeoutExpired:
            got = "it goes on", "", 0
    if got == want:
        return "error" if want[2] else "ok"
    return f"seed {seed} differs after {steps} steps\n{text}\n  off: {[str(x)[-300:] for x in want]}\n  on:  {[str(x)[-300:] for x in got]}"


def main():
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        print("there is no hand-over on this system")
        return 0
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts = {}
    with concurrent.futures.ThreadPoolExecutor(5) as pool:
        jobs = [pool.submit(f) for f in (answers, nobody_reads)] + [pool.submit(long_one, name) for name in LONG]
        for job in jobs:
            if job.result():
                print("FAIL", job.result())
            result = "failed" if job.result() else "long"
            counts[result] = counts.get(result, 0) + 1
        for result in pool.map(short_one, range(first, first + rounds)):
            if result not in ("ok", "error", "skipped"):
                print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
