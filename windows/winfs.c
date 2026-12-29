/* SPDX-License-Identifier: MIT
 * WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos: https://github.com/winfsp/winfsp
 *
 * libxtfs takes one call at a time, so one lock is held around every operation and commit.
 * WinFsp's DLL is found where its installer put it, when it's needed: no import library. */
#include <windows.h>
#include <assert.h>                         /* (WinFsp's headers use static_assert) */
#undef _ReadWriteBarrier                    /* (and declare this one, a macro in MinGW's) */
#include <winfsp/winfsp.h>
#include <sddl.h>
#include <stdlib.h>
#include <wchar.h>
#include "names.h"
#include "winfs.h"

void _ReadWriteBarrier(void) { __asm__ volatile("" ::: "memory"); }

#define NEEDED(X) X(FspFileSystemCreate) X(FspFileSystemDelete) X(FspFileSystemSetMountPoint) X(FspFileSystemStartDispatcher) \
    X(FspFileSystemStopDispatcher) X(FspFileSystemAcquireDirectoryBuffer) X(FspFileSystemFillDirectoryBuffer) \
    X(FspFileSystemReleaseDirectoryBuffer) X(FspFileSystemReadDirectoryBuffer) X(FspFileSystemDeleteDirectoryBuffer)
#define SLOT(f) void *__imp_##f;            /* what a call of a DLL's function goes through */
NEEDED(SLOT)

struct open {                               /* a file or directory Windows has open */
    struct open *next, **prev;
    xtfs_node *n;
    PVOID listing;
};
struct fs {
    xtfs_volume *v;
    struct windisk *d;
    CRITICAL_SECTION lock;
    struct wn names;
    struct open *opened;
    PSECURITY_DESCRIPTOR sd;
    ULONG sd_size;
    HANDLE stop;
    ULONGLONG since;                        /* changed then, not safe yet; 0: all is */
};
#define FS(f) ((struct fs *)(f)->UserContext)
enum { COMMIT_MS = 5000 };

static NTSTATUS status_of(int e) {
    switch (e) {
    case 0: return STATUS_SUCCESS;
    case XTFS_ENOMEM: return STATUS_INSUFFICIENT_RESOURCES;
    case XTFS_ECORRUPT: return STATUS_FILE_CORRUPT_ERROR;
    case XTFS_EROFS: case XTFS_EFEATURE: return STATUS_MEDIA_WRITE_PROTECTED;
    case XTFS_ENOSPC: return STATUS_DISK_FULL;
    case XTFS_ENOENT: return STATUS_OBJECT_NAME_NOT_FOUND;
    case XTFS_EEXIST: return STATUS_OBJECT_NAME_COLLISION;
    case XTFS_ENOTDIR: return STATUS_NOT_A_DIRECTORY;
    case XTFS_EISDIR: return STATUS_FILE_IS_A_DIRECTORY;
    case XTFS_ENOTEMPTY: return STATUS_DIRECTORY_NOT_EMPTY;
    case XTFS_ENAME: return STATUS_OBJECT_NAME_INVALID;
    case XTFS_EINVAL: return STATUS_INVALID_PARAMETER;
    case XTFS_EFBIG: return STATUS_FILE_TOO_LARGE;
    default: return STATUS_IO_DEVICE_ERROR;
    }
}

static uint16_t upper(uint16_t c) {
    return c < 128 ? (uint16_t)(c >= 'a' && c <= 'z' ? c - 32 : c) : (uint16_t)(uintptr_t)CharUpperW((LPWSTR)(uintptr_t)c);
}

static NTSTATUS enter(FSP_FILE_SYSTEM *f, FSP_FSCTL_TRANSACT_REQ *q, FSP_FSCTL_TRANSACT_RSP *r) {
    (void)q; (void)r;
    EnterCriticalSection(&FS(f)->lock);
    return STATUS_SUCCESS;
}
static NTSTATUS leave(FSP_FILE_SYSTEM *f, FSP_FSCTL_TRANSACT_REQ *q, FSP_FSCTL_TRANSACT_RSP *r) {
    struct fs *s = FS(f);
    (void)q; (void)r;
    if (!xtfs_dirty(s->v)) s->since = 0;
    else if (!s->since) s->since = GetTickCount64();
    LeaveCriticalSection(&s->lock);
    return STATUS_SUCCESS;
}

