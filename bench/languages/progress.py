#!/usr/bin/env python3
"""Shows how PPMP got faster: times the compared programs with each of its versions.

    python3 bench/languages/progress.py [--programs A,B] [--seconds N]

Builds every version in progress/versions.csv from its commit and lets it build
the programs as they were written then. Before that a program has its first form.
They are timed together with the other languages, like in compare.py, whose eleven
programs are the nine there and the two in extra/, which only have one form.

Writes to build/progress/: the times as CSV files, progress.html to open in a
browser, and page.html, which is the page alone, for an artifact of the type Data.
The programs themselves are shown below the graphs, with the colors that the
visualizer has. To add a version, commit it and add its commit to progress/versions.csv.

It takes about five minutes: two rounds of everything, and more without the slow
ones until --seconds have passed (default 240). Quick ones run twelve times a round.
All answers must agree.
"""
import argparse
import concurrent.futures
import csv
import datetime
import fcntl
import html
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time

import compare
from compare import HERE, LANGUAGES, LOCK, STYLES

ROOT = os.path.abspath(os.path.join(HERE, "../.."))
PARTS = os.path.join(HERE, "progress")
OUT = os.path.join(ROOT, "build/progress")
SLOW = 400  # ms; what takes longer is timed twice
QUICK = 30  # ms; what takes less varies most, and is timed TURNS times in every round but the first
TURNS = 12
EXTRA = ["fib", "long"]
PROGRAMS = {
    "floyd": ("Shortest paths", "Finds the shortest way between all pairs of 400 towns: 64 million small steps over one table."),
    "life": ("Game of Life", "Plays 400 rounds on a board of 128 by 128, where each cell looks at its eight neighbours."),
    "lcs": ("Common subsequence", "Finds the longest series that two lists of 3,000 numbers share. Each step needs the result of the one before."),
    "sieve": ("Primes", "Adds up the primes below 10 million by crossing out numbers in one long row."),
    "sort": ("Sorting", "Sorts 3 million numbers. Ordinary PPMP has a quicksort written by hand, while the other languages call their library. Tuned, all of them count how often each value occurs."),
    "fib": ("Recursion", "Works out the 40th Fibonacci number with a function that calls itself, about 330 million times in all. The newest PPMP gets by with 350,000 calls."),
    "queens": ("12 queens", "Counts the ways to place 12 queens on a board so that none attacks another."),
    "words": ("Counting words", "Counts how often each word occurs in a text of a million words."),
    "collatz": ("Collatz", "Finds the longest Collatz chain from a start below 600,000. Every language keeps the lengths of the chains from there in one row."),
    "pi": ("Estimating pi", "Throws 3 million random points at a square and counts those inside the circle. The random numbers have 64 bits, more than PPMP keeps in its small numbers."),
    "long": ("Very long numbers", "Does 100,000 additions that build a number of about 20,900 digits. C and Rust have no such numbers built in, so they are left out."),
}


def git(*args, check=True):
    return subprocess.run(["git", "-C", ROOT, *args], check=check, capture_output=True, text=True).stdout


def read(*path):
    with open(os.path.join(*path)) as f:
        return f.read()


def styles(program):
    return ["idiomatic"] if program in EXTRA else STYLES


def source(commit, style, program):
    """A program as it was at a commit, or else in its first form."""
    if program in EXTRA:
        return read(HERE, "extra", program + ".ppmp")
    file = f"bench/languages/{style}/{program}.ppmp"
    if not git("ls-tree", commit, file):
        added = git("log", "--diff-filter=A", "--format=%h", "--", file).split()
        if not added:  # it is new, and not committed yet
            return read(ROOT, file)
        commit = added[-1]
    return git("show", f"{commit}:{file}")


