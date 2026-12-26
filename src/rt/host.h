/* The host side for Linux and macOS. See host.c. */
#ifndef PPMP_HOST_H
#define PPMP_HOST_H

#include "ppmp.h"

/* What a compiled program gets that takes over from the interpreter: how far
 * that one came. See src/handover.c. */
typedef struct {
    uint64_t seed;
    uint64_t written; /* bytes of output */
    uint8_t *input;   /* all that was read, from malloc */
    size_t len, cap;
    bool eof;         /* and there is no more */
    PpmpAnswers *answers; /* what calls to the system gave, or NULL */
    int threads;      /* that run at the same time at most, or 0 */
} PpmpTakeover;

/* What start.c needs to know of a compiled program. */
typedef struct {
    Rt *rt;                   /* NULL if it uses threads, see ppmp_threads_main */
    const char *file;
    const uint32_t (*pos)[2]; /* line and column of every operation, for error messages */
    void (*literals)(void);   /* makes the numbers and texts that are too large for one word */
    void (*fresh)(void);      /* opens the window, clears the cells that are C variables, and
                                 puts back what the program had when it was built */
    void (*program)(void);
    void (*plain)(void);      /* the same without counting on anything, or NULL if it does not */
    bool calls, random;
    void (*begin)(void);           /* like the two above, for a thread, or NULL */
    void (*thread)(uint32_t block); /* runs a block in one */
    int cells, thread_cells;  /* the kind of cells of the main tape and of those of threads */
} PpmpProgram;

PPMP_FN int ppmp_main(const PpmpProgram *p, int argc, char **argv);
PPMP_FN void ppmp_main_from(const PpmpProgram *p, const PpmpTakeover *from); /* does not return */
/* Stops the program with an error at the operation rt.at. */
__attribute__((noreturn)) PPMP_FN void ppmp_stop(const char *msg);
__attribute__((noreturn)) PPMP_FN void ppmp_start_over(void);
/* For an operation that waits for input. */
PPMP_FN void ppmp_read_more(void);

/* For a program that was run up to some place when it was built. */
PPMP_FN void ppmp_start_stack(Rt *rt, const Val *v, size_t n);
PPMP_FN void ppmp_start_cells(Rt *rt, int64_t first, const void *cells, size_t n); /* of the kind that its tape has */
PPMP_FN void ppmp_start_key(Rt *rt, Val key, Val v); /* takes both */

PPMP_FN void ppmp_host_write(void *ctx, const uint8_t *p, size_t n);
PPMP_FN void ppmp_host_read(Rt *rt);
/* If the output is a terminal, has another thread write what is in the buffer now and
 * then. Call it when rt has its out_fn, which that thread calls too, but never while
 * the program does. See show.c. */
PPMP_FN void ppmp_show(Rt *rt);
PPMP_FN void ppmp_show_end(void); /* before rt goes. What is not written yet stays so */
PPMP_FN uint64_t ppmp_host_seed(void);
PPMP_FN bool ppmp_host_parse_seed(const char *s, uint64_t *out);
PPMP_FN bool ppmp_host_parse_size(const char *s, size_t *out);
PPMP_FN void ppmp_host_error(const char *file, uint32_t line, uint32_t col,
                             const char *msg);
PPMP_FN bool ppmp_host_value(int argc, char **argv, int *i, const char *prog, const char *name, const char **value);
PPMP_FN int ppmp_host_option(int argc, char **argv, int *i, const char *prog,
                             uint64_t *seed, bool *have_seed, size_t *limit);
PPMP_FN int ppmp_host_threads(int argc, char **argv, int *i, const char *prog, int *threads);

#endif
