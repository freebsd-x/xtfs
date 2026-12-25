/* SPDX-License-Identifier: MIT
 * libxtfs against a made-up disk in memory: random work compared with a simple model of the
 * files, and the power cut at every write and flush of a commit.
 *   cuttest SEED SECONDS */
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef BLOCKS
#define BLOCKS 8192
#endif
enum { WET = 60000 };
static uint8_t *disk;                              /* what's safe */
static struct { uint32_t block; uint8_t *data; } wet[WET];     /* written, not flushed */
static int n_wet;
static int32_t newest[BLOCKS];                     /* in wet, or -1 */
static long left = -1;                             /* till the power goes; -1: it doesn't */
static int fail_alloc = 0;
static long live;                                  /* bytes given out */
static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 32) % n; }

static int d_read(void *c, uint64_t b, uint32_t n, void *to) {
    (void)c;
    if (left == 0) return 1;
    if (b + n > BLOCKS) abort();
    for (uint32_t i = 0; i < n; ++i)
        memcpy((uint8_t *)to + i * 4096u, newest[b + i] >= 0 ? wet[newest[b + i]].data : disk + (b + i) * 4096, 4096);
    return 0;
}
static int d_write(void *c, uint64_t b, uint32_t n, const void *from) {
    (void)c;
    if (b + n > BLOCKS || n_wet + (int)n > WET) abort();
    for (uint32_t i = 0; i < n; ++i) {
        if (left == 0) return 1;
        if (left > 0) --left;
        wet[n_wet].block = (uint32_t)b + i;
        wet[n_wet].data = malloc(4096);
        memcpy(wet[n_wet].data, (const uint8_t *)from + i * 4096u, 4096);
        newest[b + i] = n_wet++;
    }
    return 0;
}
static void dry(void) {
    for (int i = 0; i < n_wet; ++i) { newest[wet[i].block] = -1; free(wet[i].data); }
    n_wet = 0;
}
static int only_wet;                               /* nothing gets to `disk`: dry() undoes it all */
static int d_flush(void *c) {
    (void)c;
    if (only_wet) return 0;
    if (left == 0) return 1;
    if (left > 0) --left;
    for (int i = 0; i < n_wet; ++i) memcpy(disk + wet[i].block * 4096ul, wet[i].data, 4096);
    dry();
    return 0;
}
/* The power's gone: of what wasn't flushed some is there, some torn, in any order. */
static void cut(void) {
    const uint32_t how = rnd(101);
    for (int i = n_wet - 1; i > 0; --i) {
        const int k = (int)rnd((uint32_t)i + 1);
        const uint32_t b = wet[i].block; uint8_t *d = wet[i].data;
        wet[i] = wet[k]; wet[k].block = b; wet[k].data = d;
    }
    for (int i = 0; i < n_wet; ++i) {
        uint8_t *to = disk + wet[i].block * 4096ul;
        const uint32_t x = rnd(100);
        if (x < how) memcpy(to, wet[i].data, 4096);
        else if (x < how + 10) memcpy(to, wet[i].data, 512 * (1 + rnd(7)));      /* some sectors of it */
        else if (x < how + 13) for (int k = 0; k < 4096; ++k) to[k] = (uint8_t)rnd(256);
    }
    for (int i = 0; i < BLOCKS; ++i) newest[i] = -1;
    for (int i = 0; i < n_wet; ++i) free(wet[i].data);
    n_wet = 0;
    left = -1;
}
static void *d_alloc(void *c, size_t n) {
    (void)c;
    if (fail_alloc > 0 && --fail_alloc == 0) return NULL;
    size_t *p = malloc(n + 16);
    p[0] = n; live += (long)n;
    memset(p + 2, 0xa5, n);
    return p + 2;
}
static void d_release(void *c, void *q, size_t n) {
    (void)c;
    size_t *p = (size_t *)q - 2;
    if (p[0] != n) { printf("released %zu, was %zu\n", n, p[0]); abort(); }
    live -= (long)n;
    free(p);
}
static int64_t d_now(void *c) { static int64_t t = 1; (void)c; return ++t; }
static const struct xtfs_io io = {NULL, BLOCKS, d_read, d_write, d_flush, d_alloc, d_release, d_now};

/* ── The model: a tree of names, with the contents. Copied whole at each commit. ── */
enum { MOST = 60, LARGE = 1 << 20 };
struct thing { int used, up, kind; char name[256]; uint32_t size; uint8_t *data; uint16_t mode; };
struct model { struct thing t[MOST]; };            /* 0: the root */
static struct model now, safe, tried, before;       /* before: the commit before the last, if known */
static int before_known;

