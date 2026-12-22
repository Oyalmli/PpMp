/* PPMP 2 runtime.
 *
 * Everything a running PPMP program needs: values, the tape, input and
 * output, the random generator and one function per operation. The
 * interpreter calls these functions, and `ppmp build` pastes the same source
 * into every compiled program, so both behave the same.
 *
 * The runtime core uses no stdio and no operating system calls. A host
 * supplies bytes with ppmp_feed and takes output through Rt.out_fn.
 */
#ifndef PPMP_H
#define PPMP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* `ppmp build` defines PPMP_FN as `static` so unused functions drop out. */
#ifndef PPMP_FN
#define PPMP_FN
#endif

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/* All runtime memory goes through these, so --max-memory can count it.
 * They never return NULL: running out calls the fatal hook instead. */
PPMP_FN void *ppmp_alloc(size_t size);
PPMP_FN void *ppmp_realloc(void *p, size_t old_size, size_t size);
PPMP_FN void ppmp_free(void *p, size_t size);
PPMP_FN size_t ppmp_mem_used(void);
PPMP_FN void ppmp_mem_set_limit(size_t bytes); /* 0 means no limit */

/* Called for errors that cannot be reported by returning, such as running
 * out of memory in the middle of a multiplication. It must not return. */
typedef void (*PpmpFatalFn)(const char *msg);
PPMP_FN void ppmp_set_fatal(PpmpFatalFn fn);
PPMP_FN void ppmp_fatal(const char *msg);

/* Asks an operation that takes long, such as multiplying two huge numbers,
 * to give up by calling the fatal hook. A signal handler can call this. */
PPMP_FN void ppmp_interrupt(bool on);
PPMP_FN void ppmp_poll(void); /* the long operations call this as they go */

/* ------------------------------------------------------------------ */
/* Values                                                              */
/* ------------------------------------------------------------------ */

/* A value is one 64-bit word. If the lowest bit is 1, the other 63 bits hold
 * a small signed integer. Otherwise the word is a pointer to a Big on the
 * heap. A number that fits in 63 bits is always stored small, so two values
 * are equal small numbers exactly when their words are equal. */
typedef uint64_t Val;

typedef struct Big {
    uint32_t refs; /* how many stack slots and cells hold this value */
    uint32_t len;  /* limbs in use; the top one is never 0 */
    uint32_t cap;  /* limbs allocated */
    uint32_t neg;  /* 1 if negative */
    uint32_t d[];  /* magnitude, lowest limb first */
} Big;

#define VAL_SMALL_MAX ((int64_t)0x3fffffffffffffff)
#define VAL_SMALL_MIN (-VAL_SMALL_MAX - 1)
#define VAL_ZERO ((Val)1)
#define VAL_ONE ((Val)3)

PPMP_FN void ppmp_big_free(Big *b);

static inline bool val_is_small(Val v) { return (v & 1) != 0; }
static inline int64_t val_small(Val v) { return (int64_t)v >> 1; }
static inline Val val_of_small(int64_t n) { return ((uint64_t)n << 1) | 1; }
static inline Big *val_big(Val v) { return (Big *)(uintptr_t)v; }
static inline bool val_is_zero(Val v) { return v == VAL_ZERO; }
static inline bool val_is_neg(Val v) {
    return val_is_small(v) ? (int64_t)v < 0 : val_big(v)->neg != 0;
}
/* One more place holds the value. */
static inline Val val_keep(Val v) {
    if (!val_is_small(v)) val_big(v)->refs++;
    return v;
}
/* One place less holds the value. */
static inline void val_drop(Val v) {
    if (!val_is_small(v)) {
        Big *b = val_big(v);
        if (--b->refs == 0) ppmp_big_free(b);
    }
}

/* The functions below borrow their arguments and return a new value that the
 * caller owns. */
PPMP_FN Val val_from_i64(int64_t n);
PPMP_FN Val val_from_u64(uint64_t n);
PPMP_FN bool val_to_i64(Val v, int64_t *out); /* false if it does not fit */

PPMP_FN Val val_add(Val a, Val b);
PPMP_FN Val val_sub(Val a, Val b);
PPMP_FN Val val_mul(Val a, Val b);
/* Floor division. b must not be 0. q or r may be NULL. */
PPMP_FN void val_divmod(Val a, Val b, Val *q, Val *r);
PPMP_FN Val val_neg(Val a);
PPMP_FN Val val_xor(Val a, Val b);
PPMP_FN int val_cmp(Val a, Val b); /* -1, 0 or 1 */
PPMP_FN bool val_eq(Val a, Val b);
PPMP_FN uint64_t val_bit_len(Val v); /* bits in the magnitude */

