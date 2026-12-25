/* SPDX-License-Identifier: MIT
 * fusefs's protocol: one request after another, each answered from libxtfs. A file's number is
 * its id, which is never given twice; the root's is 1 in both. */
#include "serve.h"
#include "fuse_kernel.h"
#include <sys/stat.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { WRITE_MOST = 128 << 10, READ_MOST = 1 << 20, BUF = WRITE_MOST + 8192, KEEP = 3600, INOS = 4096 };

struct ino {                                /* one the kernel knows of */
    struct ino *next;
    xtfs_node *n;
    uint64_t id, known;                     /* known: how often it was told */
};

struct state {
    struct serve *s;
    struct ino *table[INOS];
    uint8_t *in, *out;
};

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int to_errno(int e) {
    switch (e) {
    case 0: return 0;
    case XTFS_ENOMEM: return ENOMEM;
    case XTFS_EROFS: case XTFS_EFEATURE: return EROFS;
    case XTFS_ENOSPC: return ENOSPC;
    case XTFS_ENOENT: return ENOENT;
    case XTFS_EEXIST: return EEXIST;
    case XTFS_ENOTDIR: return ENOTDIR;
    case XTFS_EISDIR: return EISDIR;
    case XTFS_ENOTEMPTY: return ENOTEMPTY;
    case XTFS_ENAME: case XTFS_EINVAL: return EINVAL;
    case XTFS_EFBIG: return EFBIG;
    default: return EIO;
    }
}

static struct ino **slot(struct state *st, uint64_t id) {
    struct ino **p = &st->table[id % INOS];
    while (*p && (*p)->id != id) p = &(*p)->next;
    return p;
}

static xtfs_node *node_of(struct state *st, uint64_t id) {
    const struct ino *i = *slot(st, id);
    return i ? i->n : NULL;
}

/* The kernel's told of it once more. The reference is taken over. */
static int tell(struct state *st, xtfs_node *n) {
    struct xtfs_attr a;
    xtfs_getattr(n, &a);
    struct ino **p = slot(st, a.id);
    if (*p) { ++(*p)->known; xtfs_put(n); return 0; }
    struct ino *i = calloc(1, sizeof *i);
    if (!i) { xtfs_put(n); return ENOMEM; }
    i->n = n;
    i->id = a.id;
    i->known = 1;
    *p = i;
    return 0;
}

static void forget(struct state *st, uint64_t id, uint64_t times) {
    struct ino **p = slot(st, id), *i = *p;
    if (!i || id == FUSE_ROOT_ID) return;
    if (i->known > times) { i->known -= times; return; }
    *p = i->next;
    xtfs_put(i->n);
    free(i);
}

static void attr_of(const struct state *st, const xtfs_node *n, struct fuse_attr *out) {
    struct xtfs_attr a;
    xtfs_getattr(n, &a);
    int64_t sec = a.mtime / 1000000000, ns = a.mtime % 1000000000;
    if (ns < 0) { --sec; ns += 1000000000; }
    memset(out, 0, sizeof *out);
    out->ino = a.id;
    out->size = a.size;
    out->blocks = a.blocks * (XTFS_BLOCK / 512);
    out->atime = out->mtime = out->ctime = (uint64_t)sec;
    out->atimensec = out->mtimensec = out->ctimensec = (uint32_t)ns;
    out->mode = (uint32_t)(a.mode | (a.kind == XTFS_DIR ? S_IFDIR : S_IFREG));
    out->nlink = a.kind == XTFS_DIR ? 2 : 1;
    out->uid = st->s->uid >= 0 ? (uint32_t)st->s->uid : a.uid;
    out->gid = st->s->gid >= 0 ? (uint32_t)st->s->gid : a.gid;
    out->blksize = XTFS_BLOCK;
}

static void entry_of(const struct state *st, const xtfs_node *n, struct fuse_entry_out *o) {
    memset(o, 0, sizeof *o);
    attr_of(st, n, &o->attr);
    o->nodeid = o->attr.ino;
    o->entry_valid = o->attr_valid = KEEP;  /* (nobody else writes to it) */
}

/* A name in a request: it has to end inside. */
static const char *name_at(const uint8_t *p, size_t len, size_t *n) {
    const uint8_t *end = len ? memchr(p, 0, len) : NULL;
    if (!end) return NULL;
    *n = (size_t)(end - p);
    return (const char *)p;
}

