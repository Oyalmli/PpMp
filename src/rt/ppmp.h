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

/* `ppmp build` defines PPMP_FN as `static` so unused functions drop out. Or it
 * defines PPMP_APART: then the runtime was compiled beforehand, and a program has
 * the heads of its functions only. PPMP_IN is for those that it has inside even
 * then, since they are faster there. */
#ifndef PPMP_FN
#define PPMP_FN
#endif
/* 1 for a compiled program that runs threads. */
#ifndef PPMP_THREADS
#define PPMP_THREADS 0
#endif
#ifdef PPMP_APART
#define PPMP_IN static __attribute__((unused))
#else
#define PPMP_IN PPMP_FN
#endif

/* PPMP_HOT is for the short common paths, which belong right in the program,
 * and PPMP_RARE for what they call when something else is needed. Left to
 * itself a compiler may well do the opposite. */
#define PPMP_HOT static inline __attribute__((always_inline))
#define PPMP_RARE __attribute__((noinline, cold)) PPMP_FN
/* A function that is called rarely can leave most registers as they are, so that fast code
 * around the call does not have to keep its values elsewhere. */
#if defined(__has_attribute) && (defined(__aarch64__) || defined(__x86_64__))
#if __has_attribute(preserve_most)
#define PPMP_KEEPS __attribute__((preserve_most))
#endif
#endif
#ifndef PPMP_KEEPS
#define PPMP_KEEPS
#endif
/* For operations that compiled programs have only where they look rarely used.
 * Put right there they would be made small instead of fast. */
#define PPMP_LONG __attribute__((noinline)) PPMP_FN

/* Most values are small numbers. This tells the compiler to put the code for
 * them in one straight line and the rest out of the way. The rest is not rare
 * enough in programs that work on text to call it cold. */
#ifdef __has_builtin
#if __has_builtin(__builtin_expect_with_probability)
#define PPMP_USUAL(x) __builtin_expect_with_probability((x), 1, 0.8)
#endif
#endif
#ifndef PPMP_USUAL
#define PPMP_USUAL(x) __builtin_expect((x), 1)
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

/* A range of addresses that takes no memory until it is written to, and reads
 * as zeros, or NULL. What is used of it is counted by hand. */
PPMP_FN void *ppmp_reserve(size_t size);
PPMP_FN void ppmp_unreserve(void *p, size_t size);
PPMP_FN void ppmp_reserve_reset(void *p, size_t size); /* back to unused zeros */
PPMP_FN void ppmp_mem_count(size_t old_size, size_t size);
/* Is so much memory a small part of what is left under the limit? */
PPMP_FN bool ppmp_mem_plenty(size_t size);

/* For what all threads of a compiled program share, see threads.c. */
#if PPMP_THREADS
PPMP_FN void ppmp_lock(void);
PPMP_FN void ppmp_unlock(void);
PPMP_FN void ppmp_fork(bool before, bool child);
PPMP_FN void ppmp_mem_share(void);
PPMP_FN void ppmp_mem_give_back(void);
PPMP_FN void ppmp_mem_drop(void);
PPMP_FN void ppmp_mem_unshare(void);
#else
PPMP_HOT void ppmp_lock(void) {}
PPMP_HOT void ppmp_unlock(void) {}
#endif

/* Called for errors that cannot be reported by returning, such as running
 * out of memory in the middle of a multiplication. It must not return. */
typedef void (*PpmpFatalFn)(const char *msg);
PPMP_FN void ppmp_set_fatal(PpmpFatalFn fn);
PPMP_FN void ppmp_fatal(const char *msg);

/* Asks an operation that takes long, such as multiplying two huge numbers,
 * to give up by calling the fatal hook. A signal handler can call this. */
PPMP_FN void ppmp_interrupt(bool on);
PPMP_FN void ppmp_poll(void); /* the long operations call this as they go */
PPMP_FN void ppmp_poll_most(uint64_t n); /* and that so often at most, then it is fatal. 0 is no limit */

/* r = a * b, for numbers of an and bn 64-bit limbs, lowest first. It is the fastest
 * way for very long ones, but takes up to 12 times the memory of r. See ntt.c. */
PPMP_FN void ntt_mul(void *r, const void *a, uint32_t an, const void *b, uint32_t bn);

/* ------------------------------------------------------------------ */
/* Values                                                              */
/* ------------------------------------------------------------------ */

/* A value is one 64-bit word. If the lowest bit is 0, the other 63 bits hold
 * a small signed integer, so the word of n is 2n and a word of zeros is 0.
 * Otherwise the word is a pointer to a Big on the heap, plus 1. A number that
 * fits in 63 bits is always stored small, so two values are equal small
 * numbers exactly when their words are equal. */
typedef uint64_t Val;

typedef struct Big {
    uint32_t refs;     /* how many stack slots and cells hold this value */
    uint32_t len;      /* 64-bit limbs in use; the top one is never 0 */
    uint32_t cap : 31; /* limbs allocated */
    uint32_t neg : 1;  /* 1 if negative */
    uint32_t start;    /* bytes in d before the magnitude */
    uint64_t d[];      /* magnitude, lowest limb first */
} Big;

#define VAL_SMALL_MAX ((int64_t)0x3fffffffffffffff)
#define VAL_SMALL_MIN (-VAL_SMALL_MAX - 1)
#define VAL_ZERO ((Val)0)
#define VAL_ONE ((Val)2)

__attribute__((noinline)) PPMP_KEEPS PPMP_FN void ppmp_big_free(Big *b);

PPMP_HOT bool val_is_small(Val v) { return (v & 1) == 0; }
PPMP_HOT int64_t val_small(Val v) { return (int64_t)v >> 1; }
PPMP_HOT Val val_of_small(int64_t n) { return (uint64_t)n << 1; }
PPMP_HOT Big *val_big(Val v) { return (Big *)(uintptr_t)(v - 1); }
PPMP_HOT Val val_of_big(const Big *b) { return (Val)(uintptr_t)b + 1; }
PPMP_HOT bool val_is_zero(Val v) { return v == VAL_ZERO; }
PPMP_HOT bool val_is_neg(Val v) {
    return val_is_small(v) ? (int64_t)v < 0 : val_big(v)->neg != 0;
}
/* One more place holds the value. */
PPMP_HOT Val val_keep(Val v) {
    if (!PPMP_USUAL(val_is_small(v))) val_big(v)->refs++;
    return v;
}
/* One place less holds the value. */
PPMP_HOT void val_drop(Val v) {
    if (!PPMP_USUAL(val_is_small(v))) {
        Big *b = val_big(v);
        if (--b->refs == 0) ppmp_big_free(b);
    }
}