static void copy(struct model *to, const struct model *from) {
    for (int i = 0; i < MOST; ++i) {
        free(to->t[i].data);
        to->t[i] = from->t[i];
        if (from->t[i].data) { to->t[i].data = malloc(LARGE); memcpy(to->t[i].data, from->t[i].data, from->t[i].size); }
    }
}
static int kid(const struct model *m, int dir, const char *name) {
    for (int i = 1; i < MOST; ++i) if (m->t[i].used && m->t[i].up == dir && !strcmp(m->t[i].name, name)) return i;
    return 0;
}
static int kids(const struct model *m, int dir) {
    int n = 0;
    for (int i = 1; i < MOST; ++i) n += m->t[i].used && m->t[i].up == dir;
    return n;
}
static long step_no; static uint64_t seed0;
static void die(const char *what, int e) {
    printf("WRONG: %s (%s) at step %ld, seed %llu\n", what, xtfs_error(e), step_no, (unsigned long long)seed0);
    exit(1);
}
static xtfs_node *open_(xtfs_volume *v, const struct model *m, int i) {
    if (i == 0) return xtfs_root(v);
    xtfs_node *d = open_(v, m, m->t[i].up), *n;
    const int e = xtfs_lookup(d, m->t[i].name, strlen(m->t[i].name), &n);
    xtfs_put(d);
    if (e) die("not found", e);
    return n;
}
static uint8_t buf[LARGE], buf2[LARGE];
/* Is the volume what the model says? With `soft`, no is an answer. */
static int same(xtfs_volume *v, const struct model *m, int soft) {
#define NO(w, e) do { if (soft) return 0; die(w, e); } while (0)
    for (int i = 0; i < MOST; ++i) {
        if (!m->t[i].used) continue;
        xtfs_node *n = NULL; struct xtfs_attr a;
        if (i == 0) n = xtfs_root(v);
        else {                                     /* (open_, that may fail) */
            int path[MOST], k = 0;
            for (int p = i; p; p = m->t[p].up) path[k++] = p;
            n = xtfs_root(v);
            while (k) {
                xtfs_node *x; const char *name = m->t[path[--k]].name;
                const int e = xtfs_lookup(n, name, strlen(name), &x);
                xtfs_put(n);
                if (e) NO("a name is missing", e);
                n = x;
            }
        }
        xtfs_getattr(n, &a);
        if (a.kind != m->t[i].kind || (i && a.mode != m->t[i].mode)) { xtfs_put(n); NO("kind or mode", 0); }
        if (a.kind == XTFS_DIR) {
            uint64_t at = 0; struct xtfs_dirent d; int k = 0, e;
            while ((e = xtfs_readdir(n, &at, &d)) == 1) ++k;
            if (e || k != kids(m, i)) { xtfs_put(n); NO("not the names there should be", e); }
        } else {
            const int64_t r = a.size == m->t[i].size ? xtfs_read(n, 0, buf2, LARGE) : -100;
            if (r != m->t[i].size || memcmp(buf2, m->t[i].data, m->t[i].size)) { xtfs_put(n); NO("contents", (int)r); }
        }
        xtfs_put(n);
    }
    return 1;
}
static void said(void *c, const char *w, uint64_t id) { (void)c; printf("  check: %s (%llu)\n", w, (unsigned long long)id); }

/* One thing done to both. What the volume refuses for want of space (or memory) isn't done in the
 * model. */
