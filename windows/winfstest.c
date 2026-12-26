/* SPDX-License-Identifier: MIT
 * winfs.c without Windows (fake/): what WinFsp would ask, on a volume in memory. Known cases, then
 * at random against a plain list of files; in the end the volume is looked over, and compared again
 * after it's been opened anew. */
#include <winfsp/winfsp.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include "winfs.h"

enum { BLOCKS = 16384 };
static uint8_t *disk;
static int bad, done, serving;
static int rd(void *c, uint64_t b, uint32_t n, void *to) { (void)c; memcpy(to, disk + b * XTFS_BLOCK, (size_t)n * XTFS_BLOCK); return 0; }
static int wr(void *c, uint64_t b, uint32_t n, const void *p) { (void)c; memcpy(disk + b * XTFS_BLOCK, p, (size_t)n * XTFS_BLOCK); return 0; }
static int fl(void *c) { (void)c; return 0; }
static void *al(void *c, size_t n) { (void)c; return malloc(n); }
static void re(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static int64_t nw(void *c) { static int64_t t = 1790000000000000000; (void)c; return t += 1000; }

#define CHECK(x) do { ++done; if (!(x)) { if (++bad < 30) printf("WRONG, line %d: %s\n", __LINE__, #x); } } while (0)

/* ── Windows and WinFsp, as far as it goes ── */

size_t t_len(const wchar_t *s) { size_t n = 0; while (s[n]) ++n; return n; }
size_t t_cspn(const wchar_t *s, const wchar_t *stop) { size_t n = 0; while (s[n] && s[n] != *stop) ++n; return n; }
wchar_t *t_cpy(wchar_t *to, const wchar_t *s) { memcpy(to, s, (t_len(s) + 1) * 2); return to; }
wchar_t *t_cat(wchar_t *to, const wchar_t *s) { t_cpy(to + t_len(to), s); return to; }
LPWSTR CharUpperW(LPWSTR c) { const uintptr_t x = (uintptr_t)c; return (LPWSTR)(x >= 0xE0 && x <= 0xFE && x != 0xF7 ? x - 32 : x); }
int MultiByteToWideChar(unsigned cp, DWORD f, const char *s, int len, wchar_t *to, int room) { (void)cp; (void)f; (void)len; int n = 0; do { if (n == room) return 0; to[n] = (uint8_t)s[n]; } while (s[n++]); return n; }
int WideCharToMultiByte(unsigned cp, DWORD f, const wchar_t *s, int len, char *to, int room, const char *d, BOOL *u) { (void)cp; (void)f; (void)len; (void)d; (void)u; int n = 0; do { if (n == room || s[n] > 127) return 0; to[n] = (char)s[n]; } while (s[n++]); return n; }
static int told;                            /* drives Explorer was told of, less those it was told went */
void windisk_ask(struct windisk *d) { (void)d; }
void windisk_tell(wchar_t letter, int there) { told += letter == 'F' ? (there ? 1 : -1) : 100; }
const wchar_t *windisk_why(const wchar_t *what, unsigned long e) { (void)e; return what; }
const wchar_t *windisk_refused(const wchar_t *what, long s) { (void)s; return what; }
ULONGLONG GetTickCount64(void) { static ULONGLONG t = 1; return t += 100; }
DWORD GetLogicalDrives(void) { return 1u << 2 | 1u << 3; }                     /* C, D */
LONG RegGetValueW(HANDLE k, const wchar_t *a, const wchar_t *b, DWORD f, DWORD *t, void *to, DWORD *n) { (void)k; (void)a; (void)b; (void)f; (void)t; (void)n; t_cpy(to, L"C:\\F\\"); return 0; }
HMODULE LoadLibraryExW(const wchar_t *p, HANDLE h, DWORD f) { (void)h; (void)f; return t_len(p) == 5 + 14 ? disk : NULL; }
void *GetProcAddress(HMODULE m, const char *n) { (void)n; return m; }
BOOL ConvertStringSecurityDescriptorToSecurityDescriptorW(const wchar_t *s, DWORD r, PSECURITY_DESCRIPTOR *o, ULONG *n) { (void)s; (void)r; *o = calloc(1, *n = 40); return 1; }

static FSP_FILE_SYSTEM fs;
static wchar_t mounted;
NTSTATUS FspFileSystemCreate(PWSTR d, const FSP_FSCTL_VOLUME_PARAMS *p, const FSP_FILE_SYSTEM_INTERFACE *i, FSP_FILE_SYSTEM **o) { (void)d; CHECK(p->SectorSize == 4096); fs.Interface = i; *o = &fs; return 0; }
static xtfs_volume *served;
static int unsafe;                          /* the letter went while something wasn't written yet */
VOID FspFileSystemDelete(FSP_FILE_SYSTEM *f) { (void)f; if (served && xtfs_dirty(served)) unsafe = 1; }
NTSTATUS FspFileSystemSetMountPoint(FSP_FILE_SYSTEM *f, PWSTR w) { (void)f; if (w[4] == 'E') return STATUS_ACCESS_DENIED; mounted = w[4]; return 0; }
NTSTATUS FspFileSystemStartDispatcher(FSP_FILE_SYSTEM *f, ULONG n) { (void)f; (void)n; serving = 1; return 0; }
VOID FspFileSystemStopDispatcher(FSP_FILE_SYSTEM *f) { (void)f; serving = 0; }

struct listed { size_t n; struct { FSP_FSCTL_FILE_INFO i; size_t len; wchar_t name[256]; } e[5000]; };
BOOLEAN FspFileSystemAcquireDirectoryBuffer(PVOID *b, BOOLEAN reset, NTSTATUS *e) { (void)e; if (*b && !reset) return 0; if (!*b) *b = calloc(1, sizeof(struct listed)); ((struct listed *)*b)->n = 0; return 1; }
BOOLEAN FspFileSystemFillDirectoryBuffer(PVOID *b, FSP_FSCTL_DIR_INFO *d, NTSTATUS *e) {
    struct listed *l = *b;
    (void)e;
    if (l->n == 5000) { CHECK(0); return 0; }
    l->e[l->n].i = d->FileInfo;
    l->e[l->n].len = (d->Size - sizeof *d) / 2;
    memcpy(l->e[l->n].name, d->FileNameBuf, l->e[l->n].len * 2);
    l->e[l->n].name[l->e[l->n].len] = 0;
    ++l->n;
    return 1;
}
VOID FspFileSystemReleaseDirectoryBuffer(PVOID *b) { (void)b; }
VOID FspFileSystemReadDirectoryBuffer(PVOID *b, PWSTR m, PVOID to, ULONG n, PULONG got) { (void)m; (void)n; memcpy(to, b, sizeof *b); *got = sizeof *b; }    /* (the test looks at it whole) */
VOID FspFileSystemDeleteDirectoryBuffer(PVOID *b) { free(*b); *b = NULL; }

/* ── A call as WinFsp makes it: in the lock ── */

#define CALL(r, what) do { fs.EnterOperation(&fs, NULL, NULL); r = fs.Interface->what; fs.LeaveOperation(&fs, NULL, NULL); } while (0)
#define CALLV(what) do { fs.EnterOperation(&fs, NULL, NULL); fs.Interface->what; fs.LeaveOperation(&fs, NULL, NULL); } while (0)

static wchar_t norm[1024];
static FSP_FSCTL_OPEN_FILE_INFO oi;
static NTSTATUS op(const wchar_t *path, PVOID *c) { NTSTATUS r; oi.NormalizedName = norm; oi.NormalizedNameSize = sizeof norm - 2; CALL(r, Open(&fs, (PWSTR)path, 0, 0, c, &oi.FileInfo)); if (!r) norm[oi.NormalizedNameSize / 2] = 0; return r; }
static NTSTATUS cr(const wchar_t *path, int dir, PVOID *c) { NTSTATUS r; oi.NormalizedName = norm; oi.NormalizedNameSize = sizeof norm - 2; CALL(r, Create(&fs, (PWSTR)path, dir ? FILE_DIRECTORY_FILE : 0, 0, 0, NULL, 0, c, &oi.FileInfo)); if (!r) norm[oi.NormalizedNameSize / 2] = 0; return r; }
static void cl(PVOID c) { CALLV(Close(&fs, c)); }
static NTSTATUS mk(const wchar_t *path, int dir) { PVOID c; const NTSTATUS r = cr(path, dir, &c); if (!r) cl(c); return r; }
static NTSTATUS rm(const wchar_t *path) {
    PVOID c; NTSTATUS r = op(path, &c);
    if (r) return r;
    CALL(r, CanDelete(&fs, c, (PWSTR)path));
    if (!r) CALLV(Cleanup(&fs, c, (PWSTR)path, FspCleanupDelete));
    cl(c);
    return r;
}
static NTSTATUS mv(const wchar_t *a, const wchar_t *b, int over) { PVOID c; NTSTATUS r = op(a, &c); if (r) return r; CALL(r, Rename(&fs, c, (PWSTR)a, (PWSTR)b, (BOOLEAN)over)); cl(c); return r; }
static int is(const wchar_t *a, const wchar_t *b) { return t_len(a) == t_len(b) && !memcmp(a, b, t_len(a) * 2); }
static uint64_t id_of(const wchar_t *path) { PVOID c; if (op(path, &c)) return 0; cl(c); return oi.FileInfo.IndexNumber; }
static struct listed *ls(const wchar_t *path, PVOID *c) { struct listed *l = NULL; ULONG got; NTSTATUS r = op(path, c); if (r) return NULL; CALL(r, ReadDirectory(&fs, *c, NULL, NULL, &l, sizeof l, &got)); return r ? NULL : l; }

/* ── The model: files of one directory, by their names without case ── */

struct file { uint64_t id; size_t size; uint8_t *data; wchar_t name[40]; int there; };
static struct file f[300];
static wchar_t up(wchar_t c) { return c < 128 ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (wchar_t)(uintptr_t)CharUpperW((LPWSTR)(uintptr_t)c); }
static struct file *by(const wchar_t *n) {
    for (int i = 0; i < 300; ++i) if (f[i].there && t_len(f[i].name) == t_len(n)) { size_t k = 0; while (n[k] && up(n[k]) == up(f[i].name[k])) ++k; if (!n[k]) return &f[i]; }
    return NULL;
}
static void gone(struct file *x) { free(x->data); memset(x, 0, sizeof *x); }
static wchar_t *path_of(const wchar_t *n) { static wchar_t p[2][64]; static int k; k ^= 1; t_cpy(p[k], L"\\Dir\\"); return t_cat(p[k], n); }

static void compare(void) {                 /* all there, nothing else, the same bytes and names */
    PVOID c;
    struct listed *l = ls(L"\\dir", &c);
    size_t n = 0;
    CHECK(l != NULL);
    if (!l) return;
    for (int i = 0; i < 300; ++i) n += f[i].there != 0;
    CHECK(l->n == n + 2);
    for (size_t k = 2; k < l->n; ++k) {
        struct file *x = by(l->e[k].name);
        CHECK(x && is(x->name, l->e[k].name) && x->id == l->e[k].i.IndexNumber && x->size == l->e[k].i.FileSize);
        if (!x) continue;
        PVOID o;
        NTSTATUS r = op(path_of(x->name), &o);
        ULONG got = 0;
        uint8_t *b = malloc(x->size + 100);
        CHECK(!r);
        CHECK(is(norm, path_of(x->name)));
        CALL(r, Read(&fs, o, b, 0, (ULONG)x->size + 100, &got));
        CHECK(x->size ? !r : r == STATUS_END_OF_FILE);
        CHECK(got == x->size && !memcmp(b, x->data, x->size));
        free(b);
        cl(o);
    }
    cl(c);
}

static void at_random(void) {
    static const wchar_t *const part[] = {L"a", L"A", L"b", L"B", L"\xE9", L"\xC9", L"1", L".", L"\xF03A", L"\xD55C"};
    for (int i = 0; i < 20000; ++i) {
        wchar_t n[2][40] = {L"", L""}, p[2][64];
        for (int w = 0; w < 2; ++w) { for (int k = 1 + (int)(random() % 3); k > 0; --k) t_cat(n[w], part[random() % 10]); t_cat(n[w], L"x"); t_cpy(p[w], path_of(n[w])); }
        struct file *x = by(n[0]), *y = by(n[1]);
        PVOID c;
        NTSTATUS r;
        ULONG got;
        FSP_FSCTL_FILE_INFO info;
        switch (random() % 8) {
        case 0: case 1:                     /* made */
            r = cr(p[0], 0, &c);
            CHECK(x ? r == STATUS_OBJECT_NAME_COLLISION : !r);
            if (r) break;
            for (x = f; x->there; ++x) if (x == f + 299) { CHECK(0); return; }
            x->there = 1; x->id = oi.FileInfo.IndexNumber; t_cpy(x->name, n[0]);
            CHECK(is(norm, path_of(n[0])));
            cl(c);
            break;
        case 2: case 3: {                   /* written, grown or cut */
            r = op(p[0], &c);
            CHECK(x ? !r : r == STATUS_OBJECT_NAME_NOT_FOUND);
            if (r) break;
            uint8_t b[9000];
            const size_t len = (size_t)random() % sizeof b, at = (size_t)random() % 20000;
            for (size_t k = 0; k < len; ++k) b[k] = (uint8_t)random();
            const int how = (int)(random() % 4);
            size_t from = at, n_ = len, size = x->size;
            if (how == 0) {                 /* a new size */
                CALL(r, SetFileSize(&fs, c, at, 0, &info));
                CHECK(!r && info.FileSize == at);
                size = at; n_ = 0;
            } else {
                CALL(r, Write(&fs, c, b, at, (ULONG)len, how == 1, how == 2, &got, &info));
                CHECK(!r);
                if (how == 1) from = x->size;
                if (how == 2) n_ = at >= x->size ? 0 : len > x->size - at ? x->size - at : len;
                CHECK(got == n_);
                if (n_ && from + n_ > size) size = from + n_;
                CHECK(info.FileSize == size);
            }
            uint8_t *d = calloc(1, size + 1);
            if (x->size) memcpy(d, x->data, x->size < size ? x->size : size);
            if (n_) memcpy(d + from, b, n_);
            free(x->data); x->data = d; x->size = size;
            cl(c);
            break;
        }
        case 4:
            r = rm(p[0]);
            CHECK(x ? !r : r == STATUS_OBJECT_NAME_NOT_FOUND);
            if (x) gone(x);
            break;
        case 5: case 6: {                   /* renamed, sometimes over another or only in case */
            const int over = (int)(random() % 2);
            r = mv(p[0], p[1], over);
            if (!x) { CHECK(r == STATUS_OBJECT_NAME_NOT_FOUND); break; }
            if (y && y != x && !over) { CHECK(r == STATUS_OBJECT_NAME_COLLISION); break; }
            CHECK(!r);
            if (y && y != x) gone(y);
            t_cpy(x->name, n[1]);
            break;
        }
        default:                            /* emptied, as "save" does it */
            r = op(p[0], &c);
            if (r) break;
            CALL(r, Overwrite(&fs, c, FILE_ATTRIBUTE_NORMAL, 1, 0, &info));
            CHECK(!r && info.FileSize == 0);
            free(x->data); x->data = NULL; x->size = 0;
            cl(c);
        }
        if (i % 2000 == 1999) compare();
    }
}

static int again;
static void script(void) {
    PVOID c, o;
    NTSTATUS r;
    FSP_FSCTL_VOLUME_INFO v;
    FSP_FSCTL_FILE_INFO info;
    ULONG got;
    CHECK(mounted == 'F');                  /* D is taken, E can't be had */
    if (again) { compare(); CHECK(id_of(L"\\KEEP\\me.txt")); return; }
    CALL(r, GetVolumeInfo(&fs, &v));
    CHECK(!r && v.TotalSize == (uint64_t)BLOCKS * 4096 && v.VolumeLabelLength == 10 && !memcmp(v.VolumeLabel, L"Stick", 10));
    CHECK(told == 1);                       /* (the drive, to Explorer) */
    {                                       /* renamed, as in Explorer; too long a name isn't taken; and back */
        wchar_t fresh[] = L"Photos", none[] = L"", back[] = L"Stick", long_one[80];
        for (int i = 0; i < 79; ++i) long_one[i] = 'x';
        long_one[79] = 0;
        CALL(r, SetVolumeLabel(&fs, fresh, &v));
        CHECK(!r && v.VolumeLabelLength == 12 && !memcmp(v.VolumeLabel, L"Photos", 12));
        CALL(r, SetVolumeLabel(&fs, long_one, &v));
        CHECK(r != 0);
        CALL(r, GetVolumeInfo(&fs, &v));
        CHECK(!r && v.VolumeLabelLength == 12);
        CALL(r, SetVolumeLabel(&fs, none, &v));
        CHECK(!r && v.VolumeLabelLength == 0);
        CALL(r, SetVolumeLabel(&fs, back, &v));
        CHECK(!r && v.VolumeLabelLength == 10);
    }

    CHECK(id_of(L"\\") != 0 && is(norm, L"\\"));
    CHECK(!mk(L"\\Keep", 1) && !mk(L"\\Keep\\Me.txt", 0));
    CHECK(id_of(L"\\KEEP\\ME.TXT") && is(norm, L"\\Keep\\Me.txt"));
    CHECK(op(L"\\nowhere\\x", &c) == STATUS_OBJECT_PATH_NOT_FOUND && op(L"\\x", &c) == STATUS_OBJECT_NAME_NOT_FOUND);
    CHECK(op(L"\\Keep\\Me.txt\\x", &c) == STATUS_OBJECT_PATH_NOT_FOUND);
    CHECK(mk(L"\\keep", 1) == STATUS_OBJECT_NAME_COLLISION && mk(L"\\", 1) == STATUS_OBJECT_NAME_COLLISION);
    CHECK(rm(L"\\Keep") == STATUS_DIRECTORY_NOT_EMPTY);
    CHECK(mk(L"\\a\xD800", 0) == STATUS_OBJECT_NAME_INVALID);

    /* a directory that's read, removed and made again; one moved, and into itself */
    CHECK(!mk(L"\\d1", 1) && !mk(L"\\d1\\in", 0) && !rm(L"\\d1\\in") && !rm(L"\\d1") && !mk(L"\\D1", 1));
    CHECK(op(L"\\d1\\in", &c) == STATUS_OBJECT_NAME_NOT_FOUND);
    CHECK(!mk(L"\\d1\\in", 0) && !mk(L"\\d2", 1) && !mv(L"\\d1", L"\\d2\\Deep", 0));
    CHECK(id_of(L"\\d2\\deep\\in") && !id_of(L"\\d1"));
    CHECK(mv(L"\\d2", L"\\d2\\deep\\d2", 0) == STATUS_INVALID_PARAMETER && id_of(L"\\d2\\deep\\in"));
    CHECK(mv(L"\\keep\\me.txt", L"\\d2", 1) == STATUS_ACCESS_DENIED);

    /* attributes and times */
    CHECK(!op(L"\\keep\\me.txt", &c));
    CALL(r, SetBasicInfo(&fs, c, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY, 0, 0, 133500000000000000, 0, &info));
    CHECK(!r && info.FileAttributes == 3 && info.LastWriteTime == 133500000000000000);
    CALL(r, SetBasicInfo(&fs, c, INVALID_FILE_ATTRIBUTES, 0, 0, 0, 0, &info));
    CHECK(!r && info.FileAttributes == 3 && info.LastWriteTime == 133500000000000000);
    CALL(r, SetBasicInfo(&fs, c, FILE_ATTRIBUTE_NORMAL, 0, 0, 0, 0, &info));
    CHECK(!r && info.FileAttributes == FILE_ATTRIBUTE_NORMAL);
    SIZE_T n = 0;
    CALL(r, GetSecurity(&fs, c, NULL, &n));
    CHECK(r == STATUS_BUFFER_OVERFLOW && n == 40);
    UINT32 attr;
    CALL(r, GetSecurityByName(&fs, L"\\keep", &attr, NULL, NULL));
    CHECK(!r && attr == FILE_ATTRIBUTE_DIRECTORY);

    /* removed while it's open elsewhere: still read there */
    CALL(r, Write(&fs, c, "hello", 0, 5, 0, 0, &got, &info));
    CHECK(!r && got == 5 && !mk(L"\\keep\\Other", 0) && !mv(L"\\keep\\other", L"\\keep\\me.TXT", 1));
    char b[8] = "";
    CALL(r, Read(&fs, c, b, 0, 8, &got));
    CHECK(!r && got == 5 && !memcmp(b, "hello", 5));
    CHECK(id_of(L"\\keep\\Me.txt") && is(norm, L"\\Keep\\me.TXT"));
    cl(c);

    CHECK(!mk(L"\\Dir", 1));
    /* "." and ".." but in the root */
    struct listed *l = ls(L"\\dir", &c);
    CHECK(l && l->n == 2 && is(l->e[0].name, L".") && is(l->e[1].name, L".."));
    cl(c);
    l = ls(L"\\", &c);
    CHECK(l && l->n == 3);
    cl(c);
    at_random();

    CALL(r, Flush(&fs, NULL, &info));
    CHECK(!r);
    /* full: said so, and all that was there is still well */
    CHECK(!cr(L"\\big", 0, &o));
    static uint8_t mb[1 << 20];
    uint64_t at = 0;
    for (r = 0; !r && at < 1ull << 30; at += got) CALL(r, Write(&fs, o, mb, at, sizeof mb, 0, 0, &got, &info));
    CHECK(r == STATUS_DISK_FULL);
    CHECK(!op(L"\\keep", &c));              /* left open: closed with the volume */
    cl(o);
    CHECK(!rm(L"\\BIG"));
    compare();
}

DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    static int turn;
    (void)h; (void)ms;
    CHECK(serving);
    if (turn++ % 80 == 0) script();
    if (turn % 80 == 0) CHECK(!mk(L"\\late", 0) && !rm(L"\\late"));  /* a change in the last moment */
    return turn % 80 ? WAIT_TIMEOUT : 0;    /* (long enough for a commit by itself) */
}
static void ready(wchar_t c) { CHECK(c == 'F'); }
static void say(void *c, const char *what, uint64_t id) { (void)c; printf("WRONG on the volume: %s (%ju)\n", what, (uintmax_t)id); }