PPMP_FN Val val_from_i64(int64_t n);
PPMP_FN Val val_from_u64(uint64_t n);
PPMP_FN bool val_to_i64(Val v, int64_t *out); /* false if it does not fit */

/* These take their arguments, so that a large one can become the result if
 * nothing else holds it. */
__attribute__((noinline)) PPMP_FN Val val_add(Val a, Val b);
__attribute__((noinline)) PPMP_FN Val val_sub(Val a, Val b);
__attribute__((noinline)) PPMP_FN Val val_mul(Val a, Val b);
__attribute__((noinline)) PPMP_FN Val val_div(Val a, Val b); /* floor division; b must not be 0 */
__attribute__((noinline)) PPMP_FN Val val_mod(Val a, Val b);
PPMP_FN Val val_neg(Val a);
enum { BITS_AND, BITS_OR, BITS_XOR };
__attribute__((noinline)) PPMP_FN Val val_bits(Val a, Val b, int op);
PPMP_FN Val val_and(Val a, Val b);
PPMP_FN Val val_or(Val a, Val b);
PPMP_FN Val val_xor(Val a, Val b);
/* a * b modulo m for small values, where m is not 0. With `const`, which says
 * that it touches no memory, a C compiler can keep more in registers. */
__attribute__((noinline, cold, const)) PPMP_FN Val val_small_mul_mod(Val a, Val b, Val m);

/* These borrow them. */
PPMP_FN int val_cmp(Val a, Val b); /* -1, 0 or 1 */
PPMP_FN bool val_eq(Val a, Val b);
PPMP_FN uint64_t val_bit_len(Val v); /* bits in the magnitude */

/* Decimal. val_to_dec returns a buffer of *len digits (no sign) that the
 * caller frees with ppmp_free(p, *cap). */
PPMP_FN char *val_to_dec(Val v, size_t *len, size_t *cap);
PPMP_FN Val val_from_dec(const char *digits, size_t n, bool neg);
PPMP_FN uint64_t val_hash(Val v); /* of a large number */
/* Hexadecimal with a 0x prefix and a leading - for negative numbers, as the
 * trace wants it. Same ownership as val_to_dec. */
PPMP_FN char *val_to_hex(Val v, size_t *len, size_t *cap);

/* Text: a non-negative value read as bytes, first byte in the lowest digit.
 * The arguments must not be negative. */
/* The bytes themselves, val_text_len of them. A small text is put in *word. */
PPMP_HOT const uint8_t *val_text_bytes(Val t, uint64_t *word) {
    if (!val_is_small(t)) return (const uint8_t *)val_big(t)->d + val_big(t)->start;
    *word = (uint64_t)val_small(t);
    return (const uint8_t *)word;
}
PPMP_FN uint64_t val_text_len(Val t);
PPMP_FN uint8_t val_text_byte(Val t, uint64_t i);
PPMP_FN Val val_from_bytes(const uint8_t *p, size_t n);
PPMP_FN void val_text_copy(Val t, uint8_t *out, uint64_t from, size_t n);
PPMP_FN uint64_t val_text_find(Val t, uint64_t n, uint8_t c);

/* These take the texts. */
__attribute__((noinline)) PPMP_FN Val val_text_split(Val t, uint64_t at, uint64_t skip, Val *rest);
__attribute__((noinline)) PPMP_FN uint8_t val_text_first(Val *t);
__attribute__((noinline)) PPMP_FN Val val_text_join(Val t, Val u);
__attribute__((noinline)) PPMP_FN Val val_text_prepend(Val rest, uint8_t c);