static long full;
static uint64_t gen;
/* It commits by itself when it's short of space, before what's asked: that's what's safe then. */
static void noticed(xtfs_volume *v) {
    struct xtfs_volinfo i;
    xtfs_info(v, &i);
    if (i.generation != gen) {
        copy(&before, i.generation == gen + 1 ? &safe : &now);
        copy(&safe, &now);
        before_known = 1;
    }
    gen = i.generation;
}
static int work(xtfs_volume *v) {
    if (rnd(4) == 0) v->cursor = rnd(BLOCKS);      /* (all over the disk) */
    ++step_no;
    int dirs[MOST], nd = 0, files[MOST], nf = 0;
    for (int i = 0; i < MOST; ++i) if (now.t[i].used) { if (now.t[i].kind == XTFS_DIR) dirs[nd++] = i; else files[nf++] = i; }
    const uint32_t what = rnd(100);
    int e = 0;
    if (what < 25) {
        const int d = dirs[rnd((uint32_t)nd)], kind = rnd(4) ? XTFS_FILE : XTFS_DIR;
        char name[256]; int i = 1;
        while (i < MOST && now.t[i].used) ++i;
        const int len = rnd(6) ? 1 : 1 + (int)rnd(250);
        memset(name, 'a' + (int)rnd(12), (size_t)len); name[len] = 0;
        xtfs_node *dn = open_(v, &now, d);
        e = i == MOST ? XTFS_ENOSPC : xtfs_create(dn, name, (size_t)len, kind, 0640, 1, 2, NULL);
        xtfs_put(dn);
        noticed(v);
        if (i < MOST && kid(&now, d, name)) { if (e != XTFS_EEXIST) die("made twice", e); return 0; }
        if (!e) {
            now.t[i] = (struct thing){.used = 1, .up = d, .kind = kind, .mode = 0640};
            strcpy(now.t[i].name, name);
            if (kind == XTFS_FILE) now.t[i].data = malloc(LARGE);
        }
    } else if (what < 65 && nf) {
        struct thing *t = &now.t[files[rnd((uint32_t)nf)]];
        const uint32_t at = rnd(3) ? (rnd(2) ? t->size : rnd(t->size + 1)) : rnd(LARGE / 2);
        uint32_t len = rnd(3) ? 1 + rnd(9000) : 1 + rnd(LARGE / 2);
        if (at + len > LARGE) len = LARGE - at;
        for (uint32_t i = 0; i < len; i += 1 + rnd(40)) buf[i] = (uint8_t)rnd(256);
        xtfs_node *n = open_(v, &now, (int)(t - now.t));
        const int64_t w = len ? xtfs_write(n, at, buf, len) : 0;
        xtfs_put(n);
        noticed(v);
        if (w > 0) {
            if (at > t->size) memset(t->data + t->size, 0, at - t->size);
            memcpy(t->data + at, buf, (size_t)w);
            if (at + w > t->size) t->size = (uint32_t)(at + w);
        }
        e = w < 0 ? (int)w : 0;
    } else if (what < 75 && nf) {
        struct thing *t = &now.t[files[rnd((uint32_t)nf)]];
        const uint32_t size = rnd(2) ? rnd(t->size + 1) : rnd(LARGE);
        xtfs_node *n = open_(v, &now, (int)(t - now.t));
        e = xtfs_truncate(n, size);
        xtfs_put(n);
        noticed(v);
        if (!e) { if (size > t->size) memset(t->data + t->size, 0, size - t->size); t->size = size; }
    } else if (what < 88) {
        const int i = (int)rnd(MOST);
        if (i == 0 || !now.t[i].used) return 0;
        xtfs_node *d = open_(v, &now, now.t[i].up);
        xtfs_node *held = rnd(3) ? NULL : open_(v, &now, i);         /* (open while it's removed) */
        const int busy = kids(&now, i);
        e = xtfs_remove(d, now.t[i].name, strlen(now.t[i].name));
        if (busy ? e == 0 : e == XTFS_ENOTEMPTY) die("a directory that isn't empty", e);
        noticed(v);
        if (!e) {
            const struct thing t = now.t[i];
            memset(&now.t[i], 0, sizeof now.t[i]);
            if (held && t.kind == XTFS_FILE) {
                const uint32_t at = t.size / 2, len = 5000 < LARGE - at ? 5000 : LARGE - at;
                uint32_t size = t.size;
                if (rnd(2)) { (void)xtfs_commit(v); noticed(v); }
                if (rnd(2) && xtfs_write(held, at, buf, len) == len) {
                    memcpy(t.data + at, buf, len);
                    if (at + len > size) size = at + len;
                    noticed(v);
                    if (rnd(2)) { (void)xtfs_commit(v); noticed(v); }
                }
                const int64_t got = xtfs_read(held, 0, buf2, LARGE);
                if (got != size || memcmp(buf2, t.data, size)) die("a removed file still open", (int)got);
            }
            free(t.data);
        }
        if (held) xtfs_put(held);
        xtfs_put(d);
        if (busy) return 0;
    } else if (what < 96) {
        const int i = (int)rnd(MOST), to = dirs[rnd((uint32_t)nd)];
        if (i == 0 || !now.t[i].used) return 0;
        char name[2] = {(char)('a' + rnd(12)), 0};
        const int over = kid(&now, to, name);
        int inside = 0, bad = 0;
        for (int p = to; p; p = now.t[p].up) inside |= p == i;
        if (over && over != i) bad = now.t[over].kind != now.t[i].kind || kids(&now, over);
        xtfs_node *a = open_(v, &now, now.t[i].up), *b = open_(v, &now, to);
        e = xtfs_rename(a, now.t[i].name, strlen(now.t[i].name), b, name, 1);
        xtfs_put(a); xtfs_put(b);
        noticed(v);
        if (inside || bad) { if (e == 0 && over != i) die("a move that can't be", e); return 0; }
        if (!e && over != i) {
            if (over) { free(now.t[over].data); memset(&now.t[over], 0, sizeof now.t[over]); }
            now.t[i].up = to; strcpy(now.t[i].name, name);
        }
    } else {
        const int i = (int)rnd(MOST);
        if (i == 0 || !now.t[i].used) return 0;
        xtfs_node *n = open_(v, &now, i);
        struct xtfs_attr a = {.mode = (uint16_t)rnd(512)};
        e = xtfs_setattr(n, &a, XTFS_SET_MODE);
        xtfs_put(n);
        noticed(v);
        if (!e) now.t[i].mode = a.mode;
    }
    if (e == XTFS_ENOSPC) ++full;
    else if (e) die("refused", e);
    return 0;
}

