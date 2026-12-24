/* The terminal, driven with the escape sequences every terminal since the
 * VT100 knows, plus bracketed paste and synchronised output, which others
 * ignore. */
#define _GNU_SOURCE /* for wcwidth on Linux */
#include "screen.h"

#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

static void str_room(Str *s, size_t n) {
    if (s->len + n + 1 <= s->cap) return;
    size_t cap = s->cap ? s->cap : 64;
    while (cap < s->len + n + 1) cap *= 2;
    char *p = realloc(s->p, cap);
    if (!p) {
        scr_close();
        fputs("ppmp: out of memory\n", stderr);
        exit(1);
    }
    s->p = p;
    s->cap = cap;
}

void str_insert(Str *s, size_t at, const char *p, size_t n) {
    str_room(s, n);
    memmove(s->p + at + n, s->p + at, s->len - at);
    if (n) memcpy(s->p + at, p, n);
    s->len += n;
    s->p[s->len] = 0;
}

void str_add(Str *s, const char *p, size_t n) { str_insert(s, s->len, p, n); }
void str_puts(Str *s, const char *text) { str_add(s, text, strlen(text)); }

void str_printf(Str *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    str_room(s, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(s->p + s->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    s->len += (size_t)n;
}

void str_remove(Str *s, size_t at, size_t n) {
    if (!n) return;
    memmove(s->p + at, s->p + at + n, s->len - at - n);
    s->len -= n;
    s->p[s->len] = 0;
}

void str_clear(Str *s) {
    s->len = 0;
    if (s->p) s->p[0] = 0;
}

void str_free(Str *s) {
    free(s->p);
    memset(s, 0, sizeof *s);
}

const char *str_c(const Str *s) { return s->p ? s->p : ""; }

/* ------------------------------------------------------------------ */
/* Characters                                                          */
/* ------------------------------------------------------------------ */

/* Decodes UTF-8. Returns the length, or 0 if it is not valid. */
static size_t decode(const char *s, size_t n, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)s;
    static const uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
    size_t len = p[0] < 0x80 ? 1 : p[0] >= 0xc2 && p[0] < 0xe0 ? 2
               : p[0] >= 0xe0 && p[0] < 0xf0 ? 3 : p[0] >= 0xf0 && p[0] < 0xf5 ? 4 : 0;
    if (!len || len > n) return 0;
    uint32_t c = len == 1 ? p[0] : p[0] & (0x7fu >> len);
    for (size_t i = 1; i < len; i++) {
        if ((p[i] & 0xc0) != 0x80) return 0;
        c = c << 6 | (p[i] & 0x3f);
    }
    if (c < least[len] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) return 0;
    *cp = c;
    return len;
}

/* The width of the character at p, or -1 if it cannot be shown. */
static int char_width(const char *p, size_t n, size_t *len) {
    uint32_t cp;
    *len = decode(p, n, &cp);
    if (!*len) {
        *len = 1;
        return -1;
    }
    if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0)) return -1;
    return cp < 0x7f ? 1 : wcwidth((wchar_t)cp);
}

size_t scr_char(const char *p, size_t n, int *width) {
    size_t len;
    int w = char_width(p, n, &len);
    *width = w < 0 ? 1 : w;
    return len;
}

int scr_width(const char *p, size_t n) {
    int total = 0, w;
    for (size_t i = 0; i < n; i += scr_char(p + i, n - i, &w), total += w) {}
    return total;
}

