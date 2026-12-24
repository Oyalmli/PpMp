#!/usr/bin/env python3
"""Checks that a program in a terminal shows its output soon, and shows it once.

    python3 tests/show_test.py [PPMP]

A thread writes what is in the buffer now and then, see src/rt/show.c. The programs
in ENDLESS never fill the buffer and never stop, so all that they show comes from it.
Those in WHOLE must show in a terminal what they write to a pipe, also where
compiled code takes over or a program starts over after some of it was shown.
"""
import concurrent.futures
import os
import platform
import pty
import select
import subprocess
import sys
import tempfile
import time
import tty

PPMP = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "ppmp"))
SOON = 5  # seconds. It takes 0.2, but the computer may be busy
HANDS_OVER = platform.system() == "Darwin" and platform.machine() == "arm64"

# A program, and how its output must begin.
ENDLESS = {
    "numbers now and then": ("0[1+:100000000%!{:p10w}?1]", b"100000000\n200000000\n"),
    "a text and then nothing": ('"start"w10w0[7*3+1000003%1]', b"start\n"),
    "a long text and then nothing": ('"a text of more than eight bytes"w10w0[7*3+1000003%1]', b"a text of more than eight bytes\n"),
    "a cell and then nothing": ('5t"abc"s7_1+pW10w0[7*3+1000003%1]', b"-6abc\n"),
    "output in a function": ('{:p32w1-}0 3[z1+z1-:]$p10w5o@$0[7*3+1000003%1]', b"3\n5 "),
}
# Takes longer than the thread waits, also in compiled programs. It writes the result,
# or else a C compiler may leave it out.
PAUSE = "0 100000000[z7*3+1000003%z1-:]$p10w"
# Compiled programs guess that a cell with a block keeps it, and here that is wrong.
WRONG = '{1}5ts{2}6ts"first"w10w' + PAUSE + "0 9[z5tg@+z1-:]$p10w" + 2 * PAUSE + "6tg 2 3+ts0 9[z5tg@+z1-:]$p10w"
WHOLE = {
    "a pause": '"first"w10w' + PAUSE + '"second"w10w' + PAUSE,
    "starts over": WRONG,
    "more than the buffer": "0[:p10w1+:60000<]$" + PAUSE + "0[:p32w1+:60000<]$",
    "an error": '"first"w10w' + PAUSE + '"second"w1 0/',
    "input": '"name? "wc' + PAUSE + '"hello "ww"and? "wcw',
    # A call that waits is not disturbed, which would give -4. A new process has no thread.
    "system calls": '"first"w10w400000"usleep n"Ip10w"fork"I:!{"child"w10w0"_exit n"I$}?0 0"waitpid nnn"I$"parent"w10w' + PAUSE,
}


def write(folder, text):
    path = os.path.join(folder, "t.ppmp")
    with open(path, "w") as f:
        f.write(text)
    return path


def build(folder, text, **env):
    exe = os.path.join(folder, "t")
    subprocess.run([PPMP, "build", write(folder, text), "-o", exe, "--no-memory-warnings"], check=True, env={**os.environ, **env})
    return [exe]


def in_terminal(cmd, limit, enough=None, data=b"", when=None):
    """Runs cmd with a terminal for its output. Returns that and the exit code, or None
    for the code if it still ran after `limit` seconds or when there was enough."""
    ours, theirs = pty.openpty()
    tty.setraw(theirs)
    env = {**os.environ, **({"PPMP_SWITCH": when} if when else {})}
    with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=theirs, stderr=theirs, env=env) as p:
        os.close(theirs)
        p.stdin.write(data)
        p.stdin.close()
        got, end = b"", time.monotonic() + limit
        while enough is None or len(got) < len(enough):
            if not select.select([ours], [], [], max(0, end - time.monotonic()))[0]:
                break
            try:
                more = os.read(ours, 65536)
            except OSError:  # how Linux says that nobody has the other end
                more = b""
            if not more:
                p.wait()
                break
            got += more
        code = p.poll()
        p.kill()
    os.close(ours)
    return got, code


def endless(name, compiled, when=None):
    text, want = ENDLESS[name]
    with tempfile.TemporaryDirectory() as folder:
        cmd = build(folder, text) if compiled else [PPMP, "run", write(folder, text)]
        got, code = in_terminal(cmd, SOON, want, when=when)
    return "" if got.startswith(want) and code is None else f"shows {got[:200]}, exit code {code}, not {want}"


def whole(name, compiled, when=None):
    text, data = WHOLE[name], b"you\nmore\n"
    with tempfile.TemporaryDirectory() as folder:
        cmd = build(folder, text) if compiled else [PPMP, "run", write(folder, text)]
        r = subprocess.run(cmd, input=data, capture_output=True, timeout=60)
        got, code = in_terminal(cmd, 60, data=data, when=when)
    want = r.stdout + r.stderr
    if (got, code) == (want, r.returncode):
        return ""
    return f"shows {got[:200]}...{got[-100:]}, exit code {code}, not {want[:200]}...{want[-100:]}, {r.returncode}"


def starts_over():
    """What is written before that is shown by then, and does not come again."""
    with tempfile.TemporaryDirectory() as folder:
        want = subprocess.run(build(folder, WRONG), capture_output=True).stdout
        got, code = in_terminal(build(folder, WRONG, PPMP_CFLAGS="-O2 -DPPMP_TELL"), 60)
    before, over, after = got.partition(b"starting over\n")
    good = before.startswith(b"first\n") and over and before + after == want and code == 0
    return "" if good else f"shows {got}, exit code {code}, not {want}"


def main():
    jobs = []
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        def add(name, function, *args):
            jobs.append((name, pool.submit(function, *args)))

        for name in ENDLESS:
            add(name + ", compiled", endless, name, True)
            add(name + ", run", endless, name, False)
            add(name + ", interpreted", endless, name, False, "off")
        for name in WHOLE:
            add(name + ", compiled", whole, name, True)
            add(name + ", run", whole, name, False)
            if HANDS_OVER and name != "system calls":
                # After so many steps, of which there are some in each pause.
                add(name + ", handed over late", whole, name, False, "30000000")
        add("shown before it starts over", starts_over)
    failed = 0
    for name, job in jobs:
        if job.exception() or job.result():
            failed += 1
            print(f"FAIL {name}: {job.exception() or job.result()}")
    print(f"{len(jobs) - failed} ok, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
