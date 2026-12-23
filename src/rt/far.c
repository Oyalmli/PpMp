/* The far part of the tape: cells that lie anywhere on it. Programs use such
 * cells as a map, with a name or a pair of coordinates as the position, so
 * most of them stand alone, but some programs do walk along a row of cells.
 *
 * The cells are in one hash table, position and value side by side, in groups
 * of 8 slots. Each slot has a tag of one byte too, and the 8 tags of a group
 * are one number, so a search compares them all at once. It looks at a slot
 * only if its tag is right, and at the next group only if this one is full. So
 * the table can be quite full, and to find out that a cell is empty, which is
 * how a program asks whether it has seen something, takes the tags alone.
 *
 * Where a stretch of 32 cells gets two neighbours, or more than FAR_ALONE
 * cells, they move to a page, and the table holds the page instead. All cells
 * of a stretch have the same tag and start their search at the same group, so
 * one search finds the cell or its page, or that there is neither.
 *
 * A slot is never used for another cell until the table is made anew, not even
 * if its cell is set to 0 or moves to a page. So a search comes by the cells of
 * a stretch in the order in which they were added, and as a page takes the slot
 * of the first one, it is found before anything that was there earlier. */
#include "ppmp.h"

#include <string.h>

#define FAR_ALONE 3 /* cells of a stretch in the table, if none are neighbours */
#define FAR_GROUP 8 /* slots */
#define FAR_MIN 128 /* slots, which is 2 kB */

/* A tag is 0 for a slot that was never used, and else 0x80 and 7 bits of the hash. */
#define FAR_ONES 0x0101010101010101ull
#define FAR_TOPS (FAR_ONES << 7)

/* What a slot holds: a value or a page. Values are even or 1 more than a
 * multiple of 8, the address of a Big. */
PPMP_HOT bool far_is_page(Val v) { return (v & 7) == 3; }
PPMP_HOT Page *far_page(Val v) { return (Page *)(uintptr_t)(v - 3); }
PPMP_HOT Val far_of_page(const Page *p) { return (Val)(uintptr_t)p + 3; }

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

/* Multiplying by a number near 2^64 divided by the golden ratio spreads
 * positions with equal steps between them, the most common kind, better than
 * chance would. Now and then there is a step it does badly on, and then far_set
 * changes f->mix. The highest bits say in which group to start. */
#define FAR_MIX 0x9e3779b97f4a7c15ull
PPMP_HOT uint64_t far_hash(const Far *f, int64_t pos) {
    return (uint64_t)(pos >> PPMP_PAGE_BITS) * f->mix;
}
/* With equal steps, the hashes in one group have equal steps between them too,
 * and with some of those the same seven bits would be equal in all of them. So
 * this mixes two parts of the hash. */
PPMP_HOT uint64_t far_tag(uint64_t hash) {
    return ((hash ^ hash << 13) >> 35 & 0x7f) | 0x80;
}

PPMP_HOT bool far_same_page(int64_t a, int64_t b) {
    return ((uint64_t)a ^ (uint64_t)b) < PPMP_PAGE_CELLS;
}

/* The tags of a group that may be equal to the one that all of `tag` consists
 * of, as the highest bit of each. A wrong one is possible, a missing one not. */
PPMP_HOT uint64_t far_match(uint64_t tags, uint64_t tag) {
    uint64_t x = tags ^ tag;
    return (x - FAR_ONES) & ~x & FAR_TOPS;
}
/* The slots of a group that were never used, in the same way. */
PPMP_HOT uint64_t far_unused(uint64_t tags) { return ~tags & FAR_TOPS; }
PPMP_HOT size_t far_first(uint64_t bits) { return (size_t)__builtin_ctzll(bits) / 8; }

PPMP_HOT void far_put_tag(Far *f, size_t i, uint64_t tag) {
    f->tags[i / FAR_GROUP] |= tag << i % FAR_GROUP * 8;
}

/* Goes through the slots that may hold a cell of the stretch of pos, or its
 * page: `for (Search s = far_search(f, pos); far_more(f, &s);)` with the slot
 * in s.i each time. At the end s.i is a slot that was never used. */