void scr_fit(Str *s, int max) {
    int total = 0;
    size_t cut = 0;
    for (size_t i = 0; i < s->len;) {
        int w;
        size_t k = scr_char(s->p + i, s->len - i, &w);
        if (total + w <= max - 1) cut = i + k;
        total += w;
        i += k;
        if (total > max) {
            s->len = cut;
            s->p[cut] = 0;
            if (max > 0) str_puts(s, "\xe2\x80\xa6");
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* The grid                                                            */
/* ------------------------------------------------------------------ */

typedef struct Cell {
    char ch[5];   /* one character; empty after a wide one */
    int attr;
} Cell;

int scr_w, scr_h;
static Cell *cells, *shown; /* what is drawn, and what the terminal shows */
static bool stale = true;   /* the terminal may show something else */
static struct termios saved;
static volatile bool is_open;

static void write_all(const char *p, size_t n) {
    while (n) {
        ssize_t k = write(1, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && errno == EAGAIN) {
            struct pollfd fd = {1, POLLOUT, 0};
            poll(&fd, 1, 1000);
            continue;
        }
        if (k <= 0) return;
        p += k;
        n -= (size_t)k;
    }
}

void scr_resize(void) {
    struct winsize ws;
    int w = 80, h = 24;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row)
        w = ws.ws_col, h = ws.ws_row;
    if (w > 1000) w = 1000;
    if (h > 1000) h = 1000;
    if (cells && w == scr_w && h == scr_h) return;
    scr_w = w;
    scr_h = h;
    free(cells);
    free(shown);
    cells = calloc((size_t)w * (size_t)h, sizeof *cells);
    shown = calloc((size_t)w * (size_t)h, sizeof *shown);
    if (!cells || !shown) {
        scr_close();
        exit(1);
    }
    stale = true;
}

bool scr_open(void) {
    if (!isatty(0) || !isatty(1) || tcgetattr(0, &saved)) return false;
    setlocale(LC_CTYPE, "");
    /* Widths of characters are only known in a UTF-8 locale. */
    if (strcmp(nl_langinfo(CODESET), "UTF-8") && !setlocale(LC_CTYPE, "C.UTF-8"))
        setlocale(LC_CTYPE, "en_US.UTF-8");

    struct termios t = saved;
    t.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON);
    t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN);
    /* Ctrl-C stays a signal, so that it reaches a program that is running. */
    t.c_lflag |= ISIG | NOFLSH;
    t.c_cc[VSUSP] = t.c_cc[VQUIT] = _POSIX_VDISABLE;
#ifdef VDSUSP
    t.c_cc[VDSUSP] = _POSIX_VDISABLE;
#endif
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSANOW, &t)) return false;
    is_open = true;
    static const char on[] = "\033[?1049h\033[?2004h\033[2J";
    write_all(on, sizeof on - 1);
    scr_resize();
    return true;
}

void scr_close(void) {
    if (!is_open) return;
    is_open = false;
    static const char off[] = "\033[0m\033[?2004l\033[?25h\033[?1049l";
    ssize_t k = write(1, off, sizeof off - 1);
    (void)k;
    tcsetattr(0, TCSANOW, &saved);
}

void scr_disown(void) { is_open = false; }

void scr_clear(void) {
    static const Cell blank = {" ", 0};
    for (int i = 0; i < scr_w * scr_h; i++) cells[i] = blank;
}

int scr_put(int row, int c, int end, int attr, const char *p, size_t n) {
    if (end > scr_w) end = scr_w;
    if (row < 0 || row >= scr_h || c < 0) return c;
    Cell *line = cells + (size_t)row * (size_t)scr_w;
    for (size_t i = 0; i < n;) {
        size_t len;
        int w = char_width(p + i, n - i, &len);
        bool dot = w < 0;
        if (dot) w = 1;
        if (w > 0) {
            if (c + w > end) break;
            Cell *cell = &line[c];
            memset(cell, 0, sizeof *cell);
            if (dot) memcpy(cell->ch, "\xc2\xb7", 2);
            else memcpy(cell->ch, p + i, len);
            cell->attr = attr;
            for (int k = 1; k < w; k++) {
                memset(&line[c + k], 0, sizeof *line);
                line[c + k].attr = attr;
            }
            c += w;
        }
        i += len;
    }
    return c;
}

int scr_puts(int row, int c, int end, int attr, const char *text) {
    return scr_put(row, c, end, attr, text, strlen(text));
}

void scr_fill(int row, int c, int end, int attr, char ch) {
    if (c < 0) c = 0;
    for (; c < end && c < scr_w; c++) scr_put(row, c, end, attr, &ch, 1);
}