static int reply(const struct state *st, uint64_t unique, int error, size_t len) {
    struct fuse_out_header *h = (struct fuse_out_header *)st->out;
    if (error) len = 0;
    h->len = (uint32_t)(sizeof *h + len);
    h->error = -error;
    h->unique = unique;
    ssize_t w;
    do w = st->s->send ? st->s->send(st->s->fd, st->out, h->len) : write(st->s->fd, st->out, h->len); while (w < 0 && errno == EINTR);
    /* (ENOENT: whoever asked was interrupted. No harm.) */
    return w < 0 && errno != ENOENT ? errno : 0;
}

static int of_kind(xtfs_node *dir, const char *name, size_t len, int kind) {
    xtfs_node *n;
    struct xtfs_attr a;
    const int e = xtfs_lookup(dir, name, len, &n);
    if (e) return to_errno(e);
    xtfs_getattr(n, &a);
    xtfs_put(n);
    return a.kind == kind ? 0 : kind == XTFS_DIR ? ENOTDIR : EISDIR;
}

static int do_setattr(struct state *st, xtfs_node *n, const struct fuse_setattr_in *a) {
    struct xtfs_attr x;
    unsigned which = 0;
    int e = 0;
    xtfs_getattr(n, &x);
    if ((a->valid & (FATTR_UID | FATTR_GID))) {
        if (st->s->uid >= 0 || st->s->gid >= 0) return EPERM;       /* (they're only shown so) */
        if (a->valid & FATTR_UID) x.uid = a->uid;
        if (a->valid & FATTR_GID) x.gid = a->gid;
        which |= XTFS_SET_OWNER;
    }
    if (a->valid & FATTR_SIZE) e = xtfs_truncate(n, a->size);
    if (a->valid & FATTR_MODE) { x.mode = a->mode & 0777; which |= XTFS_SET_MODE; }
    if (a->valid & FATTR_MTIME) {
        struct timespec t = {(time_t)a->mtime, a->mtimensec};
        if (a->valid & FATTR_MTIME_NOW) clock_gettime(CLOCK_REALTIME, &t);
        x.mtime = (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
        which |= XTFS_SET_TIME;
    }
    if (!e && which) e = xtfs_setattr(n, &x, which);
    return to_errno(e);
}

static size_t do_readdir(xtfs_node *dir, const struct fuse_read_in *r, uint8_t *to, size_t room, int *error) {
    struct xtfs_attr self;
    uint64_t off = r->offset;
    size_t used = 0;
    xtfs_getattr(dir, &self);
    for (;;) {
        struct xtfs_dirent d;
        uint64_t next = off;
        if (off < 2) {                      /* itself and the one it's in (looked up by the kernel) */
            d.id = self.id;
            d.kind = XTFS_DIR;
            d.name_len = (uint8_t)(off + 1);
            memcpy(d.name, "..", 3);
            ++next;
        } else {
            next = off == 2 ? 0 : off;      /* (a place in a directory is 32 at least) */
            const int e = xtfs_readdir(dir, &next, &d);
            if (e < 0) *error = to_errno(e);
            if (e <= 0) break;
        }
        struct fuse_dirent *o = (struct fuse_dirent *)(to + used);
        const size_t len = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + d.name_len);
        if (used + len > room) break;
        memset(o, 0, len);
        o->ino = d.id;
        o->off = next;
        o->namelen = d.name_len;
        o->type = d.kind == XTFS_DIR ? 4 : 8;       /* DT_DIR, DT_REG */
        memcpy(o->name, d.name, d.name_len);
        used += len;
        off = next;
    }
    return used;
}

