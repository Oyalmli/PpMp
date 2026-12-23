#!/usr/bin/env python3
"""Checks the memory analysis against what programs really do.

    python3 tests/analysis_fuzz.py [rounds] [seed]

Each round makes a random program, asks `ppmp build --explain-memory` what
every loop and block does, runs the program with `ppmp run --trace` and
compares. A claim such as "runs 7 times" or "each pass leaves the stack
height and MP where they were" must hold for what the trace shows. PPMP
names the ppmp binary to test.
"""
import json
import os
import random
import re
import subprocess
import sys
import tempfile
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.environ.get("PPMP", os.path.join(ROOT, "ppmp"))
STEPS = 30000  # trace records read before the program is stopped
STATS = {}     # how often each kind of claim was made, and met in a run


def body(rng, depth, height):
    """A random run of operations for a stack of at least `height` values."""
    out = []
    for _ in range(rng.randint(1, 7)):
        pick = rng.random()
        if pick < 0.22:
            out.append(str(rng.choice([0, 1, 1, 2, 3, 5, 7, 200])))
            out.append(" ")
            height += 1
        elif pick < 0.32 and height >= 2:
            out.append(rng.choice("+-*&|~=<>,"))
            height -= 1
        elif pick < 0.36 and height >= 2:
            out.append(rng.choice("/%"))
            height -= 1
        elif pick < 0.44 and height >= 1:
            out.append(rng.choice("_!l:"))
            if out[-1] == ":":
                height += 1
        elif pick < 0.50 and height >= 1:
            out.append(rng.choice("$sp"))
            height -= 1
        elif pick < 0.54 and height >= 2:
            out.append(rng.choice("zo"))
            if out[-1] == "o":
                height += 1
        elif pick < 0.56 and height >= 3:
            out.append("r")
        elif pick < 0.66:
            out.append(rng.choice("g^v^vm"))
            if out[-1] in "gm":
                height += 1
        elif pick < 0.70 and height >= 1:
            out.append(rng.choice(["j", "t", "x", "7S", ":G", "G$", "1zA$"]))
            height -= out[-1] != ":G"
            height += out[-1] == ":G"
        elif pick < 0.72 and height >= 2:
            out.append(rng.choice("SA"))
            height -= 1 if out[-1] == "A" else 2
        elif pick < 0.74:
            out.append("n")
            height += 1
        elif pick < 0.77 and height >= 1:
            out.append(rng.choice("bi"))
            height += 1
        elif pick < 0.80 and height >= 2:
            out.append(rng.choice("kha"))
            if out[-1] == "a":
                height -= 1
        elif pick < 0.88 and depth > 0:
            inner, h = body(rng, depth - 1, 0)
            out.append("{" + inner + "}")
            how = rng.random()
            if how < 0.5:
                out.append("@")
                height = max(0, height + h)
            elif how < 0.8 and height >= 1:
                out.append("z?")
                height -= 1
            else:
                out.append("s")
        elif pick < 0.97 and depth > 0:
            inner, h = body(rng, depth - 1, height)
            kind = rng.random()
            if kind < 0.35:
                # a counted loop that keeps its counter on the stack
                out.append("%d[%s1-:]$" % (rng.randint(1, 6), body(rng, depth - 1, 1)[0]))
            elif kind < 0.6:
                out.append("[" + inner + "n]")
            elif kind < 0.8:
                out.append("(" + inner + ")")
            else:
                out.append("[" + inner + rng.choice(["g]", "n:]$", "0]", "m5<]"]))
        elif pick < 0.985:
            out.append(CALL)  # becomes a call of a block picked by number
        elif height >= 1 and depth > 0:
            out.append("{%s}{%s};" % (body(rng, depth - 1, 0)[0], body(rng, depth - 1, 0)[0]))
            height -= 1
        elif height >= 1:
            out.append(rng.choice("g@ J".split()))
    return "".join(out), height


CALL = "\x01"


def program(rng):
    text, _ = body(rng, 3, 0)
    shape = rng.random()
    count = rng.choice(["n", "n", str(rng.randint(0, 5))])
    if shape < 0.12:
        # a block that calls itself through the cell, with work left to do
        text = "{:{1-g@%s}?%s}s %s g@ %s" % (body(rng, 1, 1)[0], body(rng, 1, 1)[0], count, text)
    elif shape < 0.24:
        # a block that calls itself as its last step, called once
        text = "{%s:{1-1@}?}%s z@ %s" % (body(rng, 1, 1)[0], count, text)
    elif shape < 0.36:
        # the same, called from a loop
        text = "{%s:{1-1@}?}$ %d[%s 1@ %s1-:]$ %s" % (
            body(rng, 1, 1)[0], rng.randint(1, 4), count, body(rng, 1, 1)[0], text)
    blocks = text.count("{")
    while CALL in text:
        text = text.replace(CALL, "%d@" % rng.randint(1, blocks) if blocks else "", 1)
    return text


