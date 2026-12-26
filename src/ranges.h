/* What `ppmp build` can prove about the numbers in a program. */
#ifndef PPMP_RANGES_H
#define PPMP_RANGES_H

#include "precompute.h"
#include "program.h"

/* What a block does to the stack, if that is always the same. */
typedef struct {
    bool known;
    int takes, leaves;
    bool moves, tape; /* it may move MP, or use cells */
} BlockEffect;

/* Things that are true each time an operation runs, whatever the input. */
typedef enum {
    FACT_RESULT = 1, /* what it computes is a small number. For + - * / _ m,
                      * and for moves: the new MP is no overflow */
    FACT_CELL = 2,   /* the cell at MP holds a small number before it */
    FACT_LEFT = 4,   /* the block or blocks it calls leave small numbers. For
                      * a {: its block only gets small ones */
    FACT_ABOVE = 8,  /* / and %: the number to divide by is above 0. u: and small too */
    FACT_NATURAL = 16, /* and the other one is not below 0 */
} Fact;

typedef struct Ranges Ranges;

/* `effect` has an entry for each block, from 1 on. */
/* If start is not NULL, the program begins there. */
Ranges *ranges_find(const Program *p, const BlockEffect *effect, const Start *start);
/* The same for a program that counts on it that no operation which computes where it goes
 * gets to certain cells. These have numbers from 0 to ranges_set_apart - 1. The operations
 * with ranges_tested have to look, and if there are any, *tests is set. NULL if that gives
 * no more cells that can be C variables. */
Ranges *ranges_find_apart(const Ranges *plain, bool *tests);
bool ranges_tested(const Ranges *r, uint32_t at);
int ranges_set_apart(const Ranges *r);
int64_t ranges_apart_cell(const Ranges *r, int n);
/* If it turns out to be wrong, the program goes on with what `plain` says. Then both need
 * the same kind of tape. */
void ranges_share(Ranges *plain, Ranges *apart);
void ranges_free(Ranges *r);

bool ranges_fact(const Ranges *r, uint32_t at, Fact fact);

/* The operation computes or reads a number that is always the same, *n. */
bool ranges_always(const Ranges *r, uint32_t at, int64_t *n);
/* The largest it ever is, below or above 0. INT64_MAX if nobody knows. */
int64_t ranges_largest(const Ranges *r, uint32_t at);
/* It takes two, and the one on top is. */
bool ranges_always_with(const Ranges *r, uint32_t at, int64_t *n);
/* A product with a constant that has more than 64 bits with its sign for most of the numbers
 * that the other one can be. */
bool ranges_too_long(const Ranges *r, uint32_t at);
/* A % by a constant n that is not a power of two. The other number may be so near that it
 * takes no division: it is the result already, or n has to be added if it is below 0,
 * subtracted if it is n or more, or one of these. */
typedef enum { FAR, NEAR, NEAR_BELOW, NEAR_ABOVE, NEAR_BOTH } Nearness;
Nearness ranges_near(const Ranges *r, uint32_t at);

/* The operation finds MP in the window, if that has ranges_window cells from
 * cell 0 up. That is 0 if there is no need for one, and then it may not be there at all.
 * Threads have a window of their own. */
bool ranges_in_window(const Ranges *r, uint32_t at);
uint32_t ranges_window(const Ranges *r, bool thread);
/* And that is small enough to be sure of it. */
bool ranges_window_is_there(const Ranges *r, uint32_t at);

/* Nobody can say that this operation finds MP in the window, but it most likely does if
 * that has this many cells from cell 0 up. 0 if that is no use. */
uint32_t ranges_room(const Ranges *r, uint32_t at);

/* No D adds to the cell of the main tape that this R or K uses. */
bool ranges_no_sum(const Ranges *r, uint32_t at);

/* How many bytes is it at most, to note what all calls to the system give? INT64_MAX if
 * nobody knows. */
int64_t ranges_answers(const Ranges *r);

/* No value on the stack is ever large. */
bool ranges_all_small(const Ranges *r);

/* The cells of a tape. `bits` is the size of a cell that holds all numbers the program
 * stores there, so not in cells that are variables: 8, 16, 32 or 64 bits. If that is less
 * than 64 they are from low to high, with 0 in it, and the cells have a sign only if low
 * is below 0. */
typedef struct {
    int bits;
    int64_t low, high;
} Cells;
/* Those of the main tape, or of the tapes that threads have. */
const Cells *ranges_cells(const Ranges *r, bool thread);
/* Those that this operation uses. Each asks for its own, so that a tape may have parts of
 * different sizes some day. */
const Cells *ranges_cells_at(const Ranges *r, uint32_t at);
/* Cells of 16 bits take a little longer to store than those of 32. That pays off in a large
 * tape, for the cache, and in long loops that do many passes at once. This is for a program
 * without such a loop in its threads: it gives them cells of 32 bits if they use few of them,
 * unless those of the main tape are as small. It returns whether that changed something. */
bool ranges_widen(Ranges *r);
/* How many cells there are from the lowest to the highest one that this operation uses. */
int64_t ranges_span(const Ranges *r, uint32_t at);
/* With 64 bits, can they be numbers from 0 to 2^64 - 1 instead of a Val? */
bool ranges_words(const Ranges *r);

/* The cell that this operation uses can be a C variable instead: all operations
 * that ever get to it find MP there each time, as this one does, and each is a
 * g, an s or a ). *cell is its position. */
#define OWN_MOST 64 /* such cells */
bool ranges_own(const Ranges *r, uint32_t at, int64_t *cell);
/* The cells of its own tape that a thread stores in, if it runs this block. That is none
 * if *low is above *high. */
void ranges_stored_by(const Ranges *r, uint32_t block, int64_t *low, int64_t *high);
/* They have the numbers from 0 to ranges_owned - 1. */
int ranges_owned(const Ranges *r);
int64_t ranges_owned_cell(const Ranges *r, int n);
/* That can be so for the main program alone or for the threads alone. */
bool ranges_owned_by(const Ranges *r, int n, bool thread);
bool ranges_owned_at(const Ranges *r, int n, uint32_t at); /* the one that runs this loop */
/* Who runs this loop: 1 is the main program, 2 is a thread, and 3 is both. */
uint8_t ranges_run_by(const Ranges *r, uint32_t at);
/* It can get other values than small numbers. That is not so for the others, and
 * ranges_own is about those alone. */
bool ranges_owned_any(const Ranges *r, int n);
/* All of them are numbers from 0 to 2^64 - 1. */
bool ranges_owned_word(const Ranges *r, int n);
/* The number of the cell that this operation uses if it is such a variable, or -1. */
int ranges_owner(const Ranges *r, uint32_t at);
/* The name of the variable for such a cell, and the one that this operation uses,
 * or an empty one. */
typedef struct { char s[32]; } OwnName;
OwnName ranges_cell_name(int64_t cell);
OwnName ranges_name(const Ranges *r, uint32_t at);

/* The block that a call always calls, or 0 if there can be several. */
uint32_t ranges_target(const Ranges *r, uint32_t at);

/* The most nested calls that can be waiting when this block begins, or INT64_MAX if
 * that is not known. */
int64_t ranges_depth(const Ranges *r, uint32_t block);

#endif