/* One request. *over: no more will come. */
static int answer(struct state *st, size_t got, int *over) {
    const struct fuse_in_header *h = (const struct fuse_in_header *)st->in;
    if (got < sizeof *h || h->len != got) return EIO;
    const uint8_t *p = st->in + sizeof *h;
    const size_t len = got - sizeof *h;
    uint8_t *const o = st->out + sizeof(struct fuse_out_header);
    xtfs_volume *v = st->s->v;
    if (st->s->debug) fprintf(stderr, "mount_xtfs: op %u node %ju len %zu\n", h->opcode, (uintmax_t)h->nodeid, len);
#define NEED(t) if (len < sizeof(t)) return reply(st, h->unique, EINVAL, 0); const t *a = (const t *)p
#define NAME(from) size_t nl; const char *name = len >= (from) ? name_at(p + (from), len - (from), &nl) : NULL; if (!name) return reply(st, h->unique, EINVAL, 0)
    switch (h->opcode) {                    /* those with no answer, or no file */
    case FUSE_FORGET: { if (len >= sizeof(struct fuse_forget_in)) forget(st, h->nodeid, ((const struct fuse_forget_in *)p)->nlookup); return 0; }
    case FUSE_BATCH_FORGET: {
        const struct fuse_batch_forget_in *b = (const struct fuse_batch_forget_in *)p;
        const struct fuse_forget_one *f = (const struct fuse_forget_one *)(b + 1);
        if (len >= sizeof *b && (len - sizeof *b) / sizeof *f >= b->count)
            for (uint32_t i = 0; i < b->count; ++i) forget(st, f[i].nodeid, f[i].nlookup);
        return 0;
    }
    case FUSE_INTERRUPT: return 0;          /* (it's answered soon enough) */
    case FUSE_INIT: {
        NEED(struct fuse_init_in);
        struct fuse_init_out *r = (struct fuse_init_out *)o;
        memset(r, 0, sizeof *r);
        if (a->major != FUSE_KERNEL_VERSION) return reply(st, h->unique, EPROTO, 0);
        r->major = FUSE_KERNEL_VERSION;
        r->minor = FUSE_KERNEL_MINOR_VERSION;
        r->max_readahead = a->max_readahead;
        r->flags = a->flags & FUSE_BIG_WRITES;
        r->max_background = 16;
        r->congestion_threshold = 12;
        r->max_write = WRITE_MOST;
        r->time_gran = 1;
        return reply(st, h->unique, 0, sizeof *r);
    }
    case FUSE_DESTROY: *over = 1; return reply(st, h->unique, to_errno(xtfs_commit(v)), 0);
    case FUSE_STATFS: {
        struct fuse_statfs_out *r = (struct fuse_statfs_out *)o;
        struct xtfs_volinfo i;
        memset(r, 0, sizeof *r);
        xtfs_info(v, &i);
        r->st.blocks = i.total;
        r->st.bfree = r->st.bavail = i.free;
        r->st.files = i.total;
        r->st.ffree = i.free;
        r->st.bsize = r->st.frsize = XTFS_BLOCK;
        r->st.namelen = XTFS_NAME_MAX;
        return reply(st, h->unique, 0, sizeof *r);
    }
    default: break;
    }
    xtfs_node *n = node_of(st, h->nodeid), *x = NULL;
    if (!n) return reply(st, h->unique, ESTALE, 0);
    int e = 0;
    size_t out = 0;
    switch (h->opcode) {
    case FUSE_LOOKUP: {
        NAME(0);
        e = to_errno(xtfs_lookup(n, name, nl, &x));
        break;
    }
    case FUSE_GETATTR: case FUSE_SETATTR: {
        if (h->opcode == FUSE_SETATTR) {
            NEED(struct fuse_setattr_in);
            e = do_setattr(st, n, a);
        }
        struct fuse_attr_out *r = (struct fuse_attr_out *)o;
        memset(r, 0, sizeof *r);
        r->attr_valid = KEEP;
        attr_of(st, n, &r->attr);
        out = sizeof *r;
        break;
    }
    case FUSE_MKNOD: case FUSE_MKDIR: case FUSE_CREATE: {
        const int dir = h->opcode == FUSE_MKDIR;
        NEED(struct fuse_mkdir_in);         /* (the mode is first in all but create's) */
        NAME(dir ? sizeof(struct fuse_mkdir_in) : h->opcode == FUSE_MKNOD ? sizeof(struct fuse_mknod_in) : sizeof(struct fuse_create_in));
        const uint32_t mode = h->opcode == FUSE_CREATE ? ((const struct fuse_create_in *)p)->mode : a->mode;
        if (!dir && (mode & S_IFMT) != S_IFREG && (mode & S_IFMT) != 0) { e = EOPNOTSUPP; break; }
        e = to_errno(xtfs_create(n, name, nl, dir ? XTFS_DIR : XTFS_FILE, mode & 0777, h->uid, h->gid, &x));
        break;
    }
    case FUSE_UNLINK: case FUSE_RMDIR: {
        NAME(0);
        e = of_kind(n, name, nl, h->opcode == FUSE_RMDIR ? XTFS_DIR : XTFS_FILE);
        if (!e) e = to_errno(xtfs_remove(n, name, nl));
        break;
    }
    case FUSE_RENAME: {
        NEED(struct fuse_rename_in);
        NAME(sizeof *a);
        size_t al;
        const size_t at = sizeof *a + nl + 1;
        const char *as = name_at(p + at, len - at, &al);
        xtfs_node *to = node_of(st, a->newdir);
        e = !as ? EINVAL : !to ? ESTALE : to_errno(xtfs_rename(n, name, nl, to, as, al));
        break;
    }
    case FUSE_OPEN: case FUSE_OPENDIR: {
        struct fuse_open_out *r = (struct fuse_open_out *)o;
        memset(r, 0, sizeof *r);
        r->open_flags = FOPEN_KEEP_CACHE;
        out = sizeof *r;
        break;
    }
    case FUSE_READ: {
        NEED(struct fuse_read_in);
        const int64_t r = xtfs_read(n, a->offset, o, a->size < READ_MOST ? a->size : READ_MOST);
        if (r < 0) e = to_errno((int)r); else out = (size_t)r;
        break;
    }
    case FUSE_READDIR: {
        NEED(struct fuse_read_in);
        out = do_readdir(n, a, o, a->size < READ_MOST ? a->size : READ_MOST, &e);
        break;
    }
    case FUSE_WRITE: {
        NEED(struct fuse_write_in);
        if (a->size > len - sizeof *a) { e = EINVAL; break; }
        const int64_t w = xtfs_write(n, a->offset, a + 1, a->size);
        if (w < 0) { e = to_errno((int)w); break; }
        struct fuse_write_out *r = (struct fuse_write_out *)o;
        memset(r, 0, sizeof *r);
        r->size = (uint32_t)w;
        out = sizeof *r;
        break;
    }
    case FUSE_FSYNC: case FUSE_FSYNCDIR: e = to_errno(xtfs_commit(v)); break;
    case FUSE_FLUSH: case FUSE_RELEASE: case FUSE_RELEASEDIR: break;
    case FUSE_LINK: case FUSE_SYMLINK: e = EOPNOTSUPP; break;       /* XTFS has neither */
    default: e = ENOSYS; break;
    }
    if (!e && x) {                          /* a file told of: one it's to forget later */
        struct fuse_entry_out *r = (struct fuse_entry_out *)o;
        entry_of(st, x, r);
        out = sizeof *r;
        if (h->opcode == FUSE_CREATE) {
            struct fuse_open_out *q = (struct fuse_open_out *)(r + 1);
            memset(q, 0, sizeof *q);
            q->open_flags = FOPEN_KEEP_CACHE;
            out += sizeof *q;
        }
        e = tell(st, x);
    }
    return reply(st, h->unique, e, out);
}

