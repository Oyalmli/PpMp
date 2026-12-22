"""A terminal for tests: runs a program in one and keeps what its screen shows.

It knows the escape sequences src/screen.c uses, and stops at any other, so a
test cannot pass on a screen it has misread.
"""
import codecs, fcntl, os, pty, re, select, signal, struct, termios, time, unicodedata


class Term:
    def __init__(self, argv, width=80, height=24, cwd=None, env=None):
        self.w, self.h = width, height
        self.main = [[" "] * width for _ in range(height)]
        self.attrs = [[""] * width for _ in range(height)]
        self.r = self.c = 0
        self.attr = ""
        self.cursor_on = True
        self.alt = False
        self.rest = ""
        self.decoder = codecs.getincrementaldecoder("utf-8")()
        self.status = None
        self.frames = 0      # full redraws seen to their end
        self.full = False    # in one now
        self.stale = False   # the size changed, and it has not been drawn anew
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            if cwd:
                os.chdir(cwd)
            os.environ.update(env or {})
            os.environ.setdefault("LANG", "en_US.UTF-8")
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", height, width, 0, 0))
            os.execv(argv[0], argv)

    def resize(self, width, height):
        """Changes the size, and waits for the view to draw itself again."""
        if (width, height) == (self.w, self.h):
            return
        self.settle()
        self.w, self.h = width, height
        self.main = [[" "] * width for _ in range(height)]
        self.attrs = [[""] * width for _ in range(height)]
        self.stale = True  # a running program may still draw for the old size
        frames = self.frames
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", height, width, 0, 0))
        self.until(lambda t: t.frames > frames)

    def send(self, text):
        data = text.encode() if isinstance(text, str) else text
        os.write(self.fd, data)

    def pump(self, seconds):
        """Reads output for this long. Returns False once the program ended."""
        ready, _, _ = select.select([self.fd], [], [], seconds)
        if not ready:
            return True
        try:
            data = os.read(self.fd, 65536)
        except OSError:
            data = b""
        if not data:
            if self.status is None:
                self.status = os.waitstatus_to_exitcode(os.waitpid(self.pid, 0)[1])
            return False
        self.feed(self.decoder.decode(data))
        return True

    def feed(self, text):
        text = self.rest + text
        self.rest = ""
        i = 0
        while i < len(text):
            ch = text[i]
            if ch == "\x1b":
                m = re.match(r"\x1b\[([?0-9;]*)([A-Za-z])", text[i:])
                if not m:
                    if len(text) - i < 32:
                        self.rest = text[i:]
                        return
                    raise AssertionError("unknown sequence %r" % text[i:i + 20])
                self.control(m.group(1), m.group(2))
                i += m.end()
                continue
            if ch in "\r\n":  # printed after the view has closed
                self.c = 0 if ch == "\r" else self.c
                i += 1
                continue
            assert ch >= " " and ch != "\x7f", "control character %r on the screen" % ch
            wide = 2 if unicodedata.east_asian_width(ch) in "WF" else 1
            if self.alt and not self.stale:
                assert self.r < self.h and self.c + wide <= self.w, "drawing outside the screen: %r at %d,%d of %dx%d" % (ch, self.r, self.c, self.w, self.h)
                self.main[self.r][self.c] = ch
                self.attrs[self.r][self.c] = self.attr
                if wide == 2:
                    self.main[self.r][self.c + 1] = ""
            self.c += wide
            i += 1

    def control(self, args, kind):
        if kind == "H":
            r, c = args.split(";")
            self.r, self.c = int(r) - 1, int(c) - 1
        elif kind == "m":
            self.attr = args
        elif kind == "J":
            assert args == "2"
            self.full = True
            self.stale = False
            self.main = [[" "] * self.w for _ in range(self.h)]
            self.attrs = [[""] * self.w for _ in range(self.h)]
        elif kind in "hl":
            if args == "?25":
                self.cursor_on = kind == "h"
            elif args == "?1049":
                self.alt = kind == "h"
            else:
                assert args in ("?2004", "?2026"), args
                if args == "?2026" and kind == "l" and self.full:
                    self.frames += 1
                    self.full = False
        else:
            raise AssertionError("unknown sequence %s%s" % (args, kind))

    def rows(self):
        return ["".join(row).rstrip() for row in self.main]

    def text(self):
        return "\n".join(self.rows())

    def attr_of(self, needle):
        """How the first character of this text looks."""
        for r, row in enumerate(self.main):
            at = "".join(ch or "\0" for ch in row).find(needle)
            if at >= 0:
                return self.attrs[r][at]
        raise AssertionError("%r is not on the screen" % needle)

    def until(self, check, seconds=10):
        """Waits until check (a text, or a function of the screen) holds."""
        test = check if callable(check) else lambda t: check in t.text()
        end = time.time() + seconds
        while not test(self):
            left = end - time.time()
            if left <= 0 or not self.pump(left):
                if test(self):
                    return
                raise AssertionError("never saw %s. The screen:\n%s\n%s" % (
                    check if isinstance(check, str) else "what was expected", self.text(),
                    "the program ended with %s" % self.status if self.status is not None else ""))

    def settle(self, seconds=10):
        """Waits until all keys sent so far have been handled and drawn: the
        view answers Ctrl-L by drawing the whole screen again."""
        frames = self.frames
        self.send("\x0c")
        self.until(lambda t: t.frames > frames, seconds)

    def wait_end(self, seconds=5):
        end = time.time() + seconds
        while self.status is None and time.time() < end:
            self.pump(0.1)
        assert self.status is not None, "it did not end"
        return self.status

    def close(self):
        if self.status is None:
            os.kill(self.pid, signal.SIGKILL)
            os.waitpid(self.pid, 0)
            self.status = -9
        os.close(self.fd)