static uint64_t to_filetime(int64_t ns) {   /* (Windows counts from 1601: nothing before) */
    const int64_t t = ns / 100 + 116444736000000000;
    return t > 0 ? (uint64_t)t : 0;
}
static int64_t from_filetime(uint64_t t) {  /* (what doesn't fit: the nearest that does) */
    const int64_t x = t > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)t - 116444736000000000;
    return x > INT64_MAX / 100 ? INT64_MAX : x < INT64_MIN / 100 ? INT64_MIN : x * 100;
}

static UINT32 attributes(const struct xtfs_attr *a) {
    UINT32 w = a->kind == XTFS_DIR ? FILE_ATTRIBUTE_DIRECTORY : 0;
    if (a->flags & XTFS_READONLY) w |= FILE_ATTRIBUTE_READONLY;
    if (a->flags & XTFS_HIDDEN) w |= FILE_ATTRIBUTE_HIDDEN;
    if (a->flags & XTFS_SYSTEM) w |= FILE_ATTRIBUTE_SYSTEM;
    return w ? w : FILE_ATTRIBUTE_NORMAL;
}
static uint32_t flags_of(uint32_t old, UINT32 w) {
    return (old & ~(uint32_t)(XTFS_READONLY | XTFS_HIDDEN | XTFS_SYSTEM)) | (w & FILE_ATTRIBUTE_READONLY ? XTFS_READONLY : 0)
         | (w & FILE_ATTRIBUTE_HIDDEN ? XTFS_HIDDEN : 0) | (w & FILE_ATTRIBUTE_SYSTEM ? XTFS_SYSTEM : 0);
}

static void info_of(const xtfs_node *n, FSP_FSCTL_FILE_INFO *o) {
    struct xtfs_attr a;
    xtfs_getattr(n, &a);
    memset(o, 0, sizeof *o);
    o->FileAttributes = attributes(&a);
    if (a.kind != XTFS_DIR) {
        o->FileSize = a.size;
        o->AllocationSize = (a.size + XTFS_BLOCK - 1) / XTFS_BLOCK * XTFS_BLOCK;
    }
    o->CreationTime = to_filetime(a.btime);
    o->LastAccessTime = o->LastWriteTime = o->ChangeTime = to_filetime(a.mtime);
    o->IndexNumber = a.id;
}

/* ── Paths ── */

struct place {                              /* where a path leads */
    xtfs_node *dir, *n;                     /* n: NULL if there's nothing (yet); dir: NULL for the root */
    const wchar_t *last;                    /* its last name, as asked for */
    size_t len;
    struct xtfs_dirent real;                /* its name on the volume, if it's there */
};

static void place_end(struct place *p) {
    if (p->dir) xtfs_put(p->dir);
    if (p->n) xtfs_put(p->n);
    p->dir = p->n = NULL;
}

