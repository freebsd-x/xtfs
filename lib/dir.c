/* SPDX-License-Identifier: MIT
 * libxtfs: directories (xtfs.md, section 5). */
#include "internal.h"

static uint32_t entry_len(size_t name) { return (uint32_t)(ENTRY + name + 7) & ~7u; }

void xtfs_dir_dirty(xtfs_node *dir, uint32_t block) {
    if (dir->dir[block].dirty) return;
    dir->dir[block].dirty = true;
    ++dir->dirty_dir;
}

/* The entries fill it, and each is one. */
static bool entries_ok(const uint8_t *b) {
    uint32_t at = HEAD;
    while (at < XTFS_BLOCK) {
        const uint8_t *e = b + at;
        const uint32_t len = get16(e);
        if (len < 8 || len % 8 || len > XTFS_BLOCK - at) return false;
        if (e[2] != 0 && ((e[2] != XTFS_FILE && e[2] != XTFS_DIR) || len < entry_len(e[3]) || !xtfs_name_ok(e + ENTRY, e[3])))
            return false;
        at += len;
    }
    return true;
}

int xtfs_load_dir(xtfs_node *n) {
    xtfs_volume *v = n->v;
    if (n->a.kind != XTFS_DIR) return XTFS_ENOTDIR;
    if (n->dir_loaded) return 0;
    int e = xtfs_load_ext(n);
    if (e) return e;
    const uint32_t blocks = (uint32_t)(n->a.size / XTFS_BLOCK);
    if (n->a.blocks != blocks) return xtfs_fail(v, XTFS_ECORRUPT);
    if ((e = xtfs_grow(v, (void **)&n->dir, &n->cap_dir, blocks, sizeof *n->dir))) return e;
    for (uint32_t i = 0; i < blocks && !e; ++i) {
        uint64_t start, count;
        uint8_t *b = xtfs_new(v, XTFS_BLOCK);
        if (!b) { e = XTFS_ENOMEM; break; }
        n->dir[n->n_dir++] = (struct dirblock){b, BODY, false};
        xtfs_map_at(n, i, &start, &count);
        e = xtfs_rd(v, start, 1, b);
        if (!e && (!xtfs_sealed(b, "XTDR") || get64(b + 8) != n->a.id || get64(b + 16) != i || !entries_ok(b)))
            e = xtfs_fail(v, XTFS_ECORRUPT);
    }
    if (e) {
        while (n->n_dir) xtfs_del(v, n->dir[--n->n_dir].data, XTFS_BLOCK);
        return e;
    }
    n->dir_loaded = true;
    return 0;
}

int xtfs_store_dir(xtfs_node *n) {
    xtfs_volume *v = n->v;
    for (uint32_t i = 0; i < n->n_dir && n->dirty_dir; ++i) {
        struct dirblock *d = &n->dir[i];
        uint64_t to;
        uint32_t got;
        int e;
        if (!d->dirty) continue;
        memset(d->data, 0, HEAD);
        put64(d->data + 8, n->a.id);
        put64(d->data + 16, i);
        put64(d->data + 24, v->generation + 1);
        xtfs_seal(d->data, "XTDR");
        if ((e = xtfs_splice_room(n, i)) || (e = xtfs_take(v, 0, 1, &to, &got)) || (e = xtfs_wr(v, to, 1, d->data))) return e;
        xtfs_splice(n, i, 1, to);
        d->dirty = false;
        --n->dirty_dir;
    }
    return 0;
}

/* ── Where names are ── */

static uint32_t hash_of(const uint8_t *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) h = (h ^ s[i]) * 16777619u;
    return h ^ h >> 15;
}

static void names_drop(xtfs_node *dir) {
    xtfs_del(dir->v, dir->names, dir->cap_names * sizeof *dir->names);
    dir->names = NULL;
    dir->cap_names = dir->n_names = 0;
}

static void names_put(xtfs_node *dir, uint32_t hash, uint32_t block, uint32_t offset) {
    uint32_t i = hash & (dir->cap_names - 1);
    while (dir->names[i].offset) i = (i + 1) & (dir->cap_names - 1);
    dir->names[i] = (struct name){hash, block, (uint16_t)offset};
    ++dir->n_names;
}

