/* A session: a program being explored. It can run some steps, go back,
 * take lines of code typed while it is paused, and undo them. The terminal
 * view is one front for it; nothing here knows about a screen. */
#ifndef PPMP_SESSION_H
#define PPMP_SESSION_H

#include "interp.h"

/* A piece of source that was added to the session: a version of the file, or
 * a line from the prompt. All units share one list of operations, so a block
 * keeps its number for as long as the session lives. */
typedef struct Unit {
    char *name; /* the file, or "prompt" */
    char *src;
    size_t len;
    bool typed; /* a line from the prompt */
    uint32_t op, end;          /* its operations */
    uint32_t lits, blocks, names; /* how many there were before it */
} Unit;

/* Code that waits for a line typed on top of it to finish. */
typedef struct Ctx {
    uint32_t pc, end;
    uint32_t line; /* the id of the line it belongs to, or 0 for the file */
} Ctx;

typedef enum {
    SNAP_TIME,  /* taken while running, so that going back is quick */
    SNAP_START, /* a program was loaded */
    SNAP_RESET, /* .reset or .seed */
    SNAP_LINE,  /* a line was entered, and has not run yet */
    SNAP_EDIT,  /* a cell was edited */
    SNAP_INPUT  /* input was added */
} SnapKind;

typedef struct Snap Snap;

typedef struct SessionError {
    char *where; /* "file:line:col", or "" */
    char msg[160];
    bool taken_back; /* a line failed, and the state is as it was before it */
} SessionError;

enum {
    GO_MORE,    /* the step limit was reached, or `yield` was set */
    GO_END,     /* the line or the program ended */
    GO_ERROR,   /* session.error says what happened */
    GO_WAIT,    /* input is needed */
    GO_BREAK,   /* a breakpoint */
    GO_STOPPED  /* ppmp_interrupt gave up a long operation */
};

#define OUT_TAIL 16384 /* how much of the output is kept */

typedef struct Session {
    Program image; /* the operations, texts and blocks of all units */
    Unit *units;
    uint32_t nunits, units_cap;
    int32_t file; /* the unit of the open file, or -1 */

    Interp in;
    Ctx *ctx; /* what waits below the running line */
    uint32_t nctx, ctx_cap;
    uint32_t line, next_line;  /* the id of the running line, or 0 */
    uint64_t base_steps;       /* steps the program itself has run */

    bool in_eof;
    bool scratch; /* a throwaway copy, which takes no snapshots */

    uint8_t tail[OUT_TAIL]; /* the last bytes of the output */
    size_t tail_len;

    Snap **snaps; /* in the order they were taken; the first is a floor */
    size_t nsnaps, snaps_cap;
    size_t snap_bytes;
    double ran, snap_cost; /* seconds */
    PpmpSystemLog log;     /* what `I` did, so that going back does it only once */

    size_t limit;    /* --max-memory, or 0 */
    size_t overhead; /* memory in use that is not the program's */

    SessionError error;
} Session;

void session_init(Session *s, uint64_t seed, size_t limit);
void session_free(Session *s);

/* Starts over with a new program, or with none if src is NULL. With `keep`,
 * the stack, the tape and the older blocks stay. The input stays if
 * keep_input is set. Returns false for a compile error, which changes
 * nothing. */
bool session_load(Session *s, const char *name, const char *src, size_t len,
                  bool keep, bool keep_input, Diag *err);

/* Puts a line on top of what is running. Call session_go to run it. */
bool session_enter(Session *s, const char *src, size_t len, Diag *err);

/* Runs at most max_steps steps, and no further than to the end of the line
 * or program. brk is one entry per operation, or NULL. `resume` lets it start
 * from a breakpoint. */
int session_go(Session *s, uint64_t max_steps, const bool *brk, bool resume);

bool session_ended(const Session *s); /* nothing is left to run */

void session_input(Session *s, const uint8_t *p, size_t n, bool eof);
void session_edit(Session *s, int64_t pos, Val v); /* takes v */
/* Clears the state and goes to the start of the program. The input will be
 * read again. */
void session_reset(Session *s, uint64_t seed);

/* Goes n steps back. Returns how many it went. */
uint64_t session_back(Session *s, uint64_t n);
/* Takes back the last line, edit, input or reset. Returns what it was, or
 * SNAP_TIME if there is nothing to take back. */
SnapKind session_undo(Session *s);

/* How many times the program itself has reached op, when it is at op now. */
uint64_t session_arrivals(Session *s, uint32_t op);

/* Did the last step change this cell? After a line, the whole line counts. */
bool session_changed(Session *s, int64_t pos, bool whole_line);

/* The nearest cell above (dir 1) or below (dir -1) pos that is not 0. */
bool session_find_cell(const Session *s, int64_t pos, int dir, int64_t *out);

/* The same for the map. */
bool session_map_changed(Session *s, Val key, bool whole_line);

/* Up to `most` keys that have a value in the map, in order, from the key *from
 * on. If `from` is NULL they are the first keys, or those from the key that was
 * used last on if it is not among the first. *all is how many keys there are. */
size_t session_map(const Session *s, const Val *from, const MapSlot **out, size_t most, size_t *all);

const Unit *session_unit(const Session *s, uint32_t op);

/* Set while a step may be given up with ppmp_interrupt. */
extern volatile int session_stoppable;

/* Called before the process ends because memory ran out. */
extern void (*session_on_exit)(void);

/* Seconds of running between snapshots. The tests set it to 0. */
extern double session_snap_every;

#endif
