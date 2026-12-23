/* Runs the start of a program while it is built, like constexpr in C++ and
 * comptime in Zig. The compiled program begins with what that has left. */
#ifndef PPMP_PRECOMPUTE_H
#define PPMP_PRECOMPUTE_H

#include "interp.h"

typedef struct {
    uint32_t at;    /* the operation to go on from. It is in no loop and no block */
    uint64_t steps; /* how many the program has taken by then */
    Interp in;      /* and the stack, the cells and the map it has */
    Cell *cells;    /* those cells again that are not 0, by position */
    size_t ncells;
    PpmpBuf out;    /* what it has written */
} Start;

/* The program runs until it needs input or a random number, stops with an
 * error, ends, or has taken `most` steps. *s is the last place before that
 * where nothing but the values has to be kept. Returns false if this is the
 * beginning, or if there is too much to keep. */
bool precompute(const Program *p, uint64_t most, Start *s);
void precompute_free(Start *s);
Val start_cell(const Start *s, int64_t pos);

#endif
