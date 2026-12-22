/* The memory analysis: what one pass of every loop and one call of every
 * block does to the stack and the tape. */
#ifndef PPMP_ANALYZE_H
#define PPMP_ANALYZE_H

#include "program.h"

#include <stdio.h>

/* Analyses p and writes to `out`: a warning for every loop whose memory
 * grows on each pass if `warnings` is set, and with `explain` the answer for
 * every loop and block. Returns the number of warnings written. */
unsigned memory_check(const Program *p, FILE *out, bool warnings, bool explain);

#endif
