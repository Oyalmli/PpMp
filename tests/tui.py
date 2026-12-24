#!/usr/bin/env python3
"""Tests the terminal view in a real (pseudo) terminal.

   python3 tests/tui.py [name-pattern]
"""
import concurrent.futures, multiprocessing, os, random, re, signal, subprocess, sys, tempfile, time, traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from server import ask, server
from term import Term

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PPMP = os.environ.get("PPMP", os.path.join(ROOT, "ppmp"))
FIB = "1 0[:p10w:s+gz:]\n"


class View(Term):
    def __init__(self, *args, files=None, **kw):
        self.dir = tempfile.TemporaryDirectory()
        for name, text in (files or {}).items():
            self.write(name, text)
        super().__init__([PPMP, *args], cwd=self.dir.name, **kw)
        self.until(lambda t: t.frames > 0)

    def write(self, name, text):
        """Saves a file the way most editors do, by renaming a new one."""
        path = os.path.join(self.dir.name, name)
        with open(path + "~", "w") as f:
            f.write(text)
        os.rename(path + "~", path)

    def read(self, name):
        with open(os.path.join(self.dir.name, name)) as f:
            return f.read()

    def enter(self, *lines):
        for text in lines:
            self.send(text + "\r")
        self.settle()
        while "running" in self.status_line():
            time.sleep(0.02)
            self.settle()

    def part(self, name):
        """The rows under a title, cut to its column."""
        rows = self.rows()
        for r, row in enumerate(rows):
            m = re.search(r"-- %s\b" % name, row)
            if m:
                out = []
                right = row.find("-- ", m.start() + 3) if name == "stack" else None
                for more in rows[r + 1:]:
                    if more.startswith("-- "):
                        break
                    out.append(more[m.start():right].rstrip())
                return out
        raise AssertionError("no %s on the screen:\n%s" % (name, self.text()))

    def stack(self):
        return [v.strip().replace("  top", "") for v in self.part("stack") if v.strip()]

    def output(self):
        return "\n".join(self.part("output")).rstrip("\n")

    def status_line(self):
        return self.rows()[0]

    def step_no(self):
        return int(re.search(r"step (\d+)", self.rows()[0]).group(1))

    def message(self):
        return self.rows()[-1]

    def cell_attr(self, name):
        """How the value of a cell looks."""
        rows = self.rows()
        for r, row in enumerate(rows):
            at = re.search(r"-- memory", row)
            if at:
                break
        for r in range(r + 1, self.h, 2):
            for m in re.finditer(r"\S+", rows[r][at.start():]):
                if m.group() == name:
                    return self.attrs[r + 1][at.start() + m.end() - 1]
        raise AssertionError("cell %s is not shown" % name)

    def cells(self):
        """Cell number to what is shown for it. MP's cell is in brackets."""
        rows, out = self.part("memory"), {}
        for top, bottom in zip(rows[::2], rows[1::2]):
            names = top.split()
            values = re.findall(r'"(?:[^"\\]|\\.)*"\]?|\["[^]]*\]|\S+', bottom)
            assert len(names) == len(values), (top, bottom)
            out.update(zip(names, values))
        return out


def eq(got, want):
    assert got == want, "got %r, not %r" % (got, want)


def has(text, part):
    assert part in text, "%r is not in:\n%s" % (part, text)


# ----------------------------------------------------------------------
# The prompt
# ----------------------------------------------------------------------

def test_the_example_in_the_specification():
    t = View("fib.ppmp", files={"fib.ppmp": FIB})
    eq(t.status_line(), "fib.ppmp   step 0   paused")
    t.enter(".step 45")
    eq(t.status_line(), "fib.ppmp   step 45   paused")
    eq(t.part("code")[:2], ["1 0[:p10w:s+gz:]", "              ^"])
    eq(t.stack(), ["3", "2"])
    eq({k: t.cells()[k] for k in ("-1", "0", "1", "2")}, {"-1": "0", "0": "[2]", "1": "0", "2": "0"})
    eq(t.output(), "0\n1\n1\n2")
    t.send("+")
    t.until("preview: 5")


def test_lines_run_on_the_current_state():
    t = View()
    eq(t.status_line(), "ppmp   step 0   ready")
    t.enter("1 2 3")
    eq(t.stack(), ["3", "2", "1"])
    t.enter("+ 7s", "g p", "\"hi\"w")
    eq(t.stack(), ["5", "1"])
    eq(t.cells()["0"], "[7]")
    eq(t.output(), "7hi")
    eq([r for r in t.part("code") if r], ["1 2 3", "+ 7s", "g p", "\"hi\"w"])


