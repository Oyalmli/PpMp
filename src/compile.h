/* `ppmp build`: translates a Program to C and has the C compiler build it. */
#ifndef PPMP_COMPILE_H
#define PPMP_COMPILE_H

#include "program.h"

#include <stdio.h>

/* The runtime, compiled for cells of so many bits. */
typedef struct {
    int bits, sign;
    const char *bytes;
    size_t size;
} RuntimeObject;
extern const RuntimeObject ppmp_runtime_objects[]; /* made by tools/embed.c, the last has 0 bits */

/* Writes the C source of the compiled program to out. With `apart` that has to be
 * linked with the runtime that this returns, or there is none for it and it returns
 * NULL. Without it the source is complete, runtime included. */
const RuntimeObject *compile_to_c(const Program *p, FILE *out, bool apart);

/* Builds the program at `output` with clang or gcc. If keep_c is set, the C
 * source is written there and left for reading. Returns the exit code. */
int compile_build(const Program *p, const char *output, const char *keep_c);

#endif
