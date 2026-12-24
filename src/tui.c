/* The terminal view: code, stack, memory and output on one screen, and a
 * prompt that runs lines of PPMP on the current state. */
#include "tui.h"

#include "rt/host.h"
#include "screen.h"
#include "session.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define SLICE_US 20000      /* how long a program runs before keys are read */
#define STUCK_SLICES 15     /* slices after Ctrl-C before a step is given up */
#define SHOW_MS 50           /* how old the screen may be when the system is called */
#define QUICK_MS 100         /* keys wait this long for a line to finish */
#define PREVIEW_STEPS 1000000
#define PREVIEW_US 300000
#define PREVIEW_MEMORY ((size_t)64 << 20)

typedef enum { SHOW_NUMBER, SHOW_TEXT, SHOW_HEX } Show;
typedef enum { ST_PAUSED, ST_BREAK, ST_WAIT, ST_ERROR } State;

/* What a run is for, and so when it stops. */
typedef struct Goal {
    enum { G_RUN, G_STEPS, G_ARRIVE } kind;
    uint64_t steps;  /* G_STEPS: stop when the counter says this */
    uint32_t op;     /* G_ARRIVE: stop when the program gets here ... */
    uint64_t count;  /* ... for the count-th time */
    bool no_breaks;
    bool resume;     /* the first slice may start at a breakpoint */
    bool reloading;  /* running a new version up to where the old one was */
    double speed;    /* steps a second, or 0 for as fast as it goes */
} Goal;

typedef struct Break {
    uint32_t line, col;
    uint32_t op; /* or UINT32_MAX if this version has none there */
} Break;

static Session S;

static bool running, quit, dirty = true, redraw;
static uint64_t run_since; /* milliseconds */
static uint64_t pace_since; /* with a speed: when it was set, and the steps */
static double pace_done;    /* taken since then */
static Goal goal;
static State state;
static bool whole_line; /* show what the last line changed, not the last step */

/* The open file. */
static Str path;
static bool keep_mode;
static struct stat file_stat;
static bool have_stat, settling;
static Str file_error; /* why the version on disk was not loaded */

static Break *breaks;
static size_t nbreaks;
static bool *break_map; /* one per operation, for the breakpoints */

/* The prompt. */
static Str line;
static size_t cursor;
static bool pasting;
static char **history;
static size_t nhistory, hist_at;
static Str hist_draft;
static Str message;
static bool message_bad;

/* The memory window. */
static bool in_memory, follow = true;
static int64_t mem_first, mem_at;
static int mem_width = 5, mem_cols = 1, mem_rows = 1;
static Show show;
static bool map_follow = true; /* or else the map is shown from map_from on */
static Val map_from;
static bool editing;
static Str edit;

/* A page of help over everything else. */
static bool overlay;
static int overlay_top;

/* The live preview, worked out by a child process on a copy of the state. */
static pid_t preview_pid;
static int preview_fd = -1;
static Str preview;

static Str saved_as;   /* the file .save wrote last */
static Str save_again; /* the file .save asked about */

/* ------------------------------------------------------------------ */
/* Signals                                                             */
/* ------------------------------------------------------------------ */

static bool shown_running; /* what the last picture showed, and when that was */
static uint64_t shown_at, shown_steps;

static volatile int slice_over;
static volatile sig_atomic_t ctrl_c, resized;
static volatile int stuck;

static void on_alarm(int sig) {
    (void)sig;
    slice_over = 1;
    if (ctrl_c && session_stoppable && ++stuck > STUCK_SLICES) ppmp_interrupt(true);
}

static void on_ctrl_c(int sig) {
    (void)sig;
    ctrl_c = 1;
    slice_over = 1;
    if (S.log.calling) ppmp_interrupt(true);
}

static void on_resize(int sig) {
    (void)sig;
    resized = 1;
}

static void on_kill(int sig) {
    scr_close();
    _exit(128 + sig);
}

static void timer(long us) {
    struct itimerval t = {{0, (int)us}, {0, (int)us}};
    setitimer(ITIMER_REAL, &t, NULL);
}

static void handle(int sig, void (*fn)(int), int flags) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sa.sa_flags = flags;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

/* ------------------------------------------------------------------ */
/* Messages and values                                                 */
/* ------------------------------------------------------------------ */

static void say(const char *text) {
    str_clear(&message);
    str_puts(&message, text);
    message_bad = false;
    dirty = true;
}

static void complain(const char *text) {
    say(text);
    message_bad = true;
}

#define SAY(fn, ...)                    \
    do {                                \
        Str out_ = {0};                 \
        str_printf(&out_, __VA_ARGS__); \
        fn(str_c(&out_));               \
        str_free(&out_);                \
    } while (0)

/* Writes v so that it fits in max columns. */
static void show_value(Str *out, Val v, Show how, int max) {
    Str s = {0};
    uint64_t bits = val_bit_len(v);
    if (how == SHOW_TEXT && !val_is_neg(v) && !val_is_zero(v)) {
        uint8_t buf[512];
        uint64_t len = val_text_len(v);
        size_t n = len < sizeof buf ? (size_t)len : sizeof buf;
        val_text_copy(v, buf, 0, n);
        str_puts(&s, "\"");
        for (size_t i = 0; i < n; i++) {
            if (buf[i] == '\n') str_puts(&s, "\\n");
            else if (buf[i] == '\t') str_puts(&s, "\\t");
            else if (buf[i] == '\r') str_puts(&s, "\\r");
            else if (buf[i] == 0) str_puts(&s, "\\0");
            else if (buf[i] == '"') str_puts(&s, "\\\"");
            else if (buf[i] == '\\') str_puts(&s, "\\\\");
            else if (buf[i] < 0x20 || buf[i] == 0x7f) str_printf(&s, "\\x%02x", buf[i]);
            else str_add(&s, (char *)&buf[i], 1);
        }
        str_puts(&s, "\"");
    } else if (bits > 4096) {
        /* Too long to read, and slow to turn into digits. */
        str_printf(&s, "%s~2^%llu", val_is_neg(v) ? "-" : "",
                   (unsigned long long)bits - 1);
    } else if (how == SHOW_HEX) {
        size_t len, cap;
        char *h = val_to_hex(v, &len, &cap);
        str_add(&s, h, len);
        ppmp_free(h, cap);
    } else {
        size_t len, cap;
        char *d = val_to_dec(v, &len, &cap);
        if (val_is_neg(v)) str_puts(&s, "-");
        str_add(&s, d, len);
        ppmp_free(d, cap);
        if ((int)s.len > max && max >= 24) {
            Str digits = {0};
            str_printf(&digits, " (%zu digits)", len);
            scr_fit(&s, max - (int)digits.len);
            str_puts(&s, str_c(&digits));
            str_free(&digits);
        }
    }
    scr_fit(&s, max);
    str_puts(out, str_c(&s));
    str_free(&s);
}

static const Unit *file_unit(void) {
    return S.file >= 0 ? &S.units[S.file] : NULL;
}

/* ------------------------------------------------------------------ */
/* Breakpoints                                                         */
/* ------------------------------------------------------------------ */

/* The operation of the open file at a position, or the next one on the same
 * line. */
static uint32_t op_at(uint32_t row, uint32_t col) {
    const Unit *u = file_unit();
    if (!u) return UINT32_MAX;
    for (uint32_t i = u->op; i < u->end; i++) {
        const Op *op = &S.image.ops[i];
        if (op->line > row) break;
        if (op->line == row &&
            (op->col >= col || i + 1 == u->end || S.image.ops[i + 1].line != row ||
             S.image.ops[i + 1].col > col)) {
            /* Past its end is not at it. */
            uint32_t chars = 0;
            for (uint32_t k = 0; k < op->len; k++)
                chars += ((unsigned char)u->src[op->start + k] & 0xc0) != 0x80;
            if (op->col >= col || col < op->col + chars) return i;
        }
    }
    return UINT32_MAX;
}

static void place_breaks(void) {
    free(break_map);
    break_map = NULL;
    for (size_t i = 0; i < nbreaks; i++) breaks[i].op = op_at(breaks[i].line, breaks[i].col);
    if (!nbreaks) return;
    break_map = calloc(S.image.nops ? S.image.nops : 1, sizeof *break_map);
    for (size_t i = 0; break_map && i < nbreaks; i++)
        if (breaks[i].op != UINT32_MAX) break_map[breaks[i].op] = true;
}

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

static uint64_t millis(void) {
    struct timeval t;
    gettimeofday(&t, NULL);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_usec / 1000;
}

static void moved(void) {
    if (follow) mem_at = S.in.rt.mp;
    dirty = true;
}

