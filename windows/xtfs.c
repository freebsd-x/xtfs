/* SPDX-License-Identifier: MIT
 * xtfs: XTFS sticks on Windows. */
#include "winfs.h"
#include "service.h"
#include <ntsecapi.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static HANDLE stop, stopped;
static int held;                            /* started by the service: nobody reads what's said but the log */

static int usage(void) {
    fputws(L"XTFS, the X Transfer File System, for Windows\n\n"
           L"  xtfs list                        the disks, and what's on them\n"
           L"  xtfs mount DISK [LETTER] [-r]    open it as a drive, until Ctrl+C; -r: only to read\n"
           L"  xtfs check DISK [-y]             look it over; -y: put the free-space map right\n"
           L"  xtfs format DISK [NAME]          erase it and make it an XTFS stick\n"
           L"  xtfs name DISK [NAME]            its name; with NAME: a new one (\"\": none)\n\n"
           L"DISK: a number from the list (1), a partition of it (1:2), or an image file.\n"
           L"Run it as an administrator. Close a drive with Ctrl+C before pulling the stick out.\n"
           L"If Windows offers to format an XTFS stick, say no: it would be erased.\n\n"
           L"Drives work through WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos:\n"
           L"https://github.com/winfsp/winfsp\n", stderr);
    return 2;
}

static int fail(const wchar_t *what, const wchar_t *why) { fwprintf(stderr, L"%ls: %ls\n", what, why); return 1; }
static int fail_e(const wchar_t *what, int e) { fwprintf(stderr, L"%ls: %hs\n", what, xtfs_error(e)); return 1; }

static BOOL WINAPI on_ctrl(DWORD kind) {
    if (held && kind != CTRL_SHUTDOWN_EVENT) return TRUE;   /* (somebody signing out isn't the service's end) */
    SetEvent(stop);
    WaitForSingleObject(stopped, 10000);    /* (Windows ends the program when this returns) */
    return TRUE;
}

static struct windisk *serving;
static void ready(wchar_t letter) {
    if (held) windisk_hide(serving);
    if (held) wprintf(L"  it's drive %lc:\n", letter); else wprintf(L"It's drive %lc: now. Ctrl+C closes it.\n", letter);
    fflush(stdout);
}

/* The service that started this is gone (it shouldn't be): the drive is closed as if asked. */
static DWORD WINAPI parent_gone(void *parent) { WaitForSingleObject(parent, INFINITE); SetEvent(stop); return 0; }

static int do_list(void) {
    static struct windisk_info i[256];
    const unsigned n = windisk_list(i, 256);
    if (!n) return fail(L"list", windisk_why(L"no disk can be read", ERROR_ACCESS_DENIED));
    for (unsigned k = 0; k < n; ++k) {
        wchar_t id[24], name[65] = L"";
        if (i[k].partition) swprintf(id, 24, L"  %u:%u", i[k].disk, i[k].partition); else swprintf(id, 24, L"%u", i[k].disk);
        if (i[k].name[0]) MultiByteToWideChar(CP_UTF8, 0, i[k].name, -1, name, 65);
        wprintf(L"%-8ls %9llu MB  %ls%ls%ls%ls%ls\n", id, (unsigned long long)(i[k].bytes >> 20), i[k].partition ? L"" : i[k].model,
                !i[k].partition && i[k].removable ? L" (removable)" : L"", !i[k].partition && i[k].system ? L" (Windows is on it)" : L"",
                i[k].xtfs ? L" XTFS " : L"", name);
    }
    return 0;
}

