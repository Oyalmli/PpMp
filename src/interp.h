/* The interpreter: runs a Program one operation at a time. */
#ifndef PPMP_INTERP_H
#define PPMP_INTERP_H

#include "program.h"

enum {
    INTERP_MORE,  /* the step limit was reached; call interp_run again */
    INTERP_DONE,  /* PP passed the last operation */
    INTERP_ERROR, /* a runtime error; rt.err holds the message, pc the place */
    INTERP_WAIT,  /* input is needed: ppmp_feed or ppmp_feed_eof, then run */
    INTERP_BREAK  /* pc is at a breakpoint */
};

typedef void (*TraceFn)(void *ctx, const char *json, size_t len);

typedef struct Interp {
    const Program *prog;
    Rt rt;
    uint32_t pc;    /* the operation PP points to */
    uint32_t end;   /* the program ends when PP gets here */
    uint32_t last;  /* the operation that ran last */
    uint64_t key;   /* map_id of the key that G S or A had last, or of the cell of K or D */
    uint32_t *ret;  /* where each waiting call returns to */
    size_t nret, ret_cap;
    uint64_t steps; /* operations run so far */
    uint64_t seed;

    /* If brk is set, it has one entry per operation, and interp_run stops
     * before an operation whose entry is true. It does not stop there while
     * `steps` equals brk_pass, so that a run can start from a breakpoint. */
    const bool *brk;
    uint64_t brk_pass;
    /* If the number this points to is not 0, interp_run returns INTERP_MORE
     * after the current operation. A signal handler can set it. */
    const volatile int *yield;

    /* True if nobody looks at the cells while the program runs. Then a value
     * can be taken out of a cell that is about to be set. */
    bool unseen;

    /* If trace is set, it gets one line of JSON per operation run. */
    TraceFn trace;
    void *trace_ctx;
    PpmpBuf line; /* the record being written */
    PpmpBuf tee;  /* the bytes the operation wrote */
} Interp;

void interp_init(Interp *in, const Program *prog, uint64_t seed);
void interp_destroy(Interp *in);

/* Runs at most max_steps operations and says why it stopped. */
int interp_run(Interp *in, uint64_t max_steps);

/* Turns tracing on and sends the header line. */
void interp_trace(Interp *in, TraceFn fn, void *ctx);

/* Sends a last record for an error that could not be returned, such as
 * running out of memory. */
void interp_trace_fatal(Interp *in, const char *msg);

#endif
