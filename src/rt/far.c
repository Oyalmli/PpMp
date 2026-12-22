/* The far part of the tape: cells that lie anywhere on it. Programs use such
 * cells as a map, with a name or a pair of coordinates as the position, so
 * most of them stand alone, but some programs do walk along a row of cells.
 *
 * The cells are in one hash table, position and value side by side, so that
 * finding one touches one cache line. Where a stretch of 32 cells gets two
 * neighbours, or more than FAR_ALONE cells, they move to a page, and the table
 * holds the page instead. All cells of a stretch start their search at the
 * same slot, so one search finds the cell or its page, or that there is
 * neither.
 *
 * A cell that is set to 0 keeps its slot until the next cell that passes by
 * takes it, or the table is made anew. A slot with the value 0 is therefore
 * the same as no cell at all. The rule that makes this work: in the order of
 * the search, nothing that belongs to a stretch comes before its page, and of
 * two slots with the same position only the first counts, the other being 0. */
#include "ppmp.h"

#include <string.h>

#define FAR_ALONE 3 /* cells of a stretch in the table, if none are neighbours */
#define FAR_MIN 128 /* slots, which is 2 kB */

/* What a slot holds: FAR_NONE if it was never used, else a value or a page.
 * Values are even or 1 more than a multiple of 8, the address of a Big. */
#define FAR_NONE ((Val)5)
PPMP_HOT bool far_is_page(Val v) { return (v & 7) == 3; }
PPMP_HOT Page *far_page(Val v) { return (Page *)(uintptr_t)(v - 3); }
PPMP_HOT Val far_of_page(const Page *p) { return (Val)(uintptr_t)p + 3; }

/* Does it hold anything but 0? */
PPMP_HOT bool far_live(Val v) { return v != FAR_NONE && !val_is_zero(v); }

/* The position of the first cell of a page. */
static int64_t page_first(int64_t index) {
    return (int64_t)((uint64_t)index << PPMP_PAGE_BITS);
}

PPMP_FN Page *page_new(int64_t index) {
    Page *p = ppmp_alloc(sizeof *p);
    p->index = index;
    for (int i = 0; i < PPMP_PAGE_CELLS; i++) p->cell[i] = VAL_ZERO;
    return p;
}

PPMP_FN Page *page_copy(const Page *p) {
    Page *q = ppmp_alloc(sizeof *q);
    memcpy(q, p, sizeof *q);
    for (int i = 0; i < PPMP_PAGE_CELLS; i++) val_keep(q->cell[i]);
    return q;
}

/* Clears the cells of p that lie in first..last, which must touch p. */
PPMP_FN void page_clear(Page *p, int64_t first, int64_t last) {
    int64_t base = page_first(p->index), end = base + (PPMP_PAGE_CELLS - 1);
    int from = first > base ? (int)(first - base) : 0;
    int to = last < end ? (int)(last - base) : PPMP_PAGE_CELLS - 1;
    for (int i = from; i <= to; i++) {
        Val old = p->cell[i];
        p->cell[i] = VAL_ZERO;
        val_drop(old);
    }
}

PPMP_FN uint32_t page_used(const Page *p) {
    uint32_t n = 0;
    for (int i = 0; i < PPMP_PAGE_CELLS; i++) n += !val_is_zero(p->cell[i]);
    return n;
}

PPMP_FN Row page_row(Page *p) {
    return (Row){page_first(p->index), PPMP_PAGE_CELLS, p->cell};
}

/* Where the search for a stretch starts. Multiplying by a number near 2^64
 * divided by the golden ratio spreads positions with equal steps between them,
 * the most common kind, better than chance would. Now and then there is a step
 * it does badly on, and then far_add changes f->mix. */
#define FAR_MIX 0x9e3779b97f4a7c15ull
PPMP_HOT size_t far_home(const Far *f, int64_t pos) {
    return (size_t)((uint64_t)(pos >> PPMP_PAGE_BITS) * f->mix >> f->shift);
}

PPMP_HOT bool far_same_page(int64_t a, int64_t b) {
    return ((uint64_t)a ^ (uint64_t)b) < PPMP_PAGE_CELLS;
}

/* The slot with the cell at pos or with its page, or else an unused one. */
PPMP_HOT Cell *far_find(const Far *f, int64_t pos) {
    for (size_t i = far_home(f, pos);; i = (i + 1) & (f->nslots - 1)) {
        Cell *c = &f->slots[i];
        if (c->v == FAR_NONE || c->pos == pos) return c;
        if (far_same_page(c->pos, pos) && far_is_page(c->v)) return c;
    }
}