typedef struct Search {
    uint64_t tag, match;
    size_t group, passed, i;
} Search;
PPMP_HOT Search far_search(const Far *f, int64_t pos) {
    uint64_t hash = far_hash(f, pos), tag = far_tag(hash) * FAR_ONES;
    size_t group = (size_t)(hash >> f->shift);
    /* The cell is mostly there, so do not wait for the tags to say so. */
    __builtin_prefetch(&f->slots[group * FAR_GROUP]);
    return (Search){tag, far_match(f->tags[group], tag), group, 0, 0};
}
PPMP_HOT bool far_more(const Far *f, Search *s) {
    while (!s->match) {
        uint64_t unused = far_unused(f->tags[s->group]);
        if (unused) {
            s->i = s->group * FAR_GROUP + far_first(unused);
            return false;
        }
        s->group = (s->group + ++s->passed) & (f->nslots / FAR_GROUP - 1);
        s->match = far_match(f->tags[s->group], s->tag);
    }
    s->i = s->group * FAR_GROUP + far_first(s->match);
    s->match &= s->match - 1;
    return true;
}

/* The place of a page among those used not long ago. A program that goes back
 * and forth between some pages finds them there without a search. */
#define FAR_RECENT 64
PPMP_HOT Recent *far_recent(const Far *f, int64_t pos) {
    return &f->recent[far_hash(f, pos) >> 32 & (FAR_RECENT - 1)];
}

/* Remembers the cells of slot c as those used last, and returns the one at pos. */
PPMP_HOT Val *far_use(Far *f, Cell *c, int64_t pos) {
    if (far_is_page(c->v)) {
        f->last = pos & -(int64_t)PPMP_PAGE_CELLS;
        f->nlast = PPMP_PAGE_CELLS;
        f->last_cell = far_page(c->v)->cell;
        *far_recent(f, pos) = (Recent){f->last, f->last_cell};
        return &f->last_cell[pos - f->last];
    }
    f->last = pos;
    f->nlast = 1;
    return f->last_cell = &c->v;
}

PPMP_IN Val far_get(Far *f, int64_t pos) {
    if (!f->nslots) return VAL_ZERO;
    if (f->npages) {
        const Recent *r = far_recent(f, pos);
        if (r->first == (pos & -(int64_t)PPMP_PAGE_CELLS)) {
            f->last = r->first;
            f->nlast = PPMP_PAGE_CELLS;
            f->last_cell = r->cell;
            return r->cell[pos & (PPMP_PAGE_CELLS - 1)];
        }
    }
    for (Search s = far_search(f, pos); far_more(f, &s);) {
        Cell *c = &f->slots[s.i];
        const Val v = c->v;
        if (c->pos == pos && __builtin_expect(!far_is_page(v), 1)) {
            f->last = pos;
            f->nlast = 1;
            f->last_cell = &c->v;
            return v;
        }
        if (far_same_page(c->pos, pos) && far_is_page(v)) return *far_use(f, c, pos);
    }
    return VAL_ZERO;
}

/* How many slots may be in use. */
static size_t far_room(size_t nslots) { return nslots / 8 * 6; }

static void far_drop_page(Far *f, Cell *c) {
    Recent *r = far_recent(f, c->pos);
    if (r->cell == far_page(c->v)->cell) r->first = 1;
    ppmp_free(far_page(c->v), sizeof(Page));
    c->v = VAL_ZERO;
    f->npages--;
}

/* Does slot i hold anything but 0? */
PPMP_HOT bool far_held(const Far *f, size_t i) {
    return (f->tags[i / FAR_GROUP] >> i % FAR_GROUP * 8 & 0x80) != 0;
}
PPMP_HOT bool far_live(const Far *f, size_t i) { return far_held(f, i) && !val_is_zero(f->slots[i].v); }

/* Frees the pages without values. A cell that is set to 0 may have been the
 * last of its page, but looking at the page each time would be slow. So the
 * cells are counted, and the pages looked at when there are so many of them
 * that the work and the memory stay in proportion. */