def test_preview_changes_nothing():
    t = View()
    t.enter("5 4s")
    for text, want in [("g*", "20"), ("9s 1", "1"), ("$", "empty stack"), ("$$", "too few values on the stack"),
                       ("1[1]", "still running"), ("\"ab\"[:,:]", "uses much memory"), ("c", "reads input"), ("q", "unknown character 'q'"),
                       ("\"abc\"l", "3"), ("1 0/", "division by zero"), ("3[:*:]", "still running")]:
        t.send(text)
        t.until("preview: " + want)
        t.send("\x15")
        t.until(lambda t: "preview" not in t.text())
        eq(t.stack(), ["5"])
        eq(t.cells()["0"], "[4]")
    # Not even input that is there is read.
    t.enter(".input 12")
    t.send("n")
    t.until("preview: reads input")
    t.enter("")
    eq(t.stack(), ["12", "5"])


def test_functions_on_other_lines():
    t = View("a.ppmp", files={"a.ppmp": "'twice{2*} 5 'twice\n"})
    t.enter(".run")
    eq(t.stack(), ["10"])
    t.enter("'thrice{3*}", "4 'thrice 'twice")
    eq(t.stack(), ["24", "10"])
    t.enter("'nope")
    has(t.message(), "there is no function 'nope")
    t.send("\x05\x15")
    t.enter("'twice{4*}")
    has(t.message(), "'twice is already defined")
    t.send("\x05\x15")
    t.enter(".undo", ".undo", "4 'thrice")  # the line that made it is gone too
    has(t.message(), "there is no function 'thrice")


def test_system_calls_happen_once():
    t = View()
    # Each call of rand gives another number, so going back must not call it again.
    t.enter('"rand"I "rand"I "rand"I')
    three = t.stack()
    eq(len(set(three)), 3)
    t.enter(".back 2", ".run")
    eq(t.stack(), three)
    t.enter(".undo")
    t.send('"rand"I')
    t.until("preview: calls the system")
    t.enter("")
    assert t.stack()[0] not in three
    # Going back closes what was opened, and so does starting over.
    t.enter("$", '0 "dup n"I')
    first = t.stack()
    t.enter(".undo", '0 "dup n"I')
    eq(t.stack(), first)


def test_ctrl_c_in_a_system_call():
    t = View()
    t.send('8 "pipe b"I $ 4294967296% 10 "read nb"I\r')
    t.until("running")
    time.sleep(0.5)
    t.send("\x03")
    t.until("paused")
    t.settle()
    eq(t.stack()[1:], ["10", t.stack()[2]])
    t.enter(".undo")
    eq(t.stack(), [])


def test_a_server():
    source, port = server()
    t = View("ping.ppmp", files={"ping.ppmp": source})
    for again in range(2):
        t.send(".run\r")
        t.until("Answering")
        with concurrent.futures.ThreadPoolExecutor(1) as pool:
            for _ in range(3):
                answer = pool.submit(ask, port)
                t.until(lambda t: answer.done())  # it has to read the screen meanwhile
                eq(answer.result(), b"Pong\n")
        t.until("running")
        t.send("\x03")
        t.until("paused")
        t.settle()
        t.enter(".reset")  # which closes the port, so that it can start again


def test_undo_takes_back_lines():
    t = View()
    t.enter("1 2s^", "3 4s^", "5 x")
    eq(t.stack(), ["3", "1"])
    t.enter(".undo")
    eq(t.stack(), ["3", "1"])
    t.enter(".undo")
    eq(t.stack(), ["1"])
    eq((t.cells()["0"], t.cells()["1"]), ("2", "[0]"))
    t.enter(".undo")
    eq((t.stack(), t.cells()["0"]), ([], "[0]"))
    t.enter(".undo")
    has(t.message(), "nothing to undo")


def test_a_failed_line_leaves_the_state_as_it_was():
    t = View()
    t.enter("1 2", "7s 5 0/")
    eq(t.message(), "prompt:1:7: error: division by zero. The line was taken back")
    eq((t.stack(), t.cells()["0"], t.step_no()), (["2", "1"], "[0]", 2))
    eq([r for r in t.part("code") if r], ["1 2"])


def test_a_compile_error_keeps_the_line():
    t = View()
    t.enter("1 2 q +")
    has(t.message(), "1:5: error: unknown character 'q'")
    t.send("\x1b[3~")  # Delete: the cursor is at the error
    t.enter("")
    eq(t.stack(), ["3"])


