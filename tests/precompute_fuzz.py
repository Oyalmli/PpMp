#!/usr/bin/env python3
"""Checks `ppmp build --precompute`: a program whose start ran when it was built has
to do the same as an interpreted one, wherever it was cut.

    python3 tests/precompute_fuzz.py [rounds] [seed]

The programs are those of the other random tests, a few one after another, with a
different number of steps each time.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_fuzz
import calls_fuzz
import frames_fuzz
import ranges_fuzz

# Values of every kind that have to be kept: on the stack, in cells near and far,
# in the map, and with a text or a long number in all of these.
KEPT = ["3 4 5 ", '"a text of more than 8 bytes"', "99999999999999999999_", '7"key"S', '"long value here"12S', "5 99999999999999999999S",
        "41 20_ts", '"text in a cell"40ts', "99999999999999999999 3000000ts", "12 16384_ts", "6 123456789012ts", "0[::*o1000+ts1+:300<]$",
        "0[:7%o200000+ts1+:90<]$", '"out "w', "17p10w", "{3*1+}900ts4 900tg@", "50t", "9_ 8_ 7_", "0 1[z1+:40<z]$",
        "1 1[z o*z1+:30<]$ 901ts"]
SHOW = ["p32w", "+p32w", "12Gw10w", '"key"Gp32w', "5Gp32w", "20_tgp32w", "40tgw", "3000000tgp32w", "16384_tgp32w", "123456789012tgp32w",
        "0 0[:1000+tgr+z1+:300<]$p32w", "0 0[:200000+tgr+z1+:90<]$p32w", "4 900tg@p32w", "mp32w", "901tgp32w",
        "1 0[z901tg*7+1000003%z1+:50<]$p32w", "np32w", "cw", "9up32w"]


def make(rng):
    if rng.random() < 0.5:
        out = "".join(rng.choice(KEPT) for _ in range(rng.randint(1, 7)))
        out += "".join(rng.choice(SHOW + KEPT) for _ in range(rng.randint(1, 9)))
        return out
    if rng.random() < 0.25:
        # Threads read the cells of the start. Programs with them have fewer sizes of cells.
        value = rng.choice(["7*50%", "7*50%20-", "5000*60000%", "5000*60000%9-", "70000*", "70000*_", "700000000*", "99999999999999999999*"])
        n = rng.randint(1, 90)
        return (f"0[:{value}o{rng.choice([100, 200000, 131000])}+ts1+:{n}<]$ {rng.randint(1, 5)}{{1+0ts 0 0[:100+Rr+z1+:{n}<]$p32w 0tg5D 5 0tg300+K}}T "
                f"0[:100+tgp32w:200000+tgp32w:131000+tgp32w1+:{n}<]$ 5tgp32w303tgp" + rng.choice(SHOW))
    # The blocks of all but the first program have other numbers then, so only
    # the first can call them by number.
    text = rng.choice([build_fuzz, calls_fuzz, frames_fuzz, ranges_fuzz]).make(rng)
    text = text if isinstance(text, str) else text[0]
    return text + " " + "".join(rng.choice(SHOW) for _ in range(rng.randint(0, 3)))


def steps(rng):
    return ["--precompute", str(rng.choice([1, 2, 5, 20, 100, 400, 2000, 10000, 1000000, rng.randint(1, 5000)]))]


if __name__ == "__main__":
    sys.exit(calls_fuzz.main(make, steps))
