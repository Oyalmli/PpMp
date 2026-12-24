#!/usr/bin/env python3
"""Checks that `ppmp run` does the same when compiled code takes over.

    python3 tests/handover_test.py [rounds] [seed]

First come programs that run for long enough, so that it happens as it does for
everyone, wherever the program is by then. Then come random programs. They are
short, so with PPMP_SWITCH=N the hand-over happens after N steps, and ppmp waits
for the compiler. PPMP_SWITCH=off is the interpreter alone, and with
PPMP_SWITCH=tell ppmp says when it happens.
Programs that call the system must not call it twice. They draw random bytes from
it, print them and have the system write them to a file, so both must be the same.
PPMP names the ppmp binary to test.
"""
import concurrent.futures
import itertools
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
from server import ask, server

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


# Cell 1 has the file. Draws 8 bytes, writes them there and prints them as a number.
DRAW = '8"getentropy b"I$ : 1tgz8"write ntn"I$ p32w '


def same_draws(path, out):
    with open(path, "rb") as f:
        drawn = f.read()
    numbers = [int.from_bytes(drawn[i:i + 8], "little") for i in range(0, len(drawn), 8)]
    return numbers == [int(x) for x in out.split()]


def calls_once(seed):
    """No call to the system is made twice or left out, wherever the switch is."""
    rng = random.Random(seed)
    parts = [rng.choice([DRAW, "{%s}5ts 5tg@ " % DRAW, "0[%s1+:%d<]$ " % (DRAW, rng.randint(1, 60)), "0[1+:%d<]$ " % rng.randint(1, 900),
                         '1tg"xxxxxxxx"0"write ntn"I$ ', '"getppid"I$ '])
             for _ in range(rng.randint(2, 9))]
    steps = rng.choice([1, 3, 10, 30, 100, 300, 1000, 3000])
    with tempfile.TemporaryDirectory() as folder:
        file = os.path.join(folder, "drawn")
        text = '"%s"1537 420"open tnn"I 1ts ' % file + "".join(parts)
        got = run(write(folder, text), str(steps))
        if got[1] or got[2] or not same_draws(file, got[0]):
            return f"seed {seed}: calls differ after {steps} steps\n{text}\n  {got}"
    return "ok"


def long_calls():
    """The same as it happens for everyone, with calls before, around and after the switch."""
    with tempfile.TemporaryDirectory() as folder:
        file = os.path.join(folder, "drawn")
        path = write(folder, "{:2<{}{:1-1@z2-1@+};}$" + '"%s"1537 420"open tnn"I 1ts ' % file + "0[" + DRAW + "20 1@$1+:3000<]$")
        got = run(path, "tell", timeout=30)
        if got[1:] != (TELL, 0):
            return f"calls to the system: {got[1:]}"
        return "" if same_draws(file, got[0]) and len(got[0].split()) == 3000 else "calls to the system: they were made twice or left out"


def too_many_answers():
    """A program that gets more from the system than ppmp can keep goes on in the interpreter."""
    with tempfile.TemporaryDirectory() as folder:
        file = os.path.join(folder, "full")
        with open(file, "wb") as f:
            f.write(b"x" * 4000000)
        path = write(folder, '"%s"0"open tn"I 1ts 0[1tg 4000000 0"pread nbn"I 2tg+2ts $1+:200<]$2tgp10w{:2<{}{:1-1@z2-1@+};}$ 30 1@p' % file)
        got = run(path, "tell", timeout=30)
        return "" if got == (b"800000000\n832040", b"", 0) else f"too many answers: {got}"


def not_with_others():
    """The compiler is not started for a program that waits for its own processes."""
    with tempfile.TemporaryDirectory() as folder:
        path = write(folder, '"fork"I:0={$"in the child"w10w}{0>{0"wait n:n"I 0>p10w}?};{:2<{}{:1-1@z2-1@+};}5ts 0 60000000[z1+z1-:]$p10w')
        got = run(path, "tell", timeout=30)
        return "" if got[1:] == (b"", 0) and sorted(got[0].split(b"\n")) == [b"", b"1", b"60000000", b"60000000", b"in the child"] else f"not with others: {got}"


def ping():
    """The web server of the examples answers every request, also around the hand-over."""
    source, port = server()
    with tempfile.TemporaryDirectory() as folder:
        path = write(folder, source)
        with subprocess.Popen([PPMP, "run", path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={**os.environ, "PPMP_SWITCH": "tell"}) as p:
            try:
                p.stdout.readline()
                bad = [i for i in range(150) if time.sleep(0.005) or ask(port) != b"Pong\n"]
            except OSError as e:
                bad = e
            finally:
                p.kill()
            errors = p.stderr.read()
    return "" if not bad and errors == TELL else f"ping: {bad}, {errors}"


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
        file = os.path.join(folder, "lines")
        if random.Random(-seed).random() < 0.4:
            text = calls_fuzz.with_calls(random.Random(-seed), text, file)
        path = write(folder, text)
        try:
            want = run(path, "off", data, 3)
        except subprocess.TimeoutExpired:
            return "skipped"
        if b"memory" in want[1]:
            return "skipped"
        want_lines = calls_fuzz.lines_of(file)
        try:
            got = run(path, str(steps), data)
        except subprocess.TimeoutExpired:
            got = "it goes on", "", 0
        got_lines = calls_fuzz.lines_of(file)
        if got_lines != want_lines:
            return f"seed {seed} calls the system differently after {steps} steps\n{text}\n  off: {want_lines[-300:]}\n  on:  {got_lines[-300:]}"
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
        jobs = [pool.submit(f) for f in (answers, nobody_reads, long_calls, too_many_answers, not_with_others, ping)] + [pool.submit(long_one, name) for name in LONG]
        for job in jobs:
            if job.result():
                print("FAIL", job.result())
            result = "failed" if job.result() else "long"
            counts[result] = counts.get(result, 0) + 1
        for result in itertools.chain(pool.map(short_one, range(first, first + rounds)), pool.map(calls_once, range(first, first + rounds))):
            if result not in ("ok", "error", "skipped"):
                print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