static void far_sweep(Far *f) {
    if (f->zeroed < f->npages * 4 + f->nslots / 4 + 64) return;
    f->zeroed = 0;
    f->nlast = 0;
    for (size_t i = 0; f->npages && i < f->nslots; i++)
        if (far_held(f, i) && far_is_page(f->slots[i].v) && !page_used(far_page(f->slots[i].v)))
            far_drop_page(f, &f->slots[i]);
}

/* The number of bits in the index of a page, or 0 below cell 0. */
PPMP_FN int page_bits(int64_t index) {
    return index > 0 ? 64 - __builtin_clzll((uint64_t)index) : 0;
}
/* Counts one more stretch. The numbers are only needed where a window can be. */
PPMP_HOT void far_count(Far *f, int64_t pos) {
    if ((uint64_t)pos < (uint64_t)1 << 32) f->sizes[page_bits(pos >> PPMP_PAGE_BITS)]++;
}

/* The slots, their tags and the recent pages are one piece of memory. */
static size_t far_bytes(size_t nslots) { return nslots * (sizeof(Cell) + 1) + FAR_RECENT * sizeof(Recent); }
static void far_new_slots(Far *f, size_t nslots) {
    f->slots = ppmp_alloc(far_bytes(nslots));
    f->tags = (uint64_t *)(f->slots + nslots);
    f->recent = (Recent *)(f->tags + nslots / FAR_GROUP);
    for (int i = 0; i < FAR_RECENT; i++) f->recent[i] = (Recent){1, NULL}; /* no page starts at 1 */
    f->nslots = nslots;
}

/* Makes the table anew, without the zeros, in a size that fits. */
__attribute__((noinline)) PPMP_FN void far_rebuild(Far *f) {
    Far old = *f;
    size_t live = 0;
    for (size_t i = 0; i < old.nslots; i++) live += far_live(&old, i);
    size_t n = old.nslots ? old.nslots : FAR_MIN;
    while (live * 2 > far_room(n)) n *= 2;
    while (n > FAR_MIN && live * 2 <= far_room(n / 2)) n /= 2;

    /* Allocated first: if this fails, the table is still whole. */
    far_new_slots(f, n);
    memset(f->tags, 0, n);
    f->used = live;
    f->nlast = 0;
    f->steps = 0;
    memset(f->sizes, 0, sizeof f->sizes);
    if (!f->mix) f->mix = FAR_MIX;
    f->shift = 64 - __builtin_ctzll(n / FAR_GROUP);
    /* The slots in use are in no order that a processor could foresee, so they
     * are collected without a jump, some at a time. */
    enum { AT_ONCE = 64 };
    for (size_t from = 0; from < old.nslots; from += AT_ONCE) {
        const Cell *in[AT_ONCE];
        size_t many = 0;
        for (size_t i = 0; i < AT_ONCE; i++) {
            in[many] = &old.slots[from + i];
            many += far_held(&old, from + i);
        }
        for (size_t k = 0; k < many; k++) {
            const Cell c = *in[k];
            if (val_is_zero(c.v)) continue;
            bool first = true;
            Search s = far_search(f, c.pos);
            const uint64_t tag = s.tag & 0xff;
            while (far_more(f, &s))
                if (far_same_page(f->slots[s.i].pos, c.pos)) first = false;
            f->slots[s.i] = c;
            far_put_tag(f, s.i, tag);
            if (first) far_count(f, c.pos);
        }
    }
    if (old.slots) ppmp_free(old.slots, far_bytes(old.nslots));
}

/* Moves the cells of a stretch to a page, with v at pos, which has no slot yet. */
__attribute__((noinline)) PPMP_FN void far_add_page(Far *f, int64_t pos, Val v) {
    far_sweep(f);
    Page *p = page_new(pos >> PPMP_PAGE_BITS);
    p->cell[pos & (PPMP_PAGE_CELLS - 1)] = v;
    Cell *to = NULL;
    for (Search s = far_search(f, pos); far_more(f, &s);) {
        Cell *c = &f->slots[s.i];
        if (!far_same_page(c->pos, pos)) continue;
        p->cell[c->pos & (PPMP_PAGE_CELLS - 1)] = c->v;
        c->v = VAL_ZERO;
        if (!to) to = c;
    }
    to->pos = pos;
    to->v = far_of_page(p);
    f->npages++;
    far_use(f, to, pos);
}

