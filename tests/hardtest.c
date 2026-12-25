/* SPDX-License-Identifier: MIT
 * libxtfs where it's hardest: files in thousands of pieces, large directories, no memory, and
 * volumes made to do harm.  hardtest pieces|names|memory|harm [SECONDS] */
#define BLOCKS 70000
#define NO_MAIN
#include "cuttest.c"

static double sec(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static xtfs_volume *mnt(void) { xtfs_volume *v; const int e = xtfs_mount(&io, 0, &v); if (e) die("mount", e); return v; }
static void fresh(void) {
    struct xtfs_format f = {.name = "Hard", .mode = 0755};
    dry();
    if (xtfs_format(&io, &f)) die("format", 0);
}
static void sound(xtfs_volume *v) { const int64_t n = xtfs_check(v, 0, said, NULL); if (n) die("check", n < 0 ? (int)n : 0); }
static void ok(int e, const char *w) { if (e) die(w, e); }

/* Two files written a block each in turn, then one goes and a third fills the gaps. */
static void pieces(void) {
    enum { N = 20000 };
    fresh();
    xtfs_volume *v = mnt(); xtfs_node *r = xtfs_root(v), *a, *b, *c;
    ok(xtfs_create(r, "a", 1, XTFS_FILE, 0600, 0, 0, &a), "create");
    ok(xtfs_create(r, "b", 1, XTFS_FILE, 0600, 0, 0, &b), "create");
    double t = sec();
    for (uint32_t i = 0; i < N; ++i) {
        memset(buf, (int)(i * 7), 4096); memcpy(buf, &i, 4);
        if (xtfs_write(a, i * 4096ull, buf, 4096) != 4096 || xtfs_write(b, i * 4096ull, buf, 4096) != 4096) die("write", 0);
        if (i % 4000 == 0) ok(xtfs_commit(v), "commit");
    }
    ok(xtfs_commit(v), "commit");
    printf("two files of %d pieces: %.2fs\n", N, sec() - t);
    xtfs_put(b);
    ok(xtfs_remove(r, "b", 1), "remove");
    ok(xtfs_commit(v), "commit"); ok(xtfs_unmount(v), "unmount");
    v = mnt(); r = xtfs_root(v); sound(v);
    ok(xtfs_lookup(r, "a", 1, &a), "lookup");
    for (uint32_t i = 0; i < N; ++i) {
        uint32_t k;
        if (xtfs_read(a, i * 4096ull, buf, 4096) != 4096) die("read", 0);
        memcpy(&k, buf, 4); if (k != i || buf[4000] != (uint8_t)(i * 7)) die("contents", 0);
    }
    /* In the middle, over ends, past the end by a long way, and cut short. */
    ok(xtfs_create(r, "c", 1, XTFS_FILE, 0600, 0, 0, &c), "create");
    memset(buf, 9, LARGE);
    for (int i = 0; i < 90; ++i) if (xtfs_write(c, (uint64_t)i * LARGE, buf, LARGE) != LARGE) die("write in the gaps", 0);
    if (xtfs_write(a, 12345, buf, 700000) != 700000 || xtfs_write(a, 1ull << 45, buf, 10) != 10) die("write", 0);
    ok(xtfs_commit(v), "commit"); sound(v);
    if (xtfs_read(a, 1ull << 44, buf2, 100) != 100 || buf2[0] || xtfs_read(a, (1ull << 45) - 5, buf2, 100) != 15 || buf2[4] || buf2[5] != 9) die("far away", 0);
    ok(xtfs_truncate(a, 5000), "truncate"); ok(xtfs_truncate(a, 9000), "truncate");
    if (xtfs_read(a, 0, buf2, LARGE) != 9000 || buf2[5000] || buf2[4999] != (uint8_t)7) die("cut short", buf2[4999]);
    ok(xtfs_commit(v), "commit"); sound(v); ok(xtfs_unmount(v), "unmount");
    v = mnt(); sound(v); xtfs_abandon(v);
}
static void names(int n) {
    fresh();
    xtfs_volume *v = mnt(); xtfs_node *r = xtfs_root(v), *d, *x; char s[40];
    ok(xtfs_create(r, "d", 1, XTFS_DIR, 0700, 0, 0, &d), "create");
    double t = sec();
    for (int i = 0; i < n; ++i) { const int l = snprintf(s, sizeof s, "IMG_%07d.jpg", i); ok(xtfs_create(d, s, (size_t)l, XTFS_FILE, 0600, 0, 0, NULL), "create"); }
    ok(xtfs_commit(v), "commit");
    printf("%d files made: %.2fs", n, sec() - t); t = sec();
    for (int i = 0; i < n; ++i) { const int l = snprintf(s, sizeof s, "IMG_%07d.jpg", i); ok(xtfs_lookup(d, s, (size_t)l, &x), "lookup"); xtfs_put(x); }
    printf(", looked up: %.2fs", sec() - t); t = sec();
    uint64_t at = 0; struct xtfs_dirent e; int k = 0;
    while (xtfs_readdir(d, &at, &e) == 1) { ++k; ok(xtfs_remove(d, e.name, e.name_len), "remove"); }
    if (k != n) die("listing while removing", 0);
    struct xtfs_attr a; xtfs_getattr(d, &a);
    if (a.size != 4096) die("not short again", 0);
    printf(", removed: %.2fs\n", sec() - t);
    ok(xtfs_commit(v), "commit"); if (n < 3000) sound(v); xtfs_abandon(v);
    if (live) die("memory not given back", 0);
}
/* The nth time memory's asked for there's none, for every n: an error, nothing broken. */
static void memory(double secs) {
    long hits = 0; const double t = sec();
    for (int n = 1; sec() - t < secs; ++n) {
        fresh(); fail_alloc = n;
        xtfs_volume *v = NULL; int e = xtfs_mount(&io, 0, &v), done = 0;
        if (!e) {
            xtfs_node *r = xtfs_root(v), *d = NULL, *f = NULL;
            e = xtfs_create(r, "d", 1, XTFS_DIR, 0700, 0, 0, &d);
            for (int i = 0; i < 40 && !e; ++i) { char s[200]; memset(s, 'a' + i % 26, 199); s[1] = (char)('a' + i / 26); e = xtfs_create(d, s, 199, XTFS_FILE, 0600, 0, 0, NULL); }
            if (!e) e = xtfs_create(d, "f", 1, XTFS_FILE, 0600, 0, 0, &f);
            for (int i = 0; i < 700 && !e; ++i) { const int64_t w = xtfs_write(f, (uint64_t)i * 8192, "x", 1); if (w < 0) e = (int)w; }
            if (!e) e = xtfs_commit(v);
            if (!e) e = xtfs_rename(d, "f", 1, r, "g", 1);
            if (!e) e = xtfs_commit(v);
            if (!e) { const int64_t c = xtfs_check(v, 0, NULL, NULL); if (c > 0) die("check", 0); e = (int)c; }
            done = !e;
            if (d) xtfs_put(d);
            if (f) xtfs_put(f);
            xtfs_put(r); xtfs_abandon(v);
        }
        if (e && e != XTFS_ENOMEM) die("another error than no memory", e);
        const int through = fail_alloc > 0;
        fail_alloc = 0;
        if (live) die("memory not given back", n);
        v = mnt(); sound(v); xtfs_abandon(v);
        if (e) ++hits;
        if (through) { printf("no memory at each of %d places: %ld told, none broken%s\n", n - 1, hits, done ? "" : "?"); return; }
    }
    printf("no memory: stopped by the clock after %ld\n", hits);
}
/* Bytes changed, with the checksums put right after: whoever made it meant it. */
static void harm(double secs) {
    fresh();
    xtfs_volume *v = mnt(); xtfs_node *r = xtfs_root(v), *d = r, *f;
    for (int i = 0; i < 4; ++i) {
        ok(xtfs_create(d, "dir", 3, XTFS_DIR, 0700, 0, 0, &d), "create");
        ok(xtfs_create(d, "f", 1, XTFS_FILE, 0700, 0, 0, &f), "create");
        for (int k = 0; k < (i == 1 ? 1200 : 3); ++k) xtfs_write(f, (uint64_t)k * 8192, "hello", 5);
    }
    ok(xtfs_unmount(v), "unmount"); d_flush(NULL);
    static uint32_t at[4000]; int n = 0;
    for (uint32_t i = 0; i < BLOCKS && n < 4000; ++i) {
        const uint8_t *b = disk + i * 4096ul;
        if (i == 1 || i == 2048 || !memcmp(b, "XTDR", 4) || !memcmp(b, "XTEX", 4) || !memcmp(b, "XTBM", 4)) at[n++] = i;
    }
    long rounds = 0, refused = 0, found = 0; const double t = sec();
    static uint8_t keep[4][4096];
    only_wet = 1;
    while (sec() - t < secs) {
        uint32_t w[4]; const int k = 1 + (int)rnd(4);
        for (int i = 0; i < k; ++i) {
            uint8_t *b = disk + (w[i] = at[rnd((uint32_t)n)]) * 4096ul;
            memcpy(keep[i], b, 4096);
            for (uint32_t c = 1 + rnd(4); c; --c) {
                const uint32_t o = w[i] == 1 || w[i] == 2048 ? 12 + rnd(290) : rnd(3) ? 8 + rnd(200) : 8 + rnd(4088);
                if (rnd(2)) b[o] = (uint8_t)rnd(256); else if (rnd(2)) b[o] ^= (uint8_t)(1 << rnd(8));
                else put32(b + (o & ~3u) % 4092, rnd(3) ? rnd(BLOCKS) : rnd(2) ? 0xffffffffu : 0);
            }
            if (w[i] == 1 || w[i] == 2048) put32(b + 8, xtfs_crc(b, 8)); else put32(b + 4, xtfs_crc(b, 4));
        }
        ++rounds;
        if (xtfs_mount(&io, 0, &v)) ++refused;
        else {
            r = xtfs_ref(xtfs_root(v)); xtfs_node *x; struct xtfs_dirent e; uint64_t p = 0;
            found += xtfs_check(v, rnd(2) ? 1 : 0, NULL, NULL) != 0;
            for (int i = 0; i < 6 && xtfs_readdir(r, &p, &e) == 1; ++i) {
                if (xtfs_lookup(r, e.name, e.name_len, &x)) continue;
                (void)xtfs_read(x, rnd(9000), buf, 50000); (void)xtfs_write(x, rnd(90000), buf, 9000); (void)xtfs_truncate(x, rnd(9000));
                (void)xtfs_rename(r, e.name, e.name_len, r, "new", 3); (void)xtfs_create(x, "n", 1, XTFS_FILE, 0, 0, 0, NULL);
                (void)xtfs_remove(x, "f", 1); (void)xtfs_remove(r, "new", 3);
                if (e.kind == XTFS_DIR) { r = x; p = 0; } else xtfs_put(x);
            }
            (void)xtfs_unmount(v);
        }
        if (live) die("memory not given back", 0);
        dry();
        for (int i = k - 1; i >= 0; --i) memcpy(disk + w[i] * 4096ul, keep[i], 4096);
    }
    printf("%ld volumes made to do harm: %ld not mounted, %ld with errors found, none crashed it\n", rounds, refused, found);
}
int main(int argc, char **argv) {
    rng = 88172645463325252ull;
    disk = calloc(BLOCKS, 4096);
    for (int i = 0; i < BLOCKS; ++i) newest[i] = -1;
    const char *w = argc > 1 ? argv[1] : ""; const double s = argc > 2 ? atof(argv[2]) : 10;
    if (!strcmp(w, "pieces")) pieces();
    else if (!strcmp(w, "names")) { names(1000); names(argc > 2 ? atoi(argv[2]) : 4000); }
    else if (!strcmp(w, "memory")) memory(s);
    else if (!strcmp(w, "harm")) harm(s);
    else return 2;
    return 0;
}
