/* The tape: an endless row of cells, kept as pages of 32 in a hash table,
 * with a direct way to the pages near cell 0. */
#include "ppmp.h"

#include <string.h>

static size_t tape_home(const Tape *t, int64_t index) {
    uint64_t h = (uint64_t)index * 0x9e3779b97f4a7c15ull;
    return (size_t)(h ^ (h >> 32)) & (t->nslots - 1);
}

PPMP_FN void tape_init(Tape *t) { memset(t, 0, sizeof *t); }

/* The place of a page in the table of near pages, or NULL if it has none. */
static Page **tape_place(const Tape *t, int64_t index) {
    uint64_t k = (uint64_t)index + PPMP_NEAR_BELOW;
    return k < t->nnear ? &t->near[k] : NULL;
}

static Page *tape_find(Tape *t, int64_t index) {
    Page **place = tape_place(t, index);
    if (place) return *place;
    if (t->last && t->last->index == index) return t->last;
    if (!t->nslots) return NULL;
    for (size_t i = tape_home(t, index);; i = (i + 1) & (t->nslots - 1)) {
        Page *p = t->slots[i];
        if (!p) return NULL;
        if (p->index == index) return t->last = p;
    }
}

static void tape_put(Tape *t, Page *p) {
    size_t i = tape_home(t, p->index);
    while (t->slots[i]) i = (i + 1) & (t->nslots - 1);
    t->slots[i] = p;
}

static void tape_insert(Tape *t, Page *p) {
    if ((t->count + 1) * 4 > t->nslots * 3) {
        Page **old = t->slots;
        size_t old_n = t->nslots;
        size_t n = old_n ? old_n * 2 : 16;
        /* Allocated first: if this fails, the table is still whole. */
        Page **slots = ppmp_alloc(n * sizeof *slots);
        t->nslots = n;
        t->slots = slots;
        memset(t->slots, 0, t->nslots * sizeof *t->slots);
        for (size_t i = 0; i < old_n; i++)
            if (old[i]) tape_put(t, old[i]);
        ppmp_free(old, old_n * sizeof *old);
    }
    tape_put(t, p);
    t->count++;

    /* Give the page a place in the near table. The table may have up to 8
     * places for every page there is, which takes a quarter of the memory that
     * the pages take. */
    uint64_t k = (uint64_t)p->index + PPMP_NEAR_BELOW;
    if (k >= t->nnear && k < (t->count + PPMP_NEAR_BELOW) * 8) {
        size_t old_n = t->nnear, n = old_n ? old_n : PPMP_NEAR_BELOW * 2;
        while (n <= k) n *= 2;
        t->near = ppmp_realloc(t->near, old_n * sizeof *t->near, n * sizeof *t->near);
        t->nnear = n;
        memset(t->near + old_n, 0, (n - old_n) * sizeof *t->near);
        /* Pages that were too far away until now. */
        for (size_t i = 0; i < t->nslots; i++) {
            Page **place = t->slots[i] ? tape_place(t, t->slots[i]->index) : NULL;
            if (place) *place = t->slots[i];
        }
    } else if (k < t->nnear) {
        t->near[k] = p;
    }
}

/* Takes the page in slot i out of the table and frees it. Later pages in the
 * same run of slots move back so that lookups still find them. */
static void tape_remove_at(Tape *t, size_t i) {
    Page *p = t->slots[i];
    size_t mask = t->nslots - 1;
    size_t j = i;
    for (;;) {
        j = (j + 1) & mask;
        Page *q = t->slots[j];
        if (!q) break;
        size_t k = tape_home(t, q->index);
        /* q stays if its home slot lies after i, going round to j. */
        bool stays = i <= j ? (i < k && k <= j) : (i < k || k <= j);
        if (stays) continue;
        t->slots[i] = q;
        i = j;
    }
    t->slots[i] = NULL;
    t->count--;
    Page **place = tape_place(t, p->index);
    if (place) *place = NULL;
    if (t->last == p) t->last = NULL;
    if (t->empty == p) t->empty = NULL;
    ppmp_free(p, sizeof *p);
}

static void tape_remove(Tape *t, Page *p) {
    size_t i = tape_home(t, p->index);
    while (t->slots[i] != p) i = (i + 1) & (t->nslots - 1);
    tape_remove_at(t, i);
}

/* p has just lost its last value. It becomes the one empty page that is
 * kept, and the empty page kept until now is freed. */
static void tape_emptied(Tape *t, Page *p) {
    if (t->empty && t->empty != p) tape_remove(t, t->empty);
    t->empty = p;
}

PPMP_FN Val tape_get_far(Tape *t, int64_t pos) {
    Page *p = tape_find(t, pos >> PPMP_PAGE_BITS);
    return p ? p->cell[pos & (PPMP_PAGE_CELLS - 1)] : VAL_ZERO;
}