/* All of them anew, with space for as many again. (Without the memory for it, it goes without.) */
static void names_make(xtfs_node *dir) {
    uint32_t n = 0, cap = 256;
    names_drop(dir);
    for (int fill = 0; fill < 2; ++fill) {
        for (uint32_t k = 0; k < dir->n_dir; ++k) {
            const uint8_t *b = dir->dir[k].data;
            for (uint32_t at = HEAD; at < XTFS_BLOCK; at += get16(b + at)) {
                if (!b[at + 2]) continue;
                if (fill) names_put(dir, hash_of(b + at + ENTRY, b[at + 3]), k, at); else ++n;
            }
        }
        if (fill) break;
        while (cap / 4 < n + 1) cap *= 2;
        if (!(dir->names = xtfs_new(dir->v, cap * sizeof *dir->names))) return;
        dir->cap_names = cap;
    }
}

static void names_add(xtfs_node *dir, const uint8_t *name, size_t len, uint32_t block, uint32_t offset) {
    if (!dir->names) return;
    if (dir->n_names + 1 > dir->cap_names / 4 * 3) names_make(dir);     /* (it's in its block already) */
    else names_put(dir, hash_of(name, len), block, offset);
}

static void names_gone(xtfs_node *dir, const uint8_t *name, size_t len, uint32_t block, uint32_t offset) {
    if (!dir->names) return;
    for (uint32_t i = hash_of(name, len) & (dir->cap_names - 1); dir->names[i].offset; i = (i + 1) & (dir->cap_names - 1))
        if (dir->names[i].block == block && dir->names[i].offset == offset) { dir->names[i].offset = 1; return; }
}

static bool is(const uint8_t *e, const uint8_t *name, size_t len) {
    return e[2] && e[3] == len && memcmp(e + ENTRY, name, len) == 0;
}

bool xtfs_find(xtfs_node *dir, const uint8_t *name, size_t len, uint32_t *block, uint32_t *offset) {
    if (!dir->names && dir->n_dir > 4) names_make(dir);
    if (dir->names) {
        const uint32_t h = hash_of(name, len);
        for (uint32_t i = h & (dir->cap_names - 1); dir->names[i].offset; i = (i + 1) & (dir->cap_names - 1)) {
            const struct name *n = &dir->names[i];
            if (n->offset == 1 || n->hash != h || !is(dir->dir[n->block].data + n->offset, name, len)) continue;
            *block = n->block;
            *offset = n->offset;
            return true;
        }
        return false;
    }
    for (uint32_t i = 0; i < dir->n_dir; ++i) {
        const uint8_t *b = dir->dir[i].data;
        for (uint32_t at = HEAD; at < XTFS_BLOCK; at += get16(b + at))
            if (is(b + at, name, len)) {
                *block = i;
                *offset = at;
                return true;
            }
    }
    return false;
}

static bool find(xtfs_node *dir, const char *name, size_t len, uint32_t *block, uint32_t *offset) {
    return xtfs_find(dir, (const uint8_t *)name, len, block, offset);
}

int xtfs_entry_node(xtfs_node *dir, uint32_t block, uint32_t offset, xtfs_node **out) {
    xtfs_volume *v = dir->v;
    const uint8_t *e = dir->dir[block].data + offset;
    const uint64_t id = get64(e + 8);
    for (xtfs_node *n = v->table[id % TABLE]; n; n = n->next_id)
        if (n->a.id == id) {
            /* An id in two places: made so, or a directory inside itself. */
            if (n->parent != dir || n->block != block || n->offset != offset) return xtfs_fail(v, XTFS_ECORRUPT);
            *out = xtfs_ref(n);
            return 0;
        }
    xtfs_node *n = xtfs_node_new(v);
    if (!n) return XTFS_ENOMEM;
    const int err = xtfs_decode(n, e);
    if (err) { xtfs_node_kill(n); return err; }
    n->parent = xtfs_ref(dir);
    n->block = block;
    n->offset = offset;
    xtfs_hash(n);
    *out = n;
    return 0;
}

int xtfs_lookup(xtfs_node *dir, const char *name, size_t len, xtfs_node **out) {
    uint32_t block, offset;
    const int e = xtfs_load_dir(dir);
    if (e) return e;
    return find(dir, name, len, &block, &offset) ? xtfs_entry_node(dir, block, offset, out) : XTFS_ENOENT;
}

int xtfs_readdir(xtfs_node *dir, uint64_t *where, struct xtfs_dirent *out) {
    const int e = xtfs_load_dir(dir);
    if (e) return e;
    uint32_t from = (uint32_t)(*where % XTFS_BLOCK);
    for (uint64_t i = *where / XTFS_BLOCK; i < dir->n_dir; ++i, from = 0) {
        const uint8_t *b = dir->dir[i].data;
        /* (From the first: what was at `from` may be in the middle of free space by now.) */
        for (uint32_t at = HEAD; at < XTFS_BLOCK; at += get16(b + at)) {
            if (at < from || !b[at + 2]) continue;
            out->id = get64(b + at + 8);
            out->kind = b[at + 2];
            out->name_len = b[at + 3];
            memcpy(out->name, b + at + ENTRY, out->name_len);
            out->name[out->name_len] = 0;
            *where = i * XTFS_BLOCK + at + get16(b + at);
            return 1;
        }
    }
    *where = (uint64_t)dir->n_dir * XTFS_BLOCK;
    return 0;
}