PPMP_IN void far_set(Far *f, int64_t pos, Val v) {
    if (!f->nslots) {
        if (val_is_zero(v)) return;
        far_rebuild(f);
    }
    for (;;) {
        unsigned alone = 0, others = 0; /* cells of the same stretch */
        Search s = far_search(f, pos);
        while (far_more(f, &s)) {
            Cell *c = &f->slots[s.i];
            if (c->pos == pos || (far_same_page(c->pos, pos) && far_is_page(c->v))) {
                Val *cell = far_use(f, c, pos), old = *cell;
                *cell = v;
                f->zeroed += val_is_zero(v);
                val_drop(old);
                return;
            }
            if (!far_same_page(c->pos, pos)) continue;
            others++;
            if (val_is_zero(c->v)) continue;
            alone += c->pos - pos == 1 || pos - c->pos == 1 ? FAR_ALONE : 1;
        }
        if (val_is_zero(v)) return;
        if (alone >= FAR_ALONE) {
            far_add_page(f, pos, v);
            return;
        }
        if (f->used < far_room(f->nslots) && f->steps <= f->used * 4 + 256) {
            Cell *c = &f->slots[s.i];
            c->pos = pos;
            c->v = v;
            far_put_tag(f, s.i, s.tag & 0xff);
            f->used++;
            f->steps += s.passed;
            if (!others) far_count(f, pos);
            far_use(f, c, pos);
            return;
        }
        /* It is full, or the searches are far longer than they should be. */
        if (f->used < far_room(f->nslots)) f->mix = (f->mix ^ f->mix >> 32) * 0xd1342543de82ef95ull | 1;
        far_rebuild(f);
    }
}

/* Sets the cells of slot c that lie in first..last to 0. */
static void far_clear_slot(Far *f, Cell *c, int64_t first, int64_t last) {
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
            for (Search s = far_search(f, base); far_more(f, &s);)
                if (far_same_page(f->slots[s.i].pos, base)) far_clear_slot(f, &f->slots[s.i], first, last);
            if (index == pl) return;
        }
    }
    /* A long range: go through the table instead, so the cost follows the
     * memory in use and not the size of the range. */
    size_t left = 0;
    for (size_t i = 0; i < f->nslots; i++) {
        if (!far_live(f, i)) continue;
        Cell *c = &f->slots[i];
        int64_t base = c->pos & -(int64_t)PPMP_PAGE_CELLS;
        if (base <= last && base + (PPMP_PAGE_CELLS - 1) >= first) far_clear_slot(f, c, first, last);
        left += !val_is_zero(c->v);
    }
    if (!left) {
        ppmp_free(f->slots, far_bytes(f->nslots));
        memset(f, 0, sizeof *f);
    } else if (left * 4 < far_room(f->nslots)) {
        far_rebuild(f);
    }
}

PPMP_FN void far_free(Far *f) { far_clear(f, INT64_MIN, INT64_MAX); }

PPMP_FN void far_copy(Far *dst, const Far *src) {
    memset(dst, 0, sizeof *dst);
    if (!src->nslots) return;
    *dst = *src;
    dst->nlast = 0;
    far_new_slots(dst, src->nslots);
    memcpy(dst->slots, src->slots, src->nslots * (sizeof(Cell) + 1));
    for (size_t i = 0; i < dst->nslots; i++) {
        if (!far_held(dst, i)) continue;
        Cell *c = &dst->slots[i];
        if (far_is_page(c->v)) c->v = far_of_page(page_copy(far_page(c->v)));
        else val_keep(c->v);
    }
}

PPMP_FN bool far_next(const Far *f, size_t *at, Row *row) {
    while (*at < f->nslots) {
        size_t i = (*at)++;
        if (!far_live(f, i)) continue;
        Cell *c = &f->slots[i];
        *row = far_is_page(c->v) ? page_row(far_page(c->v)) : (Row){c->pos, 1, &c->v};
        return true;
    }
    return false;
}