/* `normal`, of `room` units: the path in the names' own case; *used: its length. May be NULL. */
static NTSTATUS find(struct fs *s, const wchar_t *path, struct place *p, wchar_t *normal, size_t room, size_t *used) {
    size_t w = 0;
    memset(p, 0, sizeof *p);
    p->n = xtfs_root(s->v);
    for (;;) {
        while (*path == L'\\') ++path;
        if (!*path) break;
        const size_t len = wcscspn(path, L"\\");
        if (!p->n) { place_end(p); return STATUS_OBJECT_PATH_NOT_FOUND; }
        if (p->dir) xtfs_put(p->dir);
        p->dir = p->n;
        p->n = NULL;
        p->last = path;
        p->len = len;
        path += len;
        struct wn_dir *d;
        int e = wn_open(&s->names, p->dir, &d);
        if (e) { place_end(p); return e == XTFS_ENOTDIR ? STATUS_OBJECT_PATH_NOT_FOUND : status_of(e); }
        const struct wn_entry *x = wn_find(d, (const uint16_t *)p->last, len);
        if (!x) continue;
        p->real.id = x->id;
        p->real.kind = x->kind;
        p->real.name_len = x->len;
        memcpy(p->real.name, x->name, x->len + 1u);
        e = xtfs_lookup(p->dir, x->name, x->len, &p->n);
        if (e) { p->n = NULL; place_end(p); return status_of(e); }
        if (normal) {
            uint16_t shown[WN_MAX];
            const size_t n = wn_shown(d, x, shown);
            if (w + n + 1 <= room) { normal[w++] = L'\\'; memcpy(normal + w, shown, n * 2); w += n; } else normal = NULL;
        }
    }
    if (normal && !w && room) normal[w++] = L'\\';
    if (used) *used = normal ? w : 0;
    return STATUS_SUCCESS;
}

static NTSTATUS opened(struct fs *s, xtfs_node *n, PVOID *out) {        /* the reference is taken over */
    struct open *o = calloc(1, sizeof *o);
    if (!o) { xtfs_put(n); return STATUS_INSUFFICIENT_RESOURCES; }
    o->n = n;
    o->next = s->opened;
    o->prev = &s->opened;
    if (o->next) o->next->prev = &o->next;
    s->opened = o;
    *out = o;
    return STATUS_SUCCESS;
}
static void closed(struct open *o) {
    *o->prev = o->next;
    if (o->next) o->next->prev = o->prev;
    xtfs_put(o->n);
    if (o->listing) FspFileSystemDeleteDirectoryBuffer(&o->listing);
    free(o);
}

/* The path as it's written is told to WinFsp, so that any case is the same file to its cache. */
static void normalized(FSP_FSCTL_FILE_INFO *info, struct fs *s, const wchar_t *path) {
    FSP_FSCTL_OPEN_FILE_INFO *o = FspFileSystemGetOpenFileInfo(info);
    struct place p;
    size_t used = 0;
    if (find(s, path, &p, o->NormalizedName, o->NormalizedNameSize / sizeof(WCHAR), &used)) used = 0;
    else place_end(&p);
    o->NormalizedNameSize = (UINT16)(used * sizeof(WCHAR));
}

/* ── What WinFsp asks ── */

static NTSTATUS f_volume(FSP_FILE_SYSTEM *f, FSP_FSCTL_VOLUME_INFO *o);

/* The drive renamed in Explorer (or with `label`): the volume's name. */
static NTSTATUS f_label(FSP_FILE_SYSTEM *f, PWSTR label, FSP_FSCTL_VOLUME_INFO *o) {
    char name[65] = "";
    if (label && *label && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, label, -1, name, sizeof name, NULL, NULL))
        return (NTSTATUS)0xC0000086;        /* STATUS_INVALID_VOLUME_LABEL: too long, or not text */
    const int e = xtfs_set_name(FS(f)->v, name);
    if (e) return e == XTFS_ENAME ? (NTSTATUS)0xC0000086 : status_of(e);
    return f_volume(f, o);
}

static NTSTATUS f_volume(FSP_FILE_SYSTEM *f, FSP_FSCTL_VOLUME_INFO *o) {
    struct xtfs_volinfo i;
    xtfs_info(FS(f)->v, &i);
    o->TotalSize = i.total * XTFS_BLOCK;
    o->FreeSize = i.free * XTFS_BLOCK;
    const int n = i.name[0] ? MultiByteToWideChar(CP_UTF8, 0, i.name, -1, o->VolumeLabel, 32) : 1;
    /* (Windows has room for 32 characters: a longer name isn't shown at all.) */
    o->VolumeLabelLength = (UINT16)(n > 1 ? (n - 1) * (int)sizeof(WCHAR) : 0);
    return STATUS_SUCCESS;
}

