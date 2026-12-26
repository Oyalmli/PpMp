#!/usr/bin/env python3
"""The AoC trials: all days of Advent of Code 2022 in PPMP, against the same methods in C.

    python3 bench/aoc2022/trials.py [--days 1,5-9] [--size real|large] [--runs N]
                                    [--inputs DIR] [NAME=PATH ...]

Each PATH is a ppmp binary (default: now=./ppmp). Every program prints both
parts. The answers must be those of the C version. Times are the processor time
of the whole program, the best of all runs in turns, in milliseconds, without
the time that a program needs which does nothing.

Days that C needs less than LEAST ms for count in the total but not in the average,
since most of what one sees there is chance.

The inputs come from aoc_inputs.py. With --inputs they are the files day01.txt to
day25.txt in DIR, such as your own; days without a file are left out.
"""
import argparse
import concurrent.futures
import fcntl
import math
import os
import random
import resource
import subprocess
import sys
import tempfile

LEAST = 1
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import aoc_inputs
from bench import LOCK


def timed(exe, file, limit):
    """The processor time in ms, and what it printed or how it failed."""
    with open(file) as f:
        before = resource.getrusage(resource.RUSAGE_CHILDREN)
        try:
            r = subprocess.run([exe], stdin=f, capture_output=True, timeout=limit)
        except subprocess.TimeoutExpired:
            return limit * 1000, "too slow"
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
    ms = (after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime) * 1000
    return ms, r.stdout.decode() if r.returncode == 0 else f"exit {r.returncode}: {r.stderr.decode()[-300:]}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("versions", nargs="*", default=["now=./ppmp"])
    ap.add_argument("--days", default="1-25")
    ap.add_argument("--size", choices=["real", "large"], default="large")
    ap.add_argument("--runs", type=int, default=7)
    ap.add_argument("--inputs")
    ap.add_argument("--answers", action="store_true", help="show them")
    args = ap.parse_args()
    versions = [v.split("=", 1) for v in args.versions]
    days = [d for part in args.days.split(",") for a, _, b in [part.partition("-")] for d in range(int(a), int(b or a) + 1)]
    sys.setrecursionlimit(100000)

    with tempfile.TemporaryDirectory() as tmp:
        def prepare(day):
            name = f"day{day:02}"
            source, exe = os.path.join(HERE, name), os.path.join(tmp, name)
            file = os.path.join(args.inputs, name + ".txt") if args.inputs else exe + ".txt"
            if args.inputs and not os.path.exists(file):
                return None
            if not args.inputs:
                with open(file, "w") as f:
                    f.write(aoc_inputs.make(day, args.size == "large"))
            for command in [["cc", "-O2", "-Wall", "-o", exe + ".C", source + ".c"]] + [
                    [os.path.abspath(path), "build", source + ".ppmp", "-o", f"{exe}.{v}", "--no-memory-warnings"] for v, path in versions]:
                r = subprocess.run(command, capture_output=True, text=True)
                if r.returncode or r.stderr:
                    print(r.stderr[-1500:], file=sys.stderr)
            return day, exe, file

        with concurrent.futures.ThreadPoolExecutor(5) as pool:
            jobs = list(filter(None, pool.map(prepare, days)))
        nothing = os.path.join(tmp, "nothing")
        subprocess.run(["cc", "-O2", "-x", "c", "-o", nothing, "-"], input=b"int main(void){return 0;}", check=True)

        names = ["C"] + [v for v, _ in versions]
        with open(LOCK, "w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            start = min(timed(nothing, os.devnull, 10)[0] for _ in range(30))
            best, said = {}, {}
            for r in range(args.runs):
                turns = [(day, exe, file, v) for day, exe, file in jobs for v in names if os.path.exists(f"{exe}.{v}")]
                for day, exe, file, v in random.sample(turns, len(turns)):
                    ms, out = timed(f"{exe}.{v}", file, 5)
                    best[day, v] = min(best.get((day, v), math.inf), max(ms - start, 0.01))
                    if said.setdefault((day, v), out) != out:
                        said[day, v] = "not the same each time"

    print(f"{'day':4}{'C':>8}" + "".join(f"{v:>10}{'/C':>7}" for v, _ in versions))
    logs, wrong = {v: [] for v, _ in versions}, 0
    for day, _, _ in jobs:
        c = best.get((day, "C"))
        row = f"{day:<4}{c or 0:8.1f}"
        for v, _ in versions:
            ms = best.get((day, v))
            if ms is None:
                row += f"{'-':>10}{'':7}"
                wrong += 1
                continue
            row += f"{ms:10.1f}" + (f"{ms / c:7.2f}" if c and c >= LEAST else f"{'':7}")
            if c and c >= LEAST:
                logs[v].append(math.log(ms / c))
            if c and said[day, v] != said[day, "C"]:
                wrong += 1
                row += f"  OTHER ANSWER: {said[day, v][:300]!r}, C says {said[day, 'C'][:200]!r}"
        print(row)
        if args.answers:
            print("    " + said.get((day, "C"), said.get((day, versions[0][0]), "")).replace("\n", "\n    "))
    for v, _ in versions:
        total = [sum(best[d, w] for d, _, _ in jobs if (d, v) in best and (d, "C") in best) for w in ("C", v)]
        if logs[v]:
            print(f"{v}: {math.exp(sum(logs[v]) / len(logs[v])):.2f} times as long as C on average, {total[1]:.0f} ms against {total[0]:.0f} in total")
    sys.exit(bool(wrong))


if __name__ == "__main__":
    main()
