/* SPDX-License-Identifier: MIT */
#include "names.h"
#include <stdlib.h>
#include <string.h>

enum { KEPT = 64, STAND_IN = 0xF000 };

struct wn_dir {
    struct wn_dir *next;
    struct wn *w;
    xtfs_node *node;
    uint64_t id;
    struct wn_entry **slot;
    size_t slots, count;                    /* slots: a power of two */
};

static int forbidden(uint32_t c) {
    return (c >= 1 && c < 32) || c == '"' || c == '*' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|';
}

/* UTF-8 of the volume (valid: the library sees to it) to UTF-16, with the stand-ins. */
static size_t to_wide(const char *s, size_t len, uint16_t *out) {
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        const uint8_t b = (uint8_t)s[i];
        const unsigned more = b < 0x80 ? 0 : b < 0xE0 ? 1 : b < 0xF0 ? 2 : 3;
        uint32_t c = more == 0 ? b : b & (0x3Fu >> more);
        if (more >= len - i) break;
        for (unsigned k = 1; k <= more; ++k) c = c << 6 | ((uint8_t)s[i + k] & 0x3F);
        i += more + 1;
        if (forbidden(c) || (i == len && (c == ' ' || c == '.'))) c += STAND_IN;
        if (c < 0x10000) out[n++] = (uint16_t)c;
        else { c -= 0x10000; out[n++] = (uint16_t)(0xD800 | c >> 10); out[n++] = (uint16_t)(0xDC00 | (c & 0x3FF)); }
    }
    return n;
}

int wn_real(const uint16_t *name, size_t len, char out[XTFS_NAME_MAX + 1]) {
    size_t n = 0;
    if (!len || len > WN_MAX) return XTFS_ENAME;
    for (size_t i = 0; i < len; ++i) {
        uint32_t c = name[i];
        if (c >= 0xD800 && c < 0xE000) {    /* two units, and in the right order */
            if (c >= 0xDC00 || i + 1 == len || name[i + 1] < 0xDC00 || name[i + 1] >= 0xE000) return XTFS_ENAME;
            c = 0x10000 + ((c & 0x3FF) << 10 | (name[++i] & 0x3FFu));
        } else if (c > STAND_IN && c < STAND_IN + 128) {
            const uint32_t real = c - STAND_IN;
            if (forbidden(real) || (i + 1 == len && (real == ' ' || real == '.'))) c = real;
        }
        const unsigned more = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        if (!c || c == '/' || n + more + 1 > XTFS_NAME_MAX) return XTFS_ENAME;
        if (!more) out[n++] = (char)c;
        else {
            out[n++] = (char)((0xFF00u >> (more + 1) & 0xFF) | c >> 6 * more);
            for (unsigned k = more; k-- > 0;) out[n++] = (char)(0x80 | (c >> 6 * k & 0x3F));
        }
    }
    out[n] = 0;
    return (n == 1 && out[0] == '.') || (n == 2 && !memcmp(out, "..", 2)) ? XTFS_ENAME : (int)n;
}

static uint32_t hash_of(const struct wn *w, const uint16_t *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) h = (h ^ w->upper(s[i])) * 16777619u;
    return h ^ h >> 15;
}

static int same(const struct wn *w, const uint16_t *a, size_t al, const uint16_t *b, size_t bl) {
    if (al != bl) return 0;
    for (size_t i = 0; i < al; ++i) if (a[i] != b[i] && w->upper(a[i]) != w->upper(b[i])) return 0;
    return 1;
}

/* The oldest of those with this name, whatever the case. */
static const struct wn_entry *oldest(const struct wn_dir *d, const uint16_t *name, size_t len, uint32_t hash) {
    const struct wn_entry *best = NULL;
    uint16_t is[WN_MAX];
    for (const struct wn_entry *e = d->slot[hash & (d->slots - 1)]; e; e = e->next)
        if (e->hash == hash && (!best || e->id < best->id) && same(d->w, name, len, is, to_wide(e->name, e->len, is))) best = e;
    return best;
}

size_t wn_shown(const struct wn_dir *d, const struct wn_entry *e, uint16_t out[WN_MAX]) {
    size_t n = to_wide(e->name, e->len, out);
    if (oldest(d, out, n, e->hash) == e) return n;
    /* " {id}" before the last dot (one that isn't the first character) */
    uint16_t tag[24], ext[WN_MAX];
    size_t t = 0, dot = n, digits = 1;
    while (digits < 16 && e->id >> 4 * digits) ++digits;
    tag[t++] = ' '; tag[t++] = '{';
    while (digits-- > 0) tag[t++] = (uint16_t)"0123456789abcdef"[e->id >> 4 * digits & 15];
    tag[t++] = '}';
    for (size_t i = n; i-- > 1;) if (out[i] == '.') { dot = i; break; }
    if (n - dot > 32) dot = n;              /* (no extension, that) */
    const size_t el = n - dot;
    memcpy(ext, out + dot, el * 2);
    if (dot + t + el > WN_MAX) {
        dot = WN_MAX - t - el;
        if ((out[dot - 1] & 0xFC00) == 0xD800) --dot;       /* (not half a character) */
    }
    memcpy(out + dot, tag, t * 2);
    memcpy(out + dot + t, ext, el * 2);
    return dot + t + el;
}

