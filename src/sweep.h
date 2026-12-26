/* Loops that `ppmp build` can run many passes of at once. */
#ifndef PPMP_SWEEP_H
#define PPMP_SWEEP_H

#include "program.h"
#include "ranges.h"

#include <stdio.h>

#define SWEEP_HELD 24 /* values a loop can have on the stack */

/* Writes a C function `name` for the loop at operation `at`, if it is one that
 * a sweep can do. `held` values are on the stack when a pass begins. Returns
 * false and writes nothing if it is not. `changes` says which of these values
 * the loop changes, and after them whether it moves MP.
 *
 *     int64_t name(int64_t *s, int64_t *wait);
 *
 * s has the held values, all small, and then MP. The sweep does a number of
 * whole passes, updates s and the tape, and returns how many passes to do in
 * the ordinary way before calling it again. It never does the last pass and
 * leaves everything unusual to the ordinary loop. */
typedef struct {
    int64_t cell;
    uint32_t block;
    bool used; /* set by sweep_write if the sweep counts on it */
} SweepName;
/* What is known about blocks in the loops of the next calls of sweep_write:
 * the blocks that cells hold, and for each held value the block it always is,
 * or 0. The caller sees to it that the cells hold these blocks when the sweep
 * begins. No pass it does changes them. NULL if nothing is known. `ranges` is
 * what src/ranges.c found out about the program, or NULL. */
void sweep_know(SweepName *names, uint32_t count, const uint32_t *held, const Ranges *ranges);
bool sweep_write(FILE *out, const Program *p, uint32_t at, int held, const char *name, bool *changes);
/* Does the last one count on a window with all that ranges_in_window says? */
bool sweep_needs_window(void);
/* Does it do many passes at once, and maybe over many cells of the tape that threads have? */
bool sweep_is_long(void);

#endif