def test_open_brackets_and_quotes_continue():
    t = View()
    t.enter("{:", "*}")
    eq(t.stack(), ["1"])
    t.enter("$ 7 1@")
    eq(t.stack(), ["49"])
    t.enter("\"a", "b\"w")
    eq(t.output(), "a\nb")
    t.enter("(")
    eq(t.part("prompt")[1][:1], "|")
    t.send("\x03")
    t.settle()
    eq(t.part("prompt")[0], ">")


def test_ctrl_c_pauses_and_run_goes_on():
    t = View()
    t.send("0[1+1]\r")
    t.until("running")
    time.sleep(0.3)
    t.send("\x03")
    t.until("paused in a line")
    t.settle()
    n = int(t.stack()[-1])  # it may be about to add a 1
    assert n > 10000
    # Another line can use the state in between.
    t.enter("5s")
    eq(t.cells()["0"], "[5]")
    has(t.status_line(), "paused in a line")
    t.send(".run\r")
    t.until("running")
    time.sleep(0.1)
    t.send("\x03")
    t.until("paused in a line")
    t.settle()
    assert int(t.stack()[-1]) > n + 10000
    t.enter(".undo", ".undo")
    eq((t.stack(), t.status_line()), ([], "ppmp   step 0   ready"))


def test_ctrl_c_in_a_step_that_takes_forever():
    t = View()
    t.send("3[:*:]\r")
    t.until("running")
    time.sleep(1.5)
    t.send("\x03")
    t.until("paused")
    has(t.message(), "paused")
    t.settle()
    before = t.step_no()
    t.enter(".back")
    eq(t.step_no(), before - 1)
    t.enter(".undo")
    eq((t.step_no(), t.stack()), (0, []))


def test_looking_around_while_it_runs():
    t = View()
    t.send("5s 1[1]\r")
    t.until("running")
    t.send(".goto 1000\r")
    t.until("cell 1000")
    t.send("1 2\r")
    t.until("the program is running")
    t.send("\x15.undo\r")
    t.settle()  # the message is the same as before, so it says nothing
    has(t.text(), "the program is running")
    has(t.status_line(), "running")
    t.send("\x03")
    t.until("paused in a line")


def test_editing_the_line():
    t = View()
    t.send("1 2 4\x1b[D3 \x01\"\xc3\xa6\"l \x05+".encode("latin-1"))
    t.settle()
    eq(t.part("prompt")[0].split("  ")[0], "> \"\u00e6\"l 1 2 3 4+")
    t.enter("")
    eq(t.stack(), ["7", "2", "1", "2"])
    t.send("\x1b[A")
    t.settle()
    has(t.part("prompt")[0], "\"\u00e6\"l 1 2 3 4+")
    t.send("\x1b[B\x1b[200~1 2\n+ p\n\x1b[201~")
    t.settle()
    eq(t.output(), "")
    t.enter("")
    eq(t.output(), "3")


# ----------------------------------------------------------------------
# The memory window
# ----------------------------------------------------------------------

def test_moving_through_the_tape():
    t = View()
    t.enter("5s 100j 6s 1000000j 7s 1000100_j")
    eq(t.cells()["0"], "[5]")
    t.enter(".goto 100")
    eq(t.cells()["100"], "6")
    has(t.text(), "cell 100: 6")
    t.enter(".follow")
    eq(t.cells()["0"], "[5]")
    t.send("\t")
    t.until("memory keys")
    t.send("n")
    t.until("cell 100: 6")
    t.send("n")
    t.until("cell 1000100: 7")
    t.send("n")
    t.until("all cells above this one are 0")
    t.send("pp")
    t.until("cell 0: 5")
    t.send("\x1b[D\x1b[D")
    t.until("cell -2: 0")
    t.send("f\t")
    t.until("-- prompt")
    # On an empty line, the arrows scroll without leaving the prompt.
    t.send("\x1b[C\x1b[C\x1b[C")
    t.until("cell 3: 0")
    eq(t.stack(), [])
    has(t.status_line(), "ready")


def test_the_ends_of_the_tape():
    t = View()
    t.enter("8s", "9223372036854775807t 9s")
    has(t.text(), "MP 9223372036854775807")
    t.enter(".goto -9223372036854775808")
    has(t.text(), "cell -9223372036854775808: 0")
    t.send("\t\x1b[D\x1b[An")
    t.until("cell 0: 8")
    t.send("n")
    t.until("cell 9223372036854775807: 9")
    t.send("\x1b[C\x1b[B")
    t.settle()
    has(t.text(), "cell 9223372036854775807: 9")


def test_showing_text_and_hexadecimal():
    t = View()
    t.enter("\"Hi\\n\"s 255")
    eq(t.cells()["0"], "[682312]")
    t.send("\td")
    t.until("as text")
    eq((t.cells()["0"], t.cells()["1"]), ("[\"Hi\\n\"]", "0"))
    t.send("d")
    t.until("in hexadecimal")
    eq((t.cells()["0"], t.stack()), ("[0xa6948]", ["0xff"]))
    t.send("d")
    t.settle()
    eq(t.cells()["0"], "[682312]")