int main(int argc, char **argv) {
    const struct xtfs_io io = {NULL, BLOCKS, rd, wr, fl, al, re, nw};
    const struct xtfs_format how = {{1}, "Stick", 0, 0, 0755};
    struct windisk d = {0};
    xtfs_volume *v;
    srandom(argc > 1 ? (unsigned)atoi(argv[1]) : 1);
    disk = calloc(BLOCKS, XTFS_BLOCK);
    if (!disk || xtfs_format(&io, &how)) return 1;
    for (again = 0; again < 2; ++again) {
        CHECK(!xtfs_mount(&io, 0, &v));
        served = v;
        CHECK(!winfs_serve(v, &d, 0, NULL, ready));
        CHECK(!unsafe);
        served = NULL;
        CHECK(xtfs_check(v, 0, say, NULL) == 0);
        CHECK(!xtfs_unmount(v));
    }
    d.gone = 1;                             /* pulled out: it ends, and says so */
    CHECK(!xtfs_mount(&io, 0, &v));
    CHECK(winfs_serve(v, &d, 0, NULL, ready) != NULL);
    xtfs_abandon(v);
    CHECK(told == 0);                       /* (every drive that came went) */
    for (int i = 0; i < 300; ++i) if (f[i].there) gone(&f[i]);
    free(disk);
    printf("%s: %d checks, %d wrong\n", bad ? "WRONG" : "ok", done, bad);
    return bad != 0;
}