static void stop_running(State st) {
    running = false;
    timer(0);
    state = st;
    ctrl_c = 0;
    moved();
}

/* At the speed of the goal from now on, beginning with a step at once. */
static void start_pace(void) {
    pace_since = millis();
    pace_done = 0;
}

/* How many steps are due by now. */
static uint64_t steps_due(void) {
    uint64_t t = millis();
    double due = t < pace_since ? -1 : (double)(t - pace_since) / 1000 * goal.speed + 1 - pace_done;
    /* After a clock change or a time when the program could not keep up, it
     * goes on from here instead of catching up all at once. */
    if (due < 0 || due > goal.speed + 1) {
        start_pace();
        due = 1;
    }
    return (uint64_t)due;
}

/* How long the main loop may wait for keys, in milliseconds. */
static int idle_ms(void) {
    if (!running) return 50;
    if (goal.speed == 0) return 0;
    uint64_t t = millis();
    double next = pace_done / goal.speed * 1000 - (t < pace_since ? 0 : (double)(t - pace_since));
    return next <= 0 ? 0 : next < 50 ? (int)next + 1 : 50;
}

static void start_running(Goal g) {
    goal = g;
    start_pace();
    if (!running) timer(SLICE_US);
    run_since = millis();
    running = true;
    state = ST_PAUSED;
    ctrl_c = 0;
    dirty = true;
}

static void report_error(void) {
    const char *where = S.error.where ? S.error.where : "";
    SAY(complain, "%s%serror: %s%s", where, *where ? ": " : "", S.error.msg,
        S.error.taken_back ? ". The line was taken back" : "");
}

static void run_slice(void) {
    static int slices;
    if (ctrl_c) {
        stop_running(ST_PAUSED);
        say("paused; .run carries on");
        return;
    }
    slice_over = 0;
    stuck = 0;
    uint64_t steps = UINT64_MAX;
    const bool *stops = goal.no_breaks ? NULL : break_map;
    static bool *one;
    if (goal.kind == G_STEPS) {
        stops = NULL;
        steps = goal.steps > S.in.steps ? goal.steps - S.in.steps : 0;
    } else if (goal.kind == G_ARRIVE) {
        if (!one) {
            one = calloc(S.image.nops, sizeof *one);
            if (one) one[goal.op] = true;
        }
        stops = one;
    }
    if (goal.speed > 0) {
        steps = steps_due();
        if (!steps) return;
    }
    uint64_t before = S.in.steps;
    /* The screen has to be up to date before a call to the system that waits. */
    S.log.show = shown_running && millis() - shown_at < SHOW_MS ? 1 : 2;
    S.log.shown = shown_running ? shown_steps : UINT64_MAX;
    int st = session_go(&S, steps, stops, goal.resume);
    if (st == GO_MORE && S.in.pc < S.image.nops && S.image.ops[S.in.pc].kind == OP_SYSTEM) moved();
    else goal.resume = false;
    pace_done += (double)(S.in.steps - before);

    /* The screen is redrawn a few times a second, not at every slice. A
     * program with a speed is there to be watched, so that is always shown. */
    if (++slices % 4 == 0 || goal.speed > 0) moved();

    switch (st) {
    case GO_MORE:
        if (goal.kind != G_STEPS || S.in.steps < goal.steps) return;
        stop_running(ST_PAUSED);
        break;
    case GO_END:
        stop_running(ST_PAUSED);
        break;
    case GO_ERROR:
        stop_running(S.error.taken_back ? ST_PAUSED : ST_ERROR);
        if (S.error.taken_back) whole_line = false, place_breaks();
        report_error();
        break;
    case GO_WAIT:
        stop_running(ST_WAIT);
        say("the program reads input: .input TEXT gives it a line, Ctrl-D ends the input");
        break;
    case GO_BREAK:
        if (goal.kind == G_ARRIVE && (S.line || --goal.count)) {
            goal.resume = true;
            return;
        }
        stop_running(ST_BREAK);
        break;
    case GO_STOPPED:
        stop_running(ST_PAUSED);
        say("paused in the middle of a long step, which .run starts again");
        break;
    }
    free(one);
    one = NULL;
}

/* ------------------------------------------------------------------ */
/* Files                                                               */
/* ------------------------------------------------------------------ */

static bool read_all(const char *name, Str *out) {
    int fd = open(name, O_RDONLY);
    if (fd < 0) return false;
    char buf[65536];
    ssize_t k;
    while ((k = read(fd, buf, sizeof buf)) > 0 || (k < 0 && errno == EINTR))
        if (k > 0) str_add(out, buf, (size_t)k);
    int err = errno;
    close(fd);
    errno = err;
    return k == 0;
}

static void view_reset(void) {
    follow = true;
    mem_at = S.in.rt.mp;
    mem_first = mem_at - 1;
    mem_width = 5;
    whole_line = false;
}

/* Has the program itself, below any line typed on top of it, ended? */
static bool program_ended(void) {
    if (S.line) return S.ctx[0].pc >= S.ctx[0].end;
    return session_ended(&S);
}

/* Takes a new version of the open file. */
static void load_version(const Str *src) {
    const Unit *u = file_unit();
    if (u && u->len == src->len && !memcmp(u->src, str_c(src), u->len)) {
        if (file_error.len) str_clear(&file_error), dirty = true;
        return;
    }
    Program check;
    Diag err;
    if (!program_parse(&check, str_c(&path), str_c(src), src->len, &err)) {
        str_clear(&file_error);
        str_printf(&file_error, "%u:%u: error: %s", err.line, err.col, err.msg);
        dirty = true;
        return;
    }
    program_free(&check);
    str_clear(&file_error);

    /* Where to run the new version to. */
    Goal g = {.kind = G_STEPS, .steps = S.base_steps, .reloading = true};
    bool go = S.base_steps > 0;
    uint32_t row = 0, col = 0;
    if (running && goal.reloading) {
        g = goal; /* it was still on its way */
        go = true;
        if (g.kind == G_ARRIVE) {
            row = S.image.ops[g.op].line;
            col = S.image.ops[g.op].col;
        }
    } else if (running && !S.line) {
        if (goal.kind == G_RUN) g = (Goal){.kind = G_RUN, .reloading = goal.speed == 0, .speed = goal.speed};
        else g.steps = goal.steps;
        go = true;
    } else if (go && (program_ended() || (!S.line && (state == ST_ERROR || state == ST_WAIT)))) {
        g = (Goal){.kind = G_RUN, .no_breaks = true, .reloading = true};
    } else if (state == ST_BREAK && !S.line && !keep_mode) {
        g.kind = G_ARRIVE;
        g.count = session_arrivals(&S, S.in.pc);
        row = S.image.ops[S.in.pc].line;
        col = S.image.ops[S.in.pc].col;
        go = true;
    }
    if (running) stop_running(ST_PAUSED);

    bool first = !u;
    session_load(&S, str_c(&path), str_c(src), src->len, keep_mode && !first, true, &err);
    state = ST_PAUSED;
    place_breaks();
    whole_line = false;
    moved();
    if (first) {
        view_reset();
        say("");
    } else if (keep_mode) {
        say("loaded the new version; .run starts it on the current stack and memory");
    } else {
        say("loaded the new version");
        if (g.kind == G_ARRIVE && (g.op = op_at(row, col)) == UINT32_MAX)
            g = (Goal){.kind = G_RUN, .reloading = true};
        if (go) start_running(g);
    }
}

static bool same_stat(const struct stat *a, const struct stat *b) {
#ifdef __APPLE__
    const struct timespec x = a->st_mtimespec, y = b->st_mtimespec;
#else
    const struct timespec x = a->st_mtim, y = b->st_mtim;
#endif
    return a->st_ino == b->st_ino && a->st_size == b->st_size &&
           x.tv_sec == y.tv_sec && x.tv_nsec == y.tv_nsec;
}

/* Called ten times a second. A changed file is read once it has stayed the
 * same from one look to the next, so that half a file is not taken. */
static void watch_file(void) {
    struct stat now;
    if (!path.len || stat(str_c(&path), &now)) return;
    if (!have_stat || !same_stat(&now, &file_stat)) {
        file_stat = now;
        have_stat = settling = true;
        return;
    }
    if (!settling) return;
    settling = false;
    Str src = {0};
    if (read_all(str_c(&path), &src)) load_version(&src);
    str_free(&src);
}

static void expand_home(Str *name) {
    const char *home = getenv("HOME");
    if (home && name->len >= 2 && name->p[0] == '~' && name->p[1] == '/') {
        str_remove(name, 0, 1);
        str_insert(name, 0, home, strlen(home));
    }
}