const struct wn_entry *wn_next(const struct wn_dir *d, size_t *where, const struct wn_entry *e) {
    if (e && e->next) return e->next;
    for (size_t i = e ? *where + 1 : 0; i < d->slots; ++i)
        if (d->slot[i]) { *where = i; return d->slot[i]; }
    return NULL;
}

const struct wn_entry *wn_find(const struct wn_dir *d, const uint16_t *name, size_t len) {
    if (!len || len > WN_MAX) return NULL;
    const struct wn_entry *e = oldest(d, name, len, hash_of(d->w, name, len));
    if (e) return e;
    /* One of the others, by its id? */
    for (size_t i = len; i-- > 2;) {
        if (name[i] != '}') continue;
        uint64_t id = 0;
        unsigned digits = 0;
        size_t k = i;
        for (; k-- > 0 && digits <= 16; ++digits) {
            const uint16_t c = name[k] | 32;
            const int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (x < 0) break;
            if (digits < 16) id |= (uint64_t)x << 4 * digits;
        }
        if (!digits || digits > 16 || k == (size_t)-1 || name[k] != '{') return NULL;
        size_t at = 0;
        uint16_t is[WN_MAX];
        for (e = wn_next(d, &at, NULL); e; e = wn_next(d, &at, e))
            if (e->id == id) return same(d->w, name, len, is, wn_shown(d, e, is)) ? e : NULL;
        return NULL;
    }
    return NULL;
}

int wn_add(struct wn_dir *d, const char *name, size_t len, uint64_t id, uint8_t kind) {
    if (!len || len > XTFS_NAME_MAX) return XTFS_ENAME;
    if (d->count >= d->slots) {             /* room for twice as many */
        const size_t slots = d->slots * 2;
        struct wn_entry **to = calloc(slots, sizeof *to);
        if (!to) return XTFS_ENOMEM;
        for (size_t i = 0; i < d->slots; ++i)
            for (struct wn_entry *e = d->slot[i], *next; e; e = next) {
                next = e->next;
                e->next = to[e->hash & (slots - 1)];
                to[e->hash & (slots - 1)] = e;
            }
        free(d->slot);
        d->slot = to;
        d->slots = slots;
    }
    struct wn_entry *e = malloc(sizeof *e + len + 1);
    if (!e) return XTFS_ENOMEM;
    uint16_t is[WN_MAX];
    e->id = id;
    e->kind = kind;
    e->len = (uint8_t)len;
    memcpy(e->name, name, len);
    e->name[len] = 0;
    e->hash = hash_of(d->w, is, to_wide(name, len, is));
    e->next = d->slot[e->hash & (d->slots - 1)];
    d->slot[e->hash & (d->slots - 1)] = e;
    ++d->count;
    return 0;
}

void wn_remove(struct wn_dir *d, uint64_t id, const char *name, size_t len) {
    uint16_t is[WN_MAX];
    if (!len || len > XTFS_NAME_MAX) return;
    struct wn_entry **p = &d->slot[hash_of(d->w, is, to_wide(name, len, is)) & (d->slots - 1)];
    while (*p && ((*p)->id != id || (*p)->len != len || memcmp((*p)->name, name, len))) p = &(*p)->next;
    struct wn_entry *e = *p;
    if (!e) return;
    *p = e->next;
    free(e);
    --d->count;
}

static void let_go(struct wn_dir *d) {
    for (size_t i = 0; i < d->slots && d->slot; ++i)
        for (struct wn_entry *e = d->slot[i], *next; e; e = next) { next = e->next; free(e); }
    free(d->slot);
    xtfs_put(d->node);
    free(d);
}

int wn_open(struct wn *w, xtfs_node *dir, struct wn_dir **out) {
    struct xtfs_attr a;
    xtfs_getattr(dir, &a);
    if (a.kind != XTFS_DIR) return XTFS_ENOTDIR;
    for (struct wn_dir **p = &w->first; *p; p = &(*p)->next)
        if ((*p)->id == a.id) {
            struct wn_dir *d = *p;
            *p = d->next;
            d->next = w->first;
            *out = w->first = d;
            return 0;
        }
    struct wn_dir *d = calloc(1, sizeof *d);
    if (!d) return XTFS_ENOMEM;
    d->w = w;
    d->id = a.id;
    d->node = xtfs_ref(dir);
    d->slots = 32;
    d->slot = calloc(d->slots, sizeof *d->slot);
    int e = d->slot ? 1 : XTFS_ENOMEM;
    for (uint64_t where = 0; e > 0;) {
        struct xtfs_dirent x;
        e = xtfs_readdir(dir, &where, &x);
        if (e > 0) { const int bad = wn_add(d, x.name, x.name_len, x.id, x.kind); if (bad) e = bad; }
    }
    if (e) { let_go(d); return e; }
    d->next = w->first;
    *out = w->first = d;
    if (++w->count > KEPT) {
        struct wn_dir **p = &w->first;
        while ((*p)->next) p = &(*p)->next;
        let_go(*p);
        *p = NULL;
        --w->count;
    }
    return 0;
}

void wn_forget(struct wn *w, uint64_t dir_id) {
    for (struct wn_dir **p = &w->first; *p; p = &(*p)->next)
        if ((*p)->id == dir_id) {
            struct wn_dir *d = *p;
            *p = d->next;
            --w->count;
            let_go(d);
            return;
        }
}

void wn_end(struct wn *w) {
    while (w->first) { struct wn_dir *d = w->first; w->first = d->next; let_go(d); }
    w->count = 0;
}
