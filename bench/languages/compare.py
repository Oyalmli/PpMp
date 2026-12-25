#!/usr/bin/env python3
"""Compares PPMP with C, Rust, Haskell, Java, C#, JavaScript and Python.

    python3 bench/languages/compare.py [--ppmp PATH] [--programs A,B]
                                       [--languages A,B] [--seconds N] [--json FILE]

Every program is written twice in each language: in idiomatic/ the way one
would normally write it, and in optimized/ for speed. All use one thread and
only what comes with the language. A method that makes one language faster goes
into the others too, unless it makes them slower. Languages that are not
installed are left out.

Times are those of the whole process, startup included, the best of all runs.
Every version runs at least twice, and the quick ones again in turns until
--seconds have passed (default 60). Each round has another order, since a quick
program takes longer right after a slow one. All answers must agree.
"""
import argparse
import concurrent.futures
import fcntl
import json
import math
import os
import random
import shutil
import string
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from bench import LOCK

PROGRAMS = {
    "words": "Count words",
    "sort": "Sort 3 million numbers",
    "queens": "12 queens",
    "floyd": "Shortest paths",
    "life": "Game of Life",
    "lcs": "Longest common subsequence",
    "collatz": "Collatz",
    "sieve": "Primes to 10 million",
    "pi": "Estimate pi",
}
LANGUAGES = {"C": "cc", "Rust": "rustc", "PPMP": None, "Haskell": "ghc", "Java": "javac", "C#": "dotnet", "JavaScript": "node", "Python": "python3"}
STYLES = ["idiomatic", "optimized"]
STARTUP = "startup"  # a program that only writes 0


def word_list(path):
    rng = random.Random(7)
    some = lambda: "".join(rng.choices(string.ascii_lowercase, k=rng.randint(1, 7)))
    vocabulary = sorted({some() for _ in range(20000)})
    with open(path, "w") as f:
        for _ in range(100000):
            f.write(" ".join(rng.choices(vocabulary, k=rng.randint(1, 20))) + "\n")


def build(language, style, programs, tmp, ppmp):
    """Builds one version and returns a function from a program to its command."""
    src = os.path.join(HERE, style)
    out = os.path.join(tmp, f"{language}-{style}")
    os.mkdir(out)
    exe = os.path.join(out, "programs")
    fast = style == "optimized"

    def run(*cmd, **more):
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **more)
        if r.returncode:
            sys.exit(f"{language}, {style}: {' '.join(cmd)}\n{r.stdout}")
        return r.stdout.strip()

    if language == "C":
        run("cc", *(["-O3", "-mcpu=native"] if fast else ["-O2"]), "-o", exe, src + "/programs.c")
    elif language == "Rust":
        flags = ["-C", "opt-level=3", "-C", "target-cpu=native", "-C", "panic=abort", "-C", "codegen-units=1"] if fast else ["-O"]
        run("rustc", *flags, "-o", exe, src + "/programs.rs")
    elif language == "Haskell":
        # With both Xcode and Apple's command line tools, GHC can take the system's
        # libraries from the second and a linker from the first that cannot read them.
        tools = "/Library/Developer/CommandLineTools"
        env = {**os.environ, "DEVELOPER_DIR": tools} if os.path.isdir(tools) else None
        # Without its timer (-V0) a program does not wait for that at the end, up to 10 ms.
        flags = ["-O2", "-with-rtsopts=-V0"] if fast else ["-O"]
        run("ghc", "-v0", *flags, "-outputdir", out, "-o", exe, src + "/Main.hs", env=env)
    elif language == "PPMP":
        with open(os.path.join(out, STARTUP + ".ppmp"), "w") as f:
            f.write("0p10w")
        for p in programs:
            file = os.path.join(out if p == STARTUP else src, p + ".ppmp")
            run(ppmp, "build", file, "-o", os.path.join(out, p), "--no-memory-warnings")
        return lambda p: [os.path.join(out, p)]
    elif language == "Java":
        run("javac", "-d", out, src + "/Main.java")
        home = run("java", "-XshowSettings:properties", "-version").split("java.home = ")[1].splitlines()[0]
        return lambda p: [home + "/bin/java", "-Xss16m", "-cp", out, "Main", p]
    elif language == "C#":
        for f in ("Program.cs", "bench.csproj"):
            shutil.copy(os.path.join(src, f), out)
        run("dotnet", "build", "-c", "Release", "-o", out + "/bin", cwd=out, env={**os.environ, "DOTNET_CLI_TELEMETRY_OPTOUT": "1"})
        exe = out + "/bin/bench"
    elif language == "JavaScript":
        node = run("node", "-p", "process.execPath")
        return lambda p: [node, src + "/programs.js", p]
    elif language == "Python":
        return lambda p: [shutil.which("python3"), src + "/programs.py", p]
    return lambda p: [exe, p]