def run_trace(path, stdin):
    """Runs the program and returns its trace header and records."""
    r, w = os.pipe()
    proc = subprocess.Popen(
        [PPMP, "run", path, "--seed", "1", "--max-memory", "64M",
         "--trace", "/dev/fd/%d" % w],
        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        pass_fds=[w])
    os.close(w)
    try:
        proc.stdin.write(stdin)
        proc.stdin.close()
    except BrokenPipeError:
        pass
    head, records, ended = None, [], True
    # A program can spend minutes on one step with a huge number.
    timer = threading.Timer(5, proc.kill)
    timer.start()
    with os.fdopen(r) as trace:
        for line in trace:
            try:
                rec = json.loads(line)
            except ValueError:  # cut short when the program was stopped
                ended = False
                break
            if head is None:
                head = rec
                continue
            records.append(rec)
            if len(records) >= STEPS:
                ended = False
                break
    timer.cancel()
    proc.kill()
    proc.wait()
    return head, records, ended


def claims(path):
    """What the analysis says, as {(line, col): text}."""
    env = dict(os.environ, PPMP_CC="true")
    out = subprocess.run(
        [PPMP, "build", path, "-o", os.devnull, "--explain-memory", "--no-memory-warnings"],
        env=env, capture_output=True, text=True, timeout=60)
    if out.returncode != 0:
        # The programs made here have no compile errors, so the analysis broke.
        raise RuntimeError("ppmp build failed with code %d: %s" % (out.returncode, out.stderr[-600:]))
    found = {}
    for line in out.stderr.splitlines():
        m = re.match(r".*?:(\d+):(\d+): note: (loop|block \d+) (is bounded|grows|is unknown): (.*)", line)
        if m:
            found[(int(m.group(1)), int(m.group(2)))] = m.group(5).replace(" (checked on its own)", "")
    return found


def updown(word, n):
    return int(n) if word == "up" else -int(n)


def check_loop(text, visits):
    """Problems with what `text` claims for a loop, given the passes of each
    visit as (height change, MP change, went round again)."""
    bad = []
    done = [v for v in visits if v["ended"]]
    start = 1
    m = re.search(r" \(from pass (\d+) on\)$", text)
    if m:
        start = int(m.group(1))
        text = text[:m.start()]
    again = [p for v in visits for p in v["passes"][start - 1:] if p[2]]
    m = re.match(r"runs (once|(\d+) times)$", text)
    if m:
        want = 1 if m.group(1) == "once" else int(m.group(2))
        for v in done:
            if len(v["passes"]) != want:
                bad.append("ran %d times" % len(v["passes"]))
        for v in visits:
            if len(v["passes"]) > want:
                bad.append("ran more than %d times" % want)
        return bad
    m = re.match(r"runs at most (\d+) times$", text)
    if m:
        return ["ran %d times" % len(v["passes"]) for v in visits if len(v["passes"]) > int(m.group(1))]
    if text == "a pass never gets to the end of the loop":
        return ["a pass ended"] if any(v["passes"] for v in visits) else []
    want = None
    if text == "each pass leaves the stack height and MP where they were":
        want = (0, 0)
    m = re.match(r"each pass takes (\d+) values? off the stack(?: and moves MP (up|down) (\d+))?", text)
    if m:
        want = (-int(m.group(1)), updown(m.group(2), m.group(3)) if m.group(2) else 0)
    m = re.match(r"each pass moves MP (up|down) (\d+) without", text)
    if m:
        want = (0, updown(m.group(1), m.group(2)))
    m = re.match(r"leaves (\d+) more values? on the stack$", text)
    if m:
        want = (int(m.group(1)), None)
    m = re.match(r"stores a value and moves MP (up|down) (\d+)$", text)
    if m:
        want = (None, updown(m.group(1), m.group(2)))
    m = re.match(r"each pass moves MP (up|down) (\d+) and stores", text)
    if m:
        want = (None, updown(m.group(1), m.group(2)))
    if want:
        for dh, dm, _ in again:
            if (want[0] is not None and dh != want[0]) or (want[1] is not None and dm != want[1]):
                bad.append("a pass changed the height by %d and MP by %d" % (dh, dm))
                break
    return bad


def check_block(text, calls):
    if text == "a call never returns":
        return ["a call returned"] if calls else []
    want = None
    if text == "a call leaves the stack height and MP where they were":
        want = (0, 0)
    m = re.match(r"a call (leaves (\d+) more values? on the stack|takes (\d+) values? off the stack|"
                 r"leaves the stack height where it was) and (moves MP (up|down) (\d+)|leaves MP where it was)$", text)
    if m:
        dh = int(m.group(2)) if m.group(2) else -int(m.group(3)) if m.group(3) else 0
        want = (dh, updown(m.group(5), m.group(6)) if m.group(5) else 0)
    if want:
        for got in calls:
            if got != want:
                return ["a call changed the height by %d and MP by %d" % got]
    return []


