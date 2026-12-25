/* SPDX-License-Identifier: MIT
 * libxtfs: a volume looked over (what fsck_xtfs does). */
#include "internal.h"

struct check {
    xtfs_volume *v;
    uint8_t **seen;               /* like the bitmap: what the files and directories have */
    int64_t wrong;
    bool blind;                   /* something couldn't be read: what it has isn't known */
    void (*say)(void *ctx, const char *what, uint64_t id);
    void *ctx;
};

static void tell(struct check *c, const char *what, uint64_t id) {
    ++c->wrong;
    if (c->say) c->say(c->ctx, what, id);
}

static int mark(struct check *c, uint64_t start, uint64_t count, uint64_t id) {
    bool twice = false;
    for (uint64_t b = start; b < start + count; ++b) {
        uint8_t **m = &c->seen[b / PER_MAP];
        const uint32_t i = (uint32_t)(b % PER_MAP);
        if (!*m && !(*m = xtfs_new(c->v, BODY))) return XTFS_ENOMEM;
        twice |= (*m)[i / 8] >> i % 8 & 1;
        (*m)[i / 8] |= (uint8_t)(1u << i % 8);
    }
    if (twice) { tell(c, "has blocks that another has too", id); c->blind = true; }
    return 0;
}

static int mark_node(struct check *c, xtfs_node *n) {
    int e = n->a.kind == XTFS_DIR ? xtfs_load_dir(n) : xtfs_load_ext(n);
    if (e == XTFS_ENOMEM) return e;
    if (e) { tell(c, n->a.kind == XTFS_DIR ? "directory can't be read" : "file's extents can't be read", n->a.id); c->blind = true; return 0; }
    for (uint32_t i = 0; i < n->n_index && !e; ++i) e = mark(c, n->index[i], 1, n->a.id);
    for (uint32_t i = 0; i < n->n_ext && !e; ++i)
        if (n->ext[i].start) e = mark(c, n->ext[i].start, n->ext[i].count, n->a.id);
    return e;
}

struct at { xtfs_node *dir; uint32_t block, offset; };

static int walk(struct check *c) {
    xtfs_volume *v = c->v;
    struct at *stack = NULL;
    uint32_t cap = 0, n = 0;
    int e = mark_node(c, v->root);
    if (!e) e = xtfs_grow(v, (void **)&stack, &cap, 1, sizeof *stack);
    if (!e) stack[n++] = (struct at){xtfs_ref(v->root), 0, HEAD};
    while (n && !e) {
        struct at *t = &stack[n - 1];
        if (t->block >= t->dir->n_dir) { xtfs_put(t->dir); --n; continue; }
        const uint32_t block = t->block, offset = t->offset;
        const uint8_t *p = t->dir->dir[block].data + offset;
        t->offset += get16(p);
        if (t->offset >= XTFS_BLOCK) { t->offset = HEAD; ++t->block; }
        if (!p[2]) continue;
        /* (Its own name a second time in the directory?) */
        xtfs_node *x;
        e = xtfs_entry_node(t->dir, block, offset, &x);
        if (e == XTFS_ECORRUPT) { tell(c, "entry isn't valid, or is in two places", get64(p + 8)); c->blind = true; e = 0; continue; }
        if (e) break;
        uint32_t b2, o2;
        if (xtfs_find(t->dir, x->name, x->name_len, &b2, &o2) && (b2 != block || o2 != offset))
            tell(c, "has the name of another beside it", x->a.id);
        e = mark_node(c, x);
        if (!e && x->a.kind == XTFS_DIR && x->dir_loaded && !(e = xtfs_grow(v, (void **)&stack, &cap, n + 1, sizeof *stack)))
            stack[n++] = (struct at){xtfs_ref(x), 0, HEAD};
        xtfs_put(x);
    }
    while (n) xtfs_put(stack[--n].dir);
    xtfs_del(v, stack, cap * sizeof *stack);
    return e;
}

int64_t xtfs_check(xtfs_volume *v, int fix, void (*say)(void *ctx, const char *what, uint64_t id), void *ctx) {
    struct check c = {.v = v, .say = say, .ctx = ctx};
    /* Read-only because of the bitmap only: that's what can be put right. */
    const bool only_map = v->no_map && v->failed == XTFS_ECORRUPT && !v->features[1];
    int e = v->read_only || v->failed ? 0 : xtfs_commit(v);
    if (e) return e;
    if (!(c.seen = xtfs_new(v, v->maps * sizeof *c.seen))) return XTFS_ENOMEM;
    if (v->no_map) tell(&c, "a part of the bitmap is lost", 0);
    e = walk(&c);
    uint64_t lost = 0, loose = 0;
    for (uint64_t i = 0; i < v->maps && !e; ++i) {
        const uint64_t first = i * PER_MAP;
        if (!c.seen[i] && !(c.seen[i] = xtfs_new(v, BODY))) { e = XTFS_ENOMEM; break; }
        for (uint32_t x = 0; x < PER_MAP; ++x) {
            const uint8_t bit = (uint8_t)(1u << x % 8);
            if (first + x >= v->total || xtfs_is_fixed(v, first + x)) c.seen[i][x / 8] |= bit;
            const bool used = v->map[i].used[x / 8] & bit, seen = c.seen[i][x / 8] & bit;
            lost += used && !seen;
            loose += seen && !used;
        }
    }
    if (loose) tell(&c, "blocks in use are free in the bitmap", loose);
    if (lost && !c.blind) tell(&c, "blocks nothing uses are taken in the bitmap", lost);
    if (!e && fix && (loose || lost || v->no_map)) {
        if (c.blind) e = XTFS_ECORRUPT;         /* what can't be read would lose its blocks */
        else if (v->read_only) e = XTFS_EROFS;
        else if (v->failed && !only_map) e = v->failed;
        for (uint64_t i = 0; i < v->maps && !e; ++i) {
            struct map *m = &v->map[i];
            if (memcmp(m->used, c.seen[i], BODY) == 0) continue;
            if (!m->freed && !(m->freed = xtfs_new(v, BODY))) { e = XTFS_ENOMEM; break; }
            for (unsigned x = 0; x < BODY; ++x) m->freed[x] |= m->used[x] & (uint8_t)~c.seen[i][x];
            memcpy(m->used, c.seen[i], BODY);
            m->dirty = true;
            m->longest = PER_MAP;
        }
        if (!e) {
            v->free = v->usable = 0;
            for (uint64_t i = 0; i < v->maps; ++i)
                for (unsigned x = 0; x < BODY; ++x) {
                    const struct map *m = &v->map[i];
                    const uint8_t used = m->used[x], shut = used | (m->held ? m->held[x] : 0) | (m->freed ? m->freed[x] : 0);
                    v->free += 8u - (unsigned)__builtin_popcount(used);
                    v->usable += 8u - (unsigned)__builtin_popcount(shut);
                }
            v->no_map = false;
            v->failed = 0;
            e = xtfs_commit_now(v);
        }
    }
    for (uint64_t i = 0; i < v->maps; ++i) xtfs_del(v, c.seen[i], BODY);
    xtfs_del(v, c.seen, v->maps * sizeof *c.seen);
    return e ? e : c.wrong;
}