static int do_mount(const wchar_t *which, wchar_t letter, int read_only, HANDLE given_stop) {
    struct windisk d;
    struct xtfs_io io;
    struct xtfs_volinfo i;
    xtfs_volume *v;
    /* First only to look: nothing's shut or changed for a disk that isn't XTFS. */
    const wchar_t *bad = windisk_open(&d, &io, which, 0, 0);
    if (bad) return fail(which, bad);
    int e = xtfs_mount(&io, XTFS_MOUNT_RO, &v);
    if (!e) xtfs_abandon(v);
    if (e || !read_only) windisk_close(&d);
    if (e) return fail_e(which, e);
    if (!read_only && (bad = windisk_open(&d, &io, which, 1, 0))) return fail(which, bad);
    e = xtfs_mount(&io, read_only ? XTFS_MOUNT_RO : 0, &v);
    if (e) { windisk_close(&d); return fail_e(which, e); }
    xtfs_info(v, &i);
    if (i.cut) wprintf(L"It was pulled out while being written to: the last whole state is used.\n");
    if (i.read_only && !read_only) wprintf(L"Only to read: %hs\n", xtfs_error(i.read_only));
    stop = given_stop ? given_stop : CreateEventW(NULL, TRUE, FALSE, NULL);
    stopped = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    if (held) { wprintf(L"  %ls\n", d.what); fflush(stdout); }
    serving = &d;
    bad = winfs_serve(v, &d, letter, stop, ready);
    if (d.gone || read_only) { xtfs_abandon(v); e = 0; } else e = xtfs_unmount(v);
    windisk_close(&d);
    windisk_show(&d);
    if (bad) fail(which, bad); else if (e) fail_e(which, e); else wprintf(L"Closed. The stick can be pulled out.\n");
    fflush(stdout);
    SetEvent(stopped);
    return bad || e;
}

static void say(void *c, const char *what, uint64_t id) {
    long *n = c;
    if (++*n <= 100) wprintf(L"  %hs (%llu)\n", what, (unsigned long long)id);
}

static int do_check(const wchar_t *which, int fix) {
    struct windisk d;
    struct xtfs_io io;
    struct xtfs_volinfo i;
    xtfs_volume *v;
    long said = 0;
    const wchar_t *bad = windisk_open(&d, &io, which, fix, 0);
    if (bad) return fail(which, bad);
    int e = xtfs_mount(&io, fix ? 0 : XTFS_MOUNT_RO, &v);
    if (e) { windisk_close(&d); return fail_e(which, e); }
    xtfs_info(v, &i);
    if (i.cut) wprintf(L"It was cut off while being written to: the last whole state is used.\n");
    int64_t n = xtfs_check(v, fix, say, &said);
    if (n > 0 && fix) { n = xtfs_check(v, 0, NULL, NULL); if (!n) wprintf(L"Put right.\n"); }
    e = fix ? xtfs_unmount(v) : (xtfs_abandon(v), 0);
    windisk_close(&d);
    if (n < 0 || e) return fail_e(which, n < 0 ? (int)n : e);
    wprintf(L"%ls: %ls, %llu MB, %llu MB free\n", which, n ? L"NOT well" : L"well", (unsigned long long)(i.total >> 8), (unsigned long long)(i.free >> 8));
    return n ? 8 : 0;
}

static int do_name(const wchar_t *which, const wchar_t *name) {
    struct windisk d;
    struct xtfs_io io;
    struct xtfs_volinfo i;
    xtfs_volume *v;
    char label[65] = "";
    wchar_t shown[65] = L"";
    if (name && *name && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, label, sizeof label, NULL, NULL)) return fail(name, L"that name is too long (64 bytes)");
    const wchar_t *bad = windisk_open(&d, &io, which, name != NULL, 0);
    if (bad) return fail(which, bad);
    int e = xtfs_mount(&io, name ? 0 : XTFS_MOUNT_RO, &v);
    if (e) { windisk_close(&d); return fail_e(which, e); }
    if (name) {
        e = xtfs_set_name(v, label);
        if (e) xtfs_abandon(v); else e = xtfs_unmount(v);
    } else {
        xtfs_info(v, &i);
        xtfs_abandon(v);
        if (i.name[0]) MultiByteToWideChar(CP_UTF8, 0, i.name, -1, shown, 65);
        wprintf(L"%ls\n", shown);
    }
    windisk_close(&d);
    if (e) return e == XTFS_ENAME ? fail(name, L"a name is 64 bytes of text at most") : fail_e(which, e);
    return 0;
}

