/* SPDX-License-Identifier: MIT
 * libxtfs: files, and where their blocks are (xtfs.md, sections 5 and 6). */
#include "internal.h"

static uint64_t up(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }
static uint64_t least(uint64_t a, uint64_t b) { return a < b ? a : b; }

int xtfs_grow(xtfs_volume *v, void **p, uint32_t *cap, uint32_t want, size_t item) {
    if (want <= *cap) return 0;
    uint32_t c = *cap ? *cap : 8;
    while (c < want) c = c > UINT32_MAX / 2 ? want : c * 2;
    void *q = xtfs_new(v, c * item);
    if (!q) return XTFS_ENOMEM;
    if (*p) memcpy(q, *p, *cap * item);
    xtfs_del(v, *p, *cap * item);
    *p = q;
    *cap = c;
    return 0;
}

/* ── Nodes ── */

xtfs_node *xtfs_node_new(xtfs_volume *v) {
    xtfs_node *n = xtfs_new(v, sizeof *n);
    if (n) { n->v = v; n->refs = 1; }
    return n;
}

void xtfs_hash(xtfs_node *n) {
    xtfs_node **at = &n->v->table[n->a.id % TABLE];
    n->next_id = *at;
    *at = n;
}

static void unhash(xtfs_node *n) {
    for (xtfs_node **p = &n->v->table[n->a.id % TABLE]; *p; p = &(*p)->next_id)
        if (*p == n) { *p = n->next_id; return; }
}

/* Its memory only. */
void xtfs_node_kill(xtfs_node *n) {
    xtfs_volume *v = n->v;
    for (uint32_t i = 0; i < n->n_dir; ++i) xtfs_del(v, n->dir[i].data, XTFS_BLOCK);
    xtfs_del(v, n->dir, n->cap_dir * sizeof *n->dir);
    xtfs_del(v, n->names, n->cap_names * sizeof *n->names);
    xtfs_del(v, n->ext, n->cap_ext * sizeof *n->ext);
    xtfs_del(v, n->index, n->cap_index * sizeof *n->index);
    xtfs_del(v, n, sizeof *n);
}

xtfs_node *xtfs_root(xtfs_volume *v) { return xtfs_ref(v->root); }
xtfs_node *xtfs_ref(xtfs_node *n) { ++n->refs; return n; }
xtfs_node *xtfs_parent(xtfs_node *n) { return n->parent ? xtfs_ref(n->parent) : NULL; }

void xtfs_put(xtfs_node *n) {
    while (n && --n->refs == 0) {
        xtfs_node *up_ = n->parent;
        if (n->orphan) {            /* (its blocks are marked freed already: two commits and they're back) */
            for (xtfs_node **p = &n->v->orphans; *p; p = &(*p)->next_orphan)
                if (*p == n) { *p = n->next_orphan; break; }
        } else unhash(n);
        xtfs_node_kill(n);
        n = up_;
    }
}

int xtfs_decode(xtfs_node *n, const uint8_t *e) {
    n->a.kind = e[2];
    n->name_len = e[3];
    n->a.mode = get16(e + 4) & 0777;
    n->levels = e[6];
    n->tops = e[7];
    n->a.id = get64(e + 8);
    n->a.size = get64(e + 16);
    n->a.mtime = (int64_t)get64(e + 24);
    n->a.btime = (int64_t)get64(e + 32);
    n->a.uid = get32(e + 40);
    n->a.gid = get32(e + 44);
    n->a.flags = get32(e + 48);
    memcpy(n->top, e + 64, sizeof n->top);
    memcpy(n->name, e + ENTRY, n->name_len);
    if ((n->a.kind != XTFS_FILE && n->a.kind != XTFS_DIR) || n->levels > EXT_LEVELS || n->tops > INLINE
        || (n->levels && !n->tops) || n->a.id == 0 || n->a.id >= n->v->next_id || n->a.size > MAX_SIZE)
        return xtfs_fail(n->v, XTFS_ECORRUPT);
    if (n->a.kind == XTFS_DIR && (n->a.size == 0 || n->a.size % XTFS_BLOCK || n->a.size / XTFS_BLOCK > DIR_BLOCKS))
        return xtfs_fail(n->v, XTFS_ECORRUPT);
    if (n->levels) n->a.blocks = up(n->a.size, XTFS_BLOCK);          /* (till they're read) */
    else for (unsigned i = 0; i < n->tops; ++i)
        if (get64(n->top + i * 16)) n->a.blocks += get32(n->top + i * 16 + 8);
    return 0;
}

