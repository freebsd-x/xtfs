/* SPDX-License-Identifier: MIT
 * The service. For each XTFS volume there is, it runs `xtfs held DISK LETTER ...`: one program a
 * drive, so that a fault with one stick isn't one with all. What's opened and when is watch.c's;
 * here it's done. What happens is written to xtfs.log beside the program. */
#include "service.h"
#include "installed.h"
#include "watch.h"
#include "windisk.h"
#include <dbt.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

static const GUID disks = {0x53f56307, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};      /* GUID_DEVINTERFACE_DISK */

static SERVICE_STATUS_HANDLE handle;
static HANDLE wake, logfile = INVALID_HANDLE_VALUE;
static volatile LONG stopping, closes, looks, afresh;
static DWORD point;

static void note(const wchar_t *how, ...) {
    wchar_t w[400];
    char line[1300];
    SYSTEMTIME t;
    DWORD put;
    va_list a;
    if (logfile == INVALID_HANDLE_VALUE) return;
    GetLocalTime(&t);
    int n = swprintf(w, 400, L"%04u-%02u-%02u %02u:%02u:%02u ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    if (n < 0) return;
    va_start(a, how);
    const int m = vswprintf(w + n, (size_t)(396 - n), how, a);
    va_end(a);
    if (m < 0) return;
    wcscpy(w + n + m, L"\r\n");
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, w, -1, line, sizeof line, NULL, NULL);
    if (bytes > 1) WriteFile(logfile, line, (DWORD)bytes - 1, &put, NULL);
}

/* Beside the program: only an administrator can write there, so nobody can lead it elsewhere. */
static void open_log(const wchar_t *exe) {
    wchar_t path[MAX_PATH + 16], old[MAX_PATH + 16];
    SECURITY_ATTRIBUTES inherited = {sizeof inherited, NULL, TRUE};
    WIN32_FILE_ATTRIBUTE_DATA is;
    wcscpy(path, exe);
    wchar_t *name = wcsrchr(path, L'\\');
    if (!name) return;
    wcscpy(name + 1, L"xtfs.log");
    wcscpy(old, path);
    wcscpy(old + (name + 1 - path), L"xtfs.old.log");
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &is) && (is.nFileSizeHigh || is.nFileSizeLow > 1u << 20))
        MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
    logfile = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherited, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

static void which_of(const struct watch_slot *s, wchar_t out[24]) {
    if (s->id.partition) swprintf(out, 24, L"%u:%u", s->id.disk, s->id.partition); else swprintf(out, 24, L"%u", s->id.disk);
}

static int s_start(void *c, struct watch_slot *s) {
    const wchar_t *exe = c;
    wchar_t line[MAX_PATH + 96], which[24];
    SECURITY_ATTRIBUTES inherited = {sizeof inherited, NULL, TRUE};
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    which_of(s, which);
    const HANDLE stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!stop) { note(L"disk %ls: no event (Windows error %lu)", which, GetLastError()); return -1; }
    const HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, NULL);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = si.hStdError = logfile != INVALID_HANDLE_VALUE ? logfile : nul;
    swprintf(line, MAX_PATH + 96, L"\"%ls\" held %ls %lc %llu %lu", exe, which, (wchar_t)s->letter, (unsigned long long)(uintptr_t)stop, GetCurrentProcessId());
    note(L"disk %ls: opening it as %lc:", which, (wchar_t)s->letter);
    /* (Its own stop event is the only one of them it gets.) */
    SetHandleInformation(stop, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    const BOOL ok = CreateProcessW(exe, line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    const DWORD e = GetLastError();
    SetHandleInformation(stop, HANDLE_FLAG_INHERIT, 0);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { note(L"disk %ls: the program didn't start (Windows error %lu)", which, e); CloseHandle(stop); return -1; }
    CloseHandle(pi.hThread);
    s->program = pi.hProcess;
    s->stop = stop;
    return 0;
}
static void s_ask(void *c, struct watch_slot *s) { (void)c; SetEvent(s->stop); }
static void s_drop(void *c, struct watch_slot *s) { (void)c; CloseHandle(s->program); CloseHandle(s->stop); }

static void look(struct watch *w, const struct watch_ops *o) {
    static struct windisk_info i[256];
    struct watch_id there[64];
    const unsigned n = windisk_list(i, 256);
    unsigned m = 0;
    for (unsigned k = 0; k < n && m < 64; ++k)
        if (i[k].xtfs) there[m++] = (struct watch_id){i[k].disk, i[k].partition};
    watch_seen(w, there, m, GetLogicalDrives(), o);
}

static void tell(DWORD state, DWORD wait) {
    SERVICE_STATUS s;
    memset(&s, 0, sizeof s);
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = state;
    s.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_PRESHUTDOWN : 0;
    s.dwWaitHint = wait;
    s.dwCheckPoint = state == SERVICE_RUNNING || state == SERVICE_STOPPED ? 0 : ++point;
    SetServiceStatus(handle, &s);
}

/* (On a thread of Windows's: it only leaves word, and the loop below does the work.) */
static DWORD WINAPI on_control(DWORD control, DWORD kind, void *data, void *c) {
    (void)data; (void)c;
    /* (Before the rest of Windows shuts down there's time for a slow stick; at the shutdown itself, seconds.) */
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_PRESHUTDOWN || control == SERVICE_CONTROL_SHUTDOWN) InterlockedExchange(&stopping, 1);
    else if (control == SERVICE_CONTROL_DEVICEEVENT) {
        if (kind != DBT_DEVICEARRIVAL && kind != DBT_DEVICEREMOVECOMPLETE) return NO_ERROR;
        InterlockedExchange(&looks, 4);     /* now, and again while it settles: a disk just in may not be read yet */
    } else if (control >= XTFS_CONTROL_CLOSE && control < XTFS_CONTROL_CLOSE + 26) InterlockedOr(&closes, 1L << (control - XTFS_CONTROL_CLOSE));
    else if (control == XTFS_CONTROL_LOOK) { InterlockedExchange(&afresh, 1); InterlockedExchange(&looks, 2); }
    else return control == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
    SetEvent(wake);
    return NO_ERROR;
}

