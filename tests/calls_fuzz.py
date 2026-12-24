#!/usr/bin/env python3
"""Checks calls and the stack in compiled programs against interpreted ones.

    python3 tests/calls_fuzz.py [rounds] [seed]

Each round makes a random program with functions, in cells or with names, that call
each other and themselves, functions that get functions, tables of blocks, and loops that
leave values on the stack or take them from there. Some of these work on texts
and on numbers of more than 63 bits. Now and then it does what a
compiled program counts on not to happen, such as storing something else in the
cell of a function, so that it has to start over. The last line says how many
programs did.
"""
import concurrent.futures
import fcntl
import os
import random
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analysis_fuzz import PPMP
from build_fuzz import INPUT as LINES, level, tidy
from text_fuzz import Maker

MARK = b"starting over\n"
INPUT = LINES + b"a line that is longer than most\n%d and another one\n7\n" * 3 % (1, 2, 3)
BIG = ["4611686018427387903 ", "99999999999999999999 ", '"a long text, over 8"']


def value(rng):
    return rng.choice(BIG) if rng.random() < 0.06 else "%d%s" % (rng.randint(0, 40), rng.choice([" ", " ", "_"]))


def body(rng, takes, leaves, depth=1):
    """Operations that take and leave so many values."""
    text = level(rng, max(takes, 1), depth) if rng.random() < 0.3 and takes else ""
    n = takes
    while n > leaves:
        text += rng.choice(["+", "-", "*1000003%", "+", "$", "o>+", "z-", "~", "&", "|", "A"])
        n -= 1
    while n < leaves:
        text += rng.choice([":", ":1+", "1 ", "g", "m"] if n else ["1 ", "g"])
        n += 1
    return text + (rng.choice(["1+", "3*7%", ":p32w", ":10ts", "", "", "10tg+", "", "3zA", "G", "7A"]) if leaves else "")


def store(rng):
    """Stores to a computed cell, which now and then is that of a function."""
    where = rng.choice(["%d 100+" % rng.randint(0, 9), "%d 1+" % rng.randint(0, 9), "%d:*100+" % rng.randint(0, 3),
                        "10tg7%100+", "10tg7%20+"] if rng.random() < 0.15 else ["%d 100+" % rng.randint(0, 9), "10tg7%100+"])
    return value(rng) + where + "ts"


def functions(rng):
    """Functions of a fixed kind, in cells 1 to 6 or with names: (how to call it, takes, leaves)."""
    out, known, last = "", [], ""
    named = rng.choice([0, 0.5, 1])
    for k in range(1, rng.randint(2, 6)):
        takes, leaves = rng.randint(0, 3), rng.randint(0, 3)
        text, n = "", takes
        for _ in range(rng.randint(0, 3)):
            usable = [f for f in known if f[1] <= n and n - f[1] + f[2] < 6]
            if usable and rng.random() < 0.7:
                f = rng.choice(usable)
                text += f[0]
                n += f[2] - f[1]
            elif n and rng.random() < 0.3:
                text += ":3%%{%s}{%s};" % (body(rng, n, n), body(rng, n, n))
            elif rng.random() < 0.3:
                text += store(rng)
        text += body(rng, n, leaves)
        name = "'f%d " % k if rng.random() < named else "%dtg@" % k
        if takes and leaves == takes and rng.random() < 0.3: # it calls itself
            text = ":0>{1-%s%s%s}{%s};" % (body(rng, takes, takes) if rng.random() < 0.5 else "", name,
                                              rng.choice(["", "1+", ":10ts"]), body(rng, takes, takes))
            text = text.replace("{1-", "{:9>{$9}?1-", 1)
        if name[0] != "'":
            out += "{%s}%dts" % (text, k)
        elif rng.random() < 0.3:
            last += "'f%d{%s}" % (k, text) # it can be called before it is made
        else:
            out += "'f%d{%s}" % (k, text)
        known.append((name, takes, leaves))
    return out, known, last


def call(rng, known):
    f = rng.choice(known)
    return "".join(value(rng) for _ in range(f[1])) + f[0] + "$" * max(0, f[2] - 1) + ("" if f[2] else "0 ")