void xtfs_encode(const xtfs_node *n, uint8_t *e) {
    const uint16_t len = (uint16_t)((ENTRY + n->name_len + 7) & ~7);
    memset(e, 0, len);
    put16(e, len);
    e[2] = n->a.kind;
    e[3] = n->name_len;
    put16(e + 4, n->a.mode);
    e[6] = n->levels;
    e[7] = n->tops;
    put64(e + 8, n->a.id);
    put64(e + 16, n->a.size);
    put64(e + 24, (uint64_t)n->a.mtime);
    put64(e + 32, (uint64_t)n->a.btime);
    put32(e + 40, n->a.uid);
    put32(e + 44, n->a.gid);
    put32(e + 48, n->a.flags);
    memcpy(e + 64, n->top, sizeof n->top);
    memcpy(e + ENTRY, n->name, n->name_len);
}

void xtfs_getattr(const xtfs_node *n, struct xtfs_attr *out) { *out = n->a; }

int xtfs_setattr(xtfs_node *n, const struct xtfs_attr *a, unsigned which) {
    int e = xtfs_writable(n->v);
    if (!e) e = xtfs_room(n, NULL, 0, true);
    if (e) return e;
    if (which & XTFS_SET_MODE) n->a.mode = a->mode & 0777;
    if (which & XTFS_SET_OWNER) { n->a.uid = a->uid; n->a.gid = a->gid; }
    if (which & XTFS_SET_TIME) n->a.mtime = a->mtime;
    if (which & XTFS_SET_FLAGS) n->a.flags = a->flags;
    xtfs_touch(n);
    return 0;
}

/* ── Extents ── */

static uint64_t end_of(const xtfs_node *n) {
    return n->n_ext ? n->ext[n->n_ext - 1].at + n->ext[n->n_ext - 1].count : 0;
}

/* Extent blocks for so many extents. */
static uint64_t index_blocks(uint64_t extents) {
    uint64_t sum = 0;
    while (extents > INLINE) sum += extents = up(extents, PER_EXT);
    return sum;
}

static int add_ext(xtfs_node *n, const uint8_t *p) {
    const uint64_t start = get64(p), at = end_of(n);
    const uint32_t count = get32(p + 8);
    if (count == 0 || (start ? !xtfs_inside(n->v, start, count) : n->a.kind == XTFS_DIR)
        || at + count > up(n->a.size, XTFS_BLOCK))
        return xtfs_fail(n->v, XTFS_ECORRUPT);
    const int e = xtfs_grow(n->v, (void **)&n->ext, &n->cap_ext, n->n_ext + 1, sizeof *n->ext);
    if (e) return e;
    n->ext[n->n_ext++] = (struct ext){at, start, count};
    if (start) n->a.blocks += count;
    return 0;
}

/* The extents under the pointer at p. (Each block has one at least, and says where in the file it
 * is: going round in circles isn't possible.) */
static int read_index(xtfs_node *n, const uint8_t *p, unsigned depth) {
    xtfs_volume *v = n->v;
    const uint64_t block = get64(p), at = get64(p + 8);
    if (!xtfs_inside(v, block, 1) || at != end_of(n)) return xtfs_fail(v, XTFS_ECORRUPT);
    int e = xtfs_grow(v, (void **)&n->index, &n->cap_index, n->n_index + 1, sizeof *n->index);
    if (e) return e;
    n->index[n->n_index++] = block;
    uint8_t *b = xtfs_new(v, XTFS_BLOCK);
    if (!b) return XTFS_ENOMEM;
    e = xtfs_rd(v, block, 1, b);
    const unsigned count = get16(b + 26);
    if (!e && (!xtfs_sealed(b, "XTEX") || get64(b + 8) != n->a.id || get64(b + 16) != at
               || get16(b + 24) != depth || count == 0 || count > PER_EXT))
        e = xtfs_fail(v, XTFS_ECORRUPT);
    for (unsigned i = 0; i < count && !e; ++i)
        e = depth ? read_index(n, b + HEAD + i * 16, depth - 1) : add_ext(n, b + HEAD + i * 16);
    xtfs_del(v, b, XTFS_BLOCK);
    return e;
}

