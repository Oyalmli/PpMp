#!/usr/bin/env python3
"""Checks PPMP's arithmetic and text operations against Python's integers.

    python3 tests/fuzz.py [rounds] [seed]

Each round writes a program of random operations on random numbers, works
out what it must print, and runs it with `ppmp run` and as a compiled
program. Not part of `make test`, since it needs Python.
"""
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.environ.get("PPMP", os.path.join(ROOT, "ppmp"))
LIMB = 1 << 32


def number(rng):
    """A number picked to land on the awkward spots: the edge of the small
    range, limb boundaries, and limbs that are all ones or all zeros."""
    kind = rng.randrange(8)
    if kind == 0:
        n = rng.randrange(0, 300)
    elif kind == 1:
        n = (1 << 62) + rng.randrange(-3, 4)
    elif kind == 2:
        n = (1 << rng.choice([31, 32, 63, 64, 96, 128, 256])) + rng.randrange(-2, 3)
    elif kind == 3:
        n = rng.getrandbits(rng.randrange(1, 64))
    elif kind == 4:
        n = rng.getrandbits(rng.randrange(64, 2200))
    else:
        limbs = rng.randrange(1, 40)
        n = 0
        for _ in range(limbs):
            n = n * LIMB + rng.choice(
                [0, 1, LIMB - 1, LIMB - 2, LIMB >> 1, (LIMB >> 1) - 1,
                 (LIMB >> 1) + 1, rng.getrandbits(32)])
    return -n if rng.randrange(3) == 0 else n


def lit(n):
    """n as PPMP source. There are no negative literals."""
    return f"{-n}_" if n < 0 else str(n)


def text_len(t):
    return (t.bit_length() + 7) // 8


def text_bytes(t):
    return t.to_bytes(text_len(t), "little")


def from_bytes(b):
    return int.from_bytes(b, "little")


def fixed(a, d):
    digits = str(abs(a))
    sign = "-" if a < 0 else ""
    if d == 0:
        return sign + digits
    if len(digits) <= d:
        digits = "0" * (d - len(digits) + 1) + digits
    return f"{sign}{digits[:-d]}.{digits[-d:]}"


def case(rng):
    """One line of program and the text it must print."""
    a, b = number(rng), number(rng)
    op = rng.choice("+-*/%~=<>_&lkhbaf")
    if op in "+-*~=<>":
        r = {"+": a + b, "-": a - b, "*": a * b, "~": a ^ b,
             "=": int(a == b), "<": int(a < b), ">": int(a > b)}[op]
        return f"{lit(a)} {lit(b)}{op}p", str(r)
    if op in "/%":
        if b == 0:
            b = 7
        return f"{lit(a)} {lit(b)}{op}p", str(a // b if op == "/" else a % b)
    if op == "_":
        return f"{lit(a)}_p", str(-a)

    # The rest are text operations, which take numbers from 0 up.
    t, u = abs(a), abs(b)
    if op == "&":
        return f"{t} {u}&p", str(t + (u << (8 * text_len(t))))
    if op == "l":
        return f"{t}lp", str(text_len(t))
    if op == "k":
        data = text_bytes(t)
        c = rng.choice(list(data)) if data and rng.randrange(4) else rng.randrange(256)
        at = data.find(bytes([c]))
        first, rest = (data, b"") if at < 0 else (data[:at], data[at + 1:])
        return f"{t} {c}kp 32w p", f"{from_bytes(first)} {from_bytes(rest)}"
    if op == "h":
        n = rng.choice([0, 1, 3, 4, 5, 8, text_len(t), text_len(t) + 1,
                        rng.randrange(0, text_len(t) + 2), u])
        first = t & ((1 << (8 * n)) - 1) if n < 10000 else t
        rest = t >> (8 * n) if n < 10000 else 0
        return f"{t} {n}hp 32w p", f"{first} {rest}"
    if op == "b":
        return f"{t}bp 32w p", f"{t & 255} {t >> 8}"
    if op == "a":
        c = rng.randrange(256)
        return f"{t} {c}ap", str(t * 256 + c)
    d = rng.choice([0, 1, 2, 5, 9, 10, 40])
    return f"{lit(a)} {d}f", fixed(a, d)


def to_int_case(rng):
    """`i` on text that is, or is almost, a number."""
    n = number(rng)
    body = str(n)
    kind = rng.randrange(6)
    if kind == 0:
        body = rng.choice(["", " ", "-", "--1", "1-", "1 2", "0x10", "1.5", "+1"])
    elif kind == 1:
        body = body + rng.choice(["x", " y", "\\x01"])
    pad_l = rng.choice(["", " ", "\\t ", "\\n", " \\r\\n"])
    pad_r = rng.choice(["", " ", "\\n", "\\r\\n", "  \\t"])
    ok = kind >= 2
    return f'"{pad_l}{body}{pad_r}"izp 32w p', f"{n if ok else 0} {int(ok)}"


def run(cmd, source_dir):
    done = subprocess.run(cmd, cwd=source_dir, capture_output=True, timeout=120)
    return done.returncode, done.stdout.decode(), done.stderr.decode()


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(1 << 32)
    rng = random.Random(seed)
    print(f"seed {seed}")
    with tempfile.TemporaryDirectory() as tmp:
        for r in range(rounds):
            lines, want = [], []
            for _ in range(300):
                src, out = case(rng) if rng.randrange(8) else to_int_case(rng)
                lines.append(src + " 10w")
                want.append(out)
            with open(os.path.join(tmp, "f.ppmp"), "w") as f:
                f.write("\n".join(lines) + "\n")
            expected = "".join(w + "\n" for w in want)

            runs = [("run", [PPMP, "run", "f.ppmp"])]
            code, _, err = run([PPMP, "build", "f.ppmp", "-o", "f.bin"], tmp)
            if code == 0:
                runs.append(("build", ["./f.bin"]))
            elif "not implemented" not in err:
                sys.exit(f"round {r}: ppmp build failed:\n{err}")
            for name, cmd in runs:
                code, out, err = run(cmd, tmp)
                if code == 0 and out == expected:
                    continue
                got = out.split("\n")
                for i, w in enumerate(want):
                    if i >= len(got) or got[i] != w:
                        print(f"round {r} ({name}), line {i + 1}: {lines[i]}")
                        print(f"  expected {w}")
                        print(f"  got      {got[i] if i < len(got) else '(nothing)'}")
                        break
                sys.exit(f"exit code {code}\n{err}")
        print(f"{rounds} rounds passed")


if __name__ == "__main__":
    main()