def table(title, languages, rows):
    print(f"\n{title:28}" + "".join(f"{l:>12}" for l in languages))
    for name, cells in rows:
        print(f"{name:28}" + "".join(f"{c:>12}" for c in cells))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ppmp", default=os.path.join(HERE, "../../ppmp"))
    ap.add_argument("--programs", default=",".join(PROGRAMS))
    ap.add_argument("--languages", default=",".join(LANGUAGES))
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--json", help="also write the times to this file")
    args = ap.parse_args()
    names = args.programs.split(",")
    languages = args.languages.split(",")
    for given, known in ((names, PROGRAMS), (languages, LANGUAGES)):
        if set(given) - set(known):
            ap.error(f"unknown: {', '.join(set(given) - set(known))}. There is: {', '.join(known)}")
    for l in [l for l in languages if LANGUAGES[l] and not shutil.which(LANGUAGES[l])]:
        print(f"{l} is left out: {LANGUAGES[l]} is not installed")
        languages.remove(l)
    programs = names + [STARTUP]

    with tempfile.TemporaryDirectory() as tmp:
        word_list(os.path.join(tmp, "words.txt"))
        versions = [(l, s) for l in languages for s in STYLES]
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            commands = dict(zip(versions, pool.map(lambda v: build(*v, programs, tmp, os.path.abspath(args.ppmp)), versions)))

        def once(job):
            language, style, program = job
            with open(os.path.join(tmp, "words.txt") if program == "words" else os.devnull) as f:
                start = time.perf_counter()
                r = subprocess.run(commands[language, style](program), stdin=f, capture_output=True, text=True)
                ms = (time.perf_counter() - start) * 1000
            return ms, r.stdout.split() if r.returncode == 0 else r.stderr[-500:]

        jobs = [(l, s, p) for p in programs for l, s in versions]
        with open(LOCK, "w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            # The first run is not timed: macOS checks new programs, which takes long.
            with concurrent.futures.ThreadPoolExecutor(4) as pool:
                answers = dict(zip(jobs, pool.map(once, jobs)))
            wrong = [f"{' '.join(j)}: {a}" for j, (_, a) in answers.items() if a != answers[jobs[0][0], jobs[0][1], j[2]][1]]
            if wrong:
                sys.exit("OTHER ANSWERS THAN THE FIRST:\n" + "\n".join(wrong))
            runs = {job: [] for job in jobs}
            start, rounds = time.monotonic(), 0
            while rounds < 2 or time.monotonic() - start < args.seconds:
                for job in random.sample(jobs, len(jobs)):
                    if rounds < 2 or answers[job][0] < 500:
                        runs[job].append(once(job)[0])
                rounds += 1
    best = {job: min(r) for job, r in runs.items()}

    print(f"{rounds} rounds, all answers agree")
    for s in STYLES:
        table(f"{s}, ms", languages, [(PROGRAMS.get(p, "Startup only"), [f"{best[l, s, p]:.1f}" for l in languages]) for p in programs])
    first = languages[0]
    mean = lambda l, s: math.exp(sum(math.log(best[l, s, p] / best[first, s, p]) for p in names) / len(names))
    total = lambda l, s: sum(best[l, s, p] - best[l, s, STARTUP] for p in names)
    table(f"Average, {first} = 1", languages, [(s, [f"{mean(l, s):.2f}x" for l in languages]) for s in STYLES])
    table("Total without startup, ms", languages, [(s, [f"{total(l, s):.0f}" for l in languages]) for s in STYLES])
    if args.json:
        with open(args.json, "w") as f:
            json.dump([{"language": l, "style": s, "program": p, "ms": round(ms, 2)} for (l, s, p), ms in best.items()], f, indent=1)


if __name__ == "__main__":
    main()
