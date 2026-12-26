/* SPDX-License-Identifier: MIT
 * libxtfs: the volume: made, mounted, and brought from one whole state to the next (xtfs.md,
 * sections 3 and 7). */
#include "internal.h"
#include "crc32c.h"

/* ── Small things ── */

uint32_t xtfs_crc(const uint8_t *b, unsigned field) {
    uint32_t c = 0xffffffffu;
    for (unsigned i = 0; i < XTFS_BLOCK; ++i)
        c = crc_table[(c ^ (i - field < 4 ? 0 : b[i])) & 0xff] ^ c >> 8;
    return ~c;
}

void xtfs_seal(uint8_t *b, const char magic[4]) {
    memcpy(b, magic, 4);
    put32(b + 4, xtfs_crc(b, 4));
}

bool xtfs_sealed(const uint8_t *b, const char magic[4]) {
    return memcmp(b, magic, 4) == 0 && get32(b + 4) == xtfs_crc(b, 4);
}

/* UTF-8 as it should be: none longer than need be, no surrogates, nothing past U+10FFFF. */
static bool utf8_ok(const uint8_t *s, size_t len) {
    for (size_t i = 0; i < len;) {
        const uint8_t c = s[i];
        const unsigned more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : 9;
        if (more == 9 || more >= len - i) return false;
        for (unsigned k = 1; k <= more; ++k)
            if ((s[i + k] & 0xc0) != 0x80) return false;
        if ((c == 0xe0 && s[i + 1] < 0xa0) || (c == 0xed && s[i + 1] >= 0xa0)
            || (c == 0xf0 && s[i + 1] < 0x90) || (c == 0xf4 && s[i + 1] >= 0x90))
            return false;
        i += more + 1;
    }
    return true;
}

bool xtfs_name_ok(const uint8_t *s, size_t len) {
    if (len == 0 || len > XTFS_NAME_MAX || memchr(s, 0, len) || memchr(s, '/', len)) return false;
    if (s[0] == '.' && (len == 1 || (len == 2 && s[1] == '.'))) return false;
    return utf8_ok(s, len);
}

void *xtfs_new(xtfs_volume *v, size_t bytes) {
    void *p = v->io.alloc(v->io.ctx, bytes ? bytes : 1);
    if (p) memset(p, 0, bytes);
    return p;
}

void xtfs_del(xtfs_volume *v, void *p, size_t bytes) {
    if (p) v->io.release(v->io.ctx, p, bytes ? bytes : 1);
}

/* Something's wrong with it: nothing is written from here on. */
int xtfs_fail(xtfs_volume *v, int why) {
    if (!v->failed) v->failed = why;
    return why;
}

int xtfs_rd(xtfs_volume *v, uint64_t block, uint32_t count, void *to) {
    if (block >= v->total || count > v->total - block) return xtfs_fail(v, XTFS_ECORRUPT);
    return v->io.read(v->io.ctx, block, count, to) ? XTFS_EIO : 0;
}

int xtfs_wr(xtfs_volume *v, uint64_t block, uint32_t count, const void *from) {
    if (v->failed) return v->failed;
    if (block >= v->total || count > v->total - block) return xtfs_fail(v, XTFS_ECORRUPT);
    return v->io.write(v->io.ctx, block, count, from) ? XTFS_EIO : 0;
}

const char *xtfs_error(int e) {
    static const char *const say[] = {
        "no error", "input/output error", "out of memory", "the volume is damaged", "not an XTFS volume",
        "made by a newer XTFS", "read-only", "no space left", "no such file", "exists already", "not a directory",
        "is a directory", "directory not empty", "name not allowed", "invalid argument", "too large"};
    return e <= 0 && e > -(int)(sizeof say / sizeof *say) ? say[-e] : "unknown error";
}

/* ── The superblock ── */

struct super {
    uint64_t generation, total, free, next_id;
    uint32_t features[3];
    uint8_t uuid[16];
    int64_t made, now;
    char name[65];
};

