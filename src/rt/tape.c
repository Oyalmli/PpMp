/* The tape: an endless row of cells. Those around cell 0 are in the window,
 * the others in far.c. */
#include "ppmp.h"

#include <string.h>

PPMP_FN void tape_init(Tape *t) { memset(t, 0, sizeof *t); }

/* ------------------------------------------------------------------ */
/* The window                                                          */
/* ------------------------------------------------------------------ */

/* Sizes are in cells. The window is PPMP_BELOW and a power of two long. */
#define WINDOW_MIN 512
#define WINDOW_MAX (1u << (sizeof(size_t) > 4 ? 30 : 24)) /* 8 GB, or 128 MB */
#define SAMPLES 64
#define SPREAD 2 /* a window grows if one in so many stretches is in use */

PPMP_FN void tape_use_window(Tape *t, int kind) {
    t->nmax = PPMP_BELOW + WINDOW_MAX;
#ifdef PPMP_CELLS_APART
    t->cells = (uint8_t)kind;
#else
    (void)kind;
#endif
}

/* Cells that lie together, as bytes. */
static size_t cells_size(const Tape *t, uint64_t n) {
    (void)t; /* without threads they are all of one kind */
    return (size_t)n << CELLS_SHIFT(CELLS_OF(t));
}
static char *cells_at(const Tape *t, int64_t pos) { return (char *)t->cell0 + pos * (int64_t)cells_size(t, 1); }
/* Are all of them 0? Every kind of cell has only zeros then. */
static bool cells_are_zero(const Tape *t, int64_t pos, uint64_t n) {
    const char *p = cells_at(t, pos);
    size_t size = cells_size(t, n);
    for (uint64_t word; size >= sizeof word; p += sizeof word, size -= sizeof word) {
        memcpy(&word, p, sizeof word);
        if (word) return false;
    }
    while (size && !*p) p++, size--;
    return !size;
}

static bool window_open(Tape *t) {
    for (; t->nmax > PPMP_BELOW + PPMP_ABOVE; t->nmax = PPMP_BELOW + (t->nmax - PPMP_BELOW) / 2) {
        char *p = ppmp_reserve(cells_size(t, t->nmax));
        if (!p) continue;
        t->cell0 = p + cells_size(t, PPMP_BELOW);
        return true;
    }
    t->nmax = 0; /* this system does not want to, so do without */
    return false;
}

/* The size of the window that has the first k cells in it. */
static uint32_t window_size(uint64_t k) {
    uint64_t above = WINDOW_MIN;
    while (PPMP_BELOW + above < k) above *= 2;
    return PPMP_BELOW + (uint32_t)above;
}

/* Makes the window n cells long and moves the far cells there into it. */
__attribute__((noinline)) PPMP_FN bool window_grow(Tape *t, uint32_t n) {
    if (n > t->nheld) {
        size_t more = cells_size(t, n - t->nheld);
        if (n > PPMP_BELOW + PPMP_SURE && !ppmp_mem_plenty(more)) return false;
        ppmp_mem_count(0, more);
        t->nheld = n;
    }
    t->nnear = n;
    if (t->stays) t->nleast = n;
    if (!t->far.nslots) return true;
    t->big = true; /* that is, one of the far cells may */
    Row row;
    for (size_t at = 0; far_next(&t->far, &at, &row);) {
        if (!tape_in_window(t, row.first)) continue;
        for (int i = 0; i < row.count; i++)
            cell_store(t->cell0, row.first + i, near_of(val_keep(row.cell[i]), CELLS_OF(t)), CELLS_OF(t));
    }
    int64_t last = (int64_t)n - PPMP_BELOW - 1;
    far_clear(&t->far, -PPMP_BELOW, last);
    for (int b = page_bits(last >> PPMP_PAGE_BITS); b > 0; b--) t->far.sizes[b] = 0;
    return true;
}

PPMP_FN bool tape_open(Tape *t, uint32_t cells) {
    if (!t->cell0 && !window_open(t)) return false;
    uint32_t n = window_size((uint64_t)PPMP_BELOW + cells);
    if (n > t->nmax || !window_grow(t, n)) return false;
    t->nleast = n;
    return true;
}

/* Looks at a few places in the upper half of the window. Are many in use? */
static bool window_is_dense(const Tape *t) {
    uint64_t half = (t->nnear - PPMP_BELOW) / 2, part = half / SAMPLES;
    uint64_t rnd = 1;
    int used = 0;
    for (uint64_t i = 0; i < SAMPLES; i++) {
        /* Not at even distances, since cells in use often are. */
        rnd = rnd * 0x5851f42d4c957f2dull + 1;
        used += !cells_are_zero(t, (int64_t)(half + i * part + ((rnd >> 32) % part & ~(uint64_t)7)), 8);
    }
    return used >= SAMPLES / 4;
}

/* A cell outside the window, and new or not used last, is about to get a value.
 * Puts it in the window if that does not waste memory: always when it is close
 * to cell 0, and else when the cells before it are in use too. */
