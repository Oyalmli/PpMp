/* The map: a value for each key, for the operations G S A. A key is any value,
 * and keys that are equal are the same key.
 *
 * It is a hash table with key and value side by side, in groups of 8 slots with
 * a tag of one byte for each slot, like the table in far.c. This one is simpler,
 * since a key says nothing about the keys next to it: each one stands alone.
 *
 * The word of a small number says all about it, so finding one takes no look at
 * anything else, and that part is in ppmp.h. A larger key is a value of its
 * own that the map holds. It is found by its limbs.
 *
 * As on the tape, 0 means that there is nothing. A key that gets 0 keeps its
 * slot until the table is made anew, but a large one is let go of at once. */
#include "ppmp.h"

#include <string.h>

#define MAP_MIN 128 /* slots, which is 2 kB */
#define MAP_GONE 1  /* in place of a large key that was let go of */

/* How many slots may be in use. */
static size_t map_room(size_t nslots) { return nslots / 8 * 6; }
static size_t map_bytes(size_t nslots) { return nslots * (sizeof(MapSlot) + 1); }

PPMP_HOT bool map_held(const Map *m, size_t i) {
    return (m->tags[i / MAP_GROUP] >> i % MAP_GROUP * 8 & 0x80) != 0;
}

/* Where the search for a key of any kind starts. */
static MapPlace map_place_any(const Map *m, Val key) {
    return val_is_small(key) ? map_place(m, key) : map_place_of(m, val_hash(key) * m->mix);
}

PPMP_HOT bool map_same(Val held, Val key, bool small) {
    if (held == key) return true;
    return !small && !val_is_small(held) && held != MAP_GONE && val_eq(held, key);
}

static void map_let_go(Val key) {
    if (key != MAP_GONE) val_drop(key);
}

/* The slot of a key, or NULL. In that case *unused is a slot for it, and *passed
 * how many groups the search has passed by. `small` says that the key is small.
 * It is a constant in every call, so there is a version for each. */
PPMP_HOT MapSlot *map_find(const Map *m, Val key, bool small, MapPlace at, size_t *unused, size_t *passed) {
    size_t group = at.group;
    for (*passed = 0;; group = (group + ++*passed) & (m->nslots / MAP_GROUP - 1)) {
        for (uint64_t match = map_match(m->tags[group], at.tag); match; match &= match - 1) {
            MapSlot *s = &m->slots[group * MAP_GROUP + map_first(match)];
            if (map_same(s->key, key, small)) return s;
        }
        uint64_t left = ~m->tags[group] & MAP_TOPS;
        if (left) {
            *unused = group * MAP_GROUP + map_first(left);
            return NULL;
        }
    }
}

/* Makes the table anew, without the zeros, in a size that fits. */
static __attribute__((noinline)) void map_rebuild(Map *m) {
    const Map old = *m;
    size_t live = 0;
    for (size_t i = 0; i < old.nslots; i++) live += map_held(&old, i) && !val_is_zero(old.slots[i].v);
    size_t n = old.nslots ? old.nslots : MAP_MIN;
    while (live * 2 > map_room(n)) n *= 2;
    while (n > MAP_MIN && live * 2 <= map_room(n / 2)) n /= 2;

    /* Allocated first: if this fails, the table is still whole. */
    m->slots = ppmp_alloc(map_bytes(n));
    m->tags = (uint64_t *)(m->slots + n);
    memset(m->tags, 0, n);
    m->nslots = n;
    m->used = live;
    m->steps = 0;
    m->last = NULL;
    if (!m->mix) m->mix = 0x9e3779b97f4a7c15ull;
    m->shift = 64 - __builtin_ctzll(n / MAP_GROUP);
    /* The slots in use are in no order that a processor could foresee, so they
     * are collected without a jump, some at a time. */
    enum { AT_ONCE = 64 };
    for (size_t from = 0; from < old.nslots; from += AT_ONCE) {
        const MapSlot *in[AT_ONCE];
        size_t many = 0;
        for (size_t i = 0; i < AT_ONCE; i++) {
            in[many] = &old.slots[from + i];
            many += map_held(&old, from + i);
        }
        for (size_t k = 0; k < many; k++) {
            const MapSlot s = *in[k];
            if (val_is_zero(s.v)) {
                map_let_go(s.key);
                continue;
            }
            MapPlace at = map_place_any(m, s.key);
            size_t group = at.group, passed = 0;
            uint64_t left;
            while (!(left = ~m->tags[group] & MAP_TOPS)) group = (group + ++passed) & (n / MAP_GROUP - 1);
            unsigned i = (unsigned)map_first(left);
            m->slots[group * MAP_GROUP + i] = s;
            m->tags[group] |= (at.tag & 0xff) << i * 8;
        }
    }
    if (old.nslots) ppmp_free(old.slots, map_bytes(old.nslots));
}

