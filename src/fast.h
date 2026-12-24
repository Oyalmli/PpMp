/* The fast way to run a whole program, for `ppmp run`. */
#ifndef PPMP_FAST_H
#define PPMP_FAST_H

#include "interp.h"

/* Runs a program from its start to its end or to an error, and returns
 * INTERP_DONE or INTERP_ERROR with the message in rt.err and the place in pc.
 * It writes the same output, stops with the same errors and counts memory the
 * same way as interp_run, but it cannot trace or stop on the way, and it does
 * not count steps. `limited` says that ppmp_mem_set_limit has set a limit.
 * need_input is called when the program waits for input and must call
 * ppmp_feed or ppmp_feed_eof. */
int fast_run(Interp *in, bool limited, void (*need_input)(Rt *rt));

/* For another thread: has fast_run call this function before its next
 * instruction, whatever that is. The function must not return. Does nothing if
 * fast_run is not running. */
void fast_replace(void (*with)(void));
/* Makes sure that this does not happen anymore. False if it is too late for that. */
bool fast_never_replace(void);

#endif