/* Draws a number from 0 to n-1 with SplitMix64. n must be at least 1. */
/* 64 random bits. This is splitmix64. */
PPMP_HOT uint64_t ppmp_draw(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
PPMP_FN Val val_random(uint64_t *state, Val n);
/* Threads have random numbers of their own. A `T` takes one from the program that starts
 * them, and makes the state of each from that and its number. */
PPMP_FN uint64_t ppmp_threads_seed(uint64_t *state);
PPMP_FN uint64_t ppmp_thread_rng(uint64_t seed, int64_t thread);

/* ------------------------------------------------------------------ */
/* Tape                                                                */
/* ------------------------------------------------------------------ */

#define PPMP_PAGE_BITS 5
#define PPMP_PAGE_CELLS (1 << PPMP_PAGE_BITS) /* 32 */

typedef struct Page {
    int64_t index; /* cell position >> PPMP_PAGE_BITS */
    Val cell[PPMP_PAGE_CELLS];
} Page;

PPMP_FN Page *page_new(int64_t index);
PPMP_FN int page_bits(int64_t index);
PPMP_FN Page *page_copy(const Page *p);
PPMP_FN void page_clear(Page *p, int64_t first, int64_t last);
PPMP_FN uint32_t page_used(const Page *p);

/* Some cells in a row, for going through the tape. */
typedef struct Row {
    int64_t first;
    int count;
    Val *cell;
} Row;
PPMP_FN Row page_row(Page *p);

/* The cells that lie far from cell 0, in a hash table. See far.c. */
typedef struct Cell {
    int64_t pos;
    Val v;
} Cell;
typedef struct Recent {
    int64_t first;
    Val *cell;
} Recent;
typedef struct Far {
    Cell *slots;
    uint64_t *tags; /* a byte for each slot, 8 slots in each number */
    Recent *recent; /* some pages that were used not long ago */
    size_t nslots; /* a power of two, or 0 */
    size_t used;   /* slots that hold something, 0 included */
    size_t npages; /* the slots that hold a page */
    size_t zeroed; /* cells set to 0 since the last look for empty pages */
    size_t sizes[64]; /* about how many stretches have an index of so many bits */
    size_t steps;  /* groups passed by when adding cells, since the last rebuild */
    uint64_t mix;  /* for the hash, and shift is 64 - log2(nslots / 8) */
    int shift;
    /* The cells used most recently: a page, a lone cell or nothing. The next
     * access is often to one of them, such as storing what was just read. */
    uint64_t nlast;
    int64_t last;
    Val *last_cell;
} Far; /* all 0 is an empty one */

__attribute__((noinline)) PPMP_IN Val far_get(Far *f, int64_t pos); /* borrowed */
PPMP_IN void far_set(Far *f, int64_t pos, Val v); /* takes v */
PPMP_FN void far_clear(Far *f, int64_t first, int64_t last);
PPMP_FN void far_free(Far *f);
PPMP_FN void far_copy(Far *dst, const Far *src); /* dst is uninitialised */
/* Goes through the cells in no special order: start with *at = 0 and call it
 * until it returns false. A row may have zeros in it. */
PPMP_FN bool far_next(const Far *f, size_t *at, Row *row);

/* The cells around cell 0 lie in one long row, the window, so that finding one
 * takes a comparison and nothing else. The row is a range of addresses that is
 * reserved once, much longer than most programs need. The system only gives it
 * memory where it is used, and that memory starts as zeros, which are cells of
 * 0. So the window never moves and growing it is just a higher limit.
 *
 * All other cells are in far. A cell is there only if it is outside the window.
 *
 * In a compiled program the cells of the window can be smaller than a Val, if it
 * is sure that no cell ever holds a number that does not fit. PPMP_CELL_BITS says
 * how large they are, and PPMP_CELL_SIGN whether some may be below 0. A cell then
 * holds the low bits of its Val.
 *
 * With 64 bits and a sign, that is PPMP_WORDS, a cell is not a Val but a number from 0
 * to 2^64 - 1, and the program is sure that no cell ever gets another one. A Val for one
 * that is not small is only made when an operation asks for it.
 *
 * A program with threads defines PPMP_CELLS_APART instead. Then every tape has a kind of
 * cell of its own, in Tape.cells, and the runtime looks there. The functions of the
 * program know which tape they run on, so for them it is a constant, see regs.h.
 *
 * A tape has no window until tape_use_window. Snapshots of a session need
 * many tapes that can be copied, and WebAssembly cannot reserve addresses, so
 * those keep all cells in far. */
enum { CELLS_VAL, CELLS_WORD, CELLS_U32, CELLS_I32, CELLS_U16, CELLS_I16, CELLS_U8, CELLS_I8 };
#define CELLS_KIND(bits, sign) (((bits) == 64 ? 0 : (bits) == 32 ? 2 : (bits) == 16 ? 4 : 6) + (sign))
#define CELLS_SHIFT(kind) (3 - (kind) / 2) /* such a cell has 1 << that many bytes */
#ifdef PPMP_CELLS_APART
#define PPMP_WORDS 0
#define CELLS_OF(t) ((t)->cells)
#else
#ifndef PPMP_CELL_BITS
#define PPMP_CELL_BITS 64
#endif
#ifndef PPMP_CELL_SIGN
#define PPMP_CELL_SIGN 0
#endif
#define PPMP_WORDS (PPMP_CELL_BITS == 64 && PPMP_CELL_SIGN)
#define CELLS_HERE CELLS_KIND(PPMP_CELL_BITS, PPMP_CELL_SIGN)
#define CELLS_OF(t) CELLS_HERE
#if PPMP_CELL_BITS == 64
typedef uint64_t Near; /* what is in a cell */
#else
#define PPMP_NEAR_(bits, sign) PPMP_NEAR_##sign(bits)
#define PPMP_NEAR_0(bits) uint##bits##_t
#define PPMP_NEAR_1(bits) int##bits##_t
#define PPMP_NEAR(bits, sign) PPMP_NEAR_(bits, sign)
typedef PPMP_NEAR(PPMP_CELL_BITS, PPMP_CELL_SIGN) Near;
#endif
#endif

/* Reads and writes a cell. `kind` is a constant in most places, and then this is one
 * instruction. */
#ifdef PPMP_CELLS_APART
#define CELLS_EACH(kind, DO)  \
    switch (kind) {           \
    case CELLS_U32: DO(uint32_t) \
    case CELLS_I32: DO(int32_t)  \
    case CELLS_U16: DO(uint16_t) \
    case CELLS_I16: DO(int16_t)  \
    case CELLS_U8: DO(uint8_t)   \
    case CELLS_I8: DO(int8_t)    \
    default: DO(uint64_t)     \
    }
#else
#define CELLS_EACH(kind, DO) (void)(kind); DO(Near)
#endif
PPMP_HOT uint64_t cell_load(const void *cell0, int64_t pos, int kind) {
#define DO(type) return (uint64_t)(int64_t)((const type *)cell0)[pos];
    CELLS_EACH(kind, DO)
#undef DO
}
PPMP_HOT void cell_store(void *cell0, int64_t pos, uint64_t near, int kind) {
#define DO(type) ((type *)cell0)[pos] = (type)near; return;
    CELLS_EACH(kind, DO)
#undef DO
}
#if PPMP_THREADS
/* Adds v to a cell that others may add to as well. Both are small, and so is the sum. */
PPMP_HOT void cell_add(void *cell0, int64_t pos, Val v, int kind) {
#define DO(type) __atomic_fetch_add((type *)cell0 + pos, (type)v, __ATOMIC_RELAXED); return;
    CELLS_EACH(kind, DO)
#undef DO
}
#endif
/* What a cell of that kind still has of it. */
PPMP_HOT uint64_t cell_cut(uint64_t near, int kind) {
#define DO(type) return (uint64_t)(int64_t)(type)near;
    CELLS_EACH(kind, DO)
#undef DO
}

#if PPMP_WORDS
PPMP_FN Val tape_word(uint64_t word); /* borrowed from the tape, until it has given a few more */
PPMP_FN uint64_t tape_word_of(Val v); /* takes v, which is not small */
PPMP_HOT Val near_val(uint64_t c) { return __builtin_expect(c >> 62 == 0, 1) ? val_of_small((int64_t)c) : tape_word(c); }
/* The same for a small number. */
PPMP_HOT Val near_small(uint64_t c) { return val_of_small((int64_t)c); }
PPMP_HOT uint64_t near_of_small(Val v, int kind) { return (void)kind, v >> 1; }
PPMP_HOT uint64_t near_of(Val v, int kind) { return val_is_small(v) ? near_of_small(v, kind) : tape_word_of(v); } /* takes v */
/* Is v one that such a cell can hold? */
#define NEAR_FITS(v, kind) ((int64_t)(v) >= 0)
#else
PPMP_HOT Val near_val(uint64_t c) { return c; }
#define near_small near_val
#define near_of_small near_of
PPMP_HOT uint64_t near_of(Val v, int kind) {
#ifdef PPMP_CHECK
    if (cell_cut(v, kind) != v) __builtin_trap();
#else
    /* So a C compiler that still has v when the cell is read can go on with it. */
    if (cell_cut(v, kind) != v) __builtin_unreachable();
#endif
    return v;
}
#define NEAR_FITS(v, kind) (cell_cut(v, kind) == (v))
#endif

typedef struct Tape {
    void *cell0;    /* the place of cell 0, or NULL if nothing is reserved */
    /* The window holds nnear cells from -PPMP_BELOW on. 32 bits are enough, and
     * tell the compiler that storing a Val does not change it. */
    uint32_t nnear;
    uint32_t nmax;  /* what nnear may become; 0 for a tape without a window */
    uint32_t nheld; /* the cells that memory is counted for, at least nnear */
    uint32_t nleast; /* nnear does not get below this again */
    bool stays;      /* it never gets smaller at all */
    uint32_t tries, wait; /* see tape_reach */
    bool big;       /* some cell of the window may hold a large value */
#ifdef PPMP_CELLS_APART
    uint8_t cells;  /* their kind, such as CELLS_U8 */
#endif

    Far far;
} Tape;
#define PPMP_BELOW 16384 /* cells below cell 0 that are in the window */
#define PPMP_SURE 4096 /* and a window of so many above it is there if a program needs it */
#define PPMP_ABOVE (1u << 17) /* cells above it that may always be in it */
/* A compiled program can open a window of up to this many cells without knowing
 * how many of them it will use. That takes no memory until they are used, but a
 * page for each cell if they are far apart, so 16 MB in the worst case. */
#define PPMP_WORTH (1u << 21)
/* One that has all cells of most programs that nobody knows the cells of. It costs up to 32 MB
 * and a millisecond, if every page of it gets used. */
#define PPMP_ROOM (1u << 22)

PPMP_FN void tape_init(Tape *t);
PPMP_FN void tape_free(Tape *t);
PPMP_FN void tape_use_window(Tape *t, int kind); /* right after tape_init. The kind counts only with PPMP_CELLS_APART */
/* Makes the window long enough for this many cells from cell 0 up, for good.
 * Returns false if that takes too much of the memory limit. */
PPMP_FN bool tape_open(Tape *t, uint32_t cells);
__attribute__((noinline)) PPMP_IN void tape_set_far(Tape *t, int64_t pos, Val v);

PPMP_HOT bool tape_in_window(const Tape *t, int64_t pos) {
    return __builtin_expect((uint64_t)pos + PPMP_BELOW < t->nnear, 1);
}
/* Some cells of a compiled program are C variables, so nothing may look for them
 * on the tape. Only sweeps do now and then, for an if that is not taken, and leave
 * out what they find. They use tape_look and tape_put. */
#ifdef PPMP_OWNED
#if PPMP_THREADS
PPMP_FN bool ppmp_is_worker(void);
#endif
#define PPMP_ON_TAPE(first, last) do { if (PPMP_OWNED(first, last)) __builtin_trap(); } while (0)
#else
#define PPMP_ON_TAPE(first, last) ((void)0)
#endif
/* These are for a tape with this kind of cell. Without the _as they find that out. */
#define tape_look(t, pos) tape_look_as(t, pos, CELLS_OF(t))
#define tape_get(t, pos) tape_get_as(t, pos, CELLS_OF(t))
#define tape_put(t, pos, v) tape_put_as(t, pos, v, CELLS_OF(t))
#define tape_set(t, pos, v) tape_set_as(t, pos, v, CELLS_OF(t))
#define tape_take(t, pos) tape_take_as(t, pos, CELLS_OF(t))
PPMP_HOT Val tape_look_as(Tape *t, int64_t pos, int kind) {
    if (tape_in_window(t, pos)) return near_val(cell_load(t->cell0, pos, kind));
    uint64_t k = (uint64_t)pos - (uint64_t)t->far.last;
    return k < t->far.nlast ? t->far.last_cell[k] : far_get(&t->far, pos);
}
PPMP_HOT Val tape_get_as(Tape *t, int64_t pos, int kind) { /* borrowed */
    PPMP_ON_TAPE(pos, pos);
    return tape_look_as(t, pos, kind);
}
PPMP_HOT void tape_put_as(Tape *t, int64_t pos, Val v, int kind) {
    Val *cell;
    if (tape_in_window(t, pos)) {
        if (kind != CELLS_VAL) {
            cell_store(t->cell0, pos, near_of(v, kind), kind);
            return;
        }
        cell = &((Val *)t->cell0)[pos];
    } else {
        uint64_t k = (uint64_t)pos - (uint64_t)t->far.last;
        if (k >= t->far.nlast) {
            tape_set_far(t, pos, v);
            return;
        }
        cell = &t->far.last_cell[k];
        if (val_is_zero(v)) t->far.zeroed++;
    }
    Val old = *cell;
    *cell = v;
    if (!PPMP_USUAL(val_is_small(old | v))) {
        t->big = true;
        val_drop(old);
    }
}
PPMP_HOT void tape_set_as(Tape *t, int64_t pos, Val v, int kind) { /* takes v */
    PPMP_ON_TAPE(pos, pos);
    tape_put_as(t, pos, v, kind);
}
/* Like tape_get, for a cell that is about to be set. A large value is taken
 * out of the cell, which holds some small number until then: nothing else
 * holds the value now, so an operation can change it where it is. */
PPMP_HOT Val tape_take_as(Tape *t, int64_t pos, int kind) {
    Val v = tape_get_as(t, pos, kind);
    if (kind == CELLS_WORD) {
        if (tape_in_window(t, pos)) return val_keep(v);
        if (!val_is_small(v)) t->far.last_cell[pos - t->far.last] = VAL_ONE;
    } else if (kind == CELLS_VAL) {
        /* Reading the cell has made it one of those used last if it is far. */
        if (!val_is_small(v)) *(tape_in_window(t, pos) ? &((Val *)t->cell0)[pos] : &t->far.last_cell[pos - t->far.last]) = VAL_ONE;
    }
    return v;
}
PPMP_FN void tape_clear(Tape *t, int64_t first, int64_t last);
/* Sets all cells to 0, for the next thread. It holds on to memory that it has. No cell
 * outside first..last can have anything in it. */
PPMP_FN void tape_restart(Tape *t, int64_t first, int64_t last);
/* dst is uninitialised, and src has no window. */
PPMP_FN void tape_copy(Tape *dst, const Tape *src);
PPMP_FN bool tape_next(const Tape *t, size_t *at, Row *row); /* as far_next */

/* ------------------------------------------------------------------ */
/* The map                                                             */
/* ------------------------------------------------------------------ */

/* See map.c. */
typedef struct MapSlot {
    Val key, v;
} MapSlot;
typedef struct Map {
    MapSlot *slots;
    uint64_t *tags; /* a byte for each slot, 8 slots in each number */
    size_t nslots;  /* a power of two, or 0 */
    size_t used;    /* slots that have a key, those with 0 included */
    size_t steps;   /* groups passed by when adding keys, since the last rebuild */
    uint64_t mix;   /* for the hash, and shift is 64 - log2(nslots / 8) */
    int shift;
    /* The value used last and its key, which is small, or NULL. What is stored
     * often goes where the program has just looked. */
    Val last_key;
    Val *last;
} Map; /* all 0 is an empty one */

/* These borrow the key, and hold on to it if they need it. */
__attribute__((noinline)) PPMP_FN Val map_get_any(const Map *m, Val key); /* borrowed */
__attribute__((noinline)) PPMP_FN void map_set_any(Map *m, Val key, Val v); /* takes v */
/* Adds n, which it takes, to the value of the key. The sum has a count of its own. */
__attribute__((noinline)) PPMP_FN Val map_add_any(Map *m, Val key, Val n);
PPMP_FN void map_free(Map *m);
PPMP_FN void map_copy(Map *dst, const Map *src); /* dst is uninitialised */
/* Goes through the keys in no special order: start with *at = 0 and call it
 * until it returns false. */
PPMP_FN bool map_next(const Map *m, size_t *at, MapSlot **s);

/* A number for a key that does not hold on to it. Keys that are equal have the
 * same one, and others most likely not. */
static inline uint64_t map_id(Val key) { return val_is_small(key) ? key : val_hash(key) | 1; }

/* A tag is 0 for a slot without a key, and else 0x80 and 7 bits of the hash. */
#define MAP_GROUP 8
#define MAP_ONES 0x0101010101010101ull
#define MAP_TOPS (MAP_ONES << 7)
typedef struct MapPlace {
    uint64_t tag; /* 8 times the same */
    size_t group;
} MapPlace;
/* For the tag it mixes two parts of the hash, see far_tag. */
PPMP_HOT MapPlace map_place_of(const Map *m, uint64_t hash) {
    return (MapPlace){(((hash ^ hash << 13) >> 35 & 0x7f) | 0x80) * MAP_ONES, (size_t)(hash >> m->shift)};
}
PPMP_HOT MapPlace map_place(const Map *m, Val key) { /* of a small number */
    return map_place_of(m, (uint64_t)val_small(key) * m->mix);
}
/* The tags of a group that may be equal to `tag`, as the highest bit of each. A
 * wrong one is possible, a missing one not. */
PPMP_HOT uint64_t map_match(uint64_t tags, uint64_t tag) {
    uint64_t x = tags ^ tag;
    return (x - MAP_ONES) & ~x & MAP_TOPS;
}
PPMP_HOT size_t map_first(uint64_t bits) { return (size_t)__builtin_ctzll(bits) / 8; }

/* Where the value of a small key is, or NULL if the map does not have the key. */
PPMP_HOT Val *map_look(Map *m, Val key) {
    if (__builtin_expect(!m->nslots, 0)) return NULL;
    const MapPlace at = map_place(m, key);
    /* The key is mostly there, so do not wait for the tags to say so. */
    __builtin_prefetch(&m->slots[at.group * MAP_GROUP]);
    size_t group = at.group;
    for (size_t passed = 1;; group = (group + passed++) & (m->nslots / MAP_GROUP - 1)) {
        for (uint64_t match = map_match(m->tags[group], at.tag); match; match &= match - 1) {
            MapSlot *s = &m->slots[group * MAP_GROUP + map_first(match)];
            if (__builtin_expect(s->key == key, 1)) return &s->v;
        }
        if (__builtin_expect((~m->tags[group] & MAP_TOPS) != 0, 1)) return NULL;
    }
}
PPMP_HOT Val map_get(Map *m, Val key) { /* of a small key, borrowed */
    Val *v = map_look(m, key);
    if (!v) return VAL_ZERO;
    m->last_key = key;
    m->last = v;
    return *v;
}
/* Stores a small number under a small key. */
PPMP_HOT void map_set(Map *m, Val key, Val v) {
    if (m->last_key == key && m->last && PPMP_USUAL(val_is_small(*m->last))) *m->last = v;
    else map_set_any(m, key, v);
}
/* Adds two small numbers, if the key is there and the sum is small. */
PPMP_HOT bool map_add(Map *m, Val key, Val n, Val *sum) {
    Val *v = map_look(m, key);
    if (__builtin_expect(!v, 0) || !PPMP_USUAL(val_is_small(*v) && val_is_small(n))) return false;
    if (__builtin_add_overflow((int64_t)*v, (int64_t)n, (int64_t *)sum)) return false;
    *v = *sum;
    return true;
}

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

/* What the text before an `I` says, see system.c. */
#define PPMP_SYSTEM_MOST 8  /* values that a function gets */
#define PPMP_SYSTEM_TEXT 96 /* bytes in the text */
typedef struct PpmpSystem {
    char name[72];
    char takes[PPMP_SYSTEM_MOST + 1]; /* n, t or b for each of `count` values */
    char gives;                       /* i, n or t */
    uint8_t count, rooms;             /* how many are b */
    void *at;                         /* the function */
} PpmpSystem;
/* What such calls got and gave, for a session. */
typedef struct PpmpSystemCall {
    Val took[PPMP_SYSTEM_MOST + 1], left[PPMP_SYSTEM_MOST + 1];
    int takes, leaves;
    int opened; /* a file or connection that is still open, or -1 */
} PpmpSystemCall;
typedef struct PpmpSystemLog {
    PpmpSystemCall *calls;
    size_t n, cap, at; /* the next call is number `at`, and has been made before if at < n */
    bool off;          /* only those, and no new ones */
    int show;          /* stop before the next one, 1: if it may well wait for something, 2: in any case */
    uint64_t shown;    /* but not at this step */
    volatile bool calling;
} PpmpSystemLog;

/* What such calls gave, for a program that starts over in compiled code and must not
 * make them twice. For each call v has one number that is made from what the call
 * got, times 256 and with how many values it left, and then those values. */
typedef struct PpmpAnswers {
    Val *v;
    size_t n, cap, at;
    size_t bytes;          /* in the large values */
    bool again;            /* the answers from `at` on are used, and no call is made until there are no more */
    bool goes_on;          /* and then more are noted, since the program may start over once more */
    bool useless;          /* nobody will want them, which another thread may say */
    bool (*give_up)(void); /* asked if there are too many. If it says no, they are wanted at once */
    /* Where threads make calls, there are two numbers more before those in a `T`, and
     * before those of each thread, see answers_part. */
    uint64_t round;        /* how many `T` there were */
    size_t of_round, of_thread; /* where the last such pairs are, plus 1 */
} PpmpAnswers;

/* `T` runs a block many times, each time as a thread with its own stack, tape and map,
 * which are gone when it ends. Compiled programs run them at the same time, see
 * threads.c. The interpreters run one after another in the order of their numbers, and
 * what the main program has waits in here. With `on` false it is what the last one had. */
typedef struct PpmpSide {
    bool on;
    Val *stack;
    size_t sp, cap;
    Tape tape;
    int64_t mp;
    Map map;
    uint64_t rng;
    uint32_t depth;

    int64_t thread, threads; /* the one that runs, of how many */
    uint64_t seed;           /* for their random numbers */
    uint32_t at;             /* the `T` */
    size_t calls;            /* for interp.c: how many are waiting in the main program */
    bool child;              /* the thread made another process, and this is that one */
} PpmpSide;

typedef struct Rt {
    Val *stack;
    size_t sp, cap;

    Tape tape;
    int64_t mp;
    Map map;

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
    PpmpSystemLog *log; /* of a session, or NULL */
    PpmpAnswers *answers; /* or NULL */
    PpmpSide *side; /* or NULL if there were no threads */
} Rt;

PPMP_FN void ppmp_init(Rt *rt, uint64_t seed);
PPMP_FN void ppmp_destroy(Rt *rt);
PPMP_FN int ppmp_fail(Rt *rt, const char *msg); /* returns PPMP_ERROR */

PPMP_FN void ppmp_feed(Rt *rt, const uint8_t *p, size_t n);
PPMP_FN void ppmp_feed_eof(Rt *rt);
PPMP_FN void ppmp_out(Rt *rt, const uint8_t *p, size_t n);
PPMP_FN void ppmp_flush(Rt *rt);
/* n more bytes are in the buffer. In a terminal another thread looks at that, see
 * show.c, and without `volatile` a C compiler may put it off until after a long loop. */
PPMP_HOT void out_add(Rt *rt, size_t n) { *(volatile size_t *)&rt->out_len = rt->out_len + n; }

/* ------------------------------------------------------------------ */
/* Operations                                                          */
/* ------------------------------------------------------------------ */

/* Each returns PPMP_OK or PPMP_ERROR; the four that read can also return
 * PPMP_WAIT. An operation that fails or waits leaves the stack, the tape and
 * the input as they were. */
/* The common operations are inline. Those that work on numbers do two small
 * numbers here and leave everything else, errors too, to the _any functions. */
PPMP_RARE void ppmp_grow(Rt *rt);
PPMP_RARE int ppmp_too_few(Rt *rt);

PPMP_HOT int ppmp_push(Rt *rt, Val v) { /* takes v */
    if (rt->sp == rt->cap) ppmp_grow(rt);
    rt->stack[rt->sp++] = v;
    return PPMP_OK;
}

/* Math on two small numbers, straight on their words. The word of n is 2n.
 * These return false for anything else: a big number, a result that is too
 * large, or a 0 to divide by. A big number has its lowest bit set, so both are
 * small if it is not set in a | b. */
#define PPMP_SMALL_MATH(name, expr)                                           \
    PPMP_HOT bool name(Val va, Val vb, Val *out) {                            \
        int64_t a = (int64_t)va, b = (int64_t)vb, r;                          \
        if (!PPMP_USUAL(!((a | b) & 1) && !(expr))) return false;             \
        *out = (Val)r;                                                        \
        return true;                                                          \
    }
PPMP_SMALL_MATH(val_small_add, __builtin_add_overflow(a, b, &r))
PPMP_SMALL_MATH(val_small_sub, __builtin_sub_overflow(a, b, &r))
PPMP_SMALL_MATH(val_small_mul, __builtin_mul_overflow(a, b >> 1, &r))
PPMP_SMALL_MATH(val_small_equal, (r = (a == b) * 2, 0))
PPMP_SMALL_MATH(val_small_less, (r = (a < b) * 2, 0))
PPMP_SMALL_MATH(val_small_greater, (r = (a > b) * 2, 0))
PPMP_SMALL_MATH(val_small_and, (r = a & b, 0))
PPMP_SMALL_MATH(val_small_or, (r = a | b, 0))
PPMP_SMALL_MATH(val_small_xor, (r = a ^ b, 0))
#undef PPMP_SMALL_MATH

/* Floor division: C rounds towards 0, so where the remainder is not 0 and has
 * another sign than b, the quotient is one lower. The only quotient that is
 * too large is the lowest number / -1, so this leaves out -1. Words can be
 * divided as they are: 2a / 2b is a / b, and the remainder is twice as large,
 * which makes it the word of the remainder. */
PPMP_HOT bool val_small_div(Val va, Val vb, Val *out) {
    int64_t a = (int64_t)va, b = (int64_t)vb;
    if (__builtin_expect(((va | vb) & 1) || b == 0 || b == -2, 0)) return false;
    int64_t q = a / b, r = a % b;
    *out = val_of_small(q - (r != 0 && (r ^ b) < 0));
    return true;
}
PPMP_HOT bool val_small_mod(Val va, Val vb, Val *out) {
    int64_t a = (int64_t)va, b = (int64_t)vb;
    if (__builtin_expect(((va | vb) & 1) || b == 0, 0)) return false;
    int64_t r = a % b;
    *out = (Val)(r != 0 && (r ^ b) < 0 ? r + b : r);
    return true;
}

/* The operations for them. The _any functions do all other values, and errors. */
#define PPMP_MATH_OP(name)                                                        \
    __attribute__((noinline)) PPMP_FN int ppmp_##name##_any(Rt *rt);              \
    PPMP_HOT int ppmp_##name(Rt *rt) {                                            \
        Val r;                                                                    \
        if (!PPMP_USUAL(rt->sp >= 2 && val_small_##name(                          \
                rt->stack[rt->sp - 2], rt->stack[rt->sp - 1], &r)))               \
            return ppmp_##name##_any(rt);                                         \
        rt->stack[--rt->sp - 1] = r;                                              \
        return PPMP_OK;                                                           \
    }