/* Opens and watches a file. A file with a compile error is opened too: the
 * error shows until it is fixed. Returns false if it cannot be read. */
static bool open_file(const char *name) {
    Str full = {0}, src = {0};
    str_puts(&full, name);
    expand_home(&full);
    if (!read_all(str_c(&full), &src)) {
        SAY(complain, "cannot open %s: %s", str_c(&full), strerror(errno));
        str_free(&full);
        str_free(&src);
        return false;
    }
    if (running) stop_running(ST_PAUSED);
    str_free(&path);
    path = full;
    have_stat = stat(str_c(&path), &file_stat) == 0;
    settling = false;
    nbreaks = 0;
    str_clear(&file_error);
    Diag err;
    session_load(&S, NULL, NULL, 0, false, false, &err);
    place_breaks();
    state = ST_PAUSED;
    view_reset();
    load_version(&src);
    if (!file_error.len) say("");
    str_free(&src);
    return true;
}

/* ------------------------------------------------------------------ */
/* Preview                                                             */
/* ------------------------------------------------------------------ */

static void preview_stop(void) {
    if (preview_fd >= 0) close(preview_fd);
    preview_fd = -1;
    if (preview_pid > 0) {
        kill(preview_pid, SIGKILL);
        while (waitpid(preview_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    preview_pid = 0;
}

static int preview_out;

static void preview_late(int sig) {
    (void)sig;
    static const char text[] = "still running";
    ssize_t k = write(preview_out, text, sizeof text - 1);
    (void)k;
    _exit(0);
}

/* In the child: runs the line and writes what is on top of the stack. */
static void preview_child(void) {
    scr_disown();
    handle(SIGTERM, SIG_DFL, 0);
    handle(SIGHUP, SIG_DFL, 0);
    handle(SIGINT, SIG_IGN, 0);
    handle(SIGALRM, preview_late, 0);
    timer(PREVIEW_US);
    static const volatile int never;
    S.in.yield = &never;
    S.scratch = S.log.off = true;
    size_t used = ppmp_mem_used() - S.overhead;
    if (!S.limit || S.limit > used + PREVIEW_MEMORY) S.limit = used + PREVIEW_MEMORY;
    /* It never reads input, not even what is there. */
    S.in.rt.in_pos = S.in.rt.in_len;
    S.in.rt.in_eof = false;

    Str out = {0};
    Diag err;
    if (!session_enter(&S, str_c(&line), line.len, &err)) {
        if (!err.unfinished) str_puts(&out, err.msg);
    } else {
        switch (session_go(&S, PREVIEW_STEPS, NULL, false)) {
        case GO_END:
            if (S.in.rt.sp) show_value(&out, S.in.rt.stack[S.in.rt.sp - 1], show, 40);
            else str_puts(&out, "empty stack");
            break;
        case GO_ERROR:
            str_puts(&out, strstr(S.error.msg, "memory") ? "uses much memory" : S.error.msg);
            break;
        case GO_WAIT: str_puts(&out, "reads input"); break;
        default: str_puts(&out, "still running"); break;
        }
    }
    ssize_t k = write(preview_out, str_c(&out), out.len);
    (void)k;
    _exit(0);
}

static bool is_blank(const Str *s) {
    for (size_t i = 0; i < s->len; i++)
        if (!strchr(" \t\r\n", s->p[i])) return false;
    return true;
}

/* The line at the prompt has changed. */
static void preview_start(void) {
    preview_stop();
    str_clear(&preview);
    dirty = true;
    if (running || is_blank(&line) || line.p[0] == '.') return;
    int fds[2];
    if (pipe(fds)) return;
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        preview_out = fds[1];
        preview_child();
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        return;
    }
    preview_pid = pid;
    preview_fd = fds[0];
}

static void preview_read(void) {
    char buf[512];
    ssize_t k = read(preview_fd, buf, sizeof buf);
    if (k > 0) str_add(&preview, buf, (size_t)k);
    if (k > 0 || (k < 0 && errno == EINTR)) return;
    preview_stop();
    dirty = true;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

/* "-- name ----" from column c to end. Returns the column after the name. */
static int draw_title(int row, int c, int end, const char *name) {
    scr_fill(row, c, end, A_DIM, '-');
    int at = scr_puts(row, c + 2, end, 0, " ");
    at = scr_puts(row, at, end, A_BOLD, name);
    return scr_puts(row, at, end, 0, " ");
}

typedef struct Mark {
    size_t from, to;
    int attr;
} Mark;

/* Draws rows of source, with the operation PP points to and a ^ under it. */
static void draw_code(int row, int rows) {
    Str joined = {0};
    const char *src = "";
    size_t len = 0;
    Mark at = {0, 0, A_BOLD | A_REV};
    bool have_at = false, to_end = false;

    bool ended = session_ended(&S);
    const Unit *u = ended ? file_unit() : session_unit(&S, S.in.pc);
    char title[64] = "code";
    if (u && !(u->typed && S.file < 0)) {
        src = u->src;
        len = u->len;
        if (u->typed) snprintf(title, sizeof title, "code, typed line");
        else if (u != file_unit()) snprintf(title, sizeof title, "code, older version");
    } else {
        /* Without a file, the code is the lines entered so far. */
        size_t base = 0;
        for (uint32_t i = 0; i < S.nunits; i++) {
            if (&S.units[i] == u) base = joined.len;
            str_add(&joined, S.units[i].src, S.units[i].len);
            str_puts(&joined, "\n");
        }
        if (joined.len) str_remove(&joined, joined.len - 1, 1);
        src = str_c(&joined);
        len = joined.len;
        at.from = base;
        to_end = true;
    }
    size_t cur = len;
    if (!ended) {
        const Op *op = &S.image.ops[S.in.pc];
        at.from += op->start;
        at.to = at.from + op->len;
        cur = at.from;
        have_at = true;
        size_t n = strlen(title);
        snprintf(title + n, sizeof title - n, " %u:%u", op->line, op->col);
    } else if (!to_end && S.in.last < S.image.nops && session_unit(&S, S.in.last) == u) {
        cur = S.image.ops[S.in.last].start;
    }

    int after = draw_title(row, 0, scr_w, title);
    if (file_error.len) {
        after = scr_puts(row, after + 1, scr_w, A_RED, "not loaded: ");
        after = scr_puts(row, after, scr_w, A_RED, str_c(&file_error));
        scr_puts(row, after, scr_w, 0, " ");
    }
    if (rows < 1) {
        str_free(&joined);
        return;
    }

    int nlines = 1, cur_line = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] != '\n' || i + 1 == len) continue;
        if (i < cur) cur_line++;
        nlines++;
    }
    int space = have_at && rows > 1 ? rows - 1 : rows;
    int top = cur_line - space / 2;
    if (top > nlines - space) top = nlines - space;
    if (top < 0) top = 0;

    size_t i = 0;
    int r = row + 1, last = row + rows;
    for (int n = 0; n < nlines && r <= last; n++) {
        size_t end = i;
        while (end < len && src[end] != '\n') end++;
        if (n < top) {
            i = end + 1;
            continue;
        }
        /* A long line is shifted so that the operation can be seen. */
        int shift = 0, caret = -1;
        bool here = have_at && n == cur_line;
        for (int pass = here ? 0 : 1; pass < 2; pass++) {
            int col = 0, w;
            for (size_t k = i; k < end;) {
                size_t step = scr_char(src + k, end - k, &w);
                if (src[k] == '\t') w = 4 - col % 4;
                if (pass == 0) {
                    if (k == at.from) {
                        caret = col;
                        if (caret > scr_w - 4) shift = caret - scr_w / 2;
                        break;
                    }
                } else if (col >= shift && src[k] != '\r') {
                    int attr = 0;
                    if (here && k >= at.from && k < at.to) attr = at.attr;
                    if (nbreaks && u && u == file_unit())
                        for (size_t b = 0; b < nbreaks; b++) {
                            if (breaks[b].op == UINT32_MAX) continue;
                            const Op *o = &S.image.ops[breaks[b].op];
                            if (k >= o->start && k < o->start + o->len) attr |= A_RED | A_UNDER;
                        }
                    if (src[k] == '\t') scr_fill(r, col - shift, col - shift + w, attr, ' ');
                    else scr_put(r, col - shift, scr_w, attr, src + k, step);
                }
                col += w;
                k += step;
            }
        }
        r++;
        if (here && r <= last && caret >= 0) {
            if (space < rows) scr_puts(r, caret - shift, scr_w, A_BOLD | A_CYAN, "^");
            r++;
        }
        i = end + 1;
    }
    str_free(&joined);
}