static bool empty_block(const uint8_t *b) { return !b[HEAD + 2] && get16(b + HEAD) == BODY; }

static int add_block(xtfs_node *dir) {
    if (dir->n_dir == DIR_BLOCKS) return XTFS_ENOSPC;
    const int e = xtfs_grow(dir->v, (void **)&dir->dir, &dir->cap_dir, dir->n_dir + 1, sizeof *dir->dir);
    if (e) return e;
    uint8_t *b = xtfs_new(dir->v, XTFS_BLOCK);
    if (!b) return XTFS_ENOMEM;
    put16(b + HEAD, BODY);
    dir->dir[dir->n_dir++] = (struct dirblock){b, BODY, false};
    dir->a.size += XTFS_BLOCK;
    xtfs_dir_dirty(dir, dir->n_dir - 1);
    return 0;
}

/* A free place of that length, made an entry's own (its first bytes are the length). */
static int place(xtfs_node *dir, uint32_t len, uint32_t *block, uint32_t *offset) {
    for (uint32_t i = 0;; ++i) {
        if (i == dir->n_dir) {
            const int e = add_block(dir);
            if (e) return e;
        }
        uint8_t *b = dir->dir[i].data;
        uint32_t longest = 0;
        if (dir->dir[i].room < len) continue;
        for (uint32_t at = HEAD; at < XTFS_BLOCK; at += get16(b + at)) {
            const uint32_t has = get16(b + at);
            if (!b[at + 2] && has > longest) longest = has;
            if (b[at + 2] || has < len) continue;
            if (has > len) put16(b + at + len, (uint16_t)(has - len));      /* (its kind is 0: free space is zeros) */
            put16(b + at, (uint16_t)len);
            b[at + 2] = XTFS_FILE;                      /* (taken: not to be joined with free ones beside it) */
            *block = i;
            *offset = at;
            return 0;
        }
        dir->dir[i].room = (uint16_t)longest;
    }
}

static void erase(xtfs_node *dir, uint32_t block, uint32_t offset) {
    uint8_t *b = dir->dir[block].data;
    const uint32_t own = get16(b + offset);
    names_gone(dir, b + offset + ENTRY, b[offset + 3], block, offset);
    dir->dir[block].room = BODY;
    memset(b + offset, 0, own);
    put16(b + offset, (uint16_t)own);
    for (uint32_t at = HEAD; at < XTFS_BLOCK;) {                             /* free ones side by side are one */
        const uint32_t len = get16(b + at), next = at + len;
        if (!b[at + 2] && next < XTFS_BLOCK && !b[next + 2]) {
            put16(b + at, (uint16_t)(len + get16(b + next)));
            put16(b + next, 0);
        } else at = next;
    }
    xtfs_dir_dirty(dir, block);
}

/* Empty blocks at the end go. (Not while something's being put in it.) */
static void shorten(xtfs_node *dir) {
    while (dir->n_dir > 1 && empty_block(dir->dir[dir->n_dir - 1].data)) {
        struct dirblock *d = &dir->dir[--dir->n_dir];
        if (d->dirty) --dir->dirty_dir;
        xtfs_del(dir->v, d->data, XTFS_BLOCK);
        dir->a.size -= XTFS_BLOCK;
    }
    xtfs_cut(dir, dir->n_dir);
}

static void changed(xtfs_node *dir) {
    dir->a.mtime = dir->v->io.now(dir->v->io.ctx);
    xtfs_touch(dir);
}

static uint32_t depth_of(const xtfs_node *n) {
    uint32_t d = 0;
    while ((n = n->parent)) ++d;
    return d;
}

/* It can be written to, and a name put in it. */
static int dir_ready(xtfs_node *dir) {
    int e = xtfs_writable(dir->v);
    if (!e) e = xtfs_load_dir(dir);
    return e ? e : dir->orphan ? XTFS_ENOENT : 0;
}

static bool dir_empty(const xtfs_node *n) {
    for (uint32_t i = 0; i < n->n_dir; ++i)
        if (!empty_block(n->dir[i].data)) return false;
    return true;
}