PPMP_MATH_OP(add)     /* + */
PPMP_MATH_OP(sub)     /* - */
PPMP_MATH_OP(mul)     /* * */
PPMP_MATH_OP(div)     /* / */
PPMP_MATH_OP(mod)     /* % */
PPMP_MATH_OP(equal)   /* = */
PPMP_MATH_OP(less)    /* < */
PPMP_MATH_OP(greater) /* > */
PPMP_MATH_OP(and)     /* & */
PPMP_MATH_OP(or)      /* | */
PPMP_MATH_OP(xor)     /* ~ */
#undef PPMP_MATH_OP

PPMP_FN int ppmp_negate(Rt *rt);  /* _ */
PPMP_FN int ppmp_random(Rt *rt);  /* u */

PPMP_HOT int ppmp_not(Rt *rt) { /* ! */
    if (rt->sp < 1) return ppmp_too_few(rt);
    Val a = rt->stack[rt->sp - 1];
    rt->stack[rt->sp - 1] = val_is_zero(a) ? VAL_ONE : VAL_ZERO;
    val_drop(a);
    return PPMP_OK;
}

PPMP_HOT int ppmp_dup(Rt *rt) { /* : */
    if (rt->sp < 1) return ppmp_too_few(rt);
    return ppmp_push(rt, val_keep(rt->stack[rt->sp - 1]));
}
PPMP_HOT int ppmp_drop(Rt *rt) { /* $ */
    if (rt->sp < 1) return ppmp_too_few(rt);
    val_drop(rt->stack[--rt->sp]);
    return PPMP_OK;
}
PPMP_HOT int ppmp_swap(Rt *rt) { /* z */
    if (rt->sp < 2) return ppmp_too_few(rt);
    Val *top = rt->stack + rt->sp, t = top[-1];
    top[-1] = top[-2];
    top[-2] = t;
    return PPMP_OK;
}
PPMP_HOT int ppmp_over(Rt *rt) { /* o */
    if (rt->sp < 2) return ppmp_too_few(rt);
    return ppmp_push(rt, val_keep(rt->stack[rt->sp - 2]));
}
PPMP_HOT int ppmp_rot(Rt *rt) { /* r */
    if (rt->sp < 3) return ppmp_too_few(rt);
    Val *top = rt->stack + rt->sp, a = top[-3];
    top[-3] = top[-2];
    top[-2] = top[-1];
    top[-1] = a;
    return PPMP_OK;
}

