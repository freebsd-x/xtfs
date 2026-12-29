/* SPDX-License-Identifier: MIT */
#include "windisk.h"
#include "watch.h"
#include "gpt.h"
#include <ntsecapi.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <shlobj.h>
#include <dbt.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

enum { DISKS = 32, LAYOUT = 64 << 10 };

static int elevated(void) {
    HANDLE token;
    TOKEN_ELEVATION is = {0};
    DWORD got;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return 0;
    if (!GetTokenInformation(token, TokenElevation, &is, sizeof is, &got)) is.TokenIsElevated = 0;
    CloseHandle(token);
    return is.TokenIsElevated != 0;
}

const wchar_t *windisk_why(const wchar_t *what, unsigned long error) {
    static wchar_t said[200];
    if (error == ERROR_ACCESS_DENIED && !elevated())
        return L"this window isn't an administrator's. Right-click Command Prompt (or PowerShell), choose "
               L"\"Run as administrator\", and try again in that window (Windows error 5)";
    swprintf(said, 200, L"%ls (Windows error %lu)", what, error);
    return said;
}

const wchar_t *windisk_refused(const wchar_t *what, long status) {
    static wchar_t said[200];
    if ((unsigned long)status == 0xC0000022ul /* STATUS_ACCESS_DENIED */) return windisk_why(what, ERROR_ACCESS_DENIED);
    swprintf(said, 200, L"%ls (WinFsp status 0x%08lX)", what, (unsigned long)status);
    return said;
}

void windisk_tell(wchar_t letter, int there) {
    wchar_t root[] = L"X:\\";
    DEV_BROADCAST_VOLUME b;
    DWORD_PTR answer;
    root[0] = letter;
    memset(&b, 0, sizeof b);
    b.dbcv_size = sizeof b;
    b.dbcv_devicetype = DBT_DEVTYP_VOLUME;
    b.dbcv_unitmask = 1ul << (letter - L'A');
    SHChangeNotify(there ? SHCNE_DRIVEADD : SHCNE_DRIVEREMOVED, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root, NULL);
    SendMessageTimeoutW(HWND_BROADCAST, WM_DEVICECHANGE, there ? DBT_DEVICEARRIVAL : DBT_DEVICEREMOVECOMPLETE, (LPARAM)&b, SMTO_ABORTIFHUNG, 1000, &answer);
}

static int gone_error(DWORD e) {
    return e == ERROR_NO_SUCH_DEVICE || e == ERROR_DEVICE_NOT_CONNECTED || e == ERROR_NOT_READY || e == ERROR_FILE_INVALID
        || e == ERROR_NO_MEDIA_IN_DRIVE || e == ERROR_MEDIA_CHANGED || e == ERROR_DEV_NOT_EXIST || e == ERROR_BAD_UNIT;
}

static int move(struct windisk *d, uint64_t block, uint32_t count, void *p, int write) {
    uint64_t at = d->start + block * XTFS_BLOCK, left = (uint64_t)count * XTFS_BLOCK;
    if (block > d->bytes / XTFS_BLOCK || left > d->bytes - block * XTFS_BLOCK) return 1;        /* (never past its own end) */
    for (uint8_t *b = p; left;) {
        const DWORD want = left > (1 << 20) ? 1 << 20 : (DWORD)left;
        DWORD got = 0;
        OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
        const BOOL ok = write ? WriteFile(d->h, b, want, &got, &o) : ReadFile(d->h, b, want, &got, &o);
        if (!ok || !got) { if (!ok) { const DWORD e = GetLastError(); if (gone_error(e)) d->gone = (int)e; } return 1; }
        b += got; at += got; left -= got;
    }
    return 0;
}
static int w_read(void *c, uint64_t block, uint32_t count, void *to) { return move(c, block, count, to, 0); }
static int w_write(void *c, uint64_t block, uint32_t count, const void *from) { return move(c, block, count, (void *)(uintptr_t)from, 1); }