int xtfs_load_ext(xtfs_node *n) {
    if (n->loaded) return 0;
    const uint64_t guess = n->a.blocks;
    int e = 0;
    n->a.blocks = 0;
    for (unsigned i = 0; i < n->tops && !e; ++i)
        e = n->levels ? read_index(n, n->top + i * 16, n->levels - 1u) : add_ext(n, n->top + i * 16);
    if (e) { n->n_ext = n->n_index = 0; n->a.blocks = guess; }
    else n->loaded = true;
    return e;
}

/* The extent with it, or n_ext: it's past the last. */
static uint32_t find(const xtfs_node *n, uint64_t at) {
    if (at >= end_of(n)) return n->n_ext;
    uint32_t lo = 0, hi = n->n_ext;
    while (hi - lo > 1) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (n->ext[mid].at <= at) lo = mid; else hi = mid;
    }
    return lo;
}

/* Where block `at` of the file is (0: a hole), and how many from it on are together. */
void xtfs_map_at(const xtfs_node *n, uint64_t at, uint64_t *start, uint64_t *count) {
    const uint32_t i = find(n, at);
    if (i == n->n_ext) { *start = 0; *count = MAX_SIZE / XTFS_BLOCK; return; }
    const uint64_t in = at - n->ext[i].at;
    *start = n->ext[i].start ? n->ext[i].start + in : 0;
    *count = n->ext[i].count - in;
}

static void let_go(xtfs_node *n, uint64_t start, uint64_t count) {
    if (!start) return;
    n->a.blocks -= count;
    if (n->orphan) xtfs_orphan_blocks(n->v, start, count);      /* (not in use on the disk already) */
    else xtfs_give(n->v, start, count);
}

int xtfs_splice_room(xtfs_node *n, uint64_t at) {
    const uint64_t end = end_of(n);
    const uint64_t want = n->n_ext + UINT64_C(3) + (at > end ? up(at - end, UINT32_MAX) : 0);
    if (want > UINT64_C(4) * PER_EXT * PER_EXT * PER_EXT) return XTFS_EFBIG;
    return xtfs_grow(n->v, (void **)&n->ext, &n->cap_ext, (uint32_t)want, sizeof *n->ext);
}

static void join(struct ext *to, unsigned *n, struct ext e) {
    if (e.count == 0) return;
    struct ext *last = *n ? &to[*n - 1] : NULL;
    if (last && (e.start ? last->start && last->start + last->count == e.start : !last->start)
        && e.count <= UINT32_MAX - last->count)
        last->count += e.count;
    else to[(*n)++] = e;
}

/* Blocks `at` to at + count are at `start` now. They were in one extent, or past the last. */
void xtfs_splice(xtfs_node *n, uint64_t at, uint32_t count, uint64_t start) {
    struct ext to[5];
    unsigned k = 0;
    n->ext_dirty = true;
    n->a.blocks += count;
    for (uint64_t end; (end = end_of(n)) < at;)
        n->ext[n->n_ext++] = (struct ext){end, 0, (uint32_t)least(at - end, UINT32_MAX)};
    const uint32_t i = find(n, at);
    const uint32_t from = i ? i - 1 : 0;
    uint32_t past = i;
    if (i) join(to, &k, n->ext[i - 1]);
    if (i < n->n_ext) {
        const struct ext was = n->ext[i];
        const uint32_t in = (uint32_t)(at - was.at), right = was.count - in - count;
        let_go(n, was.start ? was.start + in : 0, count);
        join(to, &k, (struct ext){was.at, was.start, in});
        join(to, &k, (struct ext){at, start, count});
        join(to, &k, (struct ext){at + count, was.start ? was.start + in + count : 0, right});
        past = i + 1;
        if (past < n->n_ext) join(to, &k, n->ext[past++]);
    } else join(to, &k, (struct ext){at, start, count});
    memmove(n->ext + from + k, n->ext + past, (n->n_ext - past) * sizeof *n->ext);
    memcpy(n->ext + from, to, k * sizeof *to);
    n->n_ext = n->n_ext - past + from + k;
    if (n->orphan) xtfs_orphan_blocks(n->v, start, count);       /* (no entry has them: not in use on the disk) */
}