#ifndef NO_MAIN
int main(int argc, char **argv) {
    seed0 = argc > 1 ? strtoull(argv[1], NULL, 10) : 1;
    const double secs = argc > 2 ? atof(argv[2]) : 20;
    rng = seed0 * 0x9e3779b97f4a7c15ull + 1;
    disk = malloc(BLOCKS * 4096ul);
    for (size_t i = 0; i < BLOCKS * 4096ul; ++i) disk[i] = (uint8_t)(i * 31);
    for (int i = 0; i < BLOCKS; ++i) newest[i] = -1;
    struct xtfs_format f = {.name = "Test", .mode = 0755};
    if (xtfs_format(&io, &f)) die("format", 0);
    now.t[0] = (struct thing){.used = 1, .kind = XTFS_DIR};
    copy(&safe, &now);
    copy(&before, &now);
    before_known = 1;
    long spoilt = 0;
    long cuts = 0, old = 0, neu = 0, torn = 0; const time_t begin = time(NULL);
    while (difftime(time(NULL), begin) < secs) {
        xtfs_volume *v; struct xtfs_volinfo vi;
        int e = xtfs_mount(&io, 0, &v);
        if (e) die("mount", e);
        xtfs_info(v, &vi);
        gen = vi.generation;
        same(v, &safe, 0);
        for (uint32_t k = rnd(4); k; --k) {
            for (uint32_t s = rnd(25); s; --s) work(v);
            if ((e = xtfs_commit(v))) die("commit", e);
            noticed(v);
        }
        const int64_t bad = xtfs_check(v, 0, said, NULL);
        if (bad) die("check", bad < 0 ? (int)bad : 0);
        same(v, &safe, 0);
        for (uint32_t s = rnd(20); s; --s) work(v);
        if (before_known && rnd(3) == 0) {
            /* Not a cut: the newest superblock goes bad later, with what's been written since there. */
            d_flush(NULL);
            xtfs_abandon(v);
            disk[SB_AT(gen) * 4096 + rnd(280)] ^= 1;
            if ((e = xtfs_mount(&io, 0, &v))) die("mount with a bad superblock", e);
            same(v, &before, 0);
            xtfs_abandon(v);
            copy(&safe, &before);
            copy(&now, &safe);
            before_known = 0;
            ++spoilt;
            continue;
        }
        copy(&tried, &now);
        left = (long)rnd(rnd(2) ? 12 : 80);
        const int must = xtfs_dirty(v);
        e = xtfs_commit(v);
        if (e && left != 0) die("commit", e);
        const int promised = must && !e;           /* it said it's safe */
        xtfs_abandon(v);
        if (live) die("memory not given back", 0);
        cut();
        ++cuts;
        if ((e = xtfs_mount(&io, 0, &v))) die("mount after a cut", e);
        xtfs_info(v, &vi);
        torn += vi.cut;
        if (vi.generation > gen) { copy(&before, &safe); copy(&safe, &tried); before_known = 1; ++neu; }
        else if (vi.generation == gen) { before_known = 0; ++old; }
        else die("an older state than the last", 0);
        if (promised && vi.generation == gen) die("a commit that said it was safe is gone", 0);
        same(v, &safe, 0);
        const int64_t b2 = xtfs_check(v, 0, said, NULL);
        if (b2) die("check after a cut", b2 < 0 ? (int)b2 : 0);
        copy(&now, &safe);
        xtfs_abandon(v);
        if (live) die("memory not given back", 0);
    }
    printf("seed %llu: %ld steps, %ld cuts: %ld old, %ld new, %ld found half-written and tidied; %ld bad superblocks; %ld times full, none wrong\n",
           (unsigned long long)seed0, step_no, cuts, old, neu, torn, spoilt, full);
    return 0;
}
#endif