def with_table(rng):
    """Handlers in cells from 20 on, most of one kind, and a program of numbers."""
    takes, n = rng.randint(0, 2), rng.randint(2, 5)
    leaves = max(0, takes + rng.choice([-1, 0, 0, 1]))
    out = ""
    for k in range(n):
        odd = rng.random() < 0.08
        out += "{%s}%dts" % (body(rng, takes, leaves + odd), 20 + k)
    count = rng.randint(1, 12)
    out += "".join("%d %dts" % (rng.randint(0, n - 1 + (rng.random() < 0.03)), 100 + i) for i in range(count))
    out += "7 " * 14 + "3 4 "
    fetch = "5tg:1+5ts100+tg"
    return out + rng.choice([
        "5t0s%d[9ts%s20+tg@9tg1-:]$" % (count, fetch),
        "5t0s{%s%d-_tg@}30ts%d[9ts30tg@9tg1-:]$" % (fetch, -20, count),
        "5t0s%d[9ts%s:2%%{20+tg@}{20+tg@};9tg1-:]$" % (count, fetch),
        "5t0s[%s20+tg@5tg%d<]" % (fetch, count),
        "0 %d[z20+tg@0z1-:]$$" % (n - 1),
    ]) + "ppp"


def higher(rng):
    """Functions that get functions."""
    out = "{[1-oo100+tgz@o100+ts:]$$}1ts"                       # f n: change n cells
    out += "{z7ts0z[1-zo100+tg7tg@z:]$}2ts"                     # f n: put n cells together
    out += "{oo@z@}3ts{:{1-z:@z}{};$}4ts" + "{z{@}{$};}5ts"      # twice, and only if
    out += "0[:3*o100+ts1+:9<]$"
    for _ in range(rng.randint(1, 5)):
        f = "{%s}" % body(rng, 1, 1 + (rng.random() < 0.04))
        two = "{%s}" % body(rng, 2, 1)
        out += rng.choice([f + "%d 1tg@" % rng.randint(1, 9), two + "%d 2tg@p" % rng.randint(1, 9),
                           value(rng) + f + "3tg@p", f + "8ts" + value(rng) + "8tg3tg@p",
                           value(rng) + f + rng.choice(["1", "0"]) + "z5tg@" + "p" * rng.randint(0, 1), store(rng),
                           value(rng) + "%d%%{%s}{%s};" % (2, value(rng) + f + "3tg@p", f + "4 1tg@")])
    return out


def uneven(rng):
    """Loops that leave values on the stack, and loops that take them again."""
    out = "7 " * rng.randint(0, 3)
    for _ in range(rng.randint(1, 3)):
        n = rng.randint(1, 30)
        more = rng.randint(1, 3)
        out += rng.choice([
            "0 1[%sz1+:%d<]$" % (":" * 1 + body(rng, 1, 1), n),
            "0 %d[%s1-:]$" % (n, ":" * more + body(rng, 1, 1) + "r" * (more > 1)),
            "0 %d[:%s1-:]" % (n, "o+z" if rng.random() < 0.5 else ""),
            "0 8t%ds(%s8tg1-s)" % (n, value(rng)),
            '0 "%s"[b:]' % ("abc" * rng.randint(1, 5)),
            "0 [%d 5*6%%:]" % rng.randint(0, 1),
        ])
        out += rng.choice([
            "[+o]", "%d[r%sz1-:]$" % (rng.randint(1, n + 1), rng.choice("+-~<")), "[:p32w]", "[%s]" % body(rng, 2, 1),
            "0[z+o]" if rng.random() < 0.3 else "[z$:]", "[:1<{7*}{};+o]", "[$]", "[ro+z:]" if rng.random() < 0.3 else "[+:]",
        ])
        if rng.random() < 0.2:
            out += value(rng)
    return out + rng.choice(["p", "[p10w]", "ppp", ""])