static NTSTATUS security(const struct fs *s, PSECURITY_DESCRIPTOR to, SIZE_T *size) {
    if (!size) return STATUS_SUCCESS;
    const SIZE_T room = *size;
    *size = s->sd_size;
    if (room < s->sd_size) return STATUS_BUFFER_OVERFLOW;
    if (to) memcpy(to, s->sd, s->sd_size);
    return STATUS_SUCCESS;
}

static NTSTATUS f_by_name(FSP_FILE_SYSTEM *f, PWSTR path, PUINT32 attr, PSECURITY_DESCRIPTOR sd, SIZE_T *size) {
    struct place p;
    struct xtfs_attr a;
    const NTSTATUS e = find(FS(f), path, &p, NULL, 0, NULL);
    if (e) return e;
    if (!p.n) { place_end(&p); return STATUS_OBJECT_NAME_NOT_FOUND; }
    xtfs_getattr(p.n, &a);
    place_end(&p);
    if (attr) *attr = attributes(&a);
    return security(FS(f), sd, size);
}

static NTSTATUS f_open(FSP_FILE_SYSTEM *f, PWSTR path, UINT32 options, UINT32 access, PVOID *out, FSP_FSCTL_FILE_INFO *info) {
    struct place p;
    (void)options; (void)access;
    NTSTATUS e = find(FS(f), path, &p, NULL, 0, NULL);
    if (e) return e;
    if (!p.n) { place_end(&p); return STATUS_OBJECT_NAME_NOT_FOUND; }
    normalized(info, FS(f), path);
    info_of(p.n, info);
    e = opened(FS(f), xtfs_ref(p.n), out);
    place_end(&p);
    return e;
}

static NTSTATUS f_create(FSP_FILE_SYSTEM *f, PWSTR path, UINT32 options, UINT32 access, UINT32 attr, PSECURITY_DESCRIPTOR sd,
                         UINT64 allocation, PVOID *out, FSP_FSCTL_FILE_INFO *info) {
    struct fs *s = FS(f);
    struct place p;
    struct xtfs_attr a;
    struct wn_dir *d;
    char name[XTFS_NAME_MAX + 1];
    (void)access; (void)sd; (void)allocation;
    NTSTATUS e = find(s, path, &p, NULL, 0, NULL);
    if (e) return e;
    if (p.n || !p.dir) { place_end(&p); return STATUS_OBJECT_NAME_COLLISION; }
    const int len = wn_real((const uint16_t *)p.last, p.len, name);
    const enum xtfs_kind kind = options & FILE_DIRECTORY_FILE ? XTFS_DIR : XTFS_FILE;
    xtfs_getattr(p.dir, &a);                /* it's whose the directory is */
    int x = len < 0 ? len : xtfs_create(p.dir, name, (size_t)len, kind, kind == XTFS_DIR ? 0755 : 0644, a.uid, a.gid, &p.n);
    if (x) { p.n = NULL; place_end(&p); return status_of(x); }
    xtfs_getattr(p.n, &a);
    if (wn_open(&s->names, p.dir, &d) || wn_add(d, name, (size_t)len, a.id, a.kind)) {
        struct xtfs_attr da;
        xtfs_getattr(p.dir, &da);
        wn_forget(&s->names, da.id);        /* (no memory: read anew next time) */
    }
    a.flags = flags_of(a.flags, attr);
    if (a.flags) (void)xtfs_setattr(p.n, &a, XTFS_SET_FLAGS);
    normalized(info, s, path);
    info_of(p.n, info);
    e = opened(s, xtfs_ref(p.n), out);
    place_end(&p);
    return e;
}