PPMP_HOT int ppmp_get(Rt *rt) { /* g */
    return ppmp_push(rt, val_keep(tape_get(&rt->tape, rt->mp)));
}
/* The same for a cell that is set before anything else looks at it. */
PPMP_HOT int ppmp_get_last(Rt *rt) {
    if (rt->sp == rt->cap) ppmp_grow(rt);
    return ppmp_push(rt, tape_take(&rt->tape, rt->mp));
}
PPMP_HOT int ppmp_set(Rt *rt) { /* s */
    if (rt->sp < 1) return ppmp_too_few(rt);
    tape_set(&rt->tape, rt->mp, rt->stack[--rt->sp]);
    return PPMP_OK;
}
PPMP_RARE int ppmp_goto_any(Rt *rt);
PPMP_HOT int ppmp_goto(Rt *rt) { /* t */
    if (rt->sp < 1 || !val_is_small(rt->stack[rt->sp - 1])) return ppmp_goto_any(rt);
    rt->mp = val_small(rt->stack[--rt->sp]);
    return PPMP_OK;
}
PPMP_FN int ppmp_clear(Rt *rt);     /* x */
PPMP_FN int ppmp_where(Rt *rt);     /* m */
PPMP_RARE int ppmp_off_tape(Rt *rt);
PPMP_HOT int ppmp_up(Rt *rt) { /* ^ */
    if (rt->mp == INT64_MAX) return ppmp_off_tape(rt);
    rt->mp++;
    return PPMP_OK;
}
PPMP_HOT int ppmp_down(Rt *rt) { /* v */
    if (rt->mp == INT64_MIN) return ppmp_off_tape(rt);
    rt->mp--;
    return PPMP_OK;
}
PPMP_FN int ppmp_move(Rt *rt);      /* j */
PPMP_FN int ppmp_move_cell(Rt *rt); /* J */

