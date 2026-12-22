/* `ppmp build`: translates a Program to C and has the C compiler build it. */
#ifndef PPMP_COMPILE_H
#define PPMP_COMPILE_H

#include "program.h"

#include <stdio.h>

/* Writes the whole C source of the compiled program to out. */
void compile_to_c(const Program *p, FILE *out);

/* Builds the program at `output` with clang or gcc. If keep_c is set, the C
 * source is written there and left for reading. Returns the exit code. */
int compile_build(const Program *p, const char *output, const char *keep_c);

#endif
