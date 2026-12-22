/* Loops that `ppmp build` can run many passes of at once. */
#ifndef PPMP_SWEEP_H
#define PPMP_SWEEP_H

#include "program.h"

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
bool sweep_write(FILE *out, const Program *p, uint32_t at, int held, const char *name, bool *changes);

#endif