PPMP_FN int ppmp_map_get(Rt *rt); /* G */
PPMP_FN int ppmp_map_set(Rt *rt); /* S */
PPMP_FN int ppmp_map_add(Rt *rt); /* A */

PPMP_FN int ppmp_main_get(Rt *rt); /* R */
PPMP_FN int ppmp_main_set(Rt *rt); /* K */
PPMP_FN int ppmp_main_add(Rt *rt); /* D */
/* T, one after another. The first says whether there are any, and then the state is that
 * of thread 0. The second is for when one ends: if it says no, that was the last one, and
 * the state is that of the main program again. */
PPMP_FN int ppmp_threads(Rt *rt, uint32_t block, bool *any);
PPMP_FN bool ppmp_threads_next(Rt *rt);
PPMP_FN void ppmp_threads_end(Rt *rt); /* stops them */
#if PPMP_THREADS
/* T, at the same time. The threads run this block, and store in no other cells of their
 * tapes than these. */
PPMP_FN int ppmp_run(Rt *rt, uint32_t block, int64_t low, int64_t high);
#endif
PPMP_HOT bool ppmp_in_thread(const Rt *rt) { return rt->side && rt->side->on; }

PPMP_FN int ppmp_join(Rt *rt);    /* , */
PPMP_FN int ppmp_length(Rt *rt);  /* l */
PPMP_FN int ppmp_to_int(Rt *rt);  /* i */
PPMP_FN int ppmp_split(Rt *rt);   /* k */
PPMP_FN int ppmp_cut(Rt *rt);     /* h */
PPMP_FN int ppmp_first(Rt *rt);   /* b */
PPMP_FN int ppmp_prepend(Rt *rt); /* a */