size_t scr_colors(const char *p, size_t n, int *attr) {
    if (n < 3 || p[0] != 27 || p[1] != '[') return 0;
    int part[16] = {0}, parts = 1;
    size_t i = 2;
    for (; i < n && p[i] != 'm'; i++) {
        if (p[i] == ';' && parts < 16) parts++;
        else if (p[i] >= '0' && p[i] <= '9' && part[parts - 1] < 1000) part[parts - 1] = part[parts - 1] * 10 + p[i] - '0';
        else return 0;
    }
    if (i == n) return 0;
    int front = *attr / A_FRONT & A_ANY, back = *attr / A_BACK & A_ANY, look = *attr & (A_FRONT - 1);
    for (int k = 0; k < parts; k++) {
        const int code = part[k];
        if (code == 0) front = back = look = 0;
        else if (code == 1) look |= A_BOLD;
        else if (code == 2) look |= A_DIM;
        else if (code == 4) look |= A_UNDER;
        else if (code == 7) look |= A_REV;
        else if (code == 22) look &= ~(A_BOLD | A_DIM);
        else if (code == 24) look &= ~A_UNDER;
        else if (code == 27) look &= ~A_REV;
        else if (code >= 30 && code <= 37) front = code - 30 + 1;
        else if (code >= 40 && code <= 47) back = code - 40 + 1;
        else if (code >= 90 && code <= 97) front = code - 90 + 9;
        else if (code >= 100 && code <= 107) back = code - 100 + 9;
        else if (code == 39) front = 0;
        else if (code == 49) back = 0;
        else if ((code == 38 || code == 48) && k + 2 < parts && part[k + 1] == 5) {
            *(code == 38 ? &front : &back) = (part[k + 2] & 255) + 1;
            k += 2;
        } else if (code == 38 || code == 48) break; /* some other way to name a color */
    }
    *attr = look | front * A_FRONT | back * A_BACK;
    return i + 1;
}

static void set_attr(Str *out, int attr) {
    str_puts(out, "\033[0");
    if (attr & A_BOLD) str_puts(out, ";1");
    if (attr & A_DIM) str_puts(out, ";2");
    if (attr & A_UNDER) str_puts(out, ";4");
    if (attr & A_REV) str_puts(out, ";7");
    switch (attr & A_COLOR) {
    case A_RED: str_puts(out, ";31"); break;
    case A_GREEN: str_puts(out, ";32"); break;
    case A_YELLOW: str_puts(out, ";33"); break;
    case A_CYAN: str_puts(out, ";36"); break;
    }
    const int front = attr / A_FRONT & A_ANY, back = attr / A_BACK & A_ANY;
    if (front) str_printf(out, ";38;5;%d", front - 1);
    if (back) str_printf(out, ";48;5;%d", back - 1);
    str_puts(out, "m");
}

void scr_flush(int row, int col, bool everything) {
    static Str out;
    str_clear(&out);
    str_puts(&out, "\033[?2026h\033[?25l");
    if (everything) stale = true;
    if (stale) str_puts(&out, "\033[0m\033[2J");
    int attr = 0;
    str_puts(&out, "\033[0m");
    for (int r = 0; r < scr_h; r++) {
        bool there = false; /* the cursor is where the next character goes */
        for (int c = 0; c < scr_w; c++) {
            Cell *cell = &cells[(size_t)r * (size_t)scr_w + (size_t)c];
            Cell *old = &shown[(size_t)r * (size_t)scr_w + (size_t)c];
            if (!stale && !memcmp(cell, old, sizeof *cell)) {
                there = false;
                continue;
            }
            *old = *cell;
            if (!cell->ch[0]) {
                there = false; /* the second half of a wide character */
                continue;
            }
            if (!there) str_printf(&out, "\033[%d;%dH", r + 1, c + 1);
            if (cell->attr != attr) set_attr(&out, attr = cell->attr);
            str_puts(&out, cell->ch);
            there = true;
        }
    }
    stale = false;
    str_puts(&out, "\033[0m");
    if (row >= 0) str_printf(&out, "\033[%d;%dH\033[?25h", row + 1, col + 1);
    str_puts(&out, "\033[?2026l");
    write_all(out.p, out.len);
}

/* ------------------------------------------------------------------ */
/* Keys                                                                */
/* ------------------------------------------------------------------ */

int scr_key(const char *p, size_t n, size_t *used) {
    *used = 1;
    if (p[0] != 27) return (unsigned char)p[0];
    if (n == 1) return KEY_MORE;
    if (p[1] == 'O') {
        if (n == 2) return KEY_MORE;
        *used = 3;
        switch (p[2]) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        default: return KEY_NONE;
        }
    }
    if (p[1] != '[') return KEY_ESC;
    size_t i = 2;
    while (i < n && !(p[i] >= 0x40 && p[i] <= 0x7e)) i++;
    if (i == n) {
        if (n < 32) return KEY_MORE;
        *used = n;
        return KEY_NONE;
    }
    *used = i + 1;
    switch (p[i]) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        switch (atoi(p + 2)) {
        case 1: case 7: return KEY_HOME;
        case 4: case 8: return KEY_END;
        case 3: return KEY_DELETE;
        case 5: return KEY_PGUP;
        case 6: return KEY_PGDN;
        case 200: return KEY_PASTE;
        case 201: return KEY_PASTE_END;
        }
    }
    return KEY_NONE;
}
