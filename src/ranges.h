/* What `ppmp build` can prove about the numbers in a program. */
#ifndef PPMP_RANGES_H
#define PPMP_RANGES_H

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
    FACT_ABOVE = 8,  /* / and %: the number to divide by is above 0 */
    FACT_NATURAL = 16, /* and the other one is not below 0 */
} Fact;

typedef struct Ranges Ranges;

/* `effect` has an entry for each block, from 1 on. */
Ranges *ranges_find(const Program *p, const BlockEffect *effect);
void ranges_free(Ranges *r);

bool ranges_fact(const Ranges *r, uint32_t at, Fact fact);

/* The operation finds MP in the window, if that has ranges_window cells from
 * cell 0 up. That is 0 if there is no need to make it larger. */
bool ranges_in_window(const Ranges *r, uint32_t at);
uint32_t ranges_window(const Ranges *r);

/* No value on the stack is ever large. */
bool ranges_all_small(const Ranges *r);

/* The size of a cell that holds all numbers the program stores: 8, 16, 32 or 64
 * bits. If that is less than 64 they are from *low to *high, with 0 in it, and
 * the cells have a sign only if *low is below 0. */
int ranges_cell_bits(const Ranges *r);
void ranges_cells(const Ranges *r, int64_t *low, int64_t *high);

/* The block that a call always calls, or 0 if there can be several. */
uint32_t ranges_target(const Ranges *r, uint32_t at);

#endif