def calculator(rng):
    """Numbers and operators in cells, and a loop that calculates on the stack."""
    out = "{+}10ts{*1000003%}11ts{-}12ts{:*1000003%}13ts{:}14ts{z}15ts{:p}16ts"
    codes, height = [], 0
    for _ in range(rng.randint(3, 25)):
        if height < 2 or rng.random() < 0.45:
            codes.append(rng.randint(0, 999))
            height += 1
        else:
            k = rng.randint(0, 6)
            codes.append(1000 + k)
            height += [-1, -1, -1, 0, 1, 0, 0][k]
        if rng.random() < 0.01:
            codes.append(1000 + rng.randint(0, 9))
    out += "100t" + "".join("%ds^" % c for c in codes + [2000])
    loop = rng.choice(["5t0s[5tg:1+5ts100+tg:2000={$0}{:1000<{}{990-tg@};1};]",
                       "5t0s[5tg100+tg:1000<{}{:2000<{990-tg@}{$};};5tg1+:5ts100+tg2000<]"])
    return out + rng.choice([loop, "3[9ts" + loop + "9tg1-:]$", "{%s}30ts30tg@30tg@" % loop]) + "[p32w]"


def along(rng):
    """Loops along the tape that call small functions, which src/sweep.c looks
    into. Now and then they run over the cells of these functions."""
    near, swap = rng.random() < 0.25, rng.random() < 0.3
    rows = [rng.choice([100, 170, 230, 300, 101] + ([0, 3, -20, -60] if near else [])) for _ in range(2)]
    out = "{%d+}1ts{%d+}2ts" % tuple(rows)
    out += "{%s}3ts" % rng.choice(["3*1+1023%", ":500>{500-}{};", "7+", "_", ":*97%", "11tg+", "5tg-", "1tg@tg", ":2%{1+}{};"])
    out += "{%s}4ts" % rng.choice(["+", "-", "oo<{z}{};$", "z$", "o3tg@+z$"])
    out += "3 11ts0[:7919*1009%%o1tg@ts1+:%d<]$" % rng.randint(20, 90)
    for _ in range(rng.randint(1, 4)):
        if swap and rng.random() < 0.5:
            # another function, put there where the compiler cannot see it
            out += "{%s}0 %d+ts" % (rng.choice(["5*1+1009%", "9+", "2/"]), rng.choice([1, 3]))
        n, first = rng.randint(17, 80), rng.choice([0, 0, 1, 5])
        step = rng.choice(["1+:%d<]$" % (first + n), "1+:%d<]$" % (first + n), "2+:%d<]$" % (first + n)])
        out += rng.choice([
            "%d[:1tg@tg3tg@o2tg@ts" % first + step,
            "%d[:1tg@tgo2tg@tg4tg@o2tg@ts" % first + step,
            "0 %d[:1tg@tgr4tg@z" % first + step + "p32w",
            "%d[:3%%{:1tg@tg3tg@o2tg@ts}{};" % first + step,
            "%d[:%d<{:1tg@tg3tg@o2tg@ts}{};" % (first, first + n - 5) + step,
            "{3tg@1+}%d[1-oo1tg@tgz@o2tg@ts:]$$" % n,
            "{+}12ts0 %d[1-zo1tg@tg12tg@z:]$p32w" % n,
            "{o9ts12ts[1-:1tg@tg12tg@o2tg@ts:]$}13ts{5+}%d13tg@" % n,
            value(rng) + "%d ts" % rng.choice([110, 180, 240]),
        ])
    if rng.random() < 0.3:
        # The function has changed, and the last pass does not call it. So only
        # what happens before the loop can notice.
        n = rng.randint(20, 80)
        out += "{%s}0 3+ts0[:%s{:1tg@tg3tg@o2tg@ts}{};1+:%d<]$" % (
            rng.choice(["5*1+1009%", "9+", "2/"]), rng.choice(["3%", "%d<" % (n - 4), "5%0="]), n)
        return out + "0 0[:2tg@tgr+z1+:99<]$p"
    return out + "0 0[:1tg@tgr+z1+:99<]$p32w0 0[:2tg@tgr+z1+:99<]$p" + rng.choice(["", "5 3tg@p"])


