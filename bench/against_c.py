#!/usr/bin/env python3
"""Compares compiled PPMP programs with the same programs written in C.

    python3 bench/against_c.py [--only A,B] NAME=PATH [NAME=PATH ...]

Each PATH is a ppmp binary. The programs are in bench/against_c, NAME.ppmp
beside NAME.c. Times are the processor time of the whole program, the best of
five runs, followed by how many times longer than the C program that is.
"""
import argparse
import concurrent.futures
import fcntl
import glob
import math
import os
import subprocess
import sys
import tempfile

from bench import LOCK, timed

PROGRAMS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "against_c")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("versions", nargs="+")
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    versions = [v.split("=", 1) for v in args.versions]
    only = set(filter(None, args.only.split(",")))
    names = [os.path.basename(f)[:-5] for f in sorted(glob.glob(os.path.join(PROGRAMS, "*.ppmp")))]
    names = [n for n in names if not only or n in only]

    with tempfile.TemporaryDirectory() as tmp:

        def prepare(name):
            file, exe = os.path.join(PROGRAMS, name), os.path.join(tmp, name)
            subprocess.run(["cc", "-O2", "-w", "-o", exe + ".c", file + ".c"], check=True)
            for v, ppmp in versions:
                build = [os.path.abspath(ppmp), "build", file + ".ppmp", "-o", exe + "." + v, "--no-memory-warnings"]
                subprocess.run(build, check=True)

        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            list(pool.map(prepare, names))

        print(f"{'ms':10}{'C':>8}" + "".join(f"{v:>16}" for v, _ in versions))
        logs, wrong = [0.0] * len(versions), []
        for name in names:
            with open(LOCK, "w") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                runs = {}
                for _ in range(5):
                    for v in ["c"] + [v for v, _ in versions]:
                        runs.setdefault(v, []).append(timed([os.path.join(tmp, name + "." + v)], os.devnull))
            c = min(r[0] for r in runs["c"])
            row = f"{name:10}{c:8.1f}"
            for i, (v, _) in enumerate(versions):
                if any(r is None or r[2] != runs["c"][0][2] for r in runs[v]):
                    wrong.append(f"{name} ({v})")
                    row += f"{'wrong':>16}"
                    continue
                best = min(r[0] for r in runs[v])
                logs[i] += math.log(best / c)
                row += f"{best:9.1f}{best / c:6.2f}x"
            print(row, flush=True)
        print(f"{'mean':18}" + "".join(f"{math.exp(x / max(1, len(names))):15.2f}x" for x in logs))
    if wrong:
        sys.exit("OTHER ANSWERS THAN C: " + ", ".join(wrong))


if __name__ == "__main__":
    main()
