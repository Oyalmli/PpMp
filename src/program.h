/* A parsed PPMP program: the list of operations the interpreter runs and
 * the compiler translates. */
#ifndef PPMP_PROGRAM_H
#define PPMP_PROGRAM_H

#include "rt/ppmp.h"

typedef enum {
    OP_PUSH, /* a number or text; arg is the index of the literal */

    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_NEG,
    OP_AND, OP_OR, OP_XOR,
    OP_EQ, OP_LT, OP_GT, OP_NOT,
    OP_RAND,

    OP_DUP, OP_DROP, OP_SWAP, OP_OVER, OP_ROT,

    OP_GET, OP_SET, OP_CLEAR, OP_WHERE, OP_GOTO, OP_UP, OP_DOWN, OP_MOVE,
    OP_MOVE_CELL,

    OP_MAP_GET, OP_MAP_SET, OP_MAP_ADD,

    OP_MAIN_GET, OP_MAIN_SET, OP_MAIN_ADD, /* R K D  the main tape */

    OP_BLOCK,     /* {  arg is the block number */
    OP_RETURN,    /* }  arg is the block number */
    OP_CALL,      /* @ */
    OP_IF,        /* ? */
    OP_IF_ELSE,   /* ; */
    OP_LOOP,      /* [  arg is the index of the matching ] */
    OP_LOOP_END,  /* ]  arg is the index of the matching [ */
    OP_MLOOP,     /* (  arg is the index of the matching ) */
    OP_MLOOP_END, /* )  arg is the index of the matching ( */

    OP_JOIN, OP_LENGTH, OP_TO_INT, OP_SPLIT, OP_CUT, OP_FIRST, OP_PREPEND,

    OP_WRITE, OP_WRITE_CELL, OP_PRINT, OP_PRINT_CELL, OP_FIXED,
    OP_LINE, OP_LINE_CELL, OP_NUMBER, OP_NUMBER_CELL,
    OP_SYSTEM,    /* I  arg is what it takes and leaves, see op_pops */

    OP_THREADS,   /* T  arg is the number of the block right before it */

    OP_KINDS
} OpKind;

typedef struct OpInfo {
    char ch;        /* the character in source, or 0 for OP_PUSH */
    uint8_t pops;   /* values taken off the stack */
    uint8_t pushes; /* values left on it */
    const char *stack; /* the stack effect as the specification writes it */
    const char *help;  /* what the operation does */
} OpInfo;

extern const OpInfo op_info[OP_KINDS];

typedef struct Op {
    uint8_t kind;
    uint32_t arg;
    uint32_t line, col;  /* position in the source, both from 1 */
    uint32_t start, len; /* the bytes of the source it was read from */
} Op;

/* How many values an operation takes off the stack and leaves on it. For `I` that
 * depends on the text before it. */
static inline unsigned op_pops(const Op *op) { return op->kind == OP_SYSTEM ? op->arg & 255 : op_info[op->kind].pops; }
static inline unsigned op_pushes(const Op *op) { return op->kind == OP_SYSTEM ? op->arg >> 8 : op_info[op->kind].pushes; }

typedef struct Block {
    uint32_t open, close; /* indexes of its { and } */
} Block;

/* A function, as in `'gcd{ ... }`, is a block with a name. `'gcd` pushes the number of
 * the block and calls it, so it takes an OP_PUSH and an OP_CALL. */
typedef struct Function {
    const char *text; /* in the source, without the ' */
    uint32_t len, block, line, col;
} Function;

typedef struct Program {
    char *file; /* the name used in messages */
    char *src;
    size_t src_len;
    Op *ops;
    uint32_t nops, ops_cap;
    Val *lits;
    uint32_t nlits, lits_cap;
    Block *blocks; /* block n is blocks[n - 1] */
    uint32_t nblocks, blocks_cap;
    Function *names; /* in the order of the source */
    uint32_t nnames, names_cap;
    uint32_t *uses; /* the operations that push the number of a function */
    uint32_t nuses, uses_cap;
} Program;

typedef struct Diag {
    uint32_t line, col;
    char msg[160];
    bool unfinished; /* a bracket or text is still open at the end */
} Diag;

/* Parses src into p. Returns false and fills in err for a compile error. */
bool program_parse(Program *p, const char *file, const char *src, size_t len,
                   Diag *err);

/* The same for a program that may also call the functions in `known`. Its `uses` are
 * then only those of its own. */
bool program_parse_after(Program *p, const Function *known, uint32_t nknown, const char *file,
                         const char *src, size_t len, Diag *err);
void program_free(Program *p);

bool program_uses(const Program *p, OpKind kind);
/* What the `I` at this operation calls. */
PpmpSystem program_system(const Program *p, uint32_t at);
/* Does it call something that makes or waits for other processes, or becomes another one? */
bool program_forks(const Program *p);

/* True if the operation g at index `at` reads a cell that the program sets
 * before anything else can look at it, as in `g "x" & s`. */
bool cell_is_replaced(const Program *p, uint32_t at);

#endif
