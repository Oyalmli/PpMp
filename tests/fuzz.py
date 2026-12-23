#!/usr/bin/env python3
"""Checks PPMP's arithmetic and text operations against Python's integers.

    python3 tests/fuzz.py [rounds] [seed] [run]

Each round writes a program of random operations on random numbers, works
out what it must print, and runs it with `ppmp run` and as a compiled
program, or only with `ppmp run` if the last argument says so, which allows
many more rounds. Not part of `make test`, since it needs Python.
"""
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.environ.get("PPMP", os.path.join(ROOT, "ppmp"))
LIMB = 1 << 64
sys.set_int_max_str_digits(0)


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
        # Now and then long enough for the methods that halve their work.
        n = rng.getrandbits(rng.randrange(64, 2200 if rng.randrange(8) else 40000))
    else:
        limbs = rng.randrange(1, 40 if rng.randrange(8) else 300)
        n = 0
        for _ in range(limbs):
            n = n * LIMB + rng.choice(
                [0, 1, LIMB - 1, LIMB - 2, LIMB >> 1, (LIMB >> 1) - 1,
                 (LIMB >> 1) + 1, rng.getrandbits(64)])
    return -n if rng.randrange(3) == 0 else n


def lit(n):
    """n as PPMP source, now and then in hexadecimal, octal or binary. There are no
    negative literals. The space keeps an operation such as `a` from being a digit."""
    m = abs(n)
    form = ["{}", "{}", "{}", "{}", "0x{:x} ", "0x{:X} ", "0o{:o}", "0b{:b}"][(m * 2654435761 >> 7) % 8]
    return form.format(m) + ("_" if n < 0 else "")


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
    op = rng.choice("+-*/%&|~~=<>_,lkhbaf")
    if op in "+-*&|~=<>":
        r = {"+": a + b, "-": a - b, "*": a * b, "&": a & b, "|": a | b, "~": a ^ b,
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
    if op == ",":
        return f"{t} {u},p", str(t + (u << (8 * text_len(t))))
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


def chain(rng):
    """Many operations on a few values. A value that is held in one place is
    changed where it is, and one that is held in more must not be."""
    texts = rng.randrange(2)
    st = [abs(number(rng)) if texts else number(rng) for _ in range(3)]
    src = [lit(n) for n in st]
    cells = [0, 0]
    # Near cell 0 and far away, alone and side by side.
    spot = rng.choice([(0, 1), (0, 10**15), (10**15, 10**15 + 1), (10**12, 10**15)])
    for _ in range(rng.randrange(1, 60)):
        a, b = st[-2:]
        long = max(a.bit_length(), b.bit_length()) > 60000
        op = rng.choice(":zorrsgG" + ("&&aabbkh" if texts else "+-*/%~_+-*"))
        if op == ":":
            st.append(b)
        elif op == "z":
            st[-2:] = b, a
        elif op == "o":
            st.append(a)
        elif op == "r":
            st.append(st.pop(-3))
        elif op == "s":
            c = rng.randrange(2)
            cells[c] = b
            op = f":{spot[c]}ts"
        elif op == "g":
            c = rng.randrange(2)
            st.append(cells[c])
            op = f"{spot[c]}tg"
        elif op == "G":  # a cell that is changed where it is
            c = rng.randrange(2)
            n = abs(number(rng))
            how = rng.choice([":", "o"] + ([",", "a"] if texts else ["+", "*"]))
            x = cells[c]
            if x.bit_length() > 60000 and how in ",*":
                how = ":"
            if how in ":o":  # the stack still holds it
                st.append(x if how == ":" else b)
                op = f"{spot[c]}tg:{spot[c]}ts" if how == ":" else f"{spot[c]}tgo{spot[c]}t zs"
                if how == "o":
                    cells[c] = x
            else:
                cells[c] = {",": lambda: x + (n << (8 * text_len(x))), "a": lambda: x * 256 + 7,
                            "+": lambda: x + n, "*": lambda: x * n}[how]()
                op = f"{spot[c]}tg{lit(n) if how != 'a' else 7}{how}{rng.choice(['', f'{spot[c]}t'])}s"
        elif op == "_":
            st[-1] = -b
        elif op == "a":
            c = rng.randrange(256)
            n = rng.choice([1, 1, 3, 30])
            st[-1] = from_bytes(bytes([c] * n) + (text_bytes(b) if b else b""))
            op = f"{c}a" * n
        elif op == "b":
            n = min(rng.choice([1, 1, 3, 30]), 100)
            st[-1] = b >> (8 * n)
            op = "b$" * n
        elif op == "k":
            data = text_bytes(b)
            c = rng.choice(list(data)) if data else 7
            at = data.find(bytes([c]))
            first, rest = (data, b"") if at < 0 else (data[:at], data[at + 1:])
            st[-1:] = from_bytes(rest), from_bytes(first)
            op = f"{c}k"
        elif op == "h":
            n = rng.randrange(text_len(b) + 2)
            st[-1:] = b >> (8 * n), b & ((1 << (8 * n)) - 1)
            op = f"{n}h"
        elif long and op in "*,":
            continue
        elif op in "/%" and b == 0:
            continue
        else:
            st[-2:] = [{"+": lambda: a + b, "-": lambda: a - b, "*": lambda: a * b,
                        "/": lambda: a // b, "%": lambda: a % b, "~": lambda: a ^ b, "&": lambda: a & b, "|": lambda: a | b,
                        ",": lambda: a + (b << (8 * text_len(a)))}[op]()]
            if len(st) < 3:
                n = number(rng)
                st.append(abs(n) if texts else n)
                op += f" {lit(st[-1])}"
        while len(st) > 6:
            st.pop()
            op += "$"
        src.append(op)
    out = " ".join(str(n) for n in st[::-1] + cells)
    return " ".join(src) + " p" + "32w p" * (len(st) - 1) + f" 32w{spot[0]}tP 32w{spot[1]}tP 0:{spot[0]}ts{spot[1]}ts", out


def run(cmd, source_dir):
    done = subprocess.run(cmd, cwd=source_dir, capture_output=True, timeout=120)
    return done.returncode, done.stdout.decode(), done.stderr.decode()


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(1 << 32)
    only_run = sys.argv[3:] == ["run"]
    rng = random.Random(seed)
    print(f"seed {seed}")
    with tempfile.TemporaryDirectory() as tmp:
        for r in range(rounds):
            lines, want = [], []
            for _ in range(300):
                kind = rng.randrange(24)
                src, out = to_int_case(rng) if kind < 3 else chain(rng) if kind < (12 if only_run else 4) else case(rng)
                lines.append(src + " 10w")
                want.append(out)
            with open(os.path.join(tmp, "f.ppmp"), "w") as f:
                f.write("\n".join(lines) + "\n")
            expected = "".join(w + "\n" for w in want)

            runs = [("run", [PPMP, "run", "f.ppmp"])]
            code, _, err = (1, "", "not implemented") if only_run else run([PPMP, "build", "f.ppmp", "-o", "f.bin"], tmp)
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