static NTSTATUS f_overwrite(FSP_FILE_SYSTEM *f, PVOID c, UINT32 attr, BOOLEAN replace, UINT64 allocation, FSP_FSCTL_FILE_INFO *info) {
    xtfs_node *n = ((struct open *)c)->n;
    struct xtfs_attr a;
    (void)f; (void)allocation;
    int e = xtfs_truncate(n, 0);
    xtfs_getattr(n, &a);
    const uint32_t flags = flags_of(a.flags, replace ? attr : attr | attributes(&a));
    if (!e && flags != a.flags) { a.flags = flags; e = xtfs_setattr(n, &a, XTFS_SET_FLAGS); }
    info_of(n, info);
    return status_of(e);
}

static VOID f_cleanup(FSP_FILE_SYSTEM *f, PVOID c, PWSTR path, ULONG flags) {
    struct fs *s = FS(f);
    struct place p;
    struct xtfs_attr a;
    struct wn_dir *d;
    (void)c;
    if (!(flags & FspCleanupDelete) || !path || find(s, path, &p, NULL, 0, NULL)) return;
    if (p.n && p.dir && !xtfs_remove(p.dir, p.real.name, p.real.name_len)) {
        if (!wn_open(&s->names, p.dir, &d)) wn_remove(d, p.real.id, p.real.name, p.real.name_len);
        xtfs_getattr(p.n, &a);
        if (a.kind == XTFS_DIR) wn_forget(&s->names, a.id);
    }
    place_end(&p);
}
static VOID f_close(FSP_FILE_SYSTEM *f, PVOID c) { (void)f; closed(c); }

static NTSTATUS f_read(FSP_FILE_SYSTEM *f, PVOID c, PVOID to, UINT64 at, ULONG len, PULONG got) {
    (void)f;
    const int64_t n = xtfs_read(((struct open *)c)->n, at, to, len);
    *got = n > 0 ? (ULONG)n : 0;
    return n < 0 ? status_of((int)n) : n == 0 && len ? STATUS_END_OF_FILE : STATUS_SUCCESS;
}

static NTSTATUS f_write(FSP_FILE_SYSTEM *f, PVOID c, PVOID from, UINT64 at, ULONG len, BOOLEAN to_end, BOOLEAN inside,
                        PULONG got, FSP_FSCTL_FILE_INFO *info) {
    xtfs_node *n = ((struct open *)c)->n;
    struct xtfs_attr a;
    (void)f;
    *got = 0;
    xtfs_getattr(n, &a);
    if (inside) {                           /* (from the cache: the file doesn't grow) */
        if (at >= a.size) { info_of(n, info); return STATUS_SUCCESS; }
        if (len > a.size - at) len = (ULONG)(a.size - at);
    } else if (to_end) at = a.size;
    const int64_t w = xtfs_write(n, at, from, len);
    if (w < 0) return status_of((int)w);
    *got = (ULONG)w;
    info_of(n, info);
    return STATUS_SUCCESS;
}

static NTSTATUS f_flush(FSP_FILE_SYSTEM *f, PVOID c, FSP_FSCTL_FILE_INFO *info) {
    const int e = xtfs_commit(FS(f)->v);
    if (c) info_of(((struct open *)c)->n, info);
    return status_of(e);
}

static NTSTATUS f_info(FSP_FILE_SYSTEM *f, PVOID c, FSP_FSCTL_FILE_INFO *info) { (void)f; info_of(((struct open *)c)->n, info); return STATUS_SUCCESS; }

static NTSTATUS f_basic(FSP_FILE_SYSTEM *f, PVOID c, UINT32 attr, UINT64 made, UINT64 read, UINT64 written, UINT64 changed, FSP_FSCTL_FILE_INFO *info) {
    xtfs_node *n = ((struct open *)c)->n;
    struct xtfs_attr a;
    unsigned which = 0;
    (void)f; (void)made; (void)read; (void)changed;         /* (XTFS keeps when it was made by itself, and no other) */
    xtfs_getattr(n, &a);
    if (attr != INVALID_FILE_ATTRIBUTES && flags_of(a.flags, attr) != a.flags) { a.flags = flags_of(a.flags, attr); which |= XTFS_SET_FLAGS; }
    if (written) { a.mtime = from_filetime(written); which |= XTFS_SET_TIME; }
    const int e = which ? xtfs_setattr(n, &a, which) : 0;
    info_of(n, info);
    return status_of(e);
}