static void super_put(uint8_t *b, const struct super *s) {       /* (the root's entry is there already) */
    memset(b, 0, 160);
    memset(b + 160 + ENTRY, 0, XTFS_BLOCK - 160 - ENTRY);
    memcpy(b, "XTFSv1\0\0", 8);
    put32(b + 12, XTFS_BLOCK);
    put64(b + 16, s->generation);
    put64(b + 24, s->total);
    put64(b + 32, s->free);
    put64(b + 40, s->next_id);
    for (int i = 0; i < 3; ++i) put32(b + 48 + i * 4, s->features[i]);
    memcpy(b + 64, s->uuid, 16);
    put64(b + 80, (uint64_t)s->made);
    put64(b + 88, (uint64_t)s->now);
    memcpy(b + 96, s->name, strlen(s->name));
    put32(b + 8, xtfs_crc(b, 8));
}

static bool super_get(const uint8_t *b, unsigned slot, uint64_t device, struct super *s) {
    if (memcmp(b, "XTFSv1\0\0", 8) != 0 || get32(b + 8) != xtfs_crc(b, 8) || get32(b + 12) != XTFS_BLOCK) return false;
    memset(s, 0, sizeof *s);
    s->generation = get64(b + 16);
    s->total = get64(b + 24);
    s->free = get64(b + 32);
    s->next_id = get64(b + 40);
    for (int i = 0; i < 3; ++i) s->features[i] = get32(b + 48 + i * 4);
    memcpy(s->uuid, b + 64, 16);
    s->made = (int64_t)get64(b + 80);
    memcpy(s->name, b + 96, 64);
    return s->generation && (s->generation & 1) == slot && s->total >= SMALLEST && s->total <= LARGEST && s->total <= device;
}

static uint64_t maps_for(uint64_t total) { return total / PER_MAP + (total % PER_MAP != 0); }

/* ── Format ── */

int xtfs_format(const struct xtfs_io *io, const struct xtfs_format *how) {
    enum { BATCH = 64 };
    const uint64_t total = io->blocks < LARGEST ? io->blocks : LARGEST, maps = maps_for(total);
    const uint64_t root = MAP_AT + 2 * maps;
    const size_t name = how->name ? strlen(how->name) : 0;
    if (io->blocks < SMALLEST) return XTFS_ENOSPC;
    if (name > 64 || !utf8_ok((const uint8_t *)how->name, name)) return XTFS_ENAME;
    uint8_t *b = io->alloc(io->ctx, BATCH * XTFS_BLOCK);
    if (!b) return XTFS_ENOMEM;
    int bad = 0;
    /* What was there first: from here on it's nothing, until the superblocks are written. */
    memset(b, 0, BATCH * XTFS_BLOCK);
    for (uint64_t i = 0; i < 2049 && !bad; i += BATCH)
        bad = io->write(io->ctx, i, 2049 - i < BATCH ? (uint32_t)(2049 - i) : BATCH, b);
    if (!bad) bad = io->flush(io->ctx);
    for (unsigned slot = 0; slot < 2; ++slot)
        for (uint64_t i = 0; i < maps && !bad; i += BATCH) {
            const uint32_t n = maps - i < BATCH ? (uint32_t)(maps - i) : BATCH;
            memset(b, 0, n * XTFS_BLOCK);
            for (uint32_t k = 0; k < n; ++k) {
                uint8_t *m = b + k * XTFS_BLOCK;
                const uint64_t first = (i + k) * PER_MAP;
                put64(m + 8, i + k);
                put64(m + 16, 1);
                for (uint32_t x = 0; x < PER_MAP; ++x) {
                    const uint64_t at = first + x;
                    if (at < 2 || (at >= 2048 && at <= root) || at >= total) m[HEAD + x / 8] |= (uint8_t)(1u << x % 8);
                }
                xtfs_seal(m, "XTBM");
            }
            bad = io->write(io->ctx, MAP_AT + slot * maps + i, n, b);
        }
    if (!bad) {
        memset(b, 0, XTFS_BLOCK);
        put64(b + 8, 1);
        put64(b + 24, 1);
        put16(b + HEAD, BODY);
        xtfs_seal(b, "XTDR");
        bad = io->write(io->ctx, root, 1, b) || io->flush(io->ctx);
    }
    for (uint64_t g = 1; g <= 2 && !bad; ++g) {
        struct super s = {.generation = g, .total = total, .free = total - 2 - (root - 2048) - 1, .next_id = 2};
        uint8_t *e = b + 160;
        s.made = s.now = io->now(io->ctx);
        memcpy(s.uuid, how->uuid, 16);
        if (name) memcpy(s.name, how->name, name);
        memset(b, 0, XTFS_BLOCK);
        put16(e, ENTRY);
        e[2] = XTFS_DIR;
        put16(e + 4, how->mode & 0777);
        e[7] = 1;
        put64(e + 8, 1);
        put64(e + 16, XTFS_BLOCK);
        put64(e + 24, (uint64_t)s.now);
        put64(e + 32, (uint64_t)s.now);
        put32(e + 40, how->uid);
        put32(e + 44, how->gid);
        put64(e + 64, root);
        put32(e + 72, 1);
        super_put(b, &s);
        bad = io->write(io->ctx, SB_AT(g), 1, b) || io->flush(io->ctx);
    }
    io->release(io->ctx, b, BATCH * XTFS_BLOCK);
    return bad ? XTFS_EIO : 0;
}