/* The slot of a key, made with the value 0 if there is none. The map takes a
 * count of its own on a new key. */
PPMP_HOT MapSlot *map_make(Map *m, Val key, bool small) {
    if (!m->nslots) map_rebuild(m);
    for (;;) {
        size_t unused, passed;
        const MapPlace at = small ? map_place(m, key) : map_place_any(m, key);
        MapSlot *s = map_find(m, key, small, at, &unused, &passed);
        if (s) return s;
        if (m->used < map_room(m->nslots) && m->steps <= m->used * 4 + 256) {
            s = &m->slots[unused];
            *s = (MapSlot){small ? key : val_keep(key), VAL_ZERO};
            m->tags[unused / MAP_GROUP] |= (at.tag & 0xff) << unused % MAP_GROUP * 8;
            m->used++;
            m->steps += passed;
            return s;
        }
        /* It is full, or the searches are far longer than they should be. */
        if (m->used < map_room(m->nslots)) m->mix = (m->mix ^ m->mix >> 32) * 0xd1342543de82ef95ull | 1;
        map_rebuild(m);
    }
}

/* Puts v, which it takes, in a slot. */
PPMP_HOT void map_put(Map *m, MapSlot *s, Val v, bool small) {
    Val old = s->v;
    s->v = v;
    val_drop(old);
    if (small) {
        m->last_key = s->key;
        m->last = &s->v;
    } else if (val_is_zero(v)) {
        val_drop(s->key);
        s->key = MAP_GONE;
    }
}

PPMP_FN Val map_get_any(const Map *m, Val key) {
    size_t unused, passed;
    if (!m->nslots) return VAL_ZERO;
    const MapPlace at = map_place_any(m, key);
    const MapSlot *s = val_is_small(key) ? map_find(m, key, true, at, &unused, &passed)
                                         : map_find(m, key, false, at, &unused, &passed);
    return s ? s->v : VAL_ZERO;
}

PPMP_FN void map_set_any(Map *m, Val key, Val v) {
    if (val_is_zero(v) && val_is_zero(map_get_any(m, key))) return;
    if (val_is_small(key)) map_put(m, map_make(m, key, true), v, true);
    else map_put(m, map_make(m, key, false), v, false);
}

PPMP_FN Val map_add_any(Map *m, Val key, Val n) {
    if (val_is_zero(n)) return val_keep(map_get_any(m, key));
    const bool small = val_is_small(key);
    MapSlot *s = map_make(m, key, small);
    /* The slot has lent its value: if there is no memory for the sum, the slot
     * still has it. */
    Val sum = val_add(n, s->v);
    s->v = VAL_ZERO;
    map_put(m, s, val_keep(sum), small);
    return sum;
}

PPMP_FN bool map_next(const Map *m, size_t *at, MapSlot **s) {
    while (*at < m->nslots) {
        size_t i = (*at)++;
        if (!map_held(m, i) || val_is_zero(m->slots[i].v)) continue;
        *s = &m->slots[i];
        return true;
    }
    return false;
}

PPMP_FN void map_free(Map *m) {
    for (size_t i = 0; i < m->nslots; i++) {
        if (!map_held(m, i)) continue;
        map_let_go(m->slots[i].key);
        val_drop(m->slots[i].v);
    }
    if (m->nslots) ppmp_free(m->slots, map_bytes(m->nslots));
    memset(m, 0, sizeof *m);
}

PPMP_FN void map_copy(Map *dst, const Map *src) {
    memset(dst, 0, sizeof *dst);
    if (!src->nslots) return;
    Map m = *src;
    m.last = NULL;
    m.slots = ppmp_alloc(map_bytes(m.nslots));
    m.tags = (uint64_t *)(m.slots + m.nslots);
    memcpy(m.slots, src->slots, map_bytes(m.nslots));
    *dst = m;
    for (size_t i = 0; i < m.nslots; i++) {
        if (!map_held(&m, i)) continue;
        if (m.slots[i].key != MAP_GONE) val_keep(m.slots[i].key);
        val_keep(m.slots[i].v);
    }
}
