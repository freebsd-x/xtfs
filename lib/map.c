/* SPDX-License-Identifier: MIT
 * libxtfs: which blocks are in use (xtfs.md, sections 4 and 7). */
#include "internal.h"

#define BIT(a, i) ((a)[(i) >> 3] >> ((i) & 7) & 1)
#define SET(a, i) ((a)[(i) >> 3] |= (uint8_t)(1u << ((i) & 7)))
#define CLR(a, i) ((a)[(i) >> 3] &= (uint8_t)~(1u << ((i) & 7)))

static uint32_t ones(const uint8_t *a) {
    uint32_t n = 0;
    for (unsigned i = 0; i < BODY; i += 8) n += (uint32_t)__builtin_popcountll(get64(a + i));
    return n;
}

/* 64 blocks of it: 1 where one may not be taken. */
static uint64_t closed(const struct map *m, unsigned word) {
    uint64_t w = get64(m->used + word * 8);
    if (m->held) w |= get64(m->held + word * 8);
    if (m->freed) w |= get64(m->freed + word * 8);
    return w;
}

bool xtfs_is_fixed(const xtfs_volume *v, uint64_t b) {
    return b < 2 || (b >= 2048 && b < MAP_AT + 2 * v->maps);
}

bool xtfs_inside(const xtfs_volume *v, uint64_t start, uint64_t count) {
    if (count == 0 || start < 2 || start >= v->total || count > v->total - start) return false;
    return start + count <= 2048 || start >= MAP_AT + 2 * v->maps;
}

static uint8_t *aux(xtfs_volume *v, uint8_t **a) {
    if (!*a && !(*a = xtfs_new(v, BODY))) (void)xtfs_fail(v, XTFS_ENOMEM);
    return *a;
}

static bool map_ok(const uint8_t *b, uint64_t i, uint64_t generation) {
    return xtfs_sealed(b, "XTBM") && get64(b + 8) == i && get64(b + 16) >= 1 && get64(b + 16) <= generation;
}

int xtfs_map_load(xtfs_volume *v, bool write) {
    enum { BATCH = 32 };
    uint8_t *two[2] = {xtfs_new(v, BATCH * XTFS_BLOCK), xtfs_new(v, BATCH * XTFS_BLOCK)};
    int e = two[0] && two[1] ? 0 : XTFS_ENOMEM;
    bool tidied = false;
    v->free = v->usable = 0;
    for (uint64_t i = 0; i < v->maps && !e; i += BATCH) {
        const uint32_t n = v->maps - i < BATCH ? (uint32_t)(v->maps - i) : BATCH;
        for (int s = 0; s < 2; ++s)
            if (v->io.read(v->io.ctx, MAP_AT + (uint64_t)s * v->maps + i, n, two[s]) != 0)
                /* Not to be read as one: a block at a time, those that can't be left out. */
                for (uint32_t k = 0; k < n; ++k)
                    if (v->io.read(v->io.ctx, MAP_AT + (uint64_t)s * v->maps + i + k, 1, two[s] + k * XTFS_BLOCK) != 0)
                        memset(two[s] + k * XTFS_BLOCK, 0, XTFS_BLOCK);
        for (uint32_t k = 0; k < n && !e; ++k) {
            struct map *m = &v->map[i + k];
            const uint8_t *b[2] = {two[0] + k * XTFS_BLOCK, two[1] + k * XTFS_BLOCK};
            const bool ok[2] = {map_ok(b[0], i + k, v->generation), map_ok(b[1], i + k, v->generation)};
            if (!(m->used = xtfs_new(v, BODY))) { e = XTFS_ENOMEM; break; }
            if (!ok[0] && !ok[1]) {         /* (nothing's known: nothing may be taken) */
                memset(m->used, 0xff, BODY);
                v->no_map = true;
                continue;
            }
            m->slot = ok[1] && (!ok[0] || get64(b[1] + 16) > get64(b[0] + 16));
            const uint8_t *now = b[m->slot], *was = b[1 - m->slot];
            memcpy(m->used, now + HEAD, BODY);
            /* What's never free, whatever it says. */
            const uint64_t first = (i + k) * PER_MAP;
            for (uint32_t x = 0; x < PER_MAP; ++x) {
                if (first + x >= v->total || xtfs_is_fixed(v, first + x)) SET(m->used, x);
                else if (first + x > 2 && first + x < 2047) x = (uint32_t)(2046 - first);          /* (on to the next that is) */
                else if (first + x + 1 < v->total && first + x >= MAP_AT + 2 * v->maps)
                    x = v->total - first <= PER_MAP ? (uint32_t)(v->total - first - 1) : PER_MAP;
            }
            if (ok[1 - m->slot]) {
                if (get64(now + 16) == v->generation)
                    for (unsigned x = 0; x < BODY; ++x)
                        if (was[HEAD + x] & ~m->used[x]) {
                            if (!m->held && !(m->held = xtfs_new(v, BODY))) { e = XTFS_ENOMEM; break; }
                            m->held[x] = was[HEAD + x] & (uint8_t)~m->used[x];
                        }
            } else {
                v->was_cut = true;
                if (write) {
                    if (v->io.write(v->io.ctx, MAP_AT + (uint64_t)(1 - m->slot) * v->maps + i + k, 1, now) != 0) e = XTFS_EIO;
                    tidied = true;
                }
            }
            m->longest = PER_MAP;
            const uint32_t open = PER_MAP - ones(m->used);
            v->free += open;
            v->usable += open - (m->held ? ones(m->held) : 0);
        }
    }
    if (!e && tidied && v->io.flush(v->io.ctx) != 0) e = XTFS_EIO;
    for (int s = 0; s < 2; ++s) xtfs_del(v, two[s], BATCH * XTFS_BLOCK);
    return e;
}