def either(rng):
    """A cell gets one of several blocks, and what decides is not known when the
    program is compiled."""
    def put():
        return rng.choice(["{%d+}%dts", "{%d*}%dts", "{%d-:}%dts"]) % (rng.randint(1, 9), rng.randint(1, 2)) + rng.choice(["", "", "3t"])
    out = put() + "{1+}1ts{2+}2ts"
    for _ in range(rng.randint(2, 6)):
        arm = [rng.choice(["", put(), put() + put()]) for _ in range(2)]
        out += rng.choice([
            "2u{%s}{%s};" % (arm[0], arm[1]),
            "2u{%s}?" % arm[0],
            put(),
            "3[%s2u{%s}{%s};1-:]$" % (rng.choice(["", "4 1tg@p"]), arm[0], arm[1]),
            "2u[%s0]" % arm[0],
        ])
        out += "%d %dtg@p32w" % (rng.randint(0, 9), rng.randint(1, 2))
    return out


def show(rng, kinds):
    return "".join(rng.choice(["w10w", "lp32w", "p32w"]) if k == "T" else "p32w" for k in reversed(kinds))


def texts(rng):
    """The same with texts and large numbers: tables of blocks, blocks given to
    blocks, and loops that hold some of what is on the stack."""
    m = Maker(rng)

    def block(takes, leaves):
        inner, now = m.body(takes, 1, rng.randint(0, 4))
        return "{%s%s}" % (inner, m.to(now, leaves))

    out = '"some text"1ts"another text"2ts'
    if rng.random() < 0.2:
        # Lines that wait while a block reads more of them.
        out += "{c0[1+:3<]$}200ts{cc&0[1+:3<]$}201ts{cl$c}202ts{%s}7ts" % rng.choice(["cl$c", "lc&", ":w"]) + m.value("T")
        return out + "0 60_ts[c%s%s200+tg@&%s60_tg1+:60_ts%d<]" % (
            rng.choice(["", "", ":", "32kz"]), rng.choice(["60_tg2%", "60_tg3%", "2u"]), rng.choice(["", "", "c7tg@&"]), rng.randint(1, 9)) + show(rng, "TT")
    for _ in range(rng.randint(1, 3)):
        takes = rng.choice(["T", "T", "TT", "N", "TN", "NT", ""])
        leaves = rng.choice([takes, takes, "T", "N", "TT", ""])
        start = "".join(m.value(k) for k in takes)
        n, count, odd = rng.randint(2, 4), rng.randint(1, 8), rng.random() < 0.3
        for k in range(n):
            extra = rng.choice(["", "T", "N"]) if odd else ""
            out += block(takes, leaves + extra) + "%dts" % (200 + k)
        out += "".join("%d %dts" % (rng.randint(0, n - 1), 300 + i) for i in range(count))
        fetch, more = "60_tg:1+60_ts300+tg", "60_tg%d<" % count
        under = "".join(m.value(rng.choice("TN")) for _ in range(rng.randint(0, 9)))
        out += rng.choice([
            start + "0 60_ts[%s200+tg@%s%s]" % (fetch, m.to(leaves, takes), more) + show(rng, takes),
            under + start + "0 60_ts[%s200+tg@%s]" % (fetch, more) + show(rng, leaves),
            under + start + "0 60_ts[%s200+tg@%s%s]" % (fetch, m.value(rng.choice("TN")), more) + show(rng, leaves),
            under + start + "0 60_ts[%s200+tg@%s%s%s]" % (fetch, m.body("T", 1, 2)[0], m.value("T"), more) + "p32w",
            m.value("N") + "0 60_ts[%s%s%s%s]" % (rng.choice(["1+", "3*", "2/", "_", ":9<$"]), rng.choice(["", ":", "5 "]),
                                                  m.value(rng.choice("TTN")), "60_tg1+:60_ts%d<" % count) + "p32wp",
            under + start + "0 60_ts[%s60_tg1+:60_ts%d<]" % (rng.choice(["1+p32w", "+", "l+", "$5*", "w1+", "3*z$"]), count) + "p32wp",
            "0 60_ts[%s60_tg1+:60_ts%d<]" % (m.body("", 1, 4)[0], count) + "0[%s:]" % rng.choice(["p32w", "l+z", "$", "=z"]),
            start + "2u%s%s;" % (block(takes, leaves), block(takes, leaves + "T" * odd)) + show(rng, leaves),
            start + "2u%s?" % block(takes, takes) + show(rng, takes),
            start + "2u{200}{201};tg@" + show(rng, leaves),
            start + "2u{200tg@}{201tg@};" + show(rng, leaves),
            "{%s}7ts" % rng.choice(["@", ":rz@z@", "1z?", "0{$}r;"]) + start + block(takes, takes) + "7tg@" + show(rng, takes),
            "%s7ts" % block(takes, leaves) + start + "7tg@" + show(rng, leaves),
            "%s7ts" % block(takes, takes) + start + "%d 60_ts[7tg@60_tg1-:60_ts]" % count + show(rng, takes),
        ])
    return out