/* Remembers the cells of slot c as those used last, and returns the one at pos. */
PPMP_HOT Val *far_use(Far *f, Cell *c, int64_t pos) {
    bool page = far_is_page(c->v);
    f->last = page ? pos & -(int64_t)PPMP_PAGE_CELLS : pos;
    f->nlast = page ? PPMP_PAGE_CELLS : 1;
    f->last_cell = page ? far_page(c->v)->cell : &c->v;
    return &f->last_cell[pos - f->last];
}

PPMP_FN Val far_get(Far *f, int64_t pos) {
    if (!f->nslots) return VAL_ZERO;
    Cell *c = far_find(f, pos);
    return c->v == FAR_NONE ? VAL_ZERO : *far_use(f, c, pos);
}

/* How many slots may be in use. In a table that fits in the nearest cache the
 * time goes to wrong guesses about how far a search goes, so there most cells
 * should be where their search starts. In a large table it matters more how
 * much of it fits in a cache. */
static size_t far_room(size_t nslots) {
    size_t eighths = nslots <= 4096 ? 1 : nslots <= 32768 ? 3 : 5;
    return nslots / 8 * eighths;
}

static void far_drop_page(Far *f, Cell *c) {
    ppmp_free(far_page(c->v), sizeof(Page));
    c->v = VAL_ZERO;
    f->npages--;
}

/* Frees the pages without values. A cell that is set to 0 may have been the
 * last of its page, but looking at the page each time would be slow. So the
 * cells are counted, and the pages looked at when there are so many of them
 * that the work and the memory stay in proportion. */
static void far_sweep(Far *f) {
    if (f->zeroed < f->npages * 4 + f->nslots / 4 + 64) return;
    f->zeroed = 0;
    f->nlast = 0;
    for (size_t i = 0; f->npages && i < f->nslots; i++)
        if (far_is_page(f->slots[i].v) && !page_used(far_page(f->slots[i].v)))
            far_drop_page(f, &f->slots[i]);
}

/* The number of bits in the index of a page, or 0 below cell 0. */
PPMP_FN int page_bits(int64_t index) {
    return index > 0 ? 64 - __builtin_clzll((uint64_t)index) : 0;
}

/* Makes the table anew, without the zeros, in a size that fits. */
static void far_rebuild(Far *f) {
    Cell *old = f->slots;
    size_t old_n = f->nslots, live = 0;
    for (size_t i = 0; i < old_n; i++) live += far_live(old[i].v);
    size_t n = old_n ? old_n : FAR_MIN;
    while (live * 2 > far_room(n)) n *= 2;
    while (n > FAR_MIN && live * 2 <= far_room(n / 2)) n /= 2;

    /* Allocated first: if this fails, the table is still whole. */
    Cell *slots = ppmp_alloc(n * sizeof *slots);
    for (size_t i = 0; i < n; i++) slots[i] = (Cell){0, FAR_NONE};
    f->slots = slots;
    f->nslots = n;
    f->used = live;
    f->nlast = 0;
    f->steps = 0;
    memset(f->sizes, 0, sizeof f->sizes);
    if (!f->mix) f->mix = FAR_MIX;
    f->shift = 64 - __builtin_ctzll(n);
    for (size_t i = 0; i < old_n; i++) {
        if (!far_live(old[i].v)) continue;
        size_t k = far_home(f, old[i].pos);
        bool first = true;
        for (; slots[k].v != FAR_NONE; k = (k + 1) & (n - 1))
            if (far_same_page(slots[k].pos, old[i].pos)) first = false;
        slots[k] = old[i];
        if (first) f->sizes[page_bits(old[i].pos >> PPMP_PAGE_BITS)]++;
    }
    ppmp_free(old, old_n * sizeof *old);
}

/* Stores v, which is not 0, where there is no cell yet. */
static void far_add(Far *f, int64_t pos, Val v) {
    if (f->used >= far_room(f->nslots)) far_rebuild(f);
    if (f->steps > f->used * 16 + 1024) {
        /* The searches are far longer than they should be. */
        f->mix = (f->mix ^ f->mix >> 32) * 0xd1342543de82ef95ull | 1;
        far_rebuild(f);
    }
    size_t mask = f->nslots - 1, home = far_home(f, pos), i;
    Cell *free = NULL; /* the first slot that can be taken */
    unsigned alone = 0; /* cells of the same stretch */
    for (i = home; f->slots[i].v != FAR_NONE; i = (i + 1) & mask) {
        Cell *c = &f->slots[i];
        f->steps++;
        if (val_is_zero(c->v)) {
            if (!free) free = c;
        } else if (far_same_page(c->pos, pos)) {
            alone++;
            if (c->pos - pos == 1 || pos - c->pos == 1) alone = FAR_ALONE;
        }
    }
    if (alone < FAR_ALONE) {
        if (!free) {
            free = &f->slots[i];
            f->used++;
        }
        if (!alone) f->sizes[page_bits(pos >> PPMP_PAGE_BITS)]++;
        free->pos = pos;
        free->v = v;
        far_use(f, free, pos);
        return;
    }

    far_sweep(f);
    Page *p = page_new(pos >> PPMP_PAGE_BITS);
    p->cell[pos & (PPMP_PAGE_CELLS - 1)] = v;
    for (i = home; f->slots[i].v != FAR_NONE; i = (i + 1) & mask) {
        Cell *c = &f->slots[i];
        if (!far_same_page(c->pos, pos)) continue;
        if (!val_is_zero(c->v)) p->cell[c->pos & (PPMP_PAGE_CELLS - 1)] = c->v;
        c->v = VAL_ZERO;
        /* The page goes before all of these. */
        if (!free || (((size_t)(c - f->slots) - home) & mask) < (((size_t)(free - f->slots) - home) & mask))
            free = c;
    }
    free->pos = pos;
    free->v = far_of_page(p);
    f->npages++;
    far_use(f, free, pos);
}