void xtfs_map_drop(xtfs_volume *v) {
    for (uint64_t i = 0; v->map && i < v->maps; ++i) {
        struct map *m = &v->map[i];
        xtfs_del(v, m->used, BODY);
        xtfs_del(v, m->held, BODY);
        xtfs_del(v, m->freed, BODY);
        xtfs_del(v, m->fresh, BODY);
    }
    xtfs_del(v, v->map, v->maps * sizeof *v->map);
    v->map = NULL;
}

/* The first free run of `want` from `from` on, or else the longest there is. */
static uint32_t find(const struct map *m, uint32_t from, uint32_t want, uint32_t *at) {
    uint32_t best = 0, run = 0, begin = 0;
    for (uint32_t i = from; i < PER_MAP;) {
        const uint64_t w = closed(m, i / 64) >> (i % 64);
        const uint32_t left = 64 - i % 64;
        uint32_t open = w ? (uint32_t)__builtin_ctzll(w) : left;
        if (open > left) open = left;
        if (open) {
            if (!run) begin = i;
            run += open;
            i += open;
            if (run > best) { best = run; *at = begin; }
            if (run >= want) return want;
        }
        if (open < left) {                       /* a closed one: past those with it */
            run = 0;
            const uint64_t shut = ~(w >> open);
            uint32_t n = shut ? (uint32_t)__builtin_ctzll(shut) : left - open;
            i += n > left - open ? left - open : n;
        }
    }
    return best;
}

int xtfs_take(xtfs_volume *v, uint64_t near, uint32_t want, uint64_t *start, uint32_t *got) {
    if (v->failed) return v->failed;
    if (want > PER_MAP) want = PER_MAP;
    if (near < 2 || near >= v->total) near = v->cursor < v->total ? v->cursor : 2;
    const uint64_t home = near / PER_MAP;
    uint64_t where = 0;
    uint32_t best = 0, best_at = 0;
    for (uint64_t k = 0; k <= v->maps && best < want; ++k) {
        const uint64_t i = (home + k) % v->maps;
        struct map *m = &v->map[i];
        if (m->longest <= best) continue;
        uint32_t at = 0;
        const uint32_t from = k == 0 ? (uint32_t)(near % PER_MAP) : 0;
        const uint32_t n = find(m, from, want, &at);
        if (from == 0 && n < want) m->longest = n;
        if (n > best) { best = n; best_at = at; where = i; }
    }
    if (best == 0) return XTFS_ENOSPC;
    struct map *m = &v->map[where];
    if (!aux(v, &m->fresh)) return v->failed;
    for (uint32_t i = best_at; i < best_at + best; ++i) { SET(m->used, i); SET(m->fresh, i); }
    m->dirty = true;
    v->free -= best;
    v->usable -= best;
    *start = where * PER_MAP + best_at;
    *got = best;
    v->cursor = *start + best;
    return 0;
}