def long_ones(rng):
    """A table where some blocks are too long to be copied to the call, and one
    of these may leave a value that is not small."""
    n = rng.randint(2, 4)
    out = ""
    for i in range(n):
        body = rng.choice(["4", "5 6", "", "1z"])
        if rng.random() < 0.5:
            body += "1" + "2*3+" * 30 + rng.choice(["99999999999999999999*", "", ":", '$"a text"'])
        out += "{%s}%dts" % (body, 20 + i)
    return out + "8 0 9ts[9tg%d%%20+tg@%s9tg1+:s%d<]%s" % (
        n, rng.choice(["7*p", ":w", "1+$", "p", ""]), rng.randint(2, 8), rng.choice(["", "p", "p32wp"]))


def make(rng):
    if rng.random() < 0.05:
        return long_ones(rng)
    if rng.random() < 0.35:
        return texts(rng)
    if rng.random() < 0.25:
        return along(rng)
    if rng.random() < 0.15:
        return either(rng)
    kind = rng.random()
    if kind < 0.35:
        out, known, last = functions(rng)
        for _ in range(rng.randint(1, 4)):
            pick = rng.random()
            if pick < 0.5:
                out += "0 %d[9ts%s+%s9tg1-:]$p" % (rng.randint(1, 8), call(rng, known), store(rng) if rng.random() < 0.5 else "")
            elif pick < 0.7:
                out += store(rng) + call(rng, known) + "p"
            elif pick < 0.75:
                f = rng.choice(known)
                out += ("{%s}" % f[0] if f[0][0] == "'" else f[0][:-1]) + rng.choice(["p", "1+p", ":@p", "1z?"])
            elif pick < 0.8:
                out += rng.choice(["n+p", "clp", "3%dts" % rng.randint(1, 6), "1tg2tsg@", "1t6xg@", "5tN", "5up"])
            else:
                out += "{%s}{%s};" % (call(rng, known) + "p", call(rng, known) + "$") if rng.random() < 0.1 else \
                    "%d{%s}{%s};" % (rng.randint(0, 1), call(rng, known) + "p", call(rng, known) + "$")
        return out + tidy(rng, 0, 1)[0] + last
    return (with_table if kind < 0.55 else higher if kind < 0.7 else uneven if kind < 0.88 else calculator)(rng)


def feed(child, take, give, some):
    """Writes the input so many lines at a time, and waits until the program has
    taken them. Then its buffer moves, and lines that lie in it go."""
    lines = INPUT.splitlines(True)
    for i in range(0, len(lines), some):
        os.write(give, b"".join(lines[i:i + some]))
        while child.poll() is None and struct.unpack("i", fcntl.ioctl(take, termios.FIONREAD, b"0000"))[0]:
            time.sleep(0.0002)
    os.close(give)


def run(cmd, some=0):
    if not some:
        try:
            done = subprocess.run(cmd, input=INPUT, capture_output=True, timeout=5)
        except subprocess.TimeoutExpired:
            return None
        return done.stdout, done.stderr, done.returncode
    take, give = os.pipe()
    with tempfile.TemporaryFile() as out, tempfile.TemporaryFile() as err:
        with subprocess.Popen(cmd, stdin=take, stdout=out, stderr=err) as child:
            end = threading.Timer(5, child.kill)
            end.start()
            feed(child, take, give, some)
            child.wait()
            end.cancel()
        os.close(take)
        out.seek(0)
        err.seek(0)
        return None if child.returncode == -9 else (out.read(), err.read(), child.returncode)