PPMP_FN void far_set(Far *f, int64_t pos, Val v) {
    Cell *c = f->nslots ? far_find(f, pos) : NULL;
    if (!c || !far_live(c->v)) {
        if (!val_is_zero(v)) far_add(f, pos, v);
        return;
    }
    Val *cell = far_use(f, c, pos), old = *cell;
    *cell = v;
    f->zeroed += val_is_zero(v);
    val_drop(old);
}

/* Sets the cells of slot c that lie in first..last to 0. */
static void far_clear_slot(Far *f, Cell *c, int64_t first, int64_t last) {
    if (!far_live(c->v)) return;
    if (far_is_page(c->v)) {
        page_clear(far_page(c->v), first, last);
        if (!page_used(far_page(c->v))) far_drop_page(f, c);
    } else if (c->pos >= first && c->pos <= last) {
        val_drop(c->v);
        c->v = VAL_ZERO;
    }
}

PPMP_FN void far_clear(Far *f, int64_t first, int64_t last) {
    if (!f->nslots) return;
    f->nlast = 0; /* its page may go */
    int64_t pf = first >> PPMP_PAGE_BITS, pl = last >> PPMP_PAGE_BITS;
    /* A short range: search for each stretch it touches. */
    if ((uint64_t)pl - (uint64_t)pf < f->nslots / 8) {
        for (int64_t index = pf;; index++) {
            int64_t base = page_first(index);
            for (size_t i = far_home(f, base); f->slots[i].v != FAR_NONE; i = (i + 1) & (f->nslots - 1))
                if (far_same_page(f->slots[i].pos, base)) far_clear_slot(f, &f->slots[i], first, last);
            if (index == pl) return;
        }
    }
    /* A long range: go through the table instead, so the cost follows the
     * memory in use and not the size of the range. */
    size_t left = 0;
    for (size_t i = 0; i < f->nslots; i++) {
        Cell *c = &f->slots[i];
        if (c->v == FAR_NONE) continue;
        int64_t base = c->pos & -(int64_t)PPMP_PAGE_CELLS;
        if (base <= last && base + (PPMP_PAGE_CELLS - 1) >= first) far_clear_slot(f, c, first, last);
        left += far_live(c->v);
    }
    if (!left) {
        ppmp_free(f->slots, f->nslots * sizeof *f->slots);
        memset(f, 0, sizeof *f);
    } else if (left * 4 < far_room(f->nslots)) {
        far_rebuild(f);
    }
}

PPMP_FN void far_free(Far *f) { far_clear(f, INT64_MIN, INT64_MAX); }

PPMP_FN void far_copy(Far *dst, const Far *src) {
    memset(dst, 0, sizeof *dst);
    if (!src->nslots) return;
    size_t size = src->nslots * sizeof *src->slots;
    dst->slots = ppmp_alloc(size);
    memcpy(dst->slots, src->slots, size);
    dst->nslots = src->nslots;
    dst->mix = src->mix;
    dst->shift = src->shift;
    dst->used = src->used;
    dst->npages = src->npages;
    dst->zeroed = src->zeroed;
    memcpy(dst->sizes, src->sizes, sizeof dst->sizes);
    for (size_t i = 0; i < dst->nslots; i++) {
        Cell *c = &dst->slots[i];
        if (c->v == FAR_NONE) continue;
        if (far_is_page(c->v)) c->v = far_of_page(page_copy(far_page(c->v)));
        else val_keep(c->v);
    }
}

PPMP_FN bool far_next(const Far *f, size_t *at, Row *row) {
    while (*at < f->nslots) {
        Cell *c = &f->slots[(*at)++];
        if (!far_live(c->v)) continue;
        if (far_is_page(c->v)) {
            *row = page_row(far_page(c->v));
        } else {
            *row = (Row){c->pos, 1, &c->v};
        }
        return true;
    }
    return false;
}