void xtfs_cut(xtfs_node *n, uint64_t at) {
    while (end_of(n) > at) {
        struct ext *e = &n->ext[n->n_ext - 1];
        const uint32_t keep = e->at < at ? (uint32_t)(at - e->at) : 0;
        let_go(n, e->start ? e->start + keep : 0, e->count - keep);
        if (keep) e->count = keep; else --n->n_ext;
        n->ext_dirty = true;
    }
}

/* The extents to the disk (all of them again), and what the entry says of them. */
int xtfs_store_ext(xtfs_node *n) {
    xtfs_volume *v = n->v;
    if (!n->ext_dirty) return 0;
    for (uint32_t i = 0; i < n->n_index; ++i) xtfs_give(v, n->index[i], 1);
    n->n_index = 0;
    memset(n->top, 0, sizeof n->top);
    n->levels = 0;
    int e = xtfs_grow(v, (void **)&n->index, &n->cap_index, (uint32_t)index_blocks(n->n_ext), sizeof *n->index);
    if (e) return e;
    uint64_t items = n->n_ext, span = 1;        /* on this level; extents each of them stands for */
    uint32_t below = 0;                         /* where in the index the level below begins */
    while (items > INLINE) {
        const uint32_t begin = n->n_index;
        for (uint64_t i = 0; i < items; i += PER_EXT) {
            uint8_t *b = v->scratch;
            const uint32_t count = (uint32_t)least(items - i, PER_EXT);
            memset(b, 0, XTFS_BLOCK);
            put64(b + 8, n->a.id);
            put64(b + 16, n->ext[i * span].at);
            put16(b + 24, n->levels);
            put16(b + 26, (uint16_t)count);
            for (uint32_t k = 0; k < count; ++k) {
                uint8_t *p = b + HEAD + k * 16;
                const struct ext *x = &n->ext[(i + k) * span];
                if (n->levels) { put64(p, n->index[below + i + k]); put64(p + 8, x->at); }
                else { put64(p, x->start); put32(p + 8, x->count); }
            }
            xtfs_seal(b, "XTEX");
            uint64_t at;
            uint32_t got;
            if ((e = xtfs_take(v, 0, 1, &at, &got)) || (e = xtfs_wr(v, at, 1, b))) return e;
            n->index[n->n_index++] = at;
        }
        items = up(items, PER_EXT);
        span *= PER_EXT;
        below = begin;
        ++n->levels;
    }
    n->tops = (uint8_t)items;
    for (uint32_t i = 0; i < items; ++i) {
        uint8_t *p = n->top + i * 16;
        const struct ext *x = &n->ext[i * span];
        if (n->levels) { put64(p, n->index[below + i]); put64(p + 8, x->at); }
        else { put64(p, x->start); put32(p + 8, x->count); }
    }
    n->ext_dirty = false;
    return 0;
}

/* ── What has changed, and the room it takes to store ── */

static uint64_t cost(const xtfs_node *n, uint32_t more) {
    return n->dirty_dir + more + index_blocks(n->n_ext + UINT64_C(2) * (n->dirty_dir + more));
}

void xtfs_need(xtfs_node *n) {
    const uint64_t now = !n->in_dirty || n->orphan ? 0 : n->ext_dirty || n->dirty_dir ? cost(n, 0) : 0;
    n->v->need = n->v->need - n->need + now;
    n->need = now;
}

/* It's changed, so its entry is, and the directory that's in, up to the root. */
void xtfs_touch(xtfs_node *n) {
    if (n->orphan) return;
    n->v->changed = true;
    for (; n; n = n->parent) {
        if (!n->in_dirty) {
            n->in_dirty = true;
            n->next_dirty = n->v->dirty;
            n->v->dirty = xtfs_ref(n);
        }
        xtfs_need(n);
        if (n->parent) xtfs_dir_dirty(n->parent, n->block);
    }
}

int xtfs_writable(const xtfs_volume *v) { return v->failed ? v->failed : v->read_only ? XTFS_EROFS : 0; }

/* Is there room for so many blocks more, and for storing n (and other), afterwards? If it's only
 * that freed blocks are waiting, they're waited for. */