def compiler(commit):
    """Builds ppmp as it was at a commit, unless that is done, and returns its directory."""
    dir = os.path.join(OUT, "versions", commit)
    if not os.path.exists(os.path.join(dir, "ppmp")):
        shutil.rmtree(dir, ignore_errors=True)
        os.makedirs(dir)
        files = subprocess.run(["git", "-C", ROOT, "archive", commit], check=True, capture_output=True).stdout
        subprocess.run(["tar", "x", "-C", dir], check=True, input=files)
        r = subprocess.run(["make", "-j3", "ppmp"], cwd=dir, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            sys.exit(f"version {commit}: {r.stdout[-2000:]}")
    return dir


def ppmp_jobs(versions, programs, tmp, pool):
    """The command for each version, style and program. What would be built twice from the same is built once."""
    trees = {v["commit"]: git("ls-tree", "-r", v["commit"], "--", "src", "tools", "Makefile") for v in versions}
    first = {}
    for v in versions:
        first.setdefault(trees[v["commit"]], v["commit"])
    dirs = dict(zip(first, pool.map(compiler, first.values())))
    builds, jobs = {}, {}
    for v in versions:
        for p in programs:
            for s in styles(p):
                text = source(v["commit"], s, p)
                exe = builds.setdefault((trees[v["commit"]], text), os.path.join(tmp, f"{v['commit']}-{s}-{p}"))
                jobs[v["commit"], s, p] = exe, text

    def build(item):
        (tree, text), exe = item
        with open(exe + ".ppmp", "w") as f:
            f.write(text)
        r = subprocess.run([os.path.join(dirs[tree], "ppmp"), "build", exe + ".ppmp", "-o", exe], cwd=tmp, capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"{os.path.basename(exe)}: {r.stdout}{r.stderr}")

    list(pool.map(build, builds.items()))
    return jobs


def measure(commands, words, seconds):
    """Runs commands, which are keyed by themselves and have a program, and returns the best times and the rounds."""
    def once(command):
        with open(words if commands[command] == "words" else os.devnull) as f:
            start = time.perf_counter()
            r = subprocess.run(command, stdin=f, capture_output=True, text=True)
            ms = (time.perf_counter() - start) * 1000
        return ms, r.stdout.split() if r.returncode == 0 else r.stderr[-500:]

    with open(LOCK, "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        # The first run is not timed: macOS checks new programs, which takes long.
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            answers = dict(zip(commands, pool.map(lambda c: once(c)[1], commands)))
        right = {}
        for command, program in commands.items():
            if right.setdefault(program, answers[command]) != answers[command]:
                sys.exit(f"OTHER ANSWER THAN THE FIRST: {' '.join(command)}: {answers[command]}, not {right[program]}")
        best, rounds, start = {}, 0, time.monotonic()
        while rounds < 2 or time.monotonic() - start < seconds:
            turns = [c for c in commands for _ in range(TURNS if best.get(c, SLOW) < QUICK else 1)]
            for command in random.sample(turns, len(turns)):
                if rounds < 2 or best[command] < SLOW:
                    best[command] = min(best.get(command, float("inf")), once(command)[0])
            rounds += 1
    return best, rounds


def fill(text, **values):
    for name, value in values.items():
        assert text.count("{{" + name + "}}") == 1, name
        text = text.replace("{{" + name + "}}", value)
    return text


def tokens(text):
    """What a program is made of. Two that only differ in how they are laid out, or in the base
    of a number, have the same."""
    found = [t for t in re.findall(r'#[^\n]*|"(?:\\.|[^"\\])*"|0x[0-9a-fA-F]+|0[ob][0-9]+|[0-9]+|\S', text) if t[0] != "#"]
    return [int(t, 0) if re.match("0[xob].", t) else int(t) if t.isdecimal() else t for t in found]


def highlight(text):
    """A program as HTML, with the groups of operations from the visualizer."""
    table = re.search(r"GROUP_OF = \{(.*?)\};", read(ROOT, "web/groups.js"))[1]
    group = {c: name for name, chars in re.findall(r'(\w+): "(.*?)"', table) for c in chars}
    parts = []  # neighbours in the same colour are one part
    for t in re.findall(r'#[^\n]*|"(?:\\.|[^"\\])*"|0x[0-9a-fA-F]+|0[ob][0-9]+|[0-9]+|\'[A-Za-z_]\w*|\s+|\S', text):
        kind = "note" if t[0] == "#" else "string" if t[0] == '"' else group.get(t[0], "")
        if len(t) > 2 and t[0] == "0":
            kind = {"x": "hex", "o": "octal", "b": "binary"}.get(t[1], kind)
        if parts and parts[-1][0] == kind:
            parts[-1][1] += t
        else:
            parts.append([kind, t])
    return "".join(f'<i class="pp-{kind}">{html.escape(t)}</i>' if kind else html.escape(t) for kind, t in parts)


def write_code(programs):
    """Every program, of which the page shows one."""
    for p in programs:
        for s in styles(p):
            text = read(HERE, "extra" if p in EXTRA else s, p + ".ppmp").strip()
            hidden = "" if (p, s) == (programs[0], "idiomatic") else " hidden"
            yield f'    <pre class="gf-code" data-program="{p}" data-style="{s}" tabindex="0" aria-label="{PROGRAMS[p][0]} in PPMP"{hidden}><code>{highlight(text)}</code></pre>'


def write_page(tables, programs, rounds):
    logo = lambda name: re.search(r"<svg[^>]*>(.*)</svg>", read(PARTS, "logos", name + ".svg"), re.S)[1].strip()
    logos = {l: logo(l.lower().replace("#", "sharp")) for l in LANGUAGES}
    versions, today = tables["versions"], datetime.date.today()
    options = "\n".join(f'          <option value="{p}">{PROGRAMS[p][0]}</option>' for p in programs)
    page = fill(read(PARTS, "page.html"), LOGO=logos["PPMP"], LOGOS=json.dumps(logos), ROUNDS=str(rounds), TURNS=str(1 + (rounds - 1) * TURNS),
                FIRST=versions[0]["day"], LAST=versions[-1]["day"], MEASURED=f"{today.day} {today:%B %Y}",
                OPTIONS=options, CODE_OPTIONS=options, CODE="\n".join(write_code(programs)),
                ABOUT="\n".join(f'    <p class="gf-about" id="{p}"{" hidden" if p != programs[0] else ""}>{PROGRAMS[p][1]}</p>' for p in programs))
    with open(os.path.join(OUT, "page.html"), "w") as f:
        f.write(page)
    with open(os.path.join(OUT, "progress.html"), "w") as f:
        f.write(fill(read(PARTS, "local.html"), TABLES=json.dumps(tables), PAGE=page))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--programs", default=",".join(PROGRAMS))
    ap.add_argument("--seconds", type=float, default=240)
    args = ap.parse_args()
    programs = args.programs.split(",")
    if set(programs) - set(PROGRAMS):
        ap.error(f"unknown: {', '.join(set(programs) - set(PROGRAMS))}. There is: {', '.join(PROGRAMS)}")
    languages = [l for l, tool in LANGUAGES.items() if tool and shutil.which(tool)]
    with open(os.path.join(PARTS, "versions.csv"), newline="") as f:
        versions = list(csv.DictReader(f))
    for i, v in enumerate(versions):
        date = datetime.datetime.fromisoformat(git("log", "-1", "--format=%ad", "--date=format:%Y-%m-%dT%H:%M", v["commit"]).strip())
        versions[i] = {"n": str(i + 1), "commit": v["commit"], "day": f"{date.day} {date:%B %Y}", "time": f"{date:%H:%M}", "change": v["change"]}
    os.makedirs(OUT, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(4) as pool:
        words = os.path.join(tmp, "words.txt")
        compare.word_list(words)
        ours = ppmp_jobs(versions, programs, tmp, pool)
        folders = {s: [p for p in programs if (p in EXTRA) == (s == "extra")] for s in [*STYLES, "extra"]}
        wanted = [(l, s) for l in languages for s in folders if folders[s]]
        runs = dict(zip(wanted, pool.map(lambda w: compare.build(*w, folders[w[1]], tmp, None), wanted)))
        others = {(l, "idiomatic" if s == "extra" else s, p): tuple(runs[l, s](p))
                  for l, s in wanted for p in folders[s] if not (p == "long" and l in ("C", "Rust"))}
        commands = {(exe,): p for (_, _, p), (exe, _) in ours.items()}
        commands.update({command: p for (_, _, p), command in others.items()})
        best, rounds = measure(commands, words, args.seconds)

    tables = {"versions": versions, "ppmp": [], "languages": []}
    for p in programs:
        for s in styles(p):
            before = None
            for v in versions:
                exe, text = ours[v["commit"], s, p]
                tables["ppmp"].append({"n": v["n"], "program": p, "style": s, "ms": f"{best[exe,]:.2f}", "rewritten": str(int(before not in (None, tokens(text))))})
                before = tokens(text)
    for (l, s, p), command in others.items():
        tables["languages"].append({"language": l, "program": p, "style": s, "ms": f"{best[command]:.2f}"})
    for name, rows in tables.items():
        with open(os.path.join(OUT, name + ".csv"), "w", newline="") as f:
            w = csv.DictWriter(f, rows[0])
            w.writeheader()
            w.writerows(rows)
    write_page(tables, programs, rounds)

    print(f"{rounds} rounds, all answers agree. Times in ms, * where the program was rewritten too")
    print(" " * 20 + "".join(f"{v['commit']:>9}" for v in versions))
    for p in programs:
        for s in styles(p):
            print(f"{p + (', tuned' if s == 'optimized' else ''):20}" + "".join(f"{float(r['ms']):8.1f}{'*' if r['rewritten'] == '1' else ' '}" for r in tables["ppmp"] if (r["program"], r["style"]) == (p, s)))
    print(f"Open {os.path.relpath(os.path.join(OUT, 'progress.html'))} in a browser to see the graphs.")


if __name__ == "__main__":
    main()