static NTSTATUS f_size(FSP_FILE_SYSTEM *f, PVOID c, UINT64 size, BOOLEAN allocation, FSP_FSCTL_FILE_INFO *info) {
    xtfs_node *n = ((struct open *)c)->n;
    struct xtfs_attr a;
    (void)f;
    xtfs_getattr(n, &a);
    const int e = allocation && size >= a.size ? 0 : xtfs_truncate(n, size);
    info_of(n, info);
    return status_of(e);
}

static NTSTATUS f_can_delete(FSP_FILE_SYSTEM *f, PVOID c, PWSTR path) {
    struct xtfs_attr a;
    struct xtfs_dirent d;
    uint64_t where = 0;
    (void)path;
    struct xtfs_volinfo i;
    xtfs_info(FS(f)->v, &i);
    if (i.read_only) return STATUS_MEDIA_WRITE_PROTECTED;
    xtfs_getattr(((struct open *)c)->n, &a);
    if (a.kind != XTFS_DIR) return STATUS_SUCCESS;
    const int e = xtfs_readdir(((struct open *)c)->n, &where, &d);
    return e < 0 ? status_of(e) : e ? STATUS_DIRECTORY_NOT_EMPTY : STATUS_SUCCESS;
}

static NTSTATUS f_rename(FSP_FILE_SYSTEM *f, PVOID c, PWSTR path, PWSTR to, BOOLEAN replace) {
    struct fs *s = FS(f);
    struct place a, b;
    struct wn_dir *d;
    char name[XTFS_NAME_MAX + 1];
    (void)c;
    NTSTATUS e = find(s, path, &a, NULL, 0, NULL);
    if (e) return e;
    e = find(s, to, &b, NULL, 0, NULL);
    if (e) { place_end(&a); return e; }
    int x = 0;
    const int len = b.dir ? wn_real((const uint16_t *)b.last, b.len, name) : XTFS_ENAME;
    const int over = b.n && b.real.id != a.real.id;         /* (itself, in another case: just the new name) */
    if (!a.n || !a.dir) e = STATUS_OBJECT_NAME_NOT_FOUND;
    else if (len < 0) e = status_of(len);
    else if (over && !replace) e = STATUS_OBJECT_NAME_COLLISION;
    else if (over && (b.real.kind == XTFS_DIR || a.real.kind == XTFS_DIR)) e = STATUS_ACCESS_DENIED;
    else {
        /* Over the one that's there under its own name first, in one step; then the case asked for. */
        const char *as = over ? b.real.name : name;
        size_t as_len = over ? b.real.name_len : (size_t)len;
        x = xtfs_rename(a.dir, a.real.name, a.real.name_len, b.dir, as, as_len);
        if (!x) {
            if (over && (as_len != (size_t)len || memcmp(as, name, as_len)) && !xtfs_rename(b.dir, as, as_len, b.dir, name, (size_t)len)) { as = name; as_len = (size_t)len; }
            if (!wn_open(&s->names, a.dir, &d)) wn_remove(d, a.real.id, a.real.name, a.real.name_len);
            struct xtfs_attr t;
            xtfs_getattr(b.dir, &t);
            if (!wn_open(&s->names, b.dir, &d)) {
                if (over) wn_remove(d, b.real.id, b.real.name, b.real.name_len);
                /* (a directory read only now has the new name already) */
                wn_remove(d, a.real.id, as, as_len);
                if (wn_add(d, as, as_len, a.real.id, a.real.kind)) wn_forget(&s->names, t.id);
            }
        }
        e = status_of(x);
    }
    place_end(&a);
    place_end(&b);
    return e;
}

static NTSTATUS f_security(FSP_FILE_SYSTEM *f, PVOID c, PSECURITY_DESCRIPTOR sd, SIZE_T *size) { (void)c; return security(FS(f), sd, size); }