int xtfs_room(xtfs_node *n, xtfs_node *other, uint64_t blocks, bool deleting) {
    xtfs_volume *v = n->v;
    for (int tries = 0;; ++tries) {
        uint64_t want = blocks + v->need + (deleting ? 0 : v->reserve) + index_blocks(2 * blocks + 8) + 2;
        for (const xtfs_node *p = n; p; p = p->parent) want += cost(p, 2);
        for (const xtfs_node *p = other; p; p = p->parent) want += cost(p, 2);
        if (v->usable >= want) return 0;
        if (tries == 2 || v->free < want) return XTFS_ENOSPC;
        const int e = xtfs_commit_now(v);
        if (e) return e;
    }
}

/* Its entry is gone from its directory: gone itself once nobody has it open. */
void xtfs_detach(xtfs_node *n) {
    xtfs_volume *v = n->v;
    const bool open = n->refs > 1u + n->in_dirty;       /* (one is the caller's) */
    for (uint32_t i = 0; i < n->n_index; ++i) xtfs_give(v, n->index[i], 1);
    n->n_index = 0;
    if (!open) xtfs_cut(n, 0);
    unhash(n);
    n->orphan = true;
    n->next_orphan = v->orphans;
    v->orphans = n;
    for (uint32_t i = 0; i < n->n_ext; ++i)
        if (n->ext[i].start) xtfs_orphan_blocks(v, n->ext[i].start, n->ext[i].count);
    xtfs_need(n);
    xtfs_node *dir = n->parent;
    n->parent = NULL;
    xtfs_put(dir);
}

/* ── Contents ── */

int64_t xtfs_read(xtfs_node *n, uint64_t at, void *to, size_t len) {
    xtfs_volume *v = n->v;
    uint8_t *out = to;
    if (n->a.kind != XTFS_FILE) return XTFS_EISDIR;
    const int e = xtfs_load_ext(n);
    if (e) return e;
    if (at >= n->a.size) return 0;
    len = (size_t)least(least(len, n->a.size - at), INT64_MAX);
    size_t done = 0;
    while (done < len) {
        const uint32_t in = (uint32_t)(at % XTFS_BLOCK);
        const size_t left = len - done;
        uint64_t start, count;
        size_t bytes;
        xtfs_map_at(n, at / XTFS_BLOCK, &start, &count);
        if (!start) {
            bytes = (size_t)least(left, count * XTFS_BLOCK - in);
            memset(out, 0, bytes);
        } else if (in || left < XTFS_BLOCK) {
            bytes = (size_t)least(left, XTFS_BLOCK - in);
            if (xtfs_rd(v, start, 1, v->scratch)) return done ? (int64_t)done : XTFS_EIO;
            memcpy(out, v->scratch + in, bytes);
        } else {
            const uint32_t blocks = (uint32_t)least(least(left / XTFS_BLOCK, count), 1u << 16);
            bytes = (size_t)blocks * XTFS_BLOCK;
            if (xtfs_rd(v, start, blocks, out)) return done ? (int64_t)done : XTFS_EIO;
        }
        out += bytes;
        at += bytes;
        done += bytes;
    }
    return (int64_t)done;
}

/* Block b of the file, some of it new, to `to`. The rest is as it was at `was` (0: zeros). */
static int part(xtfs_node *n, uint64_t b, uint64_t was, uint64_t to, uint32_t in, const uint8_t *from, uint32_t bytes) {
    xtfs_volume *v = n->v;
    uint8_t *s = v->scratch;
    const uint64_t begin = b * XTFS_BLOCK;
    if (was && begin < n->a.size) {
        const int e = xtfs_rd(v, was, 1, s);
        if (e) return e;
        if (n->a.size - begin < XTFS_BLOCK) memset(s + (n->a.size - begin), 0, XTFS_BLOCK - (size_t)(n->a.size - begin));
    } else memset(s, 0, XTFS_BLOCK);
    if (from) memcpy(s + in, from, bytes); else memset(s + in, 0, bytes);
    return xtfs_wr(v, to, 1, s);
}