/* ── Mount and unmount ── */

static void drop(xtfs_volume *v) {
    const struct xtfs_io io = v->io;
    for (unsigned i = 0; i < TABLE; ++i)
        for (xtfs_node *n = v->table[i], *next; n; n = next) { next = n->next_id; xtfs_node_kill(n); }
    for (xtfs_node *n = v->orphans, *next; n; n = next) { next = n->next_orphan; xtfs_node_kill(n); }
    xtfs_map_drop(v);
    xtfs_del(v, v->scratch, XTFS_BLOCK);
    io.release(io.ctx, v, sizeof *v);
}

int xtfs_mount(const struct xtfs_io *io, int flags, xtfs_volume **out) {
    if (io->blocks < SMALLEST) return XTFS_ENOTXTFS;
    xtfs_volume *v = io->alloc(io->ctx, sizeof *v);
    if (!v) return XTFS_ENOMEM;
    memset(v, 0, sizeof *v);
    v->io = *io;
    v->read_only = flags & XTFS_MOUNT_RO;
    v->scratch = xtfs_new(v, XTFS_BLOCK);
    uint8_t *other = xtfs_new(v, XTFS_BLOCK);
    struct super s[2];
    bool ok[2] = {false, false}, unread = false;
    int e = v->scratch && other ? 0 : XTFS_ENOMEM;
    uint8_t *const b[2] = {other, v->scratch};
    for (unsigned i = 0; i < 2 && !e; ++i) {
        if (io->read(io->ctx, SB_AT(i), 1, b[i]) != 0) unread = true;
        else ok[i] = super_get(b[i], i, io->blocks, &s[i]);
    }
    if (!e && !ok[0] && !ok[1]) e = unread ? XTFS_EIO : XTFS_ENOTXTFS;
    if (!e) {
        const int now = ok[1] && (!ok[0] || s[1].generation > s[0].generation);
        const struct super *c = &s[now];
        v->was_cut = !ok[1 - now];
        v->total = c->total;
        v->maps = maps_for(c->total);
        v->generation = c->generation;
        v->next_id = c->next_id;
        memcpy(v->features, c->features, sizeof v->features);
        memcpy(v->uuid, c->uuid, 16);
        memcpy(v->name, c->name, 65);
        v->made = c->made;
        v->cursor = MAP_AT + 2 * v->maps;
        v->reserve = v->total / 1024;
        v->reserve = v->reserve < 64 ? 64 : v->reserve > 4096 ? 4096 : v->reserve;
        if (c->features[0]) e = XTFS_EFEATURE;
        else if (c->features[1]) v->failed = XTFS_EFEATURE;
        if (!e && !(v->map = xtfs_new(v, v->maps * sizeof *v->map))) e = XTFS_ENOMEM;
        if (!e) e = xtfs_map_load(v, !v->read_only && !v->failed);
        if (!e && v->no_map) (void)xtfs_fail(v, XTFS_ECORRUPT);
        if (!e && !(v->root = xtfs_node_new(v))) e = XTFS_ENOMEM;
        if (!e) {
            const uint8_t *r = b[now] + 160;
            if (get16(r) != ENTRY || r[2] != XTFS_DIR || r[3] != 0) e = XTFS_ECORRUPT;
            else e = xtfs_decode(v->root, r);
            if (e) { xtfs_node_kill(v->root); v->root = NULL; }
            else xtfs_hash(v->root);
        }
    }
    xtfs_del(v, other, XTFS_BLOCK);
    if (e) { drop(v); return e; }
    *out = v;
    return 0;
}

void xtfs_abandon(xtfs_volume *v) { drop(v); }