/* Decimal. val_to_dec returns a buffer of *len digits (no sign) that the
 * caller frees with ppmp_free(p, *cap). */
PPMP_FN char *val_to_dec(Val v, size_t *len, size_t *cap);
PPMP_FN Val val_from_dec(const char *digits, size_t n, bool neg);
/* Hexadecimal with a 0x prefix and a leading - for negative numbers, as the
 * trace wants it. Same ownership as val_to_dec. */
PPMP_FN char *val_to_hex(Val v, size_t *len, size_t *cap);

/* Text: a non-negative value read as bytes, first byte in the lowest digit.
 * The arguments must not be negative. */
PPMP_FN uint64_t val_text_len(Val t);
PPMP_FN uint8_t val_text_byte(Val t, uint64_t i);
PPMP_FN Val val_from_bytes(const uint8_t *p, size_t n);
PPMP_FN void val_text_copy(Val t, uint8_t *out, uint64_t from, size_t n);
PPMP_FN Val val_text_sub(Val t, uint64_t from, uint64_t count);
PPMP_FN Val val_text_join(Val t, Val u);
PPMP_FN Val val_text_prepend(Val rest, uint8_t c);

/* Draws a number from 0 to n-1 with SplitMix64. n must be at least 1. */
PPMP_FN Val val_random(uint64_t *state, Val n);

/* ------------------------------------------------------------------ */
/* Tape                                                                */
/* ------------------------------------------------------------------ */

#define PPMP_PAGE_BITS 9
#define PPMP_PAGE_CELLS (1 << PPMP_PAGE_BITS) /* 512 */

typedef struct Page {
    int64_t index; /* cell position >> PPMP_PAGE_BITS */
    uint32_t used; /* cells that are not 0 */
    Val cell[PPMP_PAGE_CELLS];
} Page;

/* Pages live in a hash table keyed by page index. A page exists only while
 * one of its cells is not 0, except for one empty page that is kept so that
 * stepping back and forth over a page edge does not allocate every time. */
typedef struct Tape {
    Page **slots;
    size_t nslots; /* a power of two, or 0 */
    size_t count;  /* pages in the table */
    Page *last;    /* the page used most recently, or NULL */
    Page *empty;   /* the one empty page that is kept, or NULL */
} Tape;

PPMP_FN void tape_init(Tape *t);
PPMP_FN void tape_free(Tape *t);
PPMP_FN Val tape_get(Tape *t, int64_t pos);         /* borrowed */
PPMP_FN void tape_set(Tape *t, int64_t pos, Val v); /* takes v */
PPMP_FN void tape_clear(Tape *t, int64_t first, int64_t last);
PPMP_FN void tape_copy(Tape *dst, const Tape *src); /* dst is uninitialised */

/* ------------------------------------------------------------------ */
/* Runtime state                                                       */
/* ------------------------------------------------------------------ */

enum {
    PPMP_OK = 0,
    PPMP_ERROR = 1, /* Rt.err holds the message */
    PPMP_WAIT = 2   /* more input is needed; feed it and run the op again */
};

#define PPMP_MAX_DEPTH 100000 /* nested calls */
#define PPMP_OUT_CAP 65536

typedef struct PpmpBuf {
    uint8_t *p;
    size_t len, cap;
} PpmpBuf;

PPMP_FN void ppmp_buf_add(PpmpBuf *b, const void *p, size_t n);
PPMP_FN void ppmp_buf_free(PpmpBuf *b);

typedef struct Rt {
    Val *stack;
    size_t sp, cap;

    Tape tape;
    int64_t mp;

    uint64_t rng;   /* SplitMix64 state */
    uint32_t depth; /* nested calls */

    /* Input: bytes in[in_pos..in_len) have not been read yet. */
    uint8_t *in;
    size_t in_pos, in_len, in_cap;
    size_t in_scan; /* bytes after in_pos already searched for a newline */
    bool in_eof;    /* the host has no more input */

    /* Output is collected here and handed to out_fn by ppmp_flush. */
    uint8_t *out;
    size_t out_len;
    void (*out_fn)(void *ctx, const uint8_t *p, size_t n);
    void *out_ctx;
    PpmpBuf *tee; /* if set, also gets a copy of every byte written */

    /* What the last `x` cleared, for the trace. */
    bool cleared;
    int64_t clear_first, clear_last;

    const char *err;
    char errbuf[96];
    uint32_t at; /* the operation running, for error positions */
} Rt;

PPMP_FN void ppmp_init(Rt *rt, uint64_t seed);
PPMP_FN void ppmp_destroy(Rt *rt);
PPMP_FN int ppmp_fail(Rt *rt, const char *msg); /* returns PPMP_ERROR */