int serve(struct serve *s) {
    struct state st = {.s = s};
    int e = 0, over = 0, asked = 0;
    int64_t since = -1;                     /* changed, not safe yet */
    st.in = malloc(BUF);
    st.out = malloc(READ_MOST + 4096);
    if (!st.in || !st.out || tell(&st, xtfs_root(s->v))) e = ENOMEM;
    while (!e && !over) {
        int wait = -1;
        if (s->stop && *s->stop && !asked) { asked = 1; if (s->stopping) s->stopping(s->ctx); }
        if (since >= 0) {
            const int64_t left = since + s->commit_ms - now_ms();
            if (left <= 0) {                /* (if it fails, those that ask next are told) */
                (void)xtfs_commit(s->v);
                since = -1;
                continue;
            }
            wait = (int)left;
        }
        struct pollfd pf = {.fd = s->fd, .events = POLLIN};
        const int r = poll(&pf, 1, wait);
        if (r == 0 || (r < 0 && errno == EINTR)) continue;
        if (r < 0) { e = errno; break; }
        const ssize_t got = read(s->fd, st.in, BUF);
        if (got < 0 && (errno == EINTR || errno == EAGAIN || errno == ENOENT)) continue;
        if (got <= 0) { if (got < 0 && errno != ENODEV) e = errno; break; }       /* unmounted */
        e = answer(&st, (size_t)got, &over);
        if (!xtfs_dirty(s->v)) since = -1;
        else if (since < 0) since = now_ms();
    }
    for (unsigned i = 0; i < INOS; ++i)
        for (struct ino *k = st.table[i], *next; k; k = next) { next = k->next; xtfs_put(k->n); free(k); }
    free(st.in);
    free(st.out);
    return e;
}