PPMP_LONG int ppmp_write(Rt *rt);      /* w */
PPMP_FN int ppmp_write_cell(Rt *rt); /* W */
PPMP_LONG int ppmp_print(Rt *rt);      /* p */
PPMP_FN int ppmp_print_cell(Rt *rt); /* P */
PPMP_FN int ppmp_fixed(Rt *rt);      /* f */
PPMP_FN int ppmp_line(Rt *rt);       /* c */
PPMP_FN int ppmp_line_cell(Rt *rt);  /* C */
PPMP_FN int ppmp_number(Rt *rt);     /* n */
PPMP_FN int ppmp_number_cell(Rt *rt); /* N */
PPMP_FN int ppmp_system(Rt *rt);      /* I */

/* Reads the text before an `I`. Returns NULL, or what is wrong with it. */
PPMP_FN const char *ppmp_system_parse(PpmpSystem *f, const uint8_t *s, size_t n);
PPMP_FN bool ppmp_system_waits(Rt *rt); /* does the function that the next `I` calls often wait? */
PPMP_FN bool ppmp_system_find(PpmpSystem *f); /* false if there is no such function */
PPMP_FN void ppmp_system_log_cut(PpmpSystemLog *log); /* forgets the calls from `at` on */
PPMP_FN void ppmp_system_log_close(PpmpSystemLog *log, size_t from); /* closes what those opened */