/* So many bytes at most, from `at` on: how many were written. */
static int64_t put(xtfs_node *n, uint64_t at, const uint8_t *from, size_t len) {
    xtfs_volume *v = n->v;
    const uint64_t b = at / XTFS_BLOCK;
    const uint32_t in = (uint32_t)(at % XTFS_BLOCK);
    uint64_t was, count, to = 0;
    uint32_t got = 0;
    xtfs_map_at(n, b, &was, &count);
    const uint32_t want = (uint32_t)least(least(up(in + (uint64_t)len, XTFS_BLOCK), count), PER_MAP);
    int e = 0;
    if (was) got = xtfs_fresh_run(v, was, want);
    const bool same = got != 0;                 /* no committed state has them: written over */
    if (same) to = was;
    else {
        uint64_t near = 0, k;
        if (b) xtfs_map_at(n, b - 1, &near, &k);
        if ((e = xtfs_splice_room(n, b)) || (e = xtfs_take(v, near ? near + 1 : 0, want, &to, &got))) return e;
    }
    const size_t bytes = (size_t)least(len, (uint64_t)got * XTFS_BLOCK - in);
    size_t done = 0;
    while (done < bytes && !e) {
        const uint64_t k = (in + done) / XTFS_BLOCK;
        const uint32_t off = (uint32_t)((in + done) % XTFS_BLOCK);
        size_t now = bytes - done;
        if (off || now < XTFS_BLOCK) {
            now = (size_t)least(now, XTFS_BLOCK - off);
            e = part(n, b + k, was ? was + k : 0, to + k, off, from + done, (uint32_t)now);
        } else {
            now -= now % XTFS_BLOCK;
            e = xtfs_wr(v, to + k, (uint32_t)(now / XTFS_BLOCK), from + done);
        }
        done += now;
    }
    if (e) {
        if (!same) xtfs_give(v, to, got);
        return e;
    }
    if (!same) xtfs_splice(n, b, got, to);
    if (at + bytes > n->a.size) n->a.size = at + bytes;
    return (int64_t)bytes;
}

int64_t xtfs_write(xtfs_node *n, uint64_t at, const void *from, size_t len) {
    enum { STEP = 4 << 20 };
    xtfs_volume *v = n->v;
    int e = xtfs_writable(v);
    if (e) return e;
    if (n->a.kind != XTFS_FILE) return XTFS_EISDIR;
    if (at > MAX_SIZE || len > MAX_SIZE - at) return XTFS_EFBIG;
    if ((e = xtfs_load_ext(n))) return e;
    size_t done = 0;
    while (done < len && !e) {
        size_t step = (size_t)least(len - done, STEP), k = 0;
        if ((e = xtfs_room(n, NULL, step / XTFS_BLOCK + 2, false))) break;
        while (k < step) {
            const int64_t w = put(n, at + done + k, (const uint8_t *)from + done + k, step - k);
            if (w < 0) { e = (int)w; break; }
            k += (size_t)w;
        }
        if (k) {
            n->a.mtime = v->io.now(v->io.ctx);
            xtfs_touch(n);
        }
        done += k;
    }
    return done ? (int64_t)done : e;
}

int xtfs_truncate(xtfs_node *n, uint64_t size) {
    xtfs_volume *v = n->v;
    int e = xtfs_writable(v);
    if (e) return e;
    if (n->a.kind != XTFS_FILE) return XTFS_EISDIR;
    if (size > MAX_SIZE) return XTFS_EFBIG;
    if ((e = xtfs_load_ext(n)) || (e = xtfs_room(n, NULL, 2, true))) return e;
    if (size < n->a.size) {
        const uint64_t b = size / XTFS_BLOCK;
        const uint32_t in = (uint32_t)(size % XTFS_BLOCK);
        uint64_t was, count, to;
        uint32_t got;
        xtfs_map_at(n, b, &was, &count);
        if (in && was) {                        /* what's past the end is zeros, for when it grows again */
            if (xtfs_fresh_run(v, was, 1)) e = part(n, b, was, was, in, NULL, XTFS_BLOCK - in);
            else if (!(e = xtfs_splice_room(n, b)) && !(e = xtfs_take(v, was, 1, &to, &got))) {
                if ((e = part(n, b, was, to, in, NULL, XTFS_BLOCK - in))) xtfs_give(v, to, 1);
                else xtfs_splice(n, b, 1, to);
            }
            if (e) return e;
        }
        xtfs_cut(n, up(size, XTFS_BLOCK));
    }
    n->a.size = size;
    n->a.mtime = v->io.now(v->io.ctx);
    xtfs_touch(n);
    return v->failed;
}