static BOOLEAN list(PVOID *listing, const xtfs_node *n, const uint16_t *name, size_t len, NTSTATUS *e) {
    union { FSP_FSCTL_DIR_INFO d; uint8_t room[sizeof(FSP_FSCTL_DIR_INFO) + WN_MAX * sizeof(WCHAR)]; } u;
    memset(&u.d, 0, sizeof u.d);
    u.d.Size = (UINT16)(sizeof(FSP_FSCTL_DIR_INFO) + len * sizeof(WCHAR));
    info_of(n, &u.d.FileInfo);
    memcpy(u.d.FileNameBuf, name, len * sizeof(WCHAR));
    return FspFileSystemFillDirectoryBuffer(listing, &u.d, e);
}

static NTSTATUS f_list(FSP_FILE_SYSTEM *f, PVOID c, PWSTR pattern, PWSTR marker, PVOID to, ULONG len, PULONG got) {
    struct fs *s = FS(f);
    struct open *o = c;
    NTSTATUS e = STATUS_SUCCESS;
    (void)pattern;
    if (FspFileSystemAcquireDirectoryBuffer(&o->listing, !marker, &e)) {
        struct wn_dir *d;
        int x = wn_open(&s->names, o->n, &d);
        xtfs_node *up = xtfs_parent(o->n);
        BOOLEAN more = !x;
        if (up) {                           /* (the root has neither) */
            more = more && list(&o->listing, o->n, u".", 1, &e) && list(&o->listing, up, u"..", 2, &e);
            xtfs_put(up);
        }
        size_t at = 0;
        for (const struct wn_entry *i = more ? wn_next(d, &at, NULL) : NULL; i && more; i = wn_next(d, &at, i)) {
            uint16_t shown[WN_MAX];
            xtfs_node *n;
            x = xtfs_lookup(o->n, i->name, i->len, &n);
            if (x) break;
            more = list(&o->listing, n, shown, wn_shown(d, i, shown), &e);
            xtfs_put(n);
        }
        FspFileSystemReleaseDirectoryBuffer(&o->listing);
        if (x) e = status_of(x);
    }
    if (!NT_SUCCESS(e)) return e;
    FspFileSystemReadDirectoryBuffer(&o->listing, marker, to, len, got);
    return STATUS_SUCCESS;
}

static const FSP_FILE_SYSTEM_INTERFACE calls = {
    .GetVolumeInfo = f_volume, .SetVolumeLabel = f_label, .GetSecurityByName = f_by_name, .Create = f_create, .Open = f_open, .Overwrite = f_overwrite,
    .Cleanup = f_cleanup, .Close = f_close, .Read = f_read, .Write = f_write, .Flush = f_flush, .GetFileInfo = f_info,
    .SetBasicInfo = f_basic, .SetFileSize = f_size, .CanDelete = f_can_delete, .Rename = f_rename, .GetSecurity = f_security,
    .ReadDirectory = f_list,
};

/* ── Its life ── */

static int load(void) {
    wchar_t path[MAX_PATH + 32];
    DWORD size = MAX_PATH * sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"" FSP_FSCTL_PRODUCT_FULL_REGKEY, L"InstallDir", RRF_RT_REG_SZ, NULL, path, &size)) return 0;
    wcscat(path, L"bin\\" FSP_FSCTL_PRODUCT_FILE_NAME "-" FSP_FSCTL_PRODUCT_FILE_ARCH ".dll");
    const HMODULE m = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) return 0;
#define GET(f) if (!(__imp_##f = (void *)(uintptr_t)GetProcAddress(m, #f))) return 0;
    NEEDED(GET)
    return 1;
}