static bool tape_reach(Tape *t, int64_t pos) {
    uint64_t k = (uint64_t)pos + PPMP_BELOW;
    if (k >= t->nmax || (!t->cell0 && !window_open(t))) return false;
    if (k < PPMP_BELOW + PPMP_ABOVE) return window_grow(t, window_size(k + 1));

    /* The next cells of a row that grows upwards. A program that uses cells
     * for a while and sets them to 0 again gets a no each time, so ask less
     * and less often. */
    uint32_t next = t->nnear < PPMP_BELOW + PPMP_ABOVE ? 0 : t->nnear * 2 - PPMP_BELOW;
    if (k < next && next <= t->nmax && t->tries++ >= t->wait) {
        t->tries = 0;
        if (window_is_dense(t) && window_grow(t, next)) {
            t->wait = 0;
            return true;
        }
        t->wait = t->wait < 1 << 20 ? t->wait * 2 + 1 : t->wait;
    }

    /* Cells in any other order: are there enough stretches in use between the
     * window and the next power of two above this one? */
    uint64_t need = (k - PPMP_BELOW) / 2 / SPREAD / PPMP_PAGE_CELLS; /* at least */
    if (t->far.used < need && t->nnear < PPMP_BELOW + (k - PPMP_BELOW) / 2) return false;
    uint32_t size = window_size(k + 1);
    uint64_t pages = 1;
    for (int b = page_bits(pos >> PPMP_PAGE_BITS); b > 0; b--) pages += t->far.sizes[b];
    return size <= t->nmax && pages * PPMP_PAGE_CELLS * SPREAD >= size - t->nnear &&
           window_grow(t, size);
}

#if PPMP_WORDS
PPMP_FN Val tape_word(uint64_t word) {
    static Val given[8];
    static uint32_t next;
    Val *v = &given[next++ % 8];
    val_drop(*v);
    return *v = val_from_u64(word);
}
PPMP_FN uint64_t tape_word_of(Val v) {
    uint64_t word = 0;
#ifdef PPMP_CHECK
    if (val_is_neg(v) || val_bit_len(v) > 64) __builtin_trap();
#endif
    val_text_copy(v, (uint8_t *)&word, 0, sizeof word);
    val_drop(v);
    return word;
}
#endif

/* Sets the n cells from pos on to 0. */
static void cells_clear(Tape *t, int64_t pos, uint64_t n) {
    if (CELLS_OF(t) != CELLS_VAL) {
        memset(cells_at(t, pos), 0, cells_size(t, n));
        return;
    }
    Val *c = (Val *)t->cell0 + pos;
    for (; n >= 8; c += 8, n -= 8) {
        Val any = c[0] | c[1] | c[2] | c[3] | c[4] | c[5] | c[6] | c[7];
        if (!any) continue;
        if (!val_is_small(any))
            for (int i = 0; i < 8; i++) val_drop(c[i]);
        memset(c, 0, 8 * sizeof *c);
    }
    for (; n; c++, n--) {
        val_drop(*c);
        *c = VAL_ZERO;
    }
}

/* Clears the cells of the window that lie in first..last. */
static void window_clear(Tape *t, int64_t first, int64_t last) {
    int64_t end = (int64_t)t->nnear - PPMP_BELOW;
    if (first < -PPMP_BELOW) first = -PPMP_BELOW;
    if (last >= end) last = end - 1;
    if (first > last) return;
    cells_clear(t, first, (uint64_t)(last - first) + 1);

    /* If nothing is left above either, make the window shorter. The next time
     * that all is cleared then costs no more than what is used until then.
     * Look no further than what clearing has cost already. */
    if (end - 1 - last > last - first) return;
    if (!cells_are_zero(t, last + 1, (uint64_t)(end - 1 - last))) return;
    t->nnear = window_size((uint64_t)first + PPMP_BELOW);
    if (t->nnear < t->nleast) t->nnear = t->nleast;
    uint32_t keep = t->nnear > PPMP_BELOW + PPMP_ABOVE ? t->nnear : PPMP_BELOW + PPMP_ABOVE;
    if (t->nheld > keep) {
        size_t size = cells_size(t, t->nheld - keep);
        ppmp_reserve_reset(cells_at(t, (int64_t)keep - PPMP_BELOW), size);
        ppmp_mem_count(size, 0);
        t->nheld = keep;
    }
}

/* ------------------------------------------------------------------ */

PPMP_IN void tape_set_far(Tape *t, int64_t pos, Val v) {
    if (!val_is_zero(v) && tape_reach(t, pos)) {
        t->big |= !val_is_small(v);
        cell_store(t->cell0, pos, near_of(v, CELLS_OF(t)), CELLS_OF(t));
    } else {
        far_set(&t->far, pos, v);
    }
}

PPMP_FN void tape_clear(Tape *t, int64_t first, int64_t last) {
    PPMP_ON_TAPE(first, last);
    if (t->nnear) window_clear(t, first, last);
    far_clear(&t->far, first, last);
}

PPMP_FN void tape_restart(Tape *t, int64_t first, int64_t last) {
    if (t->far.nslots) far_free(&t->far);
    if (!t->nnear) return;
    const int64_t end = (int64_t)t->nnear - PPMP_BELOW;
    if (first < -PPMP_BELOW) first = -PPMP_BELOW;
    if (last >= end) last = end - 1;
    if (first <= last) cells_clear(t, first, (uint64_t)(last - first) + 1);
    t->nnear = t->nleast;
    t->tries = t->wait = 0;
    t->big = false;
}

PPMP_FN void tape_free(Tape *t) {
    if (t->cell0) {
        cells_clear(t, -PPMP_BELOW, t->nnear);
        ppmp_unreserve(cells_at(t, -PPMP_BELOW), cells_size(t, t->nmax));
        ppmp_mem_count(cells_size(t, t->nheld), 0);
    }
    far_free(&t->far);
    tape_init(t);
}

PPMP_FN void tape_copy(Tape *dst, const Tape *src) {
    tape_init(dst);
    far_copy(&dst->far, &src->far);
}

PPMP_FN bool tape_next(const Tape *t, size_t *at, Row *row) {
    return far_next(&t->far, at, row);
}