static void draw_stack(int row, int rows, int end) {
    const Rt *rt = &S.in.rt;
    char title[48];
    if (rt->sp > (size_t)(rows < 0 ? 0 : rows))
        snprintf(title, sizeof title, "stack, %zu values", rt->sp);
    else snprintf(title, sizeof title, "stack");
    draw_title(row, 0, end, title);
    for (int i = 0; i < rows && (size_t)i < rt->sp; i++) {
        Str s = {0};
        show_value(&s, rt->stack[rt->sp - 1 - (size_t)i], show, end - (i ? 2 : 7));
        int c = scr_puts(row + 1 + i, 1, end, i ? 0 : A_BOLD, str_c(&s));
        if (!i) scr_puts(row + 1, c, end, A_DIM, "  top");
        str_free(&s);
    }
}

/* first + n, if there is such a cell. */
static bool cell_at(int64_t first, int64_t n, int64_t *pos) {
    return !__builtin_add_overflow(first, n, pos);
}

static void scroll_to(int64_t pos) {
    int64_t cells = (int64_t)mem_cols * mem_rows, last;
    if (!cell_at(mem_first, cells - 1, &last)) last = INT64_MAX;
    if (pos >= mem_first && pos <= last) return;
    bool below = pos < mem_first;
    int64_t row_start;
    /* Keep whole rows if it is near, or else start one cell before it. */
    uint64_t away = below ? (uint64_t)mem_first - (uint64_t)pos
                          : (uint64_t)pos - (uint64_t)last;
    uint64_t cols = (uint64_t)mem_cols;
    if (away <= cols * (uint64_t)mem_rows) {
        int64_t shift = (int64_t)((away + cols - 1) / cols * cols);
        if (!__builtin_add_overflow(mem_first, below ? -shift : shift, &row_start)) {
            mem_first = row_start;
            return;
        }
    }
    mem_first = pos > INT64_MIN ? pos - 1 : pos;
}

static void draw_memory(int row, int rows, int left, int right_end) {
    Rt *rt = &S.in.rt;
    static const char *const names[] = {"", ", as text", ", in hexadecimal"};
    char title[64];
    snprintf(title, sizeof title, "memory%s", names[show]);
    int after = draw_title(row, left, right_end, title);
    if (in_memory || mem_at != rt->mp) {
        Str s = {0};
        str_printf(&s, " cell %lld: ", (long long)mem_at);
        show_value(&s, tape_get(&rt->tape, mem_at), show, right_end - after - (int)s.len - 2);
        after = scr_puts(row, after, right_end, A_CYAN, str_c(&s));
        scr_puts(row, after, right_end, 0, " ");
        str_free(&s);
    } else {
        Str s = {0};
        str_printf(&s, " MP %lld ", (long long)rt->mp);
        scr_puts(row, after, right_end, A_DIM, str_c(&s));
        str_free(&s);
    }

    /* The columns grow with what is in them, and do not shrink again, so the
     * window stays still while a program runs. */
    int space = right_end - left - 1;
    mem_rows = rows / 2 > 0 ? rows / 2 : 1;
    int most = space < 14 ? space : 14;
    for (;;) {
        mem_cols = space / mem_width > 0 ? space / mem_width : 1;
        scroll_to(mem_at);
        int need = 0;
        for (int i = 0; i < mem_cols * mem_rows; i++) {
            int64_t pos;
            if (!cell_at(mem_first, i, &pos)) break;
            Str s = {0};
            show_value(&s, tape_get(&rt->tape, pos), show, 40);
            int w = scr_width(str_c(&s), s.len);
            if (w > need) need = w;
            str_clear(&s);
            str_printf(&s, "%lld", (long long)pos);
            if ((int)s.len > need) need = (int)s.len;
            str_free(&s);
        }
        int want = need + 3 < most ? need + 3 : most;
        if (want <= mem_width) break;
        mem_width = want;
    }

    int edit_row = -1, edit_col = 0;
    for (int i = 0; i < mem_cols * mem_rows; i++) {
        int64_t pos;
        if (!cell_at(mem_first, i, &pos)) break;
        int r = row + 1 + i / mem_cols * 2, c = left + 1 + i % mem_cols * mem_width;
        int inner = mem_width - 3, right = c + mem_width - 1;
        if (r > row + rows) break;
        Str s = {0};
        str_printf(&s, "%lld", (long long)pos);
        scr_fit(&s, inner);
        bool cursor_here = pos == mem_at && in_memory;
        scr_puts(r, right - 1 - scr_width(str_c(&s), s.len), right, cursor_here ? A_CYAN | A_BOLD : A_DIM,
                 str_c(&s));
        str_clear(&s);
        if (r + 1 > row + rows) {
            str_free(&s);
            continue;
        }
        Val v = tape_get(&rt->tape, pos);
        show_value(&s, v, show, inner);
        int attr = session_changed(&S, pos, whole_line) ? A_YELLOW | A_BOLD
                 : pos == rt->mp ? A_BOLD : val_is_zero(v) ? A_DIM : 0;
        if (cursor_here) attr = (attr & ~A_DIM) | A_REV;
        int from = right - 1 - scr_width(str_c(&s), s.len);
        scr_puts(r + 1, from, right, attr, str_c(&s));
        if (pos == rt->mp) {
            scr_puts(r + 1, from - 1, right, A_BOLD, "[");
            scr_puts(r + 1, right - 1, right, A_BOLD, "]");
        }
        str_free(&s);
        if (cursor_here) edit_row = r + 1, edit_col = c;
    }
    if (editing && edit_row >= 0) {
        /* The new value is typed over the cell, and over those after it. */
        int w = scr_width(str_c(&edit), edit.len) + 2;
        if (w < mem_width) w = mem_width;
        if (edit_col + w > right_end) edit_col = right_end - w;
        if (edit_col < left + 1) edit_col = left + 1;
        scr_fill(edit_row, edit_col, edit_col + w, A_REV, ' ');
        size_t skip = 0;
        while (skip < edit.len && scr_width(str_c(&edit) + skip, edit.len - skip) > right_end - edit_col - 2) {
            int cw;
            skip += scr_char(edit.p + skip, edit.len - skip, &cw);
        }
        int c = scr_put(edit_row, edit_col + 1, right_end, A_REV, str_c(&edit) + skip, edit.len - skip);
        scr_puts(edit_row, c, right_end, A_REV | A_UNDER, " ");
    }
}

/* A number that is no text one would write is easier to read as a number, also
 * where the keys are texts. */
static void show_in_map(Str *s, Val v, int width) {
    show_value(s, v, show, width);
    const bool one = val_is_small(v) && val_small(v) >= 0 && val_small(v) < 32;
    if (show != SHOW_TEXT || (!one && !strstr(str_c(s), "\\x"))) return;
    str_clear(s);
    show_value(s, v, SHOW_NUMBER, width);
}

/* The map, next to the memory. It is here only if the program has used it. */
static void draw_map(int row, int rows, int left) {
    const MapSlot *at[64];
    const size_t most = rows < 0 ? 0 : rows > 64 ? 64 : (size_t)rows;
    size_t all, n = session_map(&S, map_follow ? NULL : &map_from, at, most, &all);
    char title[48];
    if (all > n) snprintf(title, sizeof title, "map, %zu keys", all);
    else snprintf(title, sizeof title, "map");
    draw_title(row, left, scr_w, title);
    const int space = scr_w - left - 3;
    int width = 0; /* of the keys, at most half of it */
    for (size_t i = 0; i < n; i++) {
        Str s = {0};
        show_in_map(&s, at[i]->key, space / 2);
        const int w = scr_width(str_c(&s), s.len);
        if (w > width) width = w;
        str_free(&s);
    }
    for (size_t i = 0; i < n; i++) {
        const int r = row + 1 + (int)i;
        Str s = {0};
        show_in_map(&s, at[i]->key, space / 2);
        const bool used = map_id(at[i]->key) == S.in.key;
        scr_puts(r, left + 1, scr_w, used ? A_BOLD : A_DIM, str_c(&s));
        str_clear(&s);
        show_in_map(&s, at[i]->v, space - width - 1);
        scr_puts(r, left + 3 + width, scr_w, session_map_changed(&S, at[i]->key, whole_line) ? A_YELLOW | A_BOLD
                 : used ? A_BOLD : 0, str_c(&s));
        str_free(&s);
    }
}