def replay(head, records):
    """Follows the trace and returns the passes of every loop visit and the
    calls of every block, by the position of their opening bracket."""
    ops = head["ops"]
    texts = [o["text"] for o in ops]
    # match the brackets
    match, stack = {}, []
    for i, t in enumerate(texts):
        if t in "{[(" and len(t) == 1:
            stack.append(i)
        elif t in "}])" and len(t) == 1:
            j = stack.pop()
            match[i], match[j] = j, i
    blocks = {b["start"]: n for n, b in enumerate(head["blocks"])} if "blocks" in head else {}
    height, mp = 0, 0
    loops = {}   # open index -> list of visits
    open_visits = {}
    calls = {}   # open index -> list of (dh, dm)
    frames = []  # (open index, height, mp, tail)
    for rec in records:
        i = rec["op"]
        t = texts[i]
        if "error" in rec:
            break
        height += len(rec.get("push", [])) - rec.get("pop", 0)
        if "mp" in rec:
            mp = int(rec["mp"], 16)
        if "map" in rec and rec["map"][1] != "0x0":
            for v in open_visits.values():
                v["keys"].append((len(v["passes"]), rec["map"][0]))
        nxt = rec["next"]
        if t in ("[", "("):
            v = {"passes": [], "keys": [], "ended": False, "at": (height, mp)}
            loops.setdefault(i, []).append(v)
            open_visits[i] = v
        elif t in ("]", ")"):
            o = match[i]
            v = open_visits.get(o)
            if v is not None:
                again = nxt != i + 1
                v["passes"].append((height - v["at"][0], mp - v["at"][1], again))
                v["at"] = (height, mp)
                if not again:
                    v["ended"] = True
                    del open_visits[o]
        elif t in ("@", "?", ";") and nxt != i + 1 and nxt < len(texts) and texts[nxt - 1] == "{":
            tail = i + 1 < len(texts) and texts[i + 1] == "}"
            frames.append((nxt - 1, height, mp, tail))
        elif t == "}" and frames:
            while frames:
                o, h0, m0, tail = frames.pop()
                calls.setdefault(o, []).append((height - h0, mp - m0))
                if not tail:
                    break
    return ops, loops, calls


def one(rng, path):
    text = program(rng)
    with open(path, "w") as f:
        f.write(text)
    try:
        said = claims(path)
    except (RuntimeError, subprocess.TimeoutExpired) as e:
        return text, b"", [str(e)]
    stdin = " ".join(str(rng.choice([0, 0, 1, 2, 3, 9])) for _ in range(rng.randint(0, 12))).encode()
    head, records, _ = run_trace(path, stdin)
    if head is None:
        return None
    ops, loops, calls = replay(head, records)
    problems = []
    for i, op in enumerate(ops):
        if (op["line"], op["col"]) in said and op["text"] in "{[(":
            kind = re.sub(r"\d+", "N", said[(op["line"], op["col"])])[:60]
            seen = loops.get(i) if op["text"] != "{" else calls.get(i)
            key = (kind, bool(seen))
            STATS[key] = STATS.get(key, 0) + 1
        where = (op["line"], op["col"])
        if where not in said:
            continue
        if op["text"] in ("[", "("):
            bad = check_loop(said[where], loops.get(i, []))
            stores = sum(o["text"] in "SA" for o in ops)
            for v in loops.get(i, []):
                # After the first passes, a store in the map has the same key each time.
                late = {k for n, k in v["keys"] if n >= 20}
                if "each pass" in said[where] and "map" not in said[where] and len(late) > 4 * stores + 4:
                    bad.append("it stored under %d keys" % len(late))
        elif op["text"] == "{":
            bad = check_block(said[where], calls.get(i, []))
        else:
            continue
        for b in bad:
            problems.append("%d:%d says \"%s\" but %s" % (where[0], where[1], said[where], b))
    if problems:
        return text, stdin, problems
    return None


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 500
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    rng = random.Random(seed)
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "t.ppmp")
        for n in range(rounds):
            result = one(rng, path)
            if result:
                failed += 1
                text, stdin, problems = result
                print("FAIL in round %d: %s" % (n, text))
                print("  input: %s" % stdin.decode())
                for p in problems:
                    print("  " + p)
                if failed >= 10:
                    break
    if os.environ.get("PPMP_FUZZ_STATS"):
        for (kind, met), count in sorted(STATS.items(), key=lambda kv: -kv[1]):
            print("%6d  %s  %s" % (count, "run " if met else "idle", kind))
    print("%d rounds, %d failed" % (n + 1, failed))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