static int w_flush(void *c) {
    struct windisk *d = c;
    if (FlushFileBuffers(d->h)) return 0;
    const DWORD e = GetLastError();
    if (gone_error(e)) d->gone = (int)e;
    /* (Not every stick knows the command. One that doesn't has no cache it tells of.) */
    return !(d->is_device && (e == ERROR_INVALID_FUNCTION || e == ERROR_NOT_SUPPORTED));
}
static void *w_alloc(void *c, size_t n) { (void)c; return malloc(n); }
static void w_release(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static int64_t w_now(void *c) {
    FILETIME t;
    (void)c;
    GetSystemTimeAsFileTime(&t);
    return ((int64_t)((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) - 116444736000000000) * 100;
}

static HANDLE open_disk(unsigned n, DWORD access) {
    wchar_t path[40];
    swprintf(path, 40, L"\\\\.\\PhysicalDrive%u", n);
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

static int ask(HANDLE h, DWORD code, void *in, DWORD in_size, void *out, DWORD size) {
    DWORD got;
    return DeviceIoControl(h, code, in, in_size, out, size, &got, NULL) != 0;
}

/* (By a question that starts no disk that's resting, and reads nothing.) */
static int answers(HANDLE h, ULONG *cards) {
    DWORD got;
    *cards = 0;
    return DeviceIoControl(h, IOCTL_STORAGE_CHECK_VERIFY2, NULL, 0, cards, sizeof *cards, &got, NULL) != 0;
}

void windisk_ask(struct windisk *d) {
    ULONG cards;
    if (!d->is_device || answers(d->h, &cards)) return;
    const DWORD e = GetLastError();
    if (gone_error(e)) d->gone = (int)e;
}

/* A card put into a reader that's in already is no new disk, and Windows tells nobody but
 * windows of it: so the service compares this now and then. */
unsigned long long windisk_mark(void) {
    unsigned long long mark = 0;
    for (unsigned k = 0; k < DISKS; ++k) {
        ULONG cards = 0;
        unsigned is = 0;
        const HANDLE h = open_disk(k, 0);
        if (h != INVALID_HANDLE_VALUE) { is = 1 + (unsigned)answers(h, &cards); CloseHandle(h); }
        mark = (mark ^ is ^ (unsigned long long)cards << 2) * 1099511628211ull;
    }
    return mark;
}

/* The disks a volume is on. 0: it isn't known. */
static int on_disk(HANDLE volume, unsigned disk, int *is) {
    union { VOLUME_DISK_EXTENTS e; uint8_t room[sizeof(VOLUME_DISK_EXTENTS) + 31 * sizeof(DISK_EXTENT)]; } x;
    *is = 0;
    if (!ask(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &x, sizeof x)) return 0;
    const DISK_EXTENT *e = x.e.Extents;
    for (DWORD i = 0; i < x.e.NumberOfDiskExtents && i < 32; ++i) if (e[i].DiskNumber == disk) *is = 1;
    return 1;
}

static int is_system(unsigned disk) {
    wchar_t dir[MAX_PATH], path[8] = L"\\\\.\\C:";
    int is = 1;
    if (!GetSystemWindowsDirectoryW(dir, MAX_PATH)) return 1;
    path[4] = dir[0];
    const HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 1;
    if (!on_disk(h, disk, &is)) is = 1;     /* (not known: rather yes) */
    CloseHandle(h);
    return is;
}

static void describe(HANDLE h, unsigned n, struct windisk_info *i) {
    union { STORAGE_DEVICE_DESCRIPTOR d; char room[1024]; } u;
    STORAGE_PROPERTY_QUERY q = {.PropertyId = StorageDeviceProperty, .QueryType = PropertyStandardQuery};
    memset(i, 0, sizeof *i);
    memset(&u, 0, sizeof u);
    i->disk = n;
    i->system = is_system(n);
    wcscpy(i->model, L"disk");
    if (!ask(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &u, sizeof u - 1)) return;
    const STORAGE_BUS_TYPE bus = u.d.BusType;
    i->removable = bus == BusTypeUsb || bus == BusTypeSd || bus == BusTypeMmc;
    wchar_t *to = i->model;
    const DWORD part[2] = {u.d.VendorIdOffset, u.d.ProductIdOffset};
    for (int k = 0; k < 2; ++k) {
        if (!part[k] || part[k] >= sizeof u) continue;
        const char *s = u.room + part[k], *end = s + strnlen(s, sizeof u - part[k]);
        while (*s == ' ') ++s;
        while (end > s && end[-1] == ' ') --end;
        if (s == end) continue;
        if (to != i->model) *to++ = ' ';
        for (; s < end && to < i->model + 90; ++s) *to++ = *s >= ' ' && *s < 127 ? (wchar_t)*s : L'?';
        *to = 0;
    }
}

static void peek(HANDLE h, struct windisk_info *i) {
    struct windisk d = {.h = h, .start = i->start, .bytes = i->bytes, .is_device = 1};
    const struct xtfs_io io = {&d, i->bytes / XTFS_BLOCK, w_read, w_write, w_flush, w_alloc, w_release, w_now};
    xtfs_volume *v;
    if (xtfs_mount(&io, XTFS_MOUNT_RO, &v)) return;
    struct xtfs_volinfo x;
    xtfs_info(v, &x);
    memcpy(i->name, x.name, sizeof i->name);
    i->xtfs = 1;
    xtfs_abandon(v);
}

/* Where the partitions with a number start; how many. */
static unsigned starts_of(const DRIVE_LAYOUT_INFORMATION_EX *l, uint64_t at[128]) {
    unsigned n = 0;
    for (DWORD p = 0; p < l->PartitionCount && n < 128; ++p)
        if (l->PartitionEntry[p].PartitionNumber && l->PartitionEntry[p].PartitionLength.QuadPart > 0) at[n++] = (uint64_t)l->PartitionEntry[p].StartingOffset.QuadPart;
    return n;
}

unsigned windisk_list(struct windisk_info *out, unsigned most) {
    unsigned n = 0;
    DRIVE_LAYOUT_INFORMATION_EX *l = malloc(LAYOUT);
    for (unsigned k = 0; l && k < DISKS && n < most; ++k) {
        const HANDLE h = open_disk(k, GENERIC_READ);
        GET_LENGTH_INFORMATION size;
        if (h == INVALID_HANDLE_VALUE) continue;
        if (ask(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &size, sizeof size)) {
            struct windisk_info whole;
            describe(h, k, &whole);
            whole.bytes = (uint64_t)size.Length.QuadPart;
            out[n] = whole;
            uint64_t at[128];
            const int parts = ask(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, l, LAYOUT);
            const int one = !parts || watch_whole(at, starts_of(l, at));
            if (one) peek(h, &out[n]);
            ++n;
            if (parts && !one)
                for (DWORD p = 0; p < l->PartitionCount && n < most; ++p) {
                    const PARTITION_INFORMATION_EX *e = &l->PartitionEntry[p];
                    if (!e->PartitionNumber || e->PartitionLength.QuadPart <= 0) continue;
                    out[n] = whole;
                    out[n].partition = e->PartitionNumber;
                    out[n].start = (uint64_t)e->StartingOffset.QuadPart;
                    out[n].bytes = (uint64_t)e->PartitionLength.QuadPart;
                    peek(h, &out[n++]);
                }
        }
        CloseHandle(h);
    }
    free(l);
    return n;
}

/* The letter Windows's list has for the volume `name` (without its last backslash), or 0. */
static wchar_t letter_of(const wchar_t *name) {
    wchar_t root[MAX_PATH + 2], paths[512];
    DWORD got;
    swprintf(root, MAX_PATH + 2, L"%ls\\", name);
    if (!GetVolumePathNamesForVolumeNameW(root, paths, 512, &got)) return 0;
    for (const wchar_t *p = paths; *p; p += wcslen(p) + 1)
        if (p[0] >= L'A' && p[0] <= L'Z' && p[1] == L':' && p[2] == L'\\' && !p[3]) return p[0];
    return 0;
}

uint32_t windisk_letters(void) {
    wchar_t name[MAX_PATH];
    uint32_t is = GetLogicalDrives();
    const HANDLE find = FindFirstVolumeW(name, MAX_PATH);
    if (find == INVALID_HANDLE_VALUE) return is;
    do {
        const size_t n = wcslen(name);
        if (n && name[n - 1] == L'\\') name[n - 1] = 0;
        const wchar_t c = letter_of(name);
        if (c) is |= 1u << (c - L'A');
    } while (FindNextVolumeW(find, name, MAX_PATH));
    FindVolumeClose(find);
    return is;
}

/* What a letter leads to now; 0: nothing (or more than fits). */
static int leads_to(wchar_t letter, wchar_t device[64]) {
    const wchar_t name[] = {letter, L':', 0};
    return QueryDosDeviceW(name, device, 64) != 0;
}

void windisk_hide(struct windisk *d) {
    wchar_t now[64];
    for (unsigned k = 0; k < d->n_letters; ++k) {
        const wchar_t name[] = {d->letters[k].letter, L':', 0};
        if (leads_to(name[0], now) && !wcscmp(now, d->letters[k].device))
            DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_RAW_TARGET_PATH | DDD_EXACT_MATCH_ON_REMOVE, name, now);
    }
}

void windisk_show(struct windisk *d) {
    wchar_t now[64];
    for (unsigned k = 0; k < d->n_letters && !d->gone; ++k) {      /* (one that's gone has none, and its letter may be another's) */
        const wchar_t name[] = {d->letters[k].letter, L':', 0};
        if (!leads_to(name[0], now) && GetLastError() == ERROR_FILE_NOT_FOUND) DefineDosDeviceW(DDD_RAW_TARGET_PATH, name, d->letters[k].device);
    }
    d->n_letters = 0;
}

/* Windows's own volumes on the disk are shut, or it wouldn't let us write there. */
static const wchar_t *shut(struct windisk *d, unsigned disk, uint64_t start, uint64_t bytes) {
    wchar_t name[MAX_PATH];
    const wchar_t *bad = NULL;
    const HANDLE find = FindFirstVolumeW(name, MAX_PATH);
    if (find == INVALID_HANDLE_VALUE) return windisk_why(L"Windows doesn't tell of its volumes", GetLastError());
    do {
        const size_t n = wcslen(name);
        if (n && name[n - 1] == L'\\') name[n - 1] = 0;     /* (with it, it's the root directory) */
        /* (Asked where it is without a right to it: that's answered also of one that another holds shut.) */
        HANDLE h = CreateFileW(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        union { VOLUME_DISK_EXTENTS e; uint8_t room[sizeof(VOLUME_DISK_EXTENTS) + 31 * sizeof(DISK_EXTENT)]; } x;
        int here = 0;
        if (ask(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &x, sizeof x)) {
            const DISK_EXTENT *e = x.e.Extents;
            for (DWORD i = 0; i < x.e.NumberOfDiskExtents && i < 32; ++i)
                here |= e[i].DiskNumber == disk && (uint64_t)e[i].StartingOffset.QuadPart < start + bytes
                     && (uint64_t)e[i].StartingOffset.QuadPart + (uint64_t)e[i].ExtentLength.QuadPart > start;
        }
        CloseHandle(h);
        if (!here) continue;
        /* Windows looks at a stick that just came, and Explorer asks whether to format it: a while. */
        int ours = 0;
        for (int turn = 0; d->n_locked < 16 && !ours && turn < 40; ++turn) {
            if (turn) Sleep(250);
            h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE) continue;
            ours = ask(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0);
            if (!ours) CloseHandle(h);
        }
        if (!ours) {
            bad = L"it's in use: close the programs and windows that show it, and try again";
            break;
        }
        ask(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0);
        d->locked[d->n_locked++] = h;
        /* (Its device is asked for by the volume's own name, "\\\\?\\" cut off: the letter may be hidden still.) */
        const wchar_t c = letter_of(name);
        if (c && n > 4 && QueryDosDeviceW(name + 4, d->letters[d->n_letters].device, 64)) d->letters[d->n_letters++].letter = c;
    } while (FindNextVolumeW(find, name, MAX_PATH));
    FindVolumeClose(find);
    return bad;
}

void windisk_close(struct windisk *d) {
    if (d->h && d->h != INVALID_HANDLE_VALUE) CloseHandle(d->h);
    while (d->n_locked) CloseHandle(d->locked[--d->n_locked]);
    d->h = NULL;
}

const wchar_t *windisk_divide(struct windisk *d, struct xtfs_io *io) {
    struct gpt g;
    if (!d->is_device || d->start) return NULL;
    if (gpt_plan(&g, d->bytes, d->sector)) return L"too small (32 MB at least)";
    d->divided = d->bytes;
    d->start = g.start;
    d->bytes = g.bytes;
    io->blocks = d->bytes / XTFS_BLOCK;
    return NULL;
}

static int raw(struct windisk *d, uint64_t at, const uint8_t *b, uint32_t n) {
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
    DWORD got = 0;
    return WriteFile(d->h, b, n, &got, &o) && got == n;
}

const wchar_t *windisk_table(struct windisk *d) {
    uint8_t ids[32], *front, *back;
    struct gpt g;
    const wchar_t *bad = NULL;
    if (!d->divided) return NULL;
    front = malloc(GPT_FRONT);
    back = malloc(GPT_BACK_MOST);
    if (!front || !back || gpt_plan(&g, d->divided, d->sector) || !RtlGenRandom(ids, sizeof ids)) bad = L"no memory for its partition table";
    else {
        gpt_make(&g, d->divided, d->sector, ids, ids + 16, front, back);
        /* (The first copy last: until it's there, the disk is none of ours.) */
        if (!raw(d, g.back, back, g.back_bytes) || !raw(d, 0, front, GPT_FRONT) || !FlushFileBuffers(d->h)) bad = windisk_why(L"its partition table couldn't be written", GetLastError());
    }
    free(front);
    free(back);
    while (d->n_locked) CloseHandle(d->locked[--d->n_locked]);
    ask(d->h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0);
    return bad;
}

const wchar_t *windisk_open(struct windisk *d, struct xtfs_io *io, const wchar_t *which, int write, int for_format) {
    wchar_t *end;
    const wchar_t *bad = NULL;
    const DWORD access = GENERIC_READ | (write ? GENERIC_WRITE : 0);
    memset(d, 0, sizeof *d);
    const unsigned long disk = wcstoul(which, &end, 10);
    unsigned long part = 0;
    int device = end != which;
    if (device && *end == L':') { const wchar_t *p = end + 1; part = wcstoul(p, &end, 10); device = end != p && part > 0; }
    device = device && !*end && which[0] >= L'0' && which[0] <= L'9';
    if (!device) {
        LARGE_INTEGER size;
        if (which[0] == L'\\' && which[1] == L'\\' && (which[2] == L'.' || which[2] == L'?')) return L"a disk is given by its number (see: xtfs list)";
        d->h = CreateFileW(which, access, write ? 0 : FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);     /* (two that write would ruin it) */
        if (d->h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            return e == ERROR_SHARING_VIOLATION ? L"in use by another program" : e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? L"no such file" : windisk_why(L"it can't be opened", e);
        }
        if (!GetFileSizeEx(d->h, &size)) { windisk_close(d); return L"not a file with a size"; }
        d->bytes = (uint64_t)size.QuadPart;
        swprintf(d->what, 128, L"the image %.100ls", which);
    } else {
        if (disk >= DISKS) return L"no such disk";
        d->h = open_disk((unsigned)disk, access);
        if (d->h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            return e == ERROR_FILE_NOT_FOUND ? L"no such disk (see: xtfs list)" : windisk_why(L"the disk can't be opened", e);
        }
        d->is_device = 1;
        struct windisk_info i;
        DISK_GEOMETRY_EX g;
        GET_LENGTH_INFORMATION size;
        describe(d->h, (unsigned)disk, &i);
        if (!ask(d->h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &size, sizeof size) || !ask(d->h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &g, sizeof g))
            bad = L"it doesn't tell its size (is there a card in it?)";
        else if (!g.Geometry.BytesPerSector || XTFS_BLOCK % g.Geometry.BytesPerSector) bad = L"its sectors are too large";
        else if (write && i.system) bad = L"Windows is on that disk";
        else if (for_format && !i.removable) bad = L"only a USB stick or a memory card is formatted";
        else if (d->sector = g.Geometry.BytesPerSector, !part) {
            uint64_t at[128];
            DRIVE_LAYOUT_INFORMATION_EX *l = malloc(LAYOUT);
            d->bytes = (uint64_t)size.Length.QuadPart;
            if (!for_format && (!l || (ask(d->h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, l, LAYOUT) && !watch_whole(at, starts_of(l, at)))))
                bad = L"it has partitions: say which one, as 1:2 (see: xtfs list)";
            free(l);
        } else {
            DRIVE_LAYOUT_INFORMATION_EX *l = malloc(LAYOUT);
            if (l && ask(d->h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, l, LAYOUT))
                for (DWORD p = 0; p < l->PartitionCount; ++p)
                    if (l->PartitionEntry[p].PartitionNumber == part) {
                        d->start = (uint64_t)l->PartitionEntry[p].StartingOffset.QuadPart;
                        d->bytes = (uint64_t)l->PartitionEntry[p].PartitionLength.QuadPart;
                    }
            free(l);
            if (!d->bytes || d->start + d->bytes > (uint64_t)size.Length.QuadPart) bad = L"no such partition";
        }
        if (!bad && write) bad = shut(d, (unsigned)disk, d->start, d->bytes);
        if (part) swprintf(d->what, 128, L"partition %lu of disk %lu, %ls, %llu MB", part, disk, i.model, (unsigned long long)(d->bytes >> 20));
        else swprintf(d->what, 128, L"all of disk %lu, %ls, %llu MB", disk, i.model, (unsigned long long)(d->bytes >> 20));
    }
    if (bad) { windisk_close(d); return bad; }
    *io = (struct xtfs_io){d, d->bytes / XTFS_BLOCK, w_read, w_write, w_flush, w_alloc, w_release, w_now};
    return NULL;
}
