/* SPDX-License-Identifier: MIT
 * names.c on a volume in memory: known cases, then at random against a plain list. */
#include "names.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCKS = 8192 };
static uint8_t *disk;
static int bad, done;
static int rd(void *c, uint64_t b, uint32_t n, void *to) { (void)c; memcpy(to, disk + b * XTFS_BLOCK, (size_t)n * XTFS_BLOCK); return 0; }
static int wr(void *c, uint64_t b, uint32_t n, const void *p) { (void)c; memcpy(disk + b * XTFS_BLOCK, p, (size_t)n * XTFS_BLOCK); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void re(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static int64_t nw(void *c) { static int64_t t = 1; (void)c; return t++; }
static uint16_t upper(uint16_t c) { return (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) ? (uint16_t)(c - 32) : c; }

#define CHECK(x) do { ++done; if (!(x)) { ++bad; printf("WRONG, line %d: %s\n", __LINE__, #x); } } while (0)

static size_t wide(const char *s, uint16_t *o) { size_t n = 0; while (*s) o[n++] = (uint8_t)*s++; return n; }
static uint64_t make(struct wn *w, xtfs_node *dir, const char *name) {
    xtfs_node *n; struct xtfs_attr a; struct wn_dir *d;
    if (xtfs_create(dir, name, strlen(name), XTFS_FILE, 0644, 0, 0, &n)) return 0;
    xtfs_getattr(n, &a); xtfs_put(n);
    CHECK(!wn_open(w, dir, &d) && (wn_find(d, u"", 0), 1));
    return a.id;
}
static uint64_t find(struct wn *w, xtfs_node *dir, const char *name) {
    struct wn_dir *d; uint16_t u[WN_MAX + 1]; const size_t n = wide(name, u);
    if (wn_open(w, dir, &d)) return 0;
    const struct wn_entry *e = wn_find(d, u, n);
    return e ? e->id : 0;
}
/* Every file: shown as something Windows allows, no two the same, and found by it in any case. */
static void all_reached(struct wn *w, xtfs_node *dir, size_t count) {
    struct wn_dir *d;
    if (wn_open(w, dir, &d)) { CHECK(0); return; }
    size_t seen = 0, at = 0, wrong = 0, trips = 0;
    for (const struct wn_entry *e = wn_next(d, &at, NULL); e; e = wn_next(d, &at, e), ++seen) {
        uint16_t u[WN_MAX];
        const size_t n = wn_shown(d, e, u);
        if (!n || n > WN_MAX) { ++wrong; continue; }
        for (size_t i = 0; i < n; ++i) if (u[i] < 32 || (u[i] < 128 && strchr("\"*:<>?\\|/", u[i]))) ++wrong;
        if (u[n - 1] == ' ' || u[n - 1] == '.') ++wrong;
        if (wn_find(d, u, n) != e) ++wrong;
        /* there and back, but for the others' ids and a stand-in that's really in the name */
        char r[XTFS_NAME_MAX + 1];
        const int l = wn_real(u, n, r);
        if (!strchr(e->name, '{') && !strstr(e->name, "\xEF\x80\xBA")) {
            int tagged = 0;
            for (size_t i = 0; i < n; ++i) tagged |= u[i] == '{';
            if (!tagged) { ++trips; if (l != e->len || strcmp(r, e->name)) ++wrong; }
        }
        for (size_t i = 0; i < n; ++i) u[i] = upper(u[i]);
        if (wn_find(d, u, n) != e) ++wrong;
    }
    CHECK(seen == count);
    CHECK(wrong == 0);
    CHECK(trips > 0);
}

int main(void) {
    const struct xtfs_io io = {NULL, BLOCKS, rd, wr, fl, al, re, nw};
    const struct xtfs_format how = {{1}, "T", 0, 0, 0755};
    xtfs_volume *v;
    char r[256];
    uint16_t u[600];
    disk = calloc(BLOCKS, XTFS_BLOCK);
    if (!disk || xtfs_format(&io, &how) || xtfs_mount(&io, 0, &v)) return 1;
    xtfs_node *root = xtfs_root(v);
    struct wn w = {.upper = upper};
    struct wn_dir *d;

    /* what Windows doesn't allow, there and back */
    CHECK(wn_real(u, wide("a.txt", u), r) == 5 && !strcmp(r, "a.txt"));
    const uint16_t colon[] = {'a', 0xF03A, 'b', 0xF020};
    CHECK(wn_real(colon, 4, r) == 4 && !strcmp(r, "a:b "));
    CHECK(wn_real(u"\xF020" u"a", 2, r) == 4);              /* a space only at the end */
    CHECK(wn_real(u"한글.txt", 6, r) == 10 && !strcmp(r, "한글.txt"));
    CHECK(wn_real(u"\xD83D\xDE00", 2, r) == 4 && !strcmp(r, "\xF0\x9F\x98\x80"));
    CHECK(wn_real(u"\xD83D", 1, r) == XTFS_ENAME && wn_real(u"\xDE00\xD83D", 2, r) == XTFS_ENAME);
    CHECK(wn_real(u".", 1, r) == XTFS_ENAME && wn_real(u"..", 2, r) == XTFS_ENAME && wn_real(u, 0, r) == XTFS_ENAME);
    CHECK(wn_real(u"\xF02E", 1, r) == XTFS_ENAME);          /* "." by its stand-in */
    CHECK(wn_real(u"a/b", 3, r) == XTFS_ENAME);
    for (int i = 0; i < 600; ++i) u[i] = 0xD55C;
    CHECK(wn_real(u, 85, r) == 255 && wn_real(u, 86, r) == XTFS_ENAME && wn_real(u, 256, r) == XTFS_ENAME);

    /* case */
    const uint64_t a = make(&w, root, "Read Me.txt");
    CHECK(a && find(&w, root, "read me.TXT") == a && !find(&w, root, "read me"));
    wn_end(&w);                                             /* (made behind its back, from here) */
    const uint64_t b = make(&w, root, "READ ME.txt");
    CHECK(b > a && find(&w, root, "READ ME.txt") == a);     /* the oldest, though this is b's name */
    char tag[64];
    snprintf(tag, sizeof tag, "read me {%jX}.txt", (uintmax_t)b);
    CHECK(find(&w, root, tag) == b);
    snprintf(tag, sizeof tag, "read me {%jx}.txt", (uintmax_t)a);
    CHECK(!find(&w, root, tag));                            /* it isn't shown so */
    CHECK(!find(&w, root, "read me {}.txt") && !find(&w, root, "}") && !find(&w, root, "{1}") && !find(&w, root, "x {ffffffffffffffffff}"));
    CHECK(!wn_open(&w, root, &d));
    wn_remove(d, a, "Read Me.txt", 11);
    CHECK(find(&w, root, "read me.txt") == b);              /* the oldest is gone: it's its turn */
    CHECK(!wn_open(&w, root, &d) && !wn_add(d, "Read Me.txt", 11, a, XTFS_FILE));
    all_reached(&w, root, 2);

    /* at random: few letters, so that many are alike; all kinds of ends */
    xtfs_node *dir;
    CHECK(!xtfs_create(root, "dir", 3, XTFS_DIR, 0755, 0, 0, &dir));
    srandom(1);
    size_t count = 0;
    static const char *const part[] = {"a", "A", "b", "B", ".", " ", ":", "é", "É", "한", "\xF0\x9F\x98\x80", "?", "{", "}", "1", "\x01", "\\", "\xEF\x80\xBA"};
    static char names[4000][256];
    static uint64_t ids[4000];
    CHECK(!wn_open(&w, dir, &d));
    for (int i = 0; i < 6000; ++i) {
        if (count && (random() % 4 == 0 || count == 4000)) {
            const size_t k = (size_t)random() % count;
            CHECK(!xtfs_remove(dir, names[k], strlen(names[k])));
            wn_remove(d, ids[k], names[k], strlen(names[k]));
            --count;
            if (k != count) { memcpy(names[k], names[count], 256); ids[k] = ids[count]; }
            continue;
        }
        char s[256] = "";
        const int parts = random() % 50 == 0 ? 60 : 1 + (int)(random() % 6);
        for (int k = 0; k < parts; ++k) strcat(s, part[random() % 18]);
        xtfs_node *n;
        struct xtfs_attr x;
        const int e = xtfs_create(dir, s, strlen(s), XTFS_FILE, 0644, 0, 0, &n);
        if (e == XTFS_EEXIST || e == XTFS_ENAME) continue;
        CHECK(e == 0);
        if (e) break;
        xtfs_getattr(n, &x);
        xtfs_put(n);
        CHECK(!wn_add(d, s, strlen(s), x.id, XTFS_FILE));
        strcpy(names[count], s);
        ids[count++] = x.id;
    }
    printf("%zu names at random\n", count);
    all_reached(&w, dir, count);
    wn_end(&w);
    all_reached(&w, dir, count);                            /* the same, read from the volume */

    /* more directories than are kept, and long names that are alike */
    char longa[256];
    memset(longa, 'x', 255); longa[255] = 0;
    CHECK(make(&w, dir, longa)); longa[0] = 'X'; CHECK(make(&w, dir, longa));
    wn_end(&w);
    all_reached(&w, dir, count + 2);
    for (int i = 0; i < 100; ++i) {
        xtfs_node *n;
        snprintf(tag, sizeof tag, "d%d", i);
        CHECK(!xtfs_create(root, tag, strlen(tag), XTFS_DIR, 0755, 0, 0, &n) && !wn_open(&w, n, &d));
        xtfs_put(n);
    }
    CHECK(w.count == 64);
    wn_end(&w);
    xtfs_put(dir);
    xtfs_put(root);
    CHECK(!xtfs_unmount(v));
    free(disk);
    printf("%s: %d checks, %d wrong\n", bad ? "WRONG" : "ok", done, bad);
    return bad != 0;
}
