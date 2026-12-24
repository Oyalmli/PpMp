/* A full-screen terminal: a grid of characters to draw on, and keys. */
#ifndef PPMP_SCREEN_H
#define PPMP_SCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Text that grows. It uses malloc, so --max-memory does not count it. */
typedef struct Str {
    char *p; /* ends in a 0 byte, or NULL if nothing was ever added */
    size_t len, cap;
} Str;

void str_add(Str *s, const char *p, size_t n);
void str_puts(Str *s, const char *text);
void str_printf(Str *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void str_clear(Str *s);
void str_insert(Str *s, size_t at, const char *p, size_t n);
void str_remove(Str *s, size_t at, size_t n);
void str_free(Str *s);
const char *str_c(const Str *s); /* never NULL */

/* How a character looks. */
enum {
    A_BOLD = 1, A_DIM = 2, A_REV = 4, A_UNDER = 8,
    A_RED = 16, A_GREEN = 32, A_YELLOW = 48, A_CYAN = 64, A_COLOR = 112,
    /* What a program asked for: 0, or 1 more than one of the 256 colors. */
    A_FRONT = 1 << 8, A_BACK = 1 << 17, A_ANY = 511
};

extern int scr_w, scr_h;

bool scr_open(void);  /* false if there is no terminal */
void scr_close(void); /* may be called from a signal handler */
void scr_disown(void); /* for a child process, which must leave it alone */
void scr_resize(void);
void scr_clear(void);
/* Draws text from column c, at most up to column end. Characters that cannot
 * be shown become a dot. Returns the column after it. */
int scr_put(int row, int c, int end, int attr, const char *p, size_t n);
int scr_puts(int row, int c, int end, int attr, const char *text);
/* The length of a code at p that sets colors, or 0 if there is none. */
size_t scr_colors(const char *p, size_t n, int *attr);
void scr_fill(int row, int c, int end, int attr, char ch);
/* Sends what changed. The cursor is hidden if row is negative. */
void scr_flush(int row, int col, bool everything);

/* One character: its length in bytes (at least 1) and width in columns. */
size_t scr_char(const char *p, size_t n, int *width);
int scr_width(const char *p, size_t n);
/* Cuts s to at most max columns, ending in an ellipsis if it was longer. */
void scr_fit(Str *s, int max);

enum {
    KEY_NONE = 256, KEY_MORE, /* KEY_MORE: the start of a longer sequence */
    KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PGUP,
    KEY_PGDN, KEY_DELETE, KEY_ESC, KEY_PASTE, KEY_PASTE_END
};
/* Takes one key from p. A byte that is not part of a sequence is returned as
 * it is. *used is how many bytes it took. */
int scr_key(const char *p, size_t n, size_t *used);

#endif