/* The programs that run, to wait for; h[0] is `wake`. How many handles. */
static DWORD running(struct watch *w, HANDLE h[1 + WATCH_MAX], struct watch_slot *of[1 + WATCH_MAX]) {
    DWORD n = 1;
    h[0] = wake;
    for (unsigned k = 0; k < WATCH_MAX; ++k)
        if (w->s[k].state == WATCH_OPEN) { h[n] = w->s[k].program; of[n++] = &w->s[k]; }
    return n;
}

static void ended(struct watch *w, struct watch_slot *s, const struct watch_ops *o) {
    wchar_t which[24];
    DWORD code = 0;
    which_of(s, which);
    GetExitCodeProcess(s->program, &code);
    if (s->asked && !code) note(L"disk %ls: %lc: is closed", which, (wchar_t)s->letter);
    else note(L"disk %ls: %lc: ended (%lu)", which, (wchar_t)s->letter, code);
    watch_ended(w, s, o);
}

static void WINAPI service_main(DWORD argc, wchar_t **argv) {
    static struct watch w;
    static wchar_t exe[MAX_PATH];
    const struct watch_ops o = {exe, s_start, s_ask, s_drop};
    HANDLE h[1 + WATCH_MAX];
    struct watch_slot *of[1 + WATCH_MAX];
    DEV_BROADCAST_DEVICEINTERFACE_W filter;
    int now = 1;
    (void)argc; (void)argv;
    if (!(handle = RegisterServiceCtrlHandlerExW(XTFS_SERVICE, on_control, NULL))) return;
    tell(SERVICE_START_PENDING, 5000);
    wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    const DWORD got = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!wake || !got || got >= MAX_PATH) { tell(SERVICE_STOPPED, 0); return; }
    open_log(exe);
    memset(&filter, 0, sizeof filter);
    filter.dbcc_size = sizeof filter;
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = disks;
    const HDEVNOTIFY told = RegisterDeviceNotificationW(handle, &filter, DEVICE_NOTIFY_SERVICE_HANDLE);
    note(L"XTFS %ls started%ls", XTFS_VERSION, told ? L"" : L"; Windows won't tell of new disks");
    InterlockedExchange(&looks, 3);         /* (as the computer starts, disks come late) */
    tell(SERVICE_RUNNING, 0);
    unsigned long long mark = windisk_mark();
    while (!stopping) {
        if (now) look(&w, &o);
        now = 0;
        const DWORD n = running(&w, h, of);
        const DWORD r = WaitForMultipleObjects(n, h, FALSE, looks > 0 ? 2000 : 3000);
        if (r == WAIT_TIMEOUT && looks > 0) { InterlockedDecrement(&looks); now = 1; }
        else if (r == WAIT_TIMEOUT) {       /* (a card put into its reader, or taken out) */
            const unsigned long long m = windisk_mark();
            if (m != mark) { mark = m; now = 1; InterlockedExchange(&looks, 1); }
        }
        else if (r == WAIT_OBJECT_0) {
            const LONG c = InterlockedExchange(&closes, 0);
            if (InterlockedExchange(&afresh, 0)) watch_afresh(&w);
            for (int b = 0; b < 26; ++b)
                if (c >> b & 1 && !watch_close(&w, 'A' + b, &o)) note(L"%lc: isn't a drive of ours", (wchar_t)(L'A' + b));
            now = 1;
        } else if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + n) { ended(&w, of[r - WAIT_OBJECT_0], &o); now = 1; }
        else { note(L"waiting failed (Windows error %lu)", GetLastError()); Sleep(2000); }
    }
    /* Every drive is closed, and what's written is on the sticks, before Windows goes on. */
    tell(SERVICE_STOP_PENDING, 30000);
    watch_close_all(&w, &o);
    for (int turn = 0; turn < 25; ++turn) {
        const DWORD n = running(&w, h, of);
        if (n == 1) break;
        const DWORD r = WaitForMultipleObjects(n - 1, h + 1, FALSE, 1000);
        if (r < WAIT_OBJECT_0 + n - 1) ended(&w, of[1 + r - WAIT_OBJECT_0], &o);
        tell(SERVICE_STOP_PENDING, 30000);
    }
    if (running(&w, h, of) > 1) note(L"a drive didn't close in time");
    if (told) UnregisterDeviceNotification(told);
    note(L"stopped");
    tell(SERVICE_STOPPED, 0);
}

int service_run(void) {
    static wchar_t name[] = XTFS_SERVICE;
    const SERVICE_TABLE_ENTRYW table[] = {{name, service_main}, {NULL, NULL}};
    if (StartServiceCtrlDispatcherW(table)) return 0;
    if (GetLastError() == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT)
        fputws(L"This is how Windows starts XTFS's service (the setup program puts it there); it isn't for typing.\n", stderr);
    return 1;
}

int service_poke(void) {
    SERVICE_STATUS s;
    int bad = 1;
    const SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!m) return 1;
    const SC_HANDLE sv = OpenServiceW(m, XTFS_SERVICE, SERVICE_USER_DEFINED_CONTROL);
    if (sv) { bad = !ControlService(sv, XTFS_CONTROL_LOOK, &s); CloseServiceHandle(sv); }
    CloseServiceHandle(m);
    return bad;
}