int xtfs_unmount(xtfs_volume *v) {
    const int e = xtfs_commit(v);
    drop(v);
    return e;
}

int xtfs_dirty(const xtfs_volume *v) { return v->changed; }

int xtfs_set_name(xtfs_volume *v, const char *name) {
    const size_t n = name ? strlen(name) : 0;
    const int e = xtfs_writable(v);
    if (e) return e;
    if (n > 64 || !utf8_ok((const uint8_t *)name, n)) return XTFS_ENAME;
    for (size_t i = 0; i < n; ++i)
        if ((uint8_t)name[i] < 0x20 || name[i] == 0x7f) return XTFS_ENAME;      /* (a line of text, to show) */
    memset(v->name, 0, sizeof v->name);
    if (n) memcpy(v->name, name, n);
    v->changed = true;
    return 0;
}

void xtfs_info(const xtfs_volume *v, struct xtfs_volinfo *out) {
    memset(out, 0, sizeof *out);
    out->total = v->total;
    out->free = v->free > v->reserve ? v->free - v->reserve : 0;
    out->generation = v->generation;
    memcpy(out->uuid, v->uuid, 16);
    memcpy(out->name, v->name, 65);
    out->read_only = v->failed;
    out->cut = v->was_cut;
}

/* ── A commit ── */

static void orphans_free(xtfs_volume *v) {
    for (const xtfs_node *n = v->orphans; n; n = n->next_orphan)
        for (uint32_t i = 0; i < n->n_ext; ++i)
            if (n->ext[i].start) xtfs_orphan_blocks(v, n->ext[i].start, n->ext[i].count);
}

/* What's in a directory before the directory: where it went is in its entry. */
static int store_nodes(xtfs_volume *v) {
    xtfs_node *ready = NULL;
    uint64_t left = 0;
    for (xtfs_node *n = v->dirty; n; n = n->next_dirty) n->kids = 0;
    for (xtfs_node *n = v->dirty; n; n = n->next_dirty)
        if (!n->orphan) { ++left; if (n->parent) ++n->parent->kids; }
    for (xtfs_node *n = v->dirty; n; n = n->next_dirty)
        if (!n->orphan && !n->kids) { n->next_ready = ready; ready = n; }
    while (ready) {
        xtfs_node *n = ready, *p = n->parent;
        ready = n->next_ready;
        --left;
        int e = n->a.kind == XTFS_DIR ? xtfs_store_dir(n) : 0;
        if (!e) e = xtfs_store_ext(n);
        if (e) return e;
        if (!p) continue;
        xtfs_encode(n, p->dir[n->block].data + n->offset);
        if (--p->kids == 0) { p->next_ready = ready; ready = p; }
    }
    return left ? XTFS_ECORRUPT : 0;
}

int xtfs_commit_now(xtfs_volume *v) {
    int e = xtfs_writable(v);
    if (e) return e;
    const uint64_t g = v->generation + 1;
    orphans_free(v);
    e = store_nodes(v);
    if (!e) e = xtfs_map_write(v, g);
    if (!e && v->io.flush(v->io.ctx)) e = XTFS_EIO;
    if (!e) {
        struct super s = {.generation = g, .total = v->total, .free = v->free, .next_id = v->next_id, .made = v->made};
        memcpy(s.features, v->features, sizeof s.features);
        memcpy(s.uuid, v->uuid, 16);
        memcpy(s.name, v->name, 65);
        s.now = v->io.now(v->io.ctx);
        memset(v->scratch, 0, XTFS_BLOCK);
        xtfs_encode(v->root, v->scratch + 160);
        super_put(v->scratch, &s);
        e = xtfs_wr(v, SB_AT(g), 1, v->scratch);
    }
    if (!e && v->io.flush(v->io.ctx)) e = XTFS_EIO;
    if (!e) e = v->failed;
    /* (Which state is on the disk isn't known then, but it's a whole one. We don't go on.) */
    if (e) return xtfs_fail(v, e);
    v->generation = g;
    xtfs_map_committed(v);
    v->changed = false;
    while (v->dirty) {
        xtfs_node *n = v->dirty;
        v->dirty = n->next_dirty;
        n->in_dirty = false;
        xtfs_need(n);
        xtfs_put(n);
    }
    orphans_free(v);
    return v->failed;
}

int xtfs_commit(xtfs_volume *v) { return v->changed ? xtfs_commit_now(v) : 0; }