static int do_format(const wchar_t *which, const wchar_t *name) {
    struct windisk d;
    struct xtfs_io io;
    struct xtfs_format f = {.mode = 0755};
    struct xtfs_volinfo i;
    xtfs_volume *v;
    char label[65] = "";
    wchar_t answer[16];
    if (name && *name && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, label, sizeof label, NULL, NULL)) return fail(name, L"that name is too long (64 bytes)");
    const wchar_t *bad = windisk_open(&d, &io, which, 1, 1);
    if (bad) return fail(which, bad);
    wprintf(L"Everything on %ls will be ERASED.\nType ERASE to go on: ", d.what);
    fflush(stdout);
    if (!fgetws(answer, 16, stdin) || (wcscmp(answer, L"ERASE\n") && wcscmp(answer, L"ERASE\r\n"))) { windisk_close(&d); wprintf(L"Nothing was changed.\n"); return 1; }
    if (!RtlGenRandom(f.uuid, sizeof f.uuid)) { windisk_close(&d); return fail(which, L"no random numbers"); }
    f.uuid[6] = (uint8_t)((f.uuid[6] & 0x0f) | 0x40);
    f.uuid[8] = (uint8_t)((f.uuid[8] & 0x3f) | 0x80);
    f.name = label[0] ? label : NULL;
    if ((bad = windisk_divide(&d, &io))) { windisk_close(&d); return fail(which, bad); }
    int e = xtfs_format(&io, &f);
    if (!e && !(e = xtfs_mount(&io, XTFS_MOUNT_RO, &v))) { xtfs_info(v, &i); xtfs_abandon(v); }
    const int divided = d.divided != 0;
    if (!e) bad = windisk_table(&d);
    windisk_close(&d);
    if (bad) return fail(which, bad);
    if (e) return e == XTFS_ENOSPC ? fail(which, L"too small (32 MB at least)") : fail_e(which, e);
    /* With the service there (the setup program's), it opens as a drive by itself. */
    if (!service_poke()) wprintf(L"It's XTFS now, %llu MB free. It opens as a drive by itself in a moment.\n", (unsigned long long)(i.free >> 8));
    else wprintf(L"It's XTFS now, %llu MB free. Open it with: xtfs mount %ls%ls\n", (unsigned long long)(i.free >> 8), which, divided && !wcschr(which, L':') ? L":1" : L"");
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    /* (Or the first name with a letter that isn't English ends what's written. The service has
     * neither of them, and Windows ends a program that asks this of one that isn't there.) */
    if (_fileno(stdout) >= 0) _setmode(_fileno(stdout), _O_U8TEXT);
    if (_fileno(stderr) >= 0) _setmode(_fileno(stderr), _O_U8TEXT);
    if (argc == 2 && !wcscmp(argv[1], L"list")) return do_list();
    if (argc == 2 && !wcscmp(argv[1], L"service")) return service_run();
    if (argc == 6 && !wcscmp(argv[1], L"held")) {       /* (the service's: held DISK LETTER its-stop-event its-number) */
        const HANDLE given = (HANDLE)(uintptr_t)wcstoull(argv[4], NULL, 10);
        const HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(argv[5], NULL, 10));
        if (!given || !parent) return usage();
        held = 1;
        stop = given;
        CloseHandle(CreateThread(NULL, 0, parent_gone, parent, 0, NULL));
        return do_mount(argv[2], argv[3][0], 0, given);
    }
    if (argc < 3) return usage();
    if (!wcscmp(argv[1], L"format") && argc <= 4) return do_format(argv[2], argc == 4 ? argv[3] : NULL);
    if (!wcscmp(argv[1], L"name") && argc <= 4) return do_name(argv[2], argc == 4 ? argv[3] : NULL);
    if (!wcscmp(argv[1], L"check") && (argc == 3 || (argc == 4 && !wcscmp(argv[3], L"-y")))) return do_check(argv[2], argc == 4);
    if (!wcscmp(argv[1], L"mount")) {
        wchar_t letter = 0;
        int read_only = 0;
        for (int k = 3; k < argc; ++k) {
            const wchar_t c = argv[k][0] & ~0x20;
            if (!wcscmp(argv[k], L"-r")) read_only = 1;
            else if (c >= L'A' && c <= L'Z' && (!argv[k][1] || (argv[k][1] == L':' && !argv[k][2]))) letter = c;
            else return usage();
        }
        return do_mount(argv[2], letter, read_only, NULL);
    }
    return usage();
}