/* No longer in use. One no committed state has may be taken again at once. */
void xtfs_give(xtfs_volume *v, uint64_t start, uint64_t count) {
    for (uint64_t b = start; b < start + count; ++b) {
        struct map *m = &v->map[b / PER_MAP];
        const uint32_t i = (uint32_t)(b % PER_MAP);
        if (!BIT(m->used, i)) { (void)xtfs_fail(v, XTFS_ECORRUPT); return; }   /* (two files with it) */
        CLR(m->used, i);
        m->dirty = true;
        ++v->free;
        if (m->fresh && BIT(m->fresh, i)) {
            CLR(m->fresh, i);
            ++v->usable;
            m->longest = PER_MAP;
        } else {
            if (!aux(v, &m->freed)) return;
            SET(m->freed, i);
        }
    }
}

/* Those of a file that's removed but still open: free for the next to mount, not for us. After
 * each commit again (xtfs_map_committed lets them go otherwise). */
void xtfs_orphan_blocks(xtfs_volume *v, uint64_t start, uint64_t count) {
    for (uint64_t b = start; b < start + count; ++b) {
        struct map *m = &v->map[b / PER_MAP];
        const uint32_t i = (uint32_t)(b % PER_MAP);
        if (BIT(m->used, i)) {
            CLR(m->used, i);
            m->dirty = true;
            ++v->free;
        }
        if (!aux(v, &m->freed)) return;
        SET(m->freed, i);
    }
}

uint32_t xtfs_fresh_run(const xtfs_volume *v, uint64_t start, uint32_t count) {
    uint32_t n = 0;
    for (; n < count; ++n) {
        const struct map *m = &v->map[(start + n) / PER_MAP];
        if (!m->fresh || !BIT(m->fresh, (start + n) % PER_MAP)) break;
    }
    return n;
}

int xtfs_map_write(xtfs_volume *v, uint64_t generation) {
    for (uint64_t i = 0; i < v->maps; ++i) {
        const struct map *m = &v->map[i];
        if (!m->dirty) continue;
        uint8_t *b = v->scratch;
        memset(b, 0, HEAD);
        put64(b + 8, i);
        put64(b + 16, generation);
        memcpy(b + HEAD, m->used, BODY);
        xtfs_seal(b, "XTBM");
        const int e = xtfs_wr(v, MAP_AT + (uint64_t)(1 - m->slot) * v->maps + i, 1, b);
        if (e) return e;
    }
    return 0;
}

/* The superblock's safe: what the commit before had may be taken, what this one freed waits. */
void xtfs_map_committed(xtfs_volume *v) {
    for (uint64_t i = 0; i < v->maps; ++i) {
        struct map *m = &v->map[i];
        if (m->dirty) m->slot = 1 - m->slot;
        m->dirty = false;
        if (m->held) {
            uint32_t n = 0;
            for (unsigned x = 0; x < BODY; ++x)
                n += (uint32_t)__builtin_popcount(m->held[x] & ~(m->used[x] | (m->freed ? m->freed[x] : 0)) & 0xff);
            v->usable += n;
            xtfs_del(v, m->held, BODY);
            m->longest = PER_MAP;
        }
        m->held = m->freed;
        m->freed = NULL;
        xtfs_del(v, m->fresh, BODY);
        m->fresh = NULL;
    }
}
