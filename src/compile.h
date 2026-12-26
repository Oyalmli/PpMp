/* `ppmp build`: translates a Program to C and has the C compiler build it. */
#ifndef PPMP_COMPILE_H
#define PPMP_COMPILE_H

#include "precompute.h"
#include "program.h"
#include "rt/host.h"

#include <stdio.h>

/* The runtime, compiled for cells of so many bits, or for all kinds of them in a program with threads. */
typedef struct {
    int bits, sign;
    bool threads;
    const char *bytes;
    size_t size;
} RuntimeObject;
extern const RuntimeObject ppmp_runtime_objects[]; /* made by tools/embed.c, the last has no bytes */

typedef enum {
    C_WHOLE,    /* complete, runtime included */
    C_APART,    /* to be linked with the runtime */
    C_TAKEOVER  /* the same, with a function ppmp_take_over instead of main */
} CKind;

/* Writes the C source of the compiled program to out. Returns the runtime to link
 * it with, or NULL if there is none for it or it has one. If start is not NULL,
 * the compiled program goes on from there. */
const RuntimeObject *compile_to_c(const Program *p, FILE *out, CKind kind, const Start *start);

/* Builds the program at `output` with clang or gcc. If keep_c is set, the C
 * source is written there and left for reading. Returns the exit code. */
int compile_build(const Program *p, const char *output, const char *keep_c, const Start *start);

/* Compiles the program into the memory of this process. Returns its function
 * ppmp_take_over, which does not return, or NULL if it did not work. */
void (*compile_in_memory(const Program *p))(const PpmpTakeover *);

#endif