def test_the_map():
    t = View()
    t.enter("5 6s")
    assert "-- map" not in t.text()  # a program without a map has no use for it
    t.enter('7 "pear"S 3 12S', '4 "a long name"S 9 1000000S')
    t.send("\td")
    t.until("as text")
    t.send("\t")
    t.settle()
    def shown():
        return [re.sub(r"  +", " ", row).strip() for row in t.part("map") if row.strip()]
    def of(key):
        return [row.split()[-1] for row in shown() if row.startswith(key)]
    eq(of('"pear"'), ["7"])
    eq(len(shown()), 4)
    t.enter('2 "pear"A')
    eq((of('"pear"'), t.stack()[0]), (["9"], '"\\t"'))
    t.enter(".back 1")
    eq(of('"pear"'), ["7"])
    t.enter(".undo")
    eq(of('"pear"'), ["7"])
    t.enter('0 "pear"S')
    eq((of('"pear"'), len(shown())), ([], 3))
    t.enter(".undo")
    eq(of('"pear"'), ["7"])
    t.enter(".map 13")
    eq(len(shown()), 3)
    has(t.text(), "map, 4 keys")
    t.enter('.map "pear"')
    has(t.message(), '"pear" has')
    t.enter(".map")
    has(t.message(), ".map takes a key")
    # The key in use is always in the window.
    t.send("\tdd")
    t.until("memory  ")
    t.send("\t")
    t.enter(".follow", "300[::*:S1-:]$", "1 40000S")
    has(t.text(), "map, 304 keys")
    has(t.rows()[t.text().split("\n").index(next(r for r in t.rows() if "-- map" in r)) + 1], "40000")
    t.enter(".reset")
    assert "-- map" not in t.text()


def test_editing_a_cell():
    t = View()
    t.enter("5s")
    t.send("\t\x1b[C\r")
    t.settle()
    for text, shown in [("-12", "-12"), ("\"A\"", "65"), ("0xff", "255"), ("-0b101", "-5"), ("0o17", "15"), ("0", "0")]:
        t.send("\x15" + text)
        t.settle()
        t.enter("")
        eq((t.cells()["0"], t.cells()["1"]), ("[5]", shown))
        t.enter("")
    t.send("\x15" + "1+")
    t.enter("")
    has(t.message(), "a cell takes a number")
    t.send("\x1b")
    t.settle()
    t.send("\t")
    t.enter(".undo")
    eq(t.cells()["1"], "15")
    t.enter(".undo", ".undo", ".undo", ".undo")
    eq(t.cells()["1"], "-12")
    t.enter("^gp")
    eq(t.output(), "-12")


def test_changed_cells_are_marked():
    def marked(t):
        return sorted(k for k in t.cells() if "33" in t.cell_attr(k))

    t = View("a.ppmp", files={"a.ppmp": "7s^ 8s vv 5x\n"})
    t.enter(".step 2")
    eq(marked(t), ["0"])
    t.enter(".step")
    eq(marked(t), [])
    t.enter(".step 2")
    eq(marked(t), ["1"])
    t.enter(".step 4")
    eq(marked(t), ["-1", "0", "1", "2", "3"])
    t.enter("3s^ 4s^")  # a line counts as one step
    eq(marked(t), ["-1", "0"])


# ----------------------------------------------------------------------
# Running a file
# ----------------------------------------------------------------------

def test_step_back_run():
    t = View("fib.ppmp", files={"fib.ppmp": FIB})
    t.enter(".step 45", ".back 45")
    eq((t.step_no(), t.stack(), t.output()), (0, [], ""))
    t.enter(".step")
    eq((t.step_no(), t.stack()), (1, ["1"]))
    t.enter(".back 9")
    has(t.message(), "went 1 steps back, as far as it goes")
    t.enter(".back")
    has(t.message(), "as far back as it goes")


def test_running_at_a_speed():
    t = View("fib.ppmp", files={"fib.ppmp": FIB})
    t.send(".run 20\r")
    t.until("running, 20 steps a second")
    start = time.time()
    time.sleep(1.5)
    t.settle()
    n, most = t.step_no(), (time.time() - start + 0.3) * 20 + 2
    assert 10 <= n <= most, (n, most)
    # Another speed while it runs, and then as fast as it goes.
    t.send(".run 0.5\r")
    t.until("running, 0.5 steps a second")
    n = t.step_no()
    time.sleep(1)
    t.settle()
    assert t.step_no() <= n + 2, (n, t.step_no())
    t.send(".run\r")
    t.until(lambda t: t.status_line().endswith("running"))
    time.sleep(0.2)
    t.send("\x03")
    t.until("paused")
    t.settle()
    assert t.step_no() > n + 1000, (n, t.step_no())
    for bad in ["0", "-5", "fast", "1.2.3", "."]:
        t.enter(".run " + bad)
        has(t.message(), "as in .run 10")