const wchar_t *winfs_serve(xtfs_volume *v, struct windisk *d, wchar_t letter, HANDLE stop, void (*ready)(wchar_t)) {
    static struct fs s;
    FSP_FSCTL_VOLUME_PARAMS p;
    FSP_FILE_SYSTEM *f = NULL;
    struct xtfs_volinfo i;
    const wchar_t *bad = NULL;
    int served = 0;
    if (!load()) return L"WinFsp isn't installed: get it from https://winfsp.dev (WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos)";
    s.v = v;
    s.d = d;
    s.stop = stop;
    s.names.upper = upper;
    InitializeCriticalSection(&s.lock);
    /* (Whoever uses the computer may use the stick, as with FAT.) */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;WD)", SDDL_REVISION_1, &s.sd, &s.sd_size))
        return L"Windows refused the permissions";
    xtfs_info(v, &i);
    memset(&p, 0, sizeof p);
    p.Version = sizeof p;
    p.SectorSize = XTFS_BLOCK;
    p.SectorsPerAllocationUnit = 1;
    p.MaxComponentLength = WN_MAX;
    memcpy(&p.VolumeSerialNumber, i.uuid, 4);
    p.FileInfoTimeout = 1000;
    p.CasePreservedNames = 1;
    p.UnicodeOnDisk = 1;
    p.ReadOnlyVolume = i.read_only != 0;
    p.PostCleanupWhenModifiedOnly = 1;
    p.UmFileContextIsUserContext2 = 1;
    wcscpy(p.FileSystemName, L"XTFS");
    NTSTATUS status = FspFileSystemCreate(L"" FSP_FSCTL_DISK_DEVICE_NAME, &p, &calls, &f);
    if (!NT_SUCCESS(status)) return windisk_refused(L"WinFsp didn't start", status);
    f->UserContext = &s;
    FspFileSystemSetOperationGuard(f, enter, leave);
    /* By the mount manager, so that every window sees it, not only an administrator's. */
    const DWORD taken = GetLogicalDrives();
    for (wchar_t c = letter ? letter : L'D'; c <= L'Z' && !bad; ++c) {
        wchar_t where[] = L"\\\\.\\X:";
        where[4] = c;
        status = taken >> (c - L'A') & 1 ? (NTSTATUS)0xC0000035 /* STATUS_OBJECT_NAME_COLLISION: in use */ : FspFileSystemSetMountPoint(f, where);
        if (NT_SUCCESS(status)) { letter = c; break; }
        if (letter) bad = taken >> (c - L'A') & 1 ? L"that drive letter is in use" : windisk_refused(L"that drive letter can't be had", status);
        else if (c == L'Z') bad = windisk_refused(L"no drive letter can be had", status);
    }
    if (!bad && !NT_SUCCESS(status = FspFileSystemStartDispatcher(f, 0))) bad = windisk_refused(L"WinFsp didn't start", status);
    if (!bad) {
        windisk_tell(letter, 1);
        ready(letter);
        for (unsigned turn = 0; WaitForSingleObject(stop, 500) == WAIT_TIMEOUT && !d->gone; ++turn) {
            if (turn % 4 == 3) windisk_ask(d);
            EnterCriticalSection(&s.lock);
            if (s.since && GetTickCount64() - s.since >= COMMIT_MS) { (void)xtfs_commit(v); s.since = 0; }
            LeaveCriticalSection(&s.lock);
        }
        FspFileSystemStopDispatcher(f);
        served = 1;
        if (d->gone) {
            static wchar_t said[120];
            swprintf(said, 120, L"it was pulled out: what was written in the last seconds may be missing (Windows error %d)", d->gone);
            bad = said;
        }
    }
    while (s.opened) closed(s.opened);      /* (those that were still open) */
    /* All of it is on the stick before the drive's letter goes: that's what tells the person
     * (and the icon by the clock) that it can be pulled out. */
    if (!d->gone && !i.read_only) {
        const int e = xtfs_commit(v);
        if (e && !bad) bad = L"the last changes couldn't be written to it";
    }
    FspFileSystemDelete(f);
    if (served) windisk_tell(letter, 0);
    wn_end(&s.names);
    LocalFree(s.sd);
    return bad;
}