int xtfs_create(xtfs_node *dir, const char *name, size_t len, enum xtfs_kind kind,
                uint16_t mode, uint32_t uid, uint32_t gid, xtfs_node **out) {
    xtfs_volume *v = dir->v;
    uint32_t block, offset;
    int e = dir_ready(dir);
    if (e) return e;
    if (kind != XTFS_FILE && kind != XTFS_DIR) return XTFS_EINVAL;
    if (!xtfs_name_ok((const uint8_t *)name, len) || depth_of(dir) >= DEEPEST) return XTFS_ENAME;
    if (find(dir, name, len, &block, &offset)) return XTFS_EEXIST;
    if ((e = xtfs_room(dir, NULL, 2, false))) return e;
    xtfs_node *n = xtfs_node_new(v);
    if (!n) return XTFS_ENOMEM;
    n->a.kind = (uint8_t)kind;
    n->loaded = true;
    if (kind == XTFS_DIR) {
        n->dir_loaded = true;
        e = add_block(n);
    }
    if (!e) e = place(dir, entry_len(len), &block, &offset);
    if (e) { xtfs_node_kill(n); return e; }
    n->a.id = v->next_id++;
    n->a.mode = mode & 0777;
    n->a.uid = uid;
    n->a.gid = gid;
    n->a.mtime = n->a.btime = v->io.now(v->io.ctx);
    n->name_len = (uint8_t)len;
    memcpy(n->name, name, len);
    n->parent = xtfs_ref(dir);
    n->block = block;
    n->offset = offset;
    xtfs_encode(n, dir->dir[block].data + offset);
    names_add(dir, n->name, len, block, offset);
    xtfs_hash(n);
    xtfs_touch(n);
    changed(dir);
    if (out) *out = n; else xtfs_put(n);
    return 0;
}

/* May it go? (All that can fail is done here.) */
static int may_go(xtfs_node *n) {
    const int e = n->a.kind == XTFS_DIR ? xtfs_load_dir(n) : xtfs_load_ext(n);
    return e ? e : n->a.kind == XTFS_DIR && !dir_empty(n) ? XTFS_ENOTEMPTY : 0;
}

int xtfs_remove(xtfs_node *dir, const char *name, size_t len) {
    xtfs_node *n;
    int e = dir_ready(dir);
    if (e || (e = xtfs_lookup(dir, name, len, &n))) return e;
    if (!(e = may_go(n)) && !(e = xtfs_room(dir, NULL, 0, true))) {
        erase(dir, n->block, n->offset);
        xtfs_detach(n);
        shorten(dir);
        changed(dir);
        e = dir->v->failed;
    }
    xtfs_put(n);
    return e;
}

int xtfs_rename(xtfs_node *from, const char *name, size_t len, xtfs_node *to, const char *as, size_t as_len) {
    xtfs_node *n, *over = NULL;
    uint32_t block, offset;
    int e = dir_ready(from);
    if (e || (e = dir_ready(to))) return e;
    if (!xtfs_name_ok((const uint8_t *)as, as_len)) return XTFS_ENAME;
    if ((e = xtfs_lookup(from, name, len, &n))) return e;
    e = xtfs_lookup(to, as, as_len, &over);
    if (e == XTFS_ENOENT) e = 0;
    if (e || over == n) goto out;
    if (n->a.kind == XTFS_DIR) {
        for (const xtfs_node *p = to; p; p = p->parent)
            if (p == n) { e = XTFS_EINVAL; goto out; }
        if (to != from && depth_of(to) >= DEEPEST) { e = XTFS_ENAME; goto out; }
    }
    if (over) {
        if (over->a.kind != n->a.kind) { e = over->a.kind == XTFS_DIR ? XTFS_EISDIR : XTFS_ENOTDIR; goto out; }
        if ((e = may_go(over))) goto out;
    }
    if ((e = xtfs_room(to, from, 2, over != NULL))) goto out;
    if (over) {                                 /* (its own place is free then, so there is one) */
        erase(to, over->block, over->offset);
        xtfs_detach(over);
    }
    if ((e = place(to, entry_len(as_len), &block, &offset))) goto out;
    erase(from, n->block, n->offset);
    if (to != from) {
        n->parent = xtfs_ref(to);
        xtfs_put(from);
    }
    n->block = block;
    n->offset = offset;
    n->name_len = (uint8_t)as_len;
    memcpy(n->name, as, as_len);
    xtfs_encode(n, to->dir[block].data + offset);
    names_add(to, n->name, as_len, block, offset);
    shorten(from);
    xtfs_touch(n);
    changed(from);
    changed(to);
    e = to->v->failed;
out:
    if (over) xtfs_put(over);
    xtfs_put(n);
    return e;
}
