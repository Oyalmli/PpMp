/* `ppmp run` compiles the program while it already runs in the interpreter, and
 * has the compiled one take over as soon as it is there. */
#ifndef PPMP_HANDOVER_H
#define PPMP_HANDOVER_H

#include "interp.h"

/* The input and output of a program that may be handed over. */
void handover_read(Rt *rt);
void handover_write(void *ctx, const uint8_t *p, size_t n);

/* Notes what calls to the system give, from before the first operation on. */
void handover_watch(Interp *in);
/* How many threads the compiled program may run at the same time, or 0. */
void handover_threads(int n);

/* Starts to compile the program that `in` is about to run, on another thread.
 * If that works, fast_run does not return: the compiled program starts from the
 * beginning with the same input, random numbers and answers of the system, leaves
 * out the output that there has been, and ends the process like `ppmp run` would. With `say`, which is
 * for tests, it writes to standard error when that happens. */
void handover_start(Interp *in, bool say);

/* For tests: does all of that at once, wherever `in` is. Returns if it cannot. */
void handover_now(Interp *in);

#endif