def with_calls(rng, text, file):
    """Calls the system here and there, and each time the file gets one more line. They
    change nothing for the program, but making one twice shows in the file."""
    places, quoted, note, before = [], False, False, ""
    for i, c in enumerate(text):
        if note:
            note = c != "\n"
        elif quoted:
            quoted = c != '"' or before == "\\"
        elif c == '"':
            quoted = True
        elif c == "#":
            note = True
        elif c in "$]" and "'" not in text:
            places.append(i + 1)
        before = "" if before == "\\" else c
    text += "\n"
    places = rng.sample(places, min(len(places), rng.randint(0, 3))) + [0, len(text)]
    for n, i in enumerate(sorted(places, reverse=True)):
        text = text[:i] + ' 99"%d\\n"2"write ntn"I$ ' % n + text[i:]
    # 521 opens it to add to it. If that emptied the file, a second time would hide what it did.
    return '"%s"521 420"open tnn"I 99"dup2 nn"I$' % file + text


def lines_of(file):
    """And then it begins empty for the next one."""
    try:
        with open(file) as f:
            lines = f.read()
        os.remove(file)
        return lines
    except FileNotFoundError:
        return ""


def one(seed, make=make, options=None):
    rng = random.Random(seed)
    text = make(rng)
    calls = not options and random.Random(-seed).random() < 0.4
    if rng.random() < 0.1:
        # more output than the buffer holds, so some is written before it starts over
        text = "20000[:p32w1-:]$" + text
    flags = os.environ.get("PPMP_CFLAGS", "-O1") + " -DPPMP_TELL"
    with tempfile.TemporaryDirectory() as folder:
        path, exe, file = os.path.join(folder, "t.ppmp"), os.path.join(folder, "t"), os.path.join(folder, "lines")
        if calls:
            text = with_calls(random.Random(-seed), text, file)
        with open(path, "w") as f:
            f.write(text)
        args = ["--seed", "1", "--max-memory", "64M"]
        want = run([PPMP, "run", path] + args)
        want_lines = lines_of(file)
        if want is None or b"memory" in want[1]:
            return "skipped"
        built = subprocess.run([PPMP, "build", path, "-o", exe] + (options(rng) if options else []), capture_output=True,
                               env=dict(os.environ, PPMP_CFLAGS=flags))
        if built.returncode:
            return "seed %d does not build\n%s\n%s" % (seed, text, built.stderr.decode()[-2000:])
        got = run([exe] + args, rng.choice([2, 3] if "{c0[" in text else [0, 0, 0, 0, 1, 2, 3]))
        got_lines = lines_of(file)
        if got is not None and got_lines != want_lines:
            return "seed %d calls the system differently\n%s\n  run:   %s\n  build: %s" % (seed, text, want_lines[-300:], got_lines[-300:])
    over = got is not None and MARK in got[1]
    if over:
        got = got[0], got[1].replace(MARK, b""), got[2]
    if got != want:
        return "seed %d differs%s\n%s\n  run:   %s\n  build: %s" % (
            seed, " after starting over" if over else "", text, [str(x)[-300:] for x in want], got and [str(x)[-300:] for x in got])
    return ("error" if want[2] else "ok") + (" with calls" if calls else "") + (" after starting over" if over else "")


def main(make=make, options=None):
    """The other tests call this with programs and options for `ppmp build` of their own."""
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    counts = {}
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) - 2)) as pool:
        for result in pool.map(lambda seed: one(seed, make, options), range(first, first + rounds)):
            if result.startswith("seed"):
                print(result)
                result = "failed"
            counts[result] = counts.get(result, 0) + 1
    print(", ".join("%d %s" % (n, name) for name, n in sorted(counts.items())))
    return 1 if counts.get("failed") else 0


if __name__ == "__main__":
    sys.exit(main())