PPMP_FN void ppmp_feed(Rt *rt, const uint8_t *p, size_t n);
PPMP_FN void ppmp_feed_eof(Rt *rt);
PPMP_FN void ppmp_out(Rt *rt, const uint8_t *p, size_t n);
PPMP_FN void ppmp_flush(Rt *rt);

/* ------------------------------------------------------------------ */
/* Operations                                                          */
/* ------------------------------------------------------------------ */

/* Each returns PPMP_OK or PPMP_ERROR; the four that read can also return
 * PPMP_WAIT. An operation that fails or waits leaves the stack, the tape and
 * the input as they were. */
PPMP_FN int ppmp_push(Rt *rt, Val v); /* takes v */

PPMP_FN int ppmp_add(Rt *rt);     /* + */
PPMP_FN int ppmp_sub(Rt *rt);     /* - */
PPMP_FN int ppmp_mul(Rt *rt);     /* * */
PPMP_FN int ppmp_div(Rt *rt);     /* / */
PPMP_FN int ppmp_mod(Rt *rt);     /* % */
PPMP_FN int ppmp_negate(Rt *rt);  /* _ */
PPMP_FN int ppmp_xor(Rt *rt);     /* ~ */
PPMP_FN int ppmp_equal(Rt *rt);   /* = */
PPMP_FN int ppmp_less(Rt *rt);    /* < */
PPMP_FN int ppmp_greater(Rt *rt); /* > */
PPMP_FN int ppmp_not(Rt *rt);     /* ! */
PPMP_FN int ppmp_random(Rt *rt);  /* u */

PPMP_FN int ppmp_dup(Rt *rt);  /* : */
PPMP_FN int ppmp_drop(Rt *rt); /* $ */
PPMP_FN int ppmp_swap(Rt *rt); /* z */
PPMP_FN int ppmp_over(Rt *rt); /* o */
PPMP_FN int ppmp_rot(Rt *rt);  /* r */

PPMP_FN int ppmp_get(Rt *rt);       /* g */
PPMP_FN int ppmp_set(Rt *rt);       /* s */
PPMP_FN int ppmp_clear(Rt *rt);     /* x */
PPMP_FN int ppmp_where(Rt *rt);     /* m */
PPMP_FN int ppmp_goto(Rt *rt);      /* t */
PPMP_FN int ppmp_up(Rt *rt);        /* ^ */
PPMP_FN int ppmp_down(Rt *rt);      /* v */
PPMP_FN int ppmp_move(Rt *rt);      /* j */
PPMP_FN int ppmp_move_cell(Rt *rt); /* J */

PPMP_FN int ppmp_join(Rt *rt);    /* & */
PPMP_FN int ppmp_length(Rt *rt);  /* l */
PPMP_FN int ppmp_to_int(Rt *rt);  /* i */
PPMP_FN int ppmp_split(Rt *rt);   /* k */
PPMP_FN int ppmp_cut(Rt *rt);     /* h */
PPMP_FN int ppmp_first(Rt *rt);   /* b */
PPMP_FN int ppmp_prepend(Rt *rt); /* a */

PPMP_FN int ppmp_write(Rt *rt);      /* w */
PPMP_FN int ppmp_write_cell(Rt *rt); /* W */
PPMP_FN int ppmp_print(Rt *rt);      /* p */
PPMP_FN int ppmp_print_cell(Rt *rt); /* P */
PPMP_FN int ppmp_fixed(Rt *rt);      /* f */
PPMP_FN int ppmp_line(Rt *rt);       /* c */
PPMP_FN int ppmp_line_cell(Rt *rt);  /* C */
PPMP_FN int ppmp_number(Rt *rt);     /* n */
PPMP_FN int ppmp_number_cell(Rt *rt); /* N */

/* Control flow. The callers own PP and the return positions; these do the
 * part that touches the value stack. *target is the block to call, or 0 for
 * none. A number is checked to be a block only when it is about to be called.
 *
 * `tail` says that the call is the last operation of its block. Such a call
 * has nothing to return to, so it replaces the running block instead of
 * nesting inside it and does not count towards the depth. For any other call
 * that is made, depth goes up by one and the caller runs ppmp_leave when the
 * block returns. */
PPMP_FN int ppmp_call(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target);    /* @ */
PPMP_FN int ppmp_if(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target);      /* ? */
PPMP_FN int ppmp_if_else(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target); /* ; */
PPMP_FN int ppmp_loop_test(Rt *rt, bool *again);                                 /* ] */
PPMP_FN bool ppmp_cell_test(Rt *rt);                                             /* ) */
static inline void ppmp_leave(Rt *rt) { rt->depth--; }

#endif