/* The last lines of the output that fit, with long lines wrapped. */
static void draw_output(int row, int rows) {
    draw_title(row, 0, scr_w, "output");
    if (rows < 1) return;
    const char *p = (const char *)S.tail;
    size_t n = S.tail_len;
    if (n && p[n - 1] == '\n') n--;
    for (int pass = 0, total = 0; pass < 2; pass++) {
        int r = 0, c = 0, w, attr = 0;
        for (size_t i = 0; i < n;) {
            size_t k = scr_colors(p + i, n - i, &attr);
            if (k) {
                i += k;
                continue;
            }
            k = scr_char(p + i, n - i, &w);
            if (p[i] == '\n') {
                r++;
                c = 0;
            } else if (p[i] == '\t') {
                c = (c / 8 + 1) * 8;
            } else if (p[i] != '\r') {
                if (c + w > scr_w) r++, c = 0;
                int at = r - (total > rows ? total - rows : 0);
                if (pass && at >= 0 && at < rows) scr_put(row + 1 + at, c, scr_w, attr, p + i, k);
                c += w;
            }
            i += k;
        }
        total = r + 1;
    }
}

static const char *status_text(void) {
    if (running && goal.reloading) return "running the new version";
    if (running && goal.speed > 0) {
        static char text[64];
        snprintf(text, sizeof text, "running, %.6g step%s a second", goal.speed, goal.speed == 1 ? "" : "s");
        return text;
    }
    if (running) return "running";
    if (state == ST_WAIT) return "waiting for input";
    if (state == ST_ERROR) return "stopped by an error";
    if (state == ST_BREAK) return "paused at a breakpoint";
    if (session_ended(&S)) return file_unit() ? "ended" : "ready";
    return S.line ? "paused in a line" : "paused";
}

static void draw_overlay(void);