PPMP_FN void tape_set_far(Tape *t, int64_t pos, Val v) {
    int64_t index = pos >> PPMP_PAGE_BITS;
    Page *p = tape_find(t, index);
    if (!p) {
        if (val_is_zero(v)) return;
        p = ppmp_alloc(sizeof *p);
        p->index = index;
        p->used = 0;
        for (int i = 0; i < PPMP_PAGE_CELLS; i++) p->cell[i] = VAL_ZERO;
        tape_insert(t, p);
        t->last = p;
    }
    Val *cell = &p->cell[pos & (PPMP_PAGE_CELLS - 1)];
    Val old = *cell;
    *cell = v;
    if (val_is_zero(old) && !val_is_zero(v)) {
        p->used++;
        if (t->empty == p) t->empty = NULL;
    } else if (!val_is_zero(old) && val_is_zero(v)) {
        if (--p->used == 0) tape_emptied(t, p);
    }
    val_drop(old);
}

/* Clears the cells of p that lie in first..last. Returns true if that left
 * the page without values. */
static bool page_clear(Page *p, int64_t first, int64_t last) {
    if (p->used == 0) return false;
    /* The page lies inside the range of pages, so base <= last and
     * first <= end, and the subtractions below cannot overflow. */
    int64_t base = (int64_t)((uint64_t)p->index << PPMP_PAGE_BITS);
    int64_t end = base + (PPMP_PAGE_CELLS - 1);
    int from = first > base ? (int)(first - base) : 0;
    int to = last < end ? (int)(last - base) : PPMP_PAGE_CELLS - 1;
    for (int i = from; i <= to && p->used; i++) {
        if (val_is_zero(p->cell[i])) continue;
        val_drop(p->cell[i]);
        p->cell[i] = VAL_ZERO;
        p->used--;
    }
    return p->used == 0;
}

PPMP_FN void tape_clear(Tape *t, int64_t first, int64_t last) {
    int64_t pf = first >> PPMP_PAGE_BITS, pl = last >> PPMP_PAGE_BITS;
    if (!t->count) return;

    /* A short range: look up each page it touches. */
    if ((uint64_t)pl - (uint64_t)pf < t->count) {
        for (int64_t index = pf;; index++) {
            Page *p = tape_find(t, index);
            if (p && page_clear(p, first, last)) tape_emptied(t, p);
            if (index == pl) break;
        }
        return;
    }

    /* A long range: visit the pages that exist instead, so the cost follows
     * the memory in use and not the size of the range. */
    for (size_t i = 0; i < t->nslots; i++) {
        Page *p = t->slots[i];
        if (p && p->index >= pf && p->index <= pl) page_clear(p, first, last);
    }
    /* Free the empty pages, all but one. Removing a page can move a later
     * one into its slot, so the slot is looked at again. */
    Page *keep = NULL;
    for (size_t i = 0; i < t->nslots;) {
        Page *p = t->slots[i];
        if (p && p->used == 0) {
            if (!keep) {
                keep = p;
            } else if (p != keep) {
                tape_remove_at(t, i);
                continue;
            }
        }
        i++;
    }
    t->empty = keep;
}

PPMP_FN void tape_free(Tape *t) {
    for (size_t i = 0; i < t->nslots; i++) {
        Page *p = t->slots[i];
        if (!p) continue;
        for (int k = 0; k < PPMP_PAGE_CELLS; k++) val_drop(p->cell[k]);
        ppmp_free(p, sizeof *p);
    }
    ppmp_free(t->slots, t->nslots * sizeof *t->slots);
    ppmp_free(t->near, t->nnear * sizeof *t->near);
    memset(t, 0, sizeof *t);
}

PPMP_FN void tape_copy(Tape *dst, const Tape *src) {
    tape_init(dst);
    if (!src->nslots) return;
    dst->nslots = src->nslots;
    dst->count = src->count;
    dst->slots = ppmp_alloc(dst->nslots * sizeof *dst->slots);
    dst->nnear = src->nnear;
    if (src->nnear) {
        dst->near = ppmp_alloc(dst->nnear * sizeof *dst->near);
        memset(dst->near, 0, dst->nnear * sizeof *dst->near);
    }
    for (size_t i = 0; i < src->nslots; i++) {
        Page *p = src->slots[i];
        if (!p) {
            dst->slots[i] = NULL;
            continue;
        }
        Page *q = ppmp_alloc(sizeof *q);
        memcpy(q, p, sizeof *q);
        for (int k = 0; k < PPMP_PAGE_CELLS; k++) val_keep(q->cell[k]);
        dst->slots[i] = q;
        Page **place = tape_place(dst, q->index);
        if (place) *place = q;
        if (src->empty == p) dst->empty = q;
    }
}