def test_a_speed_lasts():
    """Through input, a breakpoint gives it back, and an end is an end."""
    t = View("a.ppmp", files={"a.ppmp": "c$ 1 2 3 4+++p\n"})
    t.enter(".run 100")
    has(t.status_line(), "waiting for input")
    t.send(".input x\r")
    t.until("running, 100 steps a second")
    t.until("ended")
    eq(t.output(), "10")
    t.enter(".reset", ".input x", ".break 1:10", ".run 50")
    has(t.status_line(), "paused at a breakpoint")
    t.enter(".run 50")
    has(t.status_line(), "ended")


def test_going_far_back():
    t = View("a.ppmp", files={"a.ppmp": "0[1+:3000000<]p\n"})
    t.send(".run\r")
    t.until("ended", 20)
    eq(t.output(), "3000000")
    end = t.step_no()
    t.enter(".back")
    eq((t.step_no(), t.stack(), t.output()), (end - 1, ["3000000"], ""))
    t.send(".back 9000000\r")
    t.until("step %d " % (end - 1 - 9000000), 10)
    t.settle()
    # A pass is six steps, and two come before the first.
    eq(int(t.stack()[-1]), (end - 1 - 9000000 - 2) // 6)
    t.send(".run\r")
    t.until("ended", 20)
    eq((t.step_no(), t.output()), (end, "3000000"))


def test_breakpoints():
    t = View("fib.ppmp", files={"fib.ppmp": "# numbers\n" + FIB})
    t.enter(".break 2:12", ".run")
    has(t.status_line(), "paused at a breakpoint")
    eq(t.stack(), ["0", "1"])
    t.enter(".run", ".run")
    eq(t.stack(), ["1", "1"])
    t.enter(".break")
    has(t.message(), "breakpoints: 2:12")
    t.enter(".break 2:12")
    has(t.message(), "removed the breakpoint at 2:12")
    t.enter(".break 2:99")
    has(t.message(), "no operation at 2:99")
    # Inside a number, it means the number.
    t.enter(".break 2:8")
    has(t.message(), "breakpoint at 2:7")


def test_an_error_in_the_file():
    t = View("a.ppmp", files={"a.ppmp": "1 2s\n  3 0/ 4\n"})
    t.enter(".run")
    eq(t.message(), "a.ppmp:2:6: error: division by zero")
    has(t.status_line(), "stopped by an error")
    eq((t.stack(), t.cells()["0"]), (["0", "3", "1"], "[2]"))
    t.enter("$2")
    eq(t.stack(), ["2", "3", "1"])
    t.enter(".run")
    eq((t.status_line(), t.stack()), ("a.ppmp   step 9   ended", ["4", "1", "1"]))


def test_input():
    t = View("a.ppmp", files={"a.ppmp": "[cw:i$pc]\"end\"w\n"})
    t.enter(".run")
    has(t.status_line(), "waiting for input")
    t.enter(".input  a \"b\"")
    has(t.output(), " a \"b\"")
    t.enter(".back 100")
    t = View("a.ppmp", files={"a.ppmp": "n[:pn:]$c w\n"})
    t.enter(".input 3", ".run")
    has(t.status_line(), "waiting for input")
    eq(t.output(), "3")
    t.enter(".input 45")
    eq(t.output(), "345")
    t.enter(".undo")
    eq(t.output(), "3")
    t.enter(".input 6")
    eq(t.output(), "36")
    t.send("\x04")
    t.until("ended")
    t.enter(".input 7")
    has(t.message(), "the input has ended")


def test_the_random_generator_goes_back_too():
    t = View("--seed", "7")
    t.enter(".seed")
    has(t.message(), "the seed is 7")
    t.enter(".seed 42", "1000000000u")
    first = t.stack()
    t.enter(".undo", "1000000000u")
    eq(t.stack(), first)
    t.enter(".back", ".step")
    eq(t.stack(), first)
    t.enter("1000000000u")
    assert t.stack()[0] != first[0]
    path = os.path.join(t.dir.name, "r.ppmp")
    t.write("r.ppmp", "1000000000up")
    want = subprocess.run([PPMP, "run", path, "--seed", "42"], capture_output=True, text=True).stdout
    eq(first, [want])
    t.enter(".open r.ppmp", ".run")
    eq(t.output(), want)


def test_reset():
    t = View("a.ppmp", files={"a.ppmp": "n 1+p\n"})
    t.enter(".input 4", ".run", "{9}", ".reset")
    eq((t.status_line(), t.stack(), t.output()), ("a.ppmp   step 0   paused", [], ""))
    t.enter(".run")
    eq(t.output(), "5")
    t.enter("1@")  # the block typed before is still there
    eq(t.stack(), ["9"])
    t.enter(".undo", ".undo")
    eq((t.stack(), t.output()), (["1"], "5"))


def test_memory_limit():
    t = View("a.ppmp", "--max-memory", "2M", files={"a.ppmp": "0[1+:s^1]\n"})
    t.send(".run\r")
    t.until("over the memory limit", 20)
    eq(t.message(), "a.ppmp:1:6: error: over the memory limit")
    t.enter(".back 3", "1p")
    eq(t.output(), "1")
    t.enter("[\"0123456789\"1]")
    has(t.message(), "over the memory limit. The line was taken back")


# ----------------------------------------------------------------------
# Watching the file
# ----------------------------------------------------------------------

def test_saving_runs_to_the_same_step():
    t = View("fib.ppmp", files={"fib.ppmp": FIB})
    t.enter(".step 45")
    t.write("fib.ppmp", FIB.replace("10w", "32w"))
    t.until("loaded the new version")
    t.settle()
    eq((t.step_no(), t.stack(), t.output()), (45, ["3", "2"], "0 1 1 2"))
    # The same text again changes nothing.
    t.enter("8")
    t.write("fib.ppmp", FIB.replace("10w", "32w"))
    time.sleep(0.4)
    t.settle()
    eq(t.stack(), ["8", "3", "2"])


def test_saving_runs_to_the_same_breakpoint():
    t = View("fib.ppmp", files={"fib.ppmp": FIB})
    t.enter(".break 1:12", ".run", ".run", ".run", ".run")
    eq((t.stack(), t.output()), (["2", "1"], "0\n1\n1\n2"))
    t.write("fib.ppmp", "1 0[:p32w:s+gz:]")  # one step less than 10w? the same
    t.until("loaded the new version")
    t.settle()
    eq((t.stack(), t.output()), (["2", "1"], "0 1 1 2"))
    t.write("fib.ppmp", "1 0[:p9w :s+ gz:]0$")
    t.until(lambda t: "0$" in t.text())
    t.settle()
    has(t.status_line(), "paused at a breakpoint")


def test_saving_runs_to_the_end_again():
    t = View("a.ppmp", files={"a.ppmp": "n 2*p\n"})
    t.enter(".input 21", ".run")
    eq(t.output(), "42")
    t.write("a.ppmp", "n 1 1 1 +++p\n")
    t.until("24")
    has(t.status_line(), "ended")
    t.write("a.ppmp", "n 0/")
    t.until("error: division by zero")
    t.write("a.ppmp", "n p")
    t.until("ended")
    eq(t.output(), "21")


def test_saving_while_it_runs():
    t = View("a.ppmp", files={"a.ppmp": "1s[1]\n"})
    t.send(".run\r")
    t.until("running")
    t.write("a.ppmp", "2s[1]\n")
    t.until("[2]")
    has(t.status_line(), "running")
    t.write("a.ppmp", "3s\n")
    t.until("[3]")
    t.until("ended")


def test_a_broken_version_is_not_loaded():
    t = View("a.ppmp", files={"a.ppmp": "1 2\n"})
    t.enter(".step 2")
    t.write("a.ppmp", "1 2 (\n")
    t.until("not loaded: 1:5: error: '(' is never closed")
    t.enter("+")
    eq(t.stack(), ["3"])
    t.write("a.ppmp", "1 3\n")
    t.until(lambda t: "not loaded" not in t.text())
    t.settle()
    eq(t.stack(), ["3", "1"])


def test_opening_a_broken_file():
    t = View("a.ppmp", files={"a.ppmp": "q"})
    has(t.text(), "not loaded: 1:1: error: unknown character 'q'")
    t.enter(".run")
    has(t.message(), "nothing to run")
    t.write("a.ppmp", "4p")
    t.until(lambda t: "not loaded" not in t.text())
    t.enter(".run")
    eq(t.output(), "4")


def test_live_keep():
    t = View("a.ppmp", files={"a.ppmp": "{1}s 5\n"})
    t.enter(".live keep", ".run", "g{2}")
    eq(t.stack(), ["2", "1", "5"])
    t.write("a.ppmp", "{10} {20}")
    t.until("loaded the new version")
    t.settle()
    eq((t.stack(), t.cells()["0"]), (["2", "1", "5"], "[1]"))
    t.enter(".run")
    eq(t.stack(), ["4", "3", "2", "1", "5"])  # the next unused numbers
    # Each pointer still finds its own block.
    t.enter("@z@")
    eq(t.stack(), ["10", "20", "2", "1", "5"])
    t.enter("$$@", "$@")
    eq(t.stack(), ["1", "5"])


# ----------------------------------------------------------------------
# The other commands
# ----------------------------------------------------------------------

def test_save():
    t = View(files={"old.ppmp": "keep me"})
    t.enter("1 2", "0/", "9", ".undo", "+p", ".save new.ppmp")
    eq(t.read("new.ppmp"), "1 2\n+p\n")
    t.enter("4p", ".save new.ppmp")
    eq(t.read("new.ppmp"), "1 2\n+p\n4p\n")
    t.enter(".save old.ppmp")
    has(t.message(), "exists")
    eq(t.read("old.ppmp"), "keep me")
    t.enter(".save old.ppmp")
    eq(t.read("old.ppmp"), "1 2\n+p\n4p\n")


def test_open():
    t = View(files={"a.ppmp": "1 2 3"})
    t.enter("7s", ".open nofile")
    has(t.message(), "cannot open nofile")
    eq(t.cells()["0"], "[7]")
    t.enter(".open a.ppmp", ".run")
    eq((t.stack(), t.cells()["0"]), (["3", "2", "1"], "[0]"))
    t.write("a.ppmp", "4")
    t.until("loaded")
    t.settle()
    eq(t.stack(), ["4"])


def test_threads():
    t = View("a.ppmp", files={"a.ppmp": "5 3K 2{ 3D }T 3Rp"})
    for step in range(1, 13):
        t.enter(".step")
        assert t.rows()[0].count("thread") == (6 <= step <= 11), t.rows()[0]
        if step in (6, 11):
            has(t.rows()[0], "step %d   thread %d of 2" % (step, step == 11))
    eq(t.cells()["3"], "6")
    t.enter(".back 1")
    has(t.rows()[0], "step 11   thread 1 of 2")
    eq((t.stack(), t.cells()["0"]), ([], "[0]"))
    t.enter(".run")
    t.until("ended")
    # A line can come in between a block and its T.
    t.write("a.ppmp", "2{ 3D }T")
    t.until("loaded")
    t.enter(".reset", ".step 2", "100000000000000000000", ".step")
    has(t.message(), "a.ppmp:1:8: error: this is not the block right before T")


def test_help():
    t = View()
    for arg, want in [("+", "Add"), ("'gcd", "makes a function"), ("I", "system"), (":", "Duplicate the top"), (";", "If-else"), ("5", "Push a number"), ("T", "in n threads"),
                      (".step", "One step forward"), ("step", "One step forward")]:
        t.enter(".help " + arg)
        has(t.message(), want)
    t.enter(".help")
    for row in t.rows():
        assert not row or len(row) < 80, "a line of the help is cut: " + row
    t.send("\x1b[6~" * 5)
    t.until("Read a number into the cell")
    for row in t.rows():
        assert not row or len(row) < 80, "a line of the help is cut: " + row
    t.send("x")
    t.until("-- prompt")
    t.enter(".nothing")
    has(t.message(), "there is no command .nothing")


# ----------------------------------------------------------------------
# The terminal
# ----------------------------------------------------------------------

def test_colors_in_the_output():
    t = View()
    t.enter('"a\\x1b[38;5;196mb\\x1b[97;48;5;34mc\\x1b[0md\\x1b[31;1me\\x1b[39mf\\x1b[mg\\x1b[2J"w')
    eq(t.output(), "abcdefg\u00b7[2J")
    row = next(r for r, text in enumerate(t.rows()) if text.startswith("abcdefg"))
    eq([re.sub("^0;?", "", a) for a in t.attrs[row][:7]],
       ["", "38;5;196", "38;5;15;48;5;34", "", "1;38;5;1", "1", ""])


def test_every_size():
    t = View("fib.ppmp", files={"fib.ppmp": "# \u4f60\u597d " + "long " * 60 + "\n" + FIB})
    t.enter(".step 200", "\"\u4f60\u597d\\n\u00e6\u00f8\u00e5\"w \"\\xff\\x1b[2J\"w")
    t.send("\t")
    for w, h in [(200, 60), (81, 25), (80, 24), (40, 12), (30, 9), (20, 6), (10, 4), (5, 3), (2, 2), (1, 1), (80, 24)]:
        t.resize(w, h)
        t.settle()  # the terminal checks that nothing is drawn outside it
        t.send("\x1b[C")
        t.settle()
    has(t.text(), "\u4f60\u597d")
    has(t.text(), "\u00b7\u00b7[2J")
    t.send("\t")
    t.enter("1")
    eq(t.stack()[0], "1")


def random_keys(seed):
    rng = random.Random(seed)
    t = View("a.ppmp", "--max-memory", "8M", files={"a.ppmp": "0[1+:p10w :s^:40<]{9}n w"},
             width=rng.randint(1, 100), height=rng.randint(1, 40))
    keys = ["\t", "\r", "\r", "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D", "\x1b", "\x7f", "\x03", "\x15", "\x17",
            "\x0b", "\x01", "\x1b[5~", "\x1b[6~", "\x1b[3~", "n", "p", "d", "f", "[", "]", "{", "}", "@", "(", ")",
            "1", "2", ":", "*", "s", "g", "^", "v", "\"", "\xe6", "\u4f60", "+", " ", "j", "x", "c", "?",
            "0[1+1]\r", "\x03", "{1}\r", "5s^6s\r", "\x1b[200~1 2\n3\x1b[201~"]
    commands = [".run", ".run 3000", ".run 0.5", ".step", ".step 7", ".back", ".back 9", ".undo", ".undo", ".reset", ".break 1:8", ".goto 77",
                ".goto -9223372036854775808", ".follow", ".input 12", ".seed 3", ".help", ".help +", ".live keep",
                ".live restart", ".x"]
    done = []
    for _ in range(120):
        if rng.random() < 0.3:
            key = "\x15" + rng.choice(commands) + "\r"
        elif rng.random() < 0.03:
            t.write("a.ppmp", rng.choice(["1 2 3 4 5 6 7 8 9", "0[1+:s^1]", "(", "", "{:}s 5 g@ [1:]"]))
            time.sleep(0.25)
            continue
        elif rng.random() < 0.03:
            t.resize(rng.randint(1, 100), rng.randint(1, 40))
            continue
        else:
            key = rng.choice(keys)
        done.append(key)
        t.send(key)
        t.pump(0.005)
        assert t.status is None, "it ended with %s after %r (seed %d)" % (t.status, done, seed)
    t.resize(80, 24)
    # It must still answer. A pasted Enter may be waiting for its end.
    t.send("\x03")
    t.send("\x1b[201~")
    t.settle()
    while "running" in t.status_line():
        t.send("\x03")
        t.settle()
    if "any other key goes back" in t.message():
        t.send("x")
        t.settle()
    for _ in range(2):
        if "memory keys" in t.text():
            t.send("\x1b")
            time.sleep(0.2)
            t.settle()
    has(t.text(), "-- prompt")
    time.sleep(0.5)  # a version saved above may still be on its way in, which would start over
    t.settle()
    t.enter("\x15.reset", "1234 5678*p")
    has(t.output(), "7006652")
    t.close()


def test_random_keys_1():
    for seed in range(int(os.environ.get("PPMP_KEYS", 4))):
        random_keys(seed)


def test_random_keys_2():
    for seed in range(int(os.environ.get("PPMP_KEYS", 4))):
        random_keys(1000 + seed)


def test_leaving():
    for how in ("\x04", ".quit\r"):
        t = View()
        t.send(how)
        eq((t.wait_end(), t.alt, t.cursor_on), (0, False, True))
    t = View()
    os.kill(t.pid, signal.SIGTERM)
    t.wait_end()
    eq((t.alt, t.cursor_on), (False, True))


def test_without_a_terminal():
    r = subprocess.run([PPMP], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    eq(r.returncode, 2)
    has(r.stderr, "needs a terminal")
    r = subprocess.run([PPMP, "nofile"], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    eq(r.returncode, 2)
    has(r.stderr, "cannot open nofile")


def run(name):
    try:
        globals()[name]()
        return name, None
    except Exception as e:
        where = traceback.extract_tb(e.__traceback__)
        line = next(f.lineno for f in where if f.name == name)
        return name, "line %d: %s" % (line, e or type(e).__name__)


def main():
    pattern = sys.argv[1] if len(sys.argv) > 1 else ""
    names = [n for n in globals() if n.startswith("test_") and pattern in n]
    failed = 0
    with multiprocessing.get_context("fork").Pool(min(6, os.cpu_count() or 2)) as pool:
        for name, problem in pool.imap(run, names):
            if problem:
                failed += 1
                print("FAIL %s, %s\n" % (name, problem))
    print("%d terminal tests passed, %d failed" % (len(names) - failed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