static void draw(void) {
    shown_running = running;
    shown_at = millis();
    shown_steps = S.in.steps;
    scr_clear();
    if (overlay) {
        draw_overlay();
        scr_flush(-1, 0, redraw);
        redraw = false;
        return;
    }

    int prompt_rows = 1;
    for (size_t i = 0; i < line.len; i++) prompt_rows += line.p[i] == '\n';
    int most = scr_h / 4 > 1 ? scr_h / 4 : 1;
    int prompt_skip = prompt_rows > most ? prompt_rows - most : 0;
    prompt_rows -= prompt_skip;

    /* The status, four titles, the prompt and the message take their rows.
     * Code, memory and output share the rest. */
    int rest = scr_h - 6 - prompt_rows;
    if (rest < 0) rest = 0;
    int mid = rest * 2 / 5, code = rest * 7 / 20;
    if (mid < 2 && rest >= 2) mid = 2;
    if (mid % 2 && mid > 2) mid--;
    int out = rest - mid - code;

    int c = scr_puts(0, 0, scr_w, A_BOLD, path.len ? str_c(&path) : "ppmp");
    Str s = {0};
    str_printf(&s, "   step %llu   ", (unsigned long long)S.in.steps);
    if (ppmp_in_thread(&S.in.rt))
        str_printf(&s, "thread %lld of %lld   ", (long long)S.in.rt.side->thread, (long long)S.in.rt.side->threads);
    c = scr_puts(0, c, scr_w, 0, str_c(&s));
    str_free(&s);
    int attr = running ? A_GREEN : state == ST_ERROR ? A_RED : state == ST_WAIT ? A_YELLOW : 0;
    c = scr_puts(0, c, scr_w, attr | A_BOLD, status_text());
    if (path.len && keep_mode) scr_puts(0, c + 3, scr_w, A_DIM, ".live keep");

    int row = 1;
    draw_code(row, code);
    row += code + 1;
    int left = scr_w / 3;
    if (left < 18) left = 18;
    if (left > 44) left = 44;
    if (left > scr_w / 2) left = scr_w / 2;
    draw_stack(row, mid, left);
    int middle = scr_w;
    if (S.in.rt.map.nslots && scr_w - left >= 40) middle = left + (scr_w - left) * 3 / 5;
    draw_memory(row, mid, left, middle);
    if (middle < scr_w) draw_map(row, mid, middle);
    row += mid + 1;
    draw_output(row, out);
    row += out + 1;
    draw_title(row, 0, scr_w, in_memory ? "memory keys" : "prompt");
    row++;

    int cur_row = -1, cur_col = 0;
    if (in_memory) {
        scr_puts(row, 0, scr_w, 0, editing
            ? "a number, \"text\" or 0x..   Enter stores it   Esc leaves the cell as it was"
            : "arrows move  n p cells in use  Enter edit  d digits/text/hex  f follow  Tab back");
    } else {
        size_t i = 0;
        for (int skip = prompt_skip; skip; i++) skip -= line.p[i] == '\n';
        bool first = prompt_skip == 0;
        for (int r = row; r < row + prompt_rows; r++) {
            size_t end = i;
            while (end < line.len && line.p[end] != '\n') end++;
            scr_puts(r, 0, scr_w, A_BOLD | A_CYAN, first ? ">" : "|");
            /* Shift a long line so that the cursor can be seen. */
            size_t from = i;
            if (cursor >= i && cursor <= end) {
                int w;
                while (from < cursor && scr_width(str_c(&line) + from, cursor - from) > scr_w - 4)
                    from += scr_char(line.p + from, end - from, &w);
                cur_row = r;
                cur_col = 2 + scr_width(str_c(&line) + from, cursor - from);
            }
            int after = scr_put(r, 2, scr_w, 0, str_c(&line) + from, end - from);
            if (r == row + prompt_rows - 1 && preview.len) {
                Str p = {0};
                str_printf(&p, "preview: %s", str_c(&preview));
                int w = scr_width(str_c(&p), p.len);
                if (after + 3 + w <= scr_w) scr_puts(r, scr_w - w, scr_w, A_DIM, str_c(&p));
                str_free(&p);
            }
            first = false;
            i = end + 1;
        }
    }
    if (message.len) scr_puts(scr_h - 1, 0, scr_w, message_bad ? A_RED : 0, str_c(&message));
    else if (!in_memory) scr_puts(scr_h - 1, 0, scr_w, A_DIM, ".help shows the commands   Tab goes to the memory   Ctrl-D quits");
    scr_flush(cur_row, cur_col < scr_w ? cur_col : scr_w - 1, redraw);
    redraw = false;
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static const char *skip_space(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static bool parse_i64(const char *p, int64_t *out) {
    char *end;
    if (!*p) return false;
    errno = 0;
    long long v = strtoll(p, &end, 10);
    if (errno || *skip_space(end) || end == p) return false;
    *out = v;
    return true;
}

/* A count of steps, 1 if there is none. */
static bool parse_count(const char *arg, uint64_t *n) {
    *n = 1;
    return !*arg || (ppmp_host_parse_seed(arg, n) && *n > 0);
}

static void cmd_open(const char *arg) {
    if (!*arg) complain(".open needs a file name");
    else open_file(arg);
}

/* Steps a second, such as 10 or 0.5. */
static bool parse_speed(const char *p, double *speed) {
    char *end;
    if (!*p || p[strspn(p, "0123456789.")]) return false;
    *speed = strtod(p, &end);
    return !*end && *speed > 0 && *speed < 1e18;
}

static void cmd_run(const char *arg) {
    double speed = 0;
    if (*arg && !parse_speed(arg, &speed)) {
        complain(".run takes a number of steps a second, as in .run 10");
        return;
    }
    if (running) {
        if (goal.kind != G_RUN || goal.reloading || goal.speed == speed) {
            say("the program is running; Ctrl-C pauses it");
            return;
        }
        goal.speed = speed;
        start_pace();
        say("");
        return;
    }
    if (session_ended(&S)) {
        say(file_unit() ? "the program has ended; .reset goes back to its start"
            : path.len ? "the file has a compile error, so there is nothing to run"
                       : "there is nothing to run; .open opens a file");
        return;
    }
    say("");
    if (!S.line) whole_line = false;
    start_running((Goal){.kind = G_RUN, .resume = true, .speed = speed});
}

static void cmd_step(const char *arg) {
    uint64_t n;
    if (!parse_count(arg, &n)) {
        complain(".step takes a number of steps, as in .step 50");
        return;
    }
    if (session_ended(&S)) {
        cmd_run("");
        return;
    }
    say("");
    whole_line = false;
    if (n > UINT64_MAX - S.in.steps) n = UINT64_MAX - S.in.steps;
    start_running((Goal){.kind = G_STEPS, .steps = S.in.steps + n});
}

static void changed_past(void) {
    state = ST_PAUSED;
    whole_line = false;
    place_breaks();
    moved();
}

static void cmd_back(const char *arg) {
    uint64_t n;
    if (!parse_count(arg, &n)) {
        complain(".back takes a number of steps, as in .back 50");
        return;
    }
    uint64_t went = session_back(&S, n);
    changed_past();
    if (went == n) say("");
    else if (went) SAY(say, "went %llu steps back, as far as it goes", (unsigned long long)went);
    else say("this is as far back as it goes");
}

static void cmd_break(const char *arg) {
    if (!*arg) {
        if (!nbreaks) {
            say("there are no breakpoints; .break 3:14 sets one at line 3, column 14");
            return;
        }
        Str s = {0};
        str_puts(&s, "breakpoints:");
        for (size_t i = 0; i < nbreaks; i++)
            str_printf(&s, "%s %u:%u", i ? "," : "", breaks[i].line, breaks[i].col);
        str_puts(&s, ". Give one again to remove it");
        say(str_c(&s));
        str_free(&s);
        return;
    }
    unsigned row, col;
    char more;
    if (sscanf(arg, "%u:%u %c", &row, &col, &more) != 2 || !row || !col) {
        complain(".break takes a line and a column, as in .break 3:14");
        return;
    }
    uint32_t op = op_at(row, col);
    if (op != UINT32_MAX) {
        row = S.image.ops[op].line;
        col = S.image.ops[op].col;
    }
    for (size_t i = 0; i < nbreaks; i++) {
        if (breaks[i].line != row || breaks[i].col != col) continue;
        memmove(breaks + i, breaks + i + 1, (nbreaks - i - 1) * sizeof *breaks);
        nbreaks--;
        place_breaks();
        SAY(say, "removed the breakpoint at %u:%u", row, col);
        return;
    }
    if (op == UINT32_MAX) {
        if (file_unit()) SAY(complain, "there is no operation at %u:%u", row, col);
        else complain("a breakpoint needs an open file");
        return;
    }
    Break *more_breaks = realloc(breaks, (nbreaks + 1) * sizeof *breaks);
    if (!more_breaks) return;
    breaks = more_breaks;
    breaks[nbreaks++] = (Break){row, col, op};
    place_breaks();
    SAY(say, "breakpoint at %u:%u", row, col);
}

static void cmd_goto(const char *arg) {
    int64_t pos;
    if (!parse_i64(arg, &pos)) {
        complain(".goto takes a cell number, as in .goto 100");
        return;
    }
    follow = false;
    mem_at = pos;
    SAY(say, "showing cell %lld; .follow goes back to MP", (long long)pos);
}

static bool parse_value(const Str *text, Val *out);
static void cmd_map(const char *arg) {
    Str text = {0};
    Val key;
    str_puts(&text, arg);
    const bool ok = parse_value(&text, &key);
    str_free(&text);
    if (!ok) {
        complain(".map takes a key, as in .map 100 or .map \"apple\"");
        return;
    }
    val_drop(map_from);
    map_from = key;
    map_follow = false;
    Str s = {0};
    show_value(&s, key, show, 24);
    str_puts(&s, " has ");
    show_value(&s, map_get_any(&S.in.rt.map, key), show, scr_w - 70);
    SAY(say, "%s; .follow goes back to the key in use", str_c(&s));
    str_free(&s);
}

static void cmd_follow(const char *arg) {
    (void)arg;
    follow = true;
    val_drop(map_from);
    map_from = VAL_ZERO;
    map_follow = true;
    say(S.in.rt.map.nslots ? "memory and map follow the program" : "the memory window follows MP");
    moved();
}

static void after_input(void) {
    dirty = true;
    if (state != ST_WAIT) return;
    say("");
    goal.resume = true;
    start_running(goal);
}

static void cmd_input(const char *arg) {
    if (S.in_eof) {
        complain("the input has ended; .undo or .reset opens it again");
        return;
    }
    Str s = {0};
    str_puts(&s, arg);
    str_puts(&s, "\n");
    session_input(&S, (const uint8_t *)s.p, s.len, false);
    str_free(&s);
    if (state != ST_WAIT) say("added a line to the input");
    after_input();
}

static void cmd_seed(const char *arg) {
    uint64_t seed;
    if (!*arg) {
        SAY(say, "the seed is %llu", (unsigned long long)S.in.seed);
        return;
    }
    if (!ppmp_host_parse_seed(arg, &seed)) {
        complain("a seed is a whole number from 0 to 18446744073709551615");
        return;
    }
    session_reset(&S, seed);
    changed_past();
    SAY(say, "seed %llu, from the start", (unsigned long long)seed);
}

static void cmd_undo(const char *arg) {
    (void)arg;
    SnapKind kind = session_undo(&S);
    if (kind == SNAP_TIME) {
        say("there is nothing to undo");
        return;
    }
    changed_past();
    /* If the program was waiting for that input, it is waiting again. */
    if (kind == SNAP_INPUT && !session_ended(&S) && S.in.rt.in_pos == S.in.rt.in_len) {
        uint8_t op = S.image.ops[S.in.pc].kind;
        if (op == OP_LINE || op == OP_LINE_CELL || op == OP_NUMBER || op == OP_NUMBER_CELL) {
            state = ST_WAIT;
            goal = (Goal){.kind = G_RUN};
        }
    }
    say(kind == SNAP_LINE ? "took back the last line"
        : kind == SNAP_EDIT ? "took back the last edit"
        : kind == SNAP_INPUT ? "took back the last input" : "took back the reset");
}

static void cmd_reset(const char *arg) {
    (void)arg;
    session_reset(&S, S.in.seed);
    changed_past();
    say("cleared the stack, memory and output");
}

static void cmd_save(const char *arg) {
    if (!*arg) {
        complain(".save needs a file name");
        return;
    }
    Str out = {0}, name = {0};
    for (uint32_t i = 0; i < S.nunits; i++) {
        if (!S.units[i].typed) continue;
        str_add(&out, S.units[i].src, S.units[i].len);
        str_puts(&out, "\n");
    }
    str_puts(&name, arg);
    expand_home(&name);
    struct stat st;
    if (!out.len) {
        say("no lines have been entered");
    } else if (stat(str_c(&name), &st) == 0 && strcmp(str_c(&name), str_c(&saved_as)) &&
               strcmp(str_c(&name), str_c(&save_again))) {
        SAY(complain, "%s exists; give the same command again to replace it", str_c(&name));
        str_clear(&save_again);
        str_puts(&save_again, str_c(&name));
    } else {
        FILE *f = fopen(str_c(&name), "wb");
        bool ok = f && fwrite(out.p, 1, out.len, f) == out.len;
        if (f && fclose(f)) ok = false;
        if (ok) {
            SAY(say, "saved the lines in %s", str_c(&name));
            str_clear(&saved_as);
            str_puts(&saved_as, str_c(&name));
        } else {
            SAY(complain, "cannot write %s: %s", str_c(&name), strerror(errno));
        }
        str_clear(&save_again);
    }
    str_free(&out);
    str_free(&name);
}

static void cmd_live(const char *arg) {
    if (!strcmp(arg, "keep")) keep_mode = true;
    else if (!strcmp(arg, "restart")) keep_mode = false;
    else if (*arg) {
        complain(".live takes restart or keep");
        return;
    }
    say(keep_mode ? "saving the file keeps the stack and memory, and waits for .run"
                  : "saving the file runs the new version to the same place");
}

static void cmd_quit(const char *arg) {
    (void)arg;
    quit = true;
}

static void cmd_help(const char *arg);

typedef struct Command {
    const char *name, *args, *help;
    void (*fn)(const char *arg);
    bool while_running;
} Command;

static const Command commands[] = {
    {".open", " FILE", "Open and watch a file", cmd_open, true},
    {".run", " [SPEED]", "Run to a breakpoint, an error or the end. SPEED is in steps a second", cmd_run, true},
    {".step", " [N]", "One step forward, or N", cmd_step, false},
    {".back", " [N]", "One step back, or N", cmd_back, false},
    {".break", " [LINE:COL]", "Pause there, or stop pausing there. Alone: list them", cmd_break, true},
    {".goto", " N", "Show cell N", cmd_goto, true},
    {".map", " KEY", "Show what the map has for KEY, and the keys above it", cmd_map, true},
    {".follow", "", "Keep the memory window on MP, and the map on the key in use", cmd_follow, true},
    {".input", " TEXT", "Add a line of text to the program's input", cmd_input, true},
    {".seed", " [N]", "Show the seed, or set it and start over", cmd_seed, false},
    {".undo", "", "Take back the last line, edit, input or reset", cmd_undo, false},
    {".reset", "", "Clear the stack, memory and output, and start over", cmd_reset, false},
    {".save", " FILE", "Write the lines entered so far as a program", cmd_save, true},
    {".live", " restart|keep", "What saving the open file in an editor does", cmd_live, true},
    {".help", " [OP]", "Explain an operation or a command", cmd_help, true},
    {".quit", "", "Leave, as Ctrl-D does", cmd_quit, true},
};
#define NCOMMANDS (sizeof commands / sizeof *commands)

static const char *const key_help[][2] = {
    {"Enter", "Run the line, or go on if a bracket or text is open"},
    {"Ctrl-C", "Pause the program, or clear the line"},
    {"Ctrl-D", "End the input if the program waits for it, or else leave"},
    {"Up Down", "Earlier lines"},
    {"Tab", "To the memory and back, to scroll and to edit cells"},
};

static const OpInfo *find_op(const char *text) {
    for (int k = OP_PUSH + 1; k < OP_KINDS; k++)
        if (op_info[k].ch == text[0] && !text[1]) return &op_info[k];
    return NULL;
}

#define NAME_HELP "'gcd{ ... } makes a function, and 'gcd calls it"

static void cmd_help(const char *arg) {
    if (!*arg) {
        overlay = true;
        overlay_top = 0;
        return;
    }
    const OpInfo *op = find_op(arg);
    if (op) {
        SAY(say, "%c   %s   %s", op->ch, op->stack, op->help);
        return;
    }
    if ((arg[0] >= '0' && arg[0] <= '9') || arg[0] == '"') {
        SAY(say, "%s   %s   %s", arg, op_info[OP_PUSH].stack, op_info[OP_PUSH].help);
        return;
    }
    if (arg[0] == '\'') {
        say(NAME_HELP);
        return;
    }
    if (arg[0] == '#') {
        say("#   The rest of the line is a comment");
        return;
    }
    for (size_t i = 0; i < NCOMMANDS; i++)
        if (!strcmp(commands[i].name + (arg[0] != '.'), arg)) {
            SAY(say, "%s%s   %s", commands[i].name, commands[i].args, commands[i].help);
            return;
        }
    SAY(complain, "there is no operation or command %s", arg);
}

static Str *page;
static int page_rows, page_cap;

/* A label, and text from column `at` on, over as many rows as it takes. */
static void page_add(const char *label, int at, const char *text) {
    do {
        if (page_rows == page_cap) {
            int cap = page_cap ? page_cap * 2 : 64;
            Str *more = realloc(page, (size_t)cap * sizeof *page);
            if (!more) return;
            page = more;
            memset(page + page_cap, 0, (size_t)(cap - page_cap) * sizeof *page);
            page_cap = cap;
        }
        Str *s = &page[page_rows++];
        str_clear(s);
        str_puts(s, label);
        while (*text && (int)s->len < at) str_puts(s, " ");
        size_t n = strlen(text), room = scr_w > at + 20 ? (size_t)(scr_w - at) : n;
        if (n > room)
            for (n = room; n > 1 && text[n] != ' ';) n--;
        str_add(s, text, n);
        text = skip_space(text + n);
        label = "";
    } while (*text);
}

static void draw_overlay(void) {
    page_rows = 0;
    page_add("Commands", 0, "");
    for (size_t i = 0; i < NCOMMANDS; i++) {
        char label[40];
        snprintf(label, sizeof label, "  %s%s", commands[i].name, commands[i].args);
        page_add(label, 22, commands[i].help);
    }
    page_add("", 0, "");
    page_add("Keys", 0, "");
    for (size_t i = 0; i < sizeof key_help / sizeof *key_help; i++) {
        char label[40];
        snprintf(label, sizeof label, "  %s", key_help[i][0]);
        page_add(label, 22, key_help[i][1]);
    }
    page_add("", 0, "");
    page_add("Operations", 0, "");
    for (int k = OP_PUSH; k < OP_KINDS; k++) {
        char label[48];
        if (k == OP_PUSH) snprintf(label, sizeof label, "  1 \"a\"  %s", op_info[k].stack);
        else snprintf(label, sizeof label, "  %c      %s", op_info[k].ch, op_info[k].stack);
        page_add(label, 29, op_info[k].help);
    }
    page_add("  'gcd", 29, NAME_HELP);
    int space = scr_h - 1;
    if (overlay_top > page_rows - space) overlay_top = page_rows - space;
    if (overlay_top < 0) overlay_top = 0;
    for (int i = overlay_top; i < page_rows && i - overlay_top < space; i++) {
        bool title = page[i].len && page[i].p[0] != ' ';
        scr_puts(i - overlay_top, 0, scr_w, title ? A_BOLD : 0, str_c(&page[i]));
    }
    scr_puts(scr_h - 1, 0, scr_w, A_DIM, "Up and Down scroll, any other key goes back");
}

static void run_command(const char *text) {
    size_t n = strcspn(text, " \t");
    for (size_t i = 0; i < NCOMMANDS; i++) {
        if (strlen(commands[i].name) != n || strncmp(commands[i].name, text, n)) continue;
        if (running && !commands[i].while_running) {
            say("the program is running; Ctrl-C pauses it");
            return;
        }
        /* The text for .input is taken as it is, after one space. */
        if (commands[i].fn == cmd_input) {
            cmd_input(text[n] ? text + n + 1 : "");
            return;
        }
        Str arg = {0};
        str_puts(&arg, skip_space(text + n));
        while (arg.len && strchr(" \t\r\n", arg.p[arg.len - 1])) str_remove(&arg, arg.len - 1, 1);
        commands[i].fn(str_c(&arg));
        str_free(&arg);
        return;
    }
    SAY(complain, "there is no command %.*s; .help lists them", (int)(n > 40 ? 40 : n), text);
}

/* ------------------------------------------------------------------ */
/* Keys                                                                */
/* ------------------------------------------------------------------ */

static void set_line(const char *text) {
    str_clear(&line);
    str_puts(&line, text);
    cursor = line.len;
    preview_start();
}

static void remember(void) {
    if (!nhistory || strcmp(history[nhistory - 1], str_c(&line))) {
        char **more = realloc(history, (nhistory + 1) * sizeof *history);
        if (more) {
            history = more;
            if ((history[nhistory] = strdup(str_c(&line)))) nhistory++;
        }
    }
    hist_at = nhistory;
}

static void enter_line(void) {
    if (is_blank(&line)) {
        set_line("");
        return;
    }
    if (line.p[0] == '.') {
        remember();
        char *text = strdup(str_c(&line));
        set_line("");
        if (text) run_command(text);
        free(text);
        return;
    }
    if (running) {
        say("the program is running; Ctrl-C pauses it");
        return;
    }
    Diag err;
    if (!session_enter(&S, str_c(&line), line.len, &err)) {
        if (err.unfinished) {
            str_add(&line, "\n", 1);
            cursor = line.len;
            preview_start();
            return;
        }
        SAY(complain, "%u:%u: error: %s", err.line, err.col, err.msg);
        /* The line stays, with the cursor at the error. */
        size_t i = 0;
        uint32_t row = 1, col = 1;
        while (i < line.len && (row < err.line || col < err.col)) {
            if (line.p[i] == '\n') row++, col = 1;
            else if (((unsigned char)line.p[i + 1] & 0xc0) != 0x80) col++;
            i++;
        }
        cursor = i;
        dirty = true;
        return;
    }
    remember();
    set_line("");
    say("");
    place_breaks();
    whole_line = true;
    start_running((Goal){.kind = G_RUN, .resume = true});
}

static size_t char_before(const Str *s, size_t at) {
    if (at) at--;
    while (at && ((unsigned char)s->p[at] & 0xc0) == 0x80) at--;
    return at;
}

static size_t char_after(const Str *s, size_t at) {
    if (at < s->len) at++;
    while (at < s->len && ((unsigned char)s->p[at] & 0xc0) == 0x80) at++;
    return at;
}

static void move_history(int dir) {
    if (dir < 0 ? hist_at == 0 : hist_at >= nhistory) return;
    if (hist_at == nhistory) {
        str_clear(&hist_draft);
        str_puts(&hist_draft, str_c(&line));
    }
    hist_at = dir < 0 ? hist_at - 1 : hist_at + 1;
    set_line(hist_at < nhistory ? history[hist_at] : str_c(&hist_draft));
}

static void move_cell(int64_t by) {
    int64_t pos;
    if (__builtin_add_overflow(mem_at, by, &pos)) pos = by < 0 ? INT64_MIN : INT64_MAX;
    mem_at = pos;
    follow = false;
}

static void insert(const char *p, size_t n) {
    str_insert(&line, cursor, p, n);
    cursor += n;
    preview_start();
}

static void prompt_key(int key) {
    size_t at;
    switch (key) {
    case '\r': case '\n':
        if (pasting) insert("\n", 1);
        else enter_line();
        break;
    case KEY_PASTE: pasting = true; break;
    case KEY_PASTE_END: pasting = false; break;
    case '\t':
        if (pasting) insert("\t", 1);
        else in_memory = true;
        break;
    case KEY_UP: move_history(-1); break;
    case KEY_DOWN: move_history(1); break;
    case KEY_LEFT:
        if (line.len) cursor = char_before(&line, cursor);
        else move_cell(-1);
        break;
    case KEY_RIGHT:
        if (line.len) cursor = char_after(&line, cursor);
        else move_cell(1);
        break;
    case KEY_HOME: case 1: cursor = 0; break;
    case KEY_END: case 5: cursor = line.len; break;
    case 8: case 127:
        if (!cursor) break;
        at = char_before(&line, cursor);
        str_remove(&line, at, cursor - at);
        cursor = at;
        preview_start();
        break;
    case 4:
        if (!line.len) {
            if (state == ST_WAIT) {
                session_input(&S, NULL, 0, true);
                after_input();
            } else {
                quit = true;
            }
            break;
        }
        /* fall through */
    case KEY_DELETE:
        str_remove(&line, cursor, char_after(&line, cursor) - cursor);
        preview_start();
        break;
    case 11: /* Ctrl-K */
        str_remove(&line, cursor, line.len - cursor);
        preview_start();
        break;
    case 21: /* Ctrl-U */
        str_remove(&line, 0, cursor);
        cursor = 0;
        preview_start();
        break;
    case 23: /* Ctrl-W */
        at = cursor;
        while (at && line.p[at - 1] == ' ') at--;
        while (at && line.p[at - 1] != ' ' && line.p[at - 1] != '\n') at--;
        str_remove(&line, at, cursor - at);
        cursor = at;
        preview_start();
        break;
    default:
        if (key >= 32 && key < 256) {
            char c = (char)key;
            insert(&c, 1);
        }
    }
}

/* A number as in a program, but with a - in front if it is below 0, or a text in quotes. */
static bool parse_value(const Str *text, Val *out) {
    const char *p = skip_space(str_c(text));
    bool neg = *p == '-';
    if (neg) p = skip_space(p + 1);
    Program prog;
    Diag err;
    if (!program_parse(&prog, "", p, strlen(p), &err)) return false;
    bool ok = prog.nops == 1 && prog.ops[0].kind == OP_PUSH;
    if (ok) *out = neg ? val_neg(val_keep(prog.lits[0])) : val_keep(prog.lits[0]);
    program_free(&prog);
    return ok;
}

static void edit_key(int key) {
    char c = (char)key;
    Val v;
    switch (key) {
    case KEY_ESC:
        editing = false;
        say("");
        break;
    case '\r': case '\n':
        if (!parse_value(&edit, &v)) {
            complain("a cell takes a number, such as 12, -12 or 0xff, or a \"text\"");
            break;
        }
        editing = false;
        session_edit(&S, mem_at, v);
        SAY(say, "changed cell %lld; .undo takes it back", (long long)mem_at);
        break;
    case 8: case 127: {
        size_t at = char_before(&edit, edit.len);
        str_remove(&edit, at, edit.len - at);
        break;
    }
    case 21: str_clear(&edit); break;
    default:
        if (key >= 32 && key < 256) str_add(&edit, &c, 1);
    }
}

static void memory_key(int key) {
    int64_t pos;
    if (editing) {
        edit_key(key);
        return;
    }
    switch (key) {
    case KEY_LEFT: move_cell(-1); break;
    case KEY_RIGHT: move_cell(1); break;
    case KEY_UP: move_cell(-(int64_t)mem_cols); break;
    case KEY_DOWN: move_cell(mem_cols); break;
    case KEY_PGUP: move_cell(-(int64_t)mem_cols * mem_rows); break;
    case KEY_PGDN: move_cell((int64_t)mem_cols * mem_rows); break;
    case KEY_HOME: mem_at = 0; follow = false; break;
    case 'n': case 'p': case 'N':
        if (session_find_cell(&S, mem_at, key == 'n' ? 1 : -1, &pos)) {
            mem_at = pos;
            follow = false;
        } else {
            SAY(say, "all cells %s this one are 0", key == 'n' ? "above" : "below");
        }
        break;
    case 'd':
        show = show == SHOW_HEX ? SHOW_NUMBER : show + 1;
        mem_width = 5;
        preview_start();
        break;
    case 'f': cmd_follow(""); break;
    case '\r': case '\n':
        if (running) {
            say("the program is running; Ctrl-C pauses it");
            break;
        }
        editing = true;
        say("");
        str_clear(&edit);
        if (!val_is_zero(tape_get(&S.in.rt.tape, mem_at)) &&
            val_bit_len(tape_get(&S.in.rt.tape, mem_at)) <= 1024)
            show_value(&edit, tape_get(&S.in.rt.tape, mem_at), show, 100000);
        break;
    case '\t': case KEY_ESC: in_memory = false; break;
    case 4: quit = true; break;
    }
}

static void on_key(int key) {
    dirty = true;
    if (key == KEY_NONE) return;
    if (key == 12) { /* Ctrl-L */
        redraw = true;
        return;
    }
    if (overlay) {
        if (key == KEY_UP) overlay_top--;
        else if (key == KEY_DOWN) overlay_top++;
        else if (key == KEY_PGUP) overlay_top -= scr_h - 2;
        else if (key == KEY_PGDN || key == ' ') overlay_top += scr_h - 2;
        else overlay = false;
    } else if (in_memory && !pasting) {
        memory_key(key);
    } else {
        prompt_key(key);
    }
}

/* Most lines are done at once. What was typed after such a line waits for it,
 * so that it is not refused because the line is still running. */
static bool keys_wait(void) {
    uint64_t t = millis();
    return running && t >= run_since && t - run_since < QUICK_MS;
}

/* Reads what has been typed. Returns false if the terminal is gone. */
static bool read_keys(bool more_comes) {
    static char buf[4096];
    static size_t n;
    if (more_comes && n < sizeof buf) {
        ssize_t k = read(0, buf + n, sizeof buf - n);
        if (k < 0) return errno == EINTR || errno == EAGAIN;
        n += (size_t)k;
    }
    size_t i = 0;
    while (i < n && !quit && !keys_wait()) {
        size_t used;
        int key = scr_key(buf + i, n - i, &used);
        /* An Esc that nothing follows is the key itself. */
        if (key == KEY_MORE && more_comes) break;
        if (key == KEY_MORE) key = KEY_ESC;
        on_key(key);
        i += used;
    }
    memmove(buf, buf + i, n - i);
    n -= i;
    return true;
}

/* ------------------------------------------------------------------ */

int tui_main(const char *file, uint64_t seed, size_t limit) {
    if (file && access(file, R_OK)) {
        fprintf(stderr, "ppmp: cannot open %s: %s\n", file, strerror(errno));
        return 2;
    }
    if (!scr_open()) {
        fputs("ppmp: the terminal view needs a terminal; `ppmp run FILE` runs a program without one\n",
              stderr);
        return 2;
    }
    atexit(scr_close);
    session_on_exit = scr_close;
    handle(SIGALRM, on_alarm, SA_RESTART);
    handle(SIGINT, on_ctrl_c, 0);
    handle(SIGWINCH, on_resize, 0);
    handle(SIGTERM, on_kill, 0);
    handle(SIGHUP, on_kill, 0);
    handle(SIGPIPE, SIG_IGN, 0);

    session_init(&S, seed, limit);
    S.in.yield = &slice_over;
    view_reset();
    if (file) open_file(file);

    uint64_t looked = millis();
    while (!quit) {
        if (resized) {
            resized = 0;
            scr_resize();
            redraw = dirty = true;
        }
        if (dirty) {
            dirty = false;
            draw();
        }
        struct pollfd fds[2] = {{0, POLLIN, 0}, {preview_fd, POLLIN, 0}};
        int k = poll(fds, preview_fd >= 0 ? 2 : 1, idle_ms());
        if (k > 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (!read_keys(true) || !(fds[0].revents & POLLIN)) break;
        } else if (k == 0) {
            read_keys(false);
        }
        if (k > 0 && preview_fd >= 0 && preview_fd == fds[1].fd && fds[1].revents) preview_read();
        if (ctrl_c && !running) {
            ctrl_c = 0;
            if (editing) edit_key(KEY_ESC);
            else if (line.len) set_line("");
            else say("Ctrl-D or .quit leaves");
            overlay = false;
            dirty = true;
        }
        uint64_t t = millis();
        if (t - looked >= 100 || t < looked) {
            looked = t;
            watch_file();
        }
        if (running) {
            run_slice();
            if (!keys_wait()) read_keys(true);
        }
    }
    preview_stop();
    timer(0);
    scr_close();
    session_free(&S);
    return 0;
}