/* Control flow. The callers own PP and the return positions; these do the
 * part that touches the value stack. *target is the block to call, or 0 for
 * none. A number is checked to be a block only when it is about to be called.
 *
 * `tail` says that the call is the last operation of its block. Such a call
 * has nothing to return to, so it replaces the running block instead of
 * nesting inside it and does not count towards the depth. For any other call
 * that is made, depth goes up by one and the caller runs ppmp_leave when the
 * block returns. */
PPMP_RARE int ppmp_bad_call(Rt *rt, Val p); /* the error for a call to p */
PPMP_RARE int ppmp_too_deep(Rt *rt);

/* Checks that p is a block and that one more call may be made. */
PPMP_HOT int ppmp_call_check(Rt *rt, Val p, uint32_t nblocks, bool tail,
                                  uint32_t *target) {
    if (!val_is_small(p) || val_small(p) < 1 || val_small(p) > (int64_t)nblocks)
        return ppmp_bad_call(rt, p);
    if (!tail) {
        if (rt->depth >= PPMP_MAX_DEPTH) return ppmp_too_deep(rt);
        rt->depth++;
    }
    *target = (uint32_t)val_small(p);
    return PPMP_OK;
}
PPMP_HOT int ppmp_call(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target) { /* @ */
    if (rt->sp < 1) return ppmp_too_few(rt);
    /* A block number is small, so there is nothing to drop. */
    if (ppmp_call_check(rt, rt->stack[rt->sp - 1], nblocks, tail, target)) return PPMP_ERROR;
    rt->sp--;
    return PPMP_OK;
}
PPMP_HOT int ppmp_if(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target) { /* ? */
    if (rt->sp < 2) return ppmp_too_few(rt);
    const Val *top = rt->stack + rt->sp;
    *target = 0;
    if (!val_is_zero(top[-2]) && ppmp_call_check(rt, top[-1], nblocks, tail, target))
        return PPMP_ERROR;
    rt->sp -= 2;
    val_drop(top[-1]);
    val_drop(top[-2]);
    return PPMP_OK;
}
PPMP_HOT int ppmp_if_else(Rt *rt, uint32_t nblocks, bool tail, uint32_t *target) { /* ; */
    if (rt->sp < 3) return ppmp_too_few(rt);
    const Val *top = rt->stack + rt->sp;
    Val chosen = val_is_zero(top[-3]) ? top[-1] : top[-2];
    if (ppmp_call_check(rt, chosen, nblocks, tail, target)) return PPMP_ERROR;
    rt->sp -= 3;
    val_drop(top[-1]);
    val_drop(top[-2]);
    val_drop(top[-3]);
    return PPMP_OK;
}
PPMP_HOT int ppmp_loop_test(Rt *rt, bool *again) { /* ] */
    if (rt->sp < 1) return ppmp_too_few(rt);
    Val f = rt->stack[--rt->sp];
    *again = !val_is_zero(f);
    val_drop(f);
    return PPMP_OK;
}
PPMP_HOT bool ppmp_cell_test(Rt *rt) { /* ) */
    return !val_is_zero(tape_get(&rt->tape, rt->mp));
}
PPMP_HOT void ppmp_leave(Rt *rt) { rt->depth--; }

#if PPMP_THREADS
/* ------------------------------------------------------------------ */
/* Threads of compiled programs                                        */
/* ------------------------------------------------------------------ */

#define PPMP_OWN_MOST 64 /* cells that are C variables */
/* It is as large as a Val but not the same type, so storing a cell of the tape does
 * not make the C compiler read these again. */
#ifdef __APPLE__
typedef unsigned long PpmpOwn;
#else
typedef unsigned long long PpmpOwn;
#endif
__extension__ typedef __int128 PpmpWide; /* for a cell with numbers of up to 127 bits */

/* What a worker has added to a cell of the main tape, but not put there yet. If all cores
 * added to the same cell all the time, they would mostly wait for each other. It comes to
 * the same as if the threads had done it at another moment. */
typedef struct {
    uint64_t cell; /* its number as a Val, and 1 more. 0 if there is none */
    int64_t sum;   /* a Val too */
} PpmpAdd;
#define PPMP_ADDS 64

/* What each thread has for itself. mem.c has more of it. */
typedef struct PpmpHere {
    Rt rt;
    PpmpAdd adds[PPMP_ADDS];
    bool worker; /* and not the main program */
    PpmpOwn own[PPMP_OWN_MOST];
    PpmpWide own_wide[PPMP_OWN_MOST];
    Val *lits;      /* the large numbers and texts that stand in the program */
    int64_t *waits; /* what the loops know about sweeps, see src/emit.c */
} PpmpHere;

/* Where that is. On this system a thread_local variable takes a call each time, and
 * this is a slot of pthread_getspecific. */
#if defined __APPLE__ && defined __aarch64__ && !defined PPMP_PLAIN_THREADS /* for tests */
#define PPMP_HERE_SLOT 1
static unsigned long ppmp_here_slot; /* this file has its own, see ppmp_threads_begin */
PPMP_HOT PpmpHere *ppmp_here(void) {
    uintptr_t slots;
    __asm__("mrs %0, TPIDRRO_EL0" : "=r"(slots));
    return *(PpmpHere **)((slots & ~(uintptr_t)7) + ppmp_here_slot);
}
#else
#define PPMP_HERE_SLOT 0
extern _Thread_local PpmpHere *ppmp_here_at;
PPMP_HOT PpmpHere *ppmp_here(void) { return ppmp_here_at; }
#endif
#define HERE ppmp_here()

/* For the main program, once for each thread it runs on. Returns ppmp_here_slot. */
PPMP_FN unsigned long ppmp_threads_begin(void);
#if PPMP_HERE_SLOT
#define ppmp_here_begin() ((void)(ppmp_here_slot = ppmp_threads_begin()))
#else
#define ppmp_here_begin() ((void)ppmp_threads_begin())
#endif
PPMP_FN void ppmp_threads_most(int n); /* workers, 0 for as many as there are cores */
PPMP_FN PpmpHere *ppmp_threads_main(void);
PPMP_FN void ppmp_adds_begin(PpmpAdd *a, Val v, Val n);
PPMP_FN void ppmp_adds_end(PpmpAdd *a);
PPMP_FN void ppmp_adds_end_all(void);
#define PPMP_WORKERS 256 /* there are never more */
#endif

#endif
