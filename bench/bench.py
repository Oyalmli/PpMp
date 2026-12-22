#!/usr/bin/env python3
"""Times ppmp on many kinds of programs.

    python3 bench/bench.py [options] NAME=PATH [NAME=PATH ...]

Each PATH is a ppmp binary, and the first is the one the others are compared
with. All are run in turns, and only one bench.py measures at a time, so that
a busy machine disturbs them equally. Times are the processor time of the
whole program, the best of several runs. The score is the geometric mean over
all programs of how many times faster than the first a build is.

    --run          time `ppmp run` instead of compiled programs
    --only A,B     only these programs
    --rounds N     how many times each is run (default 7)
    --dir DIR      take the programs from DIR instead of this folder
    --memory       also show peak memory
"""
import argparse
import concurrent.futures
import fcntl
import glob
import hashlib
import json
import math
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from inputs import INPUTS

LOCK = os.path.join(tempfile.gettempdir(), "ppmp-bench.lock")


def timed(cmd, stdin):
    """Processor time in ms, peak memory in MB and a hash of the output."""
    with open(stdin, "rb") as f, tempfile.TemporaryFile() as out:
        child = subprocess.Popen(cmd, stdin=f, stdout=out, stderr=subprocess.DEVNULL)
        _, status, used = os.wait4(child.pid, 0)
        child.returncode = os.waitstatus_to_exitcode(status)
        out.seek(0)
        output = out.read()
    if child.returncode:
        return None
    memory = used.ru_maxrss / (1e6 if sys.platform == "darwin" else 1e3)
    return (used.ru_utime + used.ru_stime) * 1e3, memory, hashlib.sha256(output).hexdigest()[:16]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("versions", nargs="+")
    ap.add_argument("--run", action="store_true")
    ap.add_argument("--only", default="")
    ap.add_argument("--rounds", type=int, default=7)
    ap.add_argument("--dir", default=HERE)
    ap.add_argument("--memory", action="store_true")
    args = ap.parse_args()
    versions = [v.split("=", 1) for v in args.versions]
    only = set(filter(None, args.only.split(",")))
    programs = {os.path.basename(f)[:-5]: f for f in sorted(glob.glob(os.path.join(args.dir, "*.ppmp")))}
    programs = {n: f for n, f in programs.items() if not only or n in only}
    with open(os.path.join(args.dir, "expected.json")) as f:
        expected = json.load(f)

    with tempfile.TemporaryDirectory() as tmp:
        commands = {}

        def prepare(job):
            name, file, version, ppmp = job
            ppmp = os.path.abspath(ppmp)
            if args.run:
                return (name, version), [ppmp, "run", file]
            exe = os.path.join(tmp, f"{name}.{version}")
            done = subprocess.run([ppmp, "build", file, "-o", exe, "--no-memory-warnings"], capture_output=True)
            if done.returncode:
                sys.exit(f"{version} cannot build {name}:\n{done.stderr.decode()[-1500:]}")
            timed([exe], os.devnull) if name not in INPUTS else None  # the first start is slow
            return (name, version), [exe]

        jobs = [(n, f, v, p) for n, f in programs.items() for v, p in versions]
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            commands = dict(pool.map(prepare, jobs))

        print(f"{'ms':12}" + "".join(f"{v:>16}" for v, _ in versions))
        logs, wrong = {v: 0.0 for v, _ in versions}, []
        for name in programs:
            stdin = os.devnull
            if name in INPUTS:
                stdin = os.path.join(tmp, "input")
                with open(stdin, "wb") as f:
                    f.write(INPUTS[name]())
            best = {v: (math.inf, 0) for v, _ in versions}
            with open(LOCK, "w") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                for i in range(args.rounds):
                    k = i % len(versions)
                    for v, _ in versions[k:] + versions[:k]:
                        got = timed(commands[name, v], stdin)
                        if got is None or got[2] != expected[name]:
                            wrong.append(f"{name} ({v})")
                            continue
                        best[v] = min(best[v], got[:2])
            first = best[versions[0][0]][0]
            row = f"{name:12}"
            for v, _ in versions:
                logs[v] += math.log(first / best[v][0]) if best[v][0] < math.inf else 0
                row += f"{best[v][0]:9.1f}" + (f" {first / best[v][0]:5.2f}x" if v != versions[0][0] else " " * 7)
                row += f" {best[v][1]:4.0f}MB" if args.memory else ""
            print(row, flush=True)
        print(f"{'score':12}" + "".join(f"{math.exp(logs[v] / max(1, len(programs))):15.3f}x" for v, _ in versions))
    if wrong:
        sys.exit("WRONG ANSWERS: " + ", ".join(sorted(set(wrong))))


if __name__ == "__main__":
    main()
