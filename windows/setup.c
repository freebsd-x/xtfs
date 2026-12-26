/* SPDX-License-Identifier: MIT
 * xtfs-setup: puts XTFS on a Windows computer, and takes it off again (/uninstall).
 *   - WinFsp, if it isn't there (its own installer, carried in here, run without questions)
 *   - xtfs.exe and xtfs-tray.exe in Program Files\XTFS
 *   - the service that opens XTFS sticks when they're plugged in; the icon by the clock at sign-in
 *   - an entry in Settings > Apps to remove it
 * /S: without questions (and without a word at the end). */
#include <windows.h>
#include <sddl.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include "installed.h"

/* What's carried: put in by the assembler from the files build-setup.sh lays out. */
#define CARRIED(name, file) \
    __asm__(".section .rdata,\"dr\"\n.balign 16\n.globl " #name "\n" #name ":\n.incbin \"" file "\"\n.globl " #name "_end\n" #name "_end:\n.text\n"); \
    extern const unsigned char name[], name##_end[]
CARRIED(c_xtfs, "xtfs.exe");
CARRIED(c_tray, "xtfs-tray.exe");
CARRIED(c_msi, "winfsp.msi");
CARRIED(c_license, "LICENSE.txt");
CARRIED(c_winfsp_license, "WinFsp-License.txt");

#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\XTFS"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define WINFSP_KEY L"Software\\WOW6432Node\\WinFsp"
/* The service: the system and administrators as usual; whoever sits at the computer may also
 * see how it is and ask it to close a drive (CR: the controls of installed.h). */
#define SERVICE_RIGHTS L"D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCSWLOCRRC;;;IU)(A;;CCLCSWLOCRRC;;;SU)"

static int quiet;
static wchar_t dir[MAX_PATH];               /* ...\Program Files\XTFS */
static wchar_t said[600];

static void show(const wchar_t *text, UINT kind) { if (!quiet) MessageBoxW(NULL, text, L"XTFS", MB_OK | kind | MB_SETFOREGROUND); }
static const wchar_t *why(const wchar_t *what, DWORD e) { swprintf(said, 600, L"%ls (Windows error %lu).\n\nNothing else was changed after this.", what, e); return said; }

static int elevated(void) {
    HANDLE token;
    TOKEN_ELEVATION is = {0};
    DWORD got;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return 0;
    if (!GetTokenInformation(token, TokenElevation, &is, sizeof is, &got)) is.TokenIsElevated = 0;
    CloseHandle(token);
    return is.TokenIsElevated != 0;
}

static void path_of(wchar_t out[MAX_PATH + 32], const wchar_t *name) { swprintf(out, MAX_PATH + 32, L"%ls\\%ls", dir, name); }

static const wchar_t *put(const wchar_t *name, const unsigned char *from, const unsigned char *end) {
    wchar_t path[MAX_PATH + 32];
    DWORD done = 0;
    path_of(path, name);
    const HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        swprintf(said, 600, L"%ls can't be written (Windows error %lu).%ls", path, e, e == ERROR_SHARING_VIOLATION ? L"\n\nIt's in use: close the windows where xtfs runs, and start this again." : L"");
        return said;
    }
    const BOOL ok = WriteFile(h, from, (DWORD)(end - from), &done, NULL) && done == (DWORD)(end - from);
    const DWORD e = GetLastError();
    CloseHandle(h);
    return ok ? NULL : why(L"A file couldn't be written whole", e);
}

/* Runs it and waits. Its exit code, or (DWORD)-1 with GetLastError. */
static DWORD run(const wchar_t *exe, wchar_t *line, DWORD flags) {
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = (DWORD)-1;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(exe, line, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi)) return code;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code;
}

static int winfsp_there(void) {
    wchar_t at[MAX_PATH];
    DWORD size = sizeof at;
    return !RegGetValueW(HKEY_LOCAL_MACHINE, WINFSP_KEY, L"InstallDir", RRF_RT_REG_SZ, NULL, at, &size);
}

/* 0, or what to show. *restart: Windows wants to be started again for it. */
static const wchar_t *winfsp(int *restart) {
    wchar_t msi[MAX_PATH + 32], exe[MAX_PATH + 16], line[2 * MAX_PATH + 80];
    if (winfsp_there()) return NULL;        /* (whichever version: it's somebody's, and xtfs works with 2.0 on) */
    const wchar_t *bad = put(L"winfsp.msi", c_msi, c_msi_end);       /* (in our folder: nobody else can change it before it runs) */
    if (bad) return bad;
    path_of(msi, L"winfsp.msi");
    if (!GetSystemDirectoryW(exe, MAX_PATH)) return why(L"Windows doesn't say where it is", GetLastError());
    wcscat(exe, L"\\msiexec.exe");
    swprintf(line, 2 * MAX_PATH + 80, L"msiexec.exe /i \"%ls\" /qn /norestart", msi);
    const DWORD code = run(exe, line, 0);
    DeleteFileW(msi);
    if (code == ERROR_SUCCESS_REBOOT_REQUIRED || code == ERROR_SUCCESS_REBOOT_INITIATED) *restart = 1;
    else if (code) {
        swprintf(said, 600, L"WinFsp, which XTFS needs for its drives, couldn't be installed (its installer said %lu).\n\n"
                 L"You can install it yourself from https://winfsp.dev and start this again.", code);
        return said;
    }
    return winfsp_there() ? NULL : L"WinFsp's installer said it went well, but WinFsp isn't there.";
}

/* The icon's program of whoever is signed in is asked to leave (its file is to be written or removed). */
static void close_tray(void) {
    for (int turn = 0; turn < 40; ++turn) {
        const HWND w = FindWindowW(XTFS_TRAY_CLASS, NULL);
        if (!w) return;
        if (!(turn % 10)) PostMessageW(w, WM_CLOSE, 0, 0);
        Sleep(100);
    }
}

/* The service is stopped (its drives are closed first, by itself), and with `gone` removed. */
static const wchar_t *stop_service(int gone) {
    SERVICE_STATUS s;
    const wchar_t *bad = NULL;
    const SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!m) return why(L"Windows's list of services can't be opened", GetLastError());
    const SC_HANDLE sv = OpenServiceW(m, XTFS_SERVICE, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    memset(&s, 0, sizeof s);
    if (sv) {
        ControlService(sv, SERVICE_CONTROL_STOP, &s);
        for (int turn = 0; turn < 400 && QueryServiceStatus(sv, &s) && s.dwCurrentState != SERVICE_STOPPED; ++turn) Sleep(100);
        if (s.dwCurrentState != SERVICE_STOPPED) bad = L"XTFS's service didn't stop: a drive of it is busy. Close the programs that use the stick, and start this again.";
        else if (gone && !DeleteService(sv) && GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE) bad = why(L"The service couldn't be removed", GetLastError());
        CloseServiceHandle(sv);
    }
    CloseServiceHandle(m);
    return bad;
}

static const wchar_t *start_service(void) {
    wchar_t exe[MAX_PATH + 32], line[MAX_PATH + 48];
    SERVICE_DESCRIPTIONW text = {L"Opens USB sticks and memory cards with XTFS (the X Transfer File System) on them as drives when they're plugged in."};
    PSECURITY_DESCRIPTOR rights = NULL;
    const wchar_t *bad = NULL;
    path_of(exe, L"xtfs.exe");
    swprintf(line, MAX_PATH + 48, L"\"%ls\" service", exe);
    const SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!m) return why(L"Windows's list of services can't be opened", GetLastError());
    SC_HANDLE sv = OpenServiceW(m, XTFS_SERVICE, SERVICE_ALL_ACCESS);
    if (sv) {                               /* (from an earlier setup: put right, not made anew) */
        if (!ChangeServiceConfigW(sv, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, line, NULL, NULL, NULL, NULL, NULL, L"XTFS sticks"))
            bad = why(L"The service couldn't be changed", GetLastError());
    } else if (!(sv = CreateServiceW(m, XTFS_SERVICE, L"XTFS sticks", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, line, NULL, NULL, NULL, NULL, NULL)))
        bad = why(L"The service couldn't be made", GetLastError());
    if (sv && !bad) {
        ChangeServiceConfig2W(sv, SERVICE_CONFIG_DESCRIPTION, &text);
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(SERVICE_RIGHTS, SDDL_REVISION_1, &rights, NULL) || !SetServiceObjectSecurity(sv, DACL_SECURITY_INFORMATION, rights))
            bad = why(L"The service's permissions couldn't be set", GetLastError());
        if (rights) LocalFree(rights);
        if (!bad && !StartServiceW(sv, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) bad = why(L"The service is there but didn't start", GetLastError());
    }
    if (sv) CloseServiceHandle(sv);
    CloseServiceHandle(m);
    return bad;
}

static void set_text(HKEY k, const wchar_t *name, const wchar_t *value) { RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)value, (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))); }
static void set_number(HKEY k, const wchar_t *name, DWORD value) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&value, sizeof value); }

static const wchar_t *registered(void) {
    wchar_t path[MAX_PATH + 32], line[MAX_PATH + 48];
    HKEY k;
    LONG e = RegCreateKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL);
    if (e) return why(L"The entry in Settings > Apps couldn't be made", (DWORD)e);
    path_of(path, L"uninstall.exe");
    swprintf(line, MAX_PATH + 48, L"\"%ls\" /uninstall", path);
    set_text(k, L"DisplayName", L"XTFS");
    set_text(k, L"DisplayVersion", XTFS_VERSION);
    set_text(k, L"Publisher", L"FreeBSD-X");
    set_text(k, L"InstallLocation", dir);
    set_text(k, L"UninstallString", line);
    wcscat(line, L" /S");
    set_text(k, L"QuietUninstallString", line);
    path_of(path, L"xtfs-tray.exe");
    set_text(k, L"DisplayIcon", path);
    set_text(k, L"URLInfoAbout", L"https://github.com/freebsd-x/xtfs");
    set_number(k, L"NoModify", 1);
    set_number(k, L"NoRepair", 1);
    set_number(k, L"EstimatedSize", (DWORD)((c_xtfs_end - c_xtfs + c_tray_end - c_tray + c_msi_end - c_msi) / 1024 + 300));
    RegCloseKey(k);
    if ((e = RegOpenKeyExW(HKEY_LOCAL_MACHINE, RUN_KEY, 0, KEY_SET_VALUE, &k))) return why(L"The icon couldn't be set to start at sign-in", (DWORD)e);
    swprintf(line, MAX_PATH + 48, L"\"%ls\"", path);
    set_text(k, L"XTFS", line);
    RegCloseKey(k);
    return NULL;
}

static int install(void) {
    wchar_t self[MAX_PATH], path[MAX_PATH + 32], explorer[MAX_PATH + 16], quoted[MAX_PATH + 40];
    const wchar_t *bad;
    int restart = 0;
    if (!quiet && MessageBoxW(NULL, L"This puts XTFS " XTFS_VERSION L", the X Transfer File System, on this computer:\n\n"
            L"  \x2022  USB sticks and memory cards with XTFS on them open as drives when they're plugged in\n"
            L"  \x2022  an icon by the clock closes a drive, so that the stick can be pulled out\n"
            L"  \x2022  WinFsp, which Windows needs for such drives, is installed too if it isn't there\n\n"
            L"It can be removed again in Settings > Apps. Go on?", L"XTFS", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return 1;
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { show(why(L"The folder for XTFS couldn't be made", GetLastError()), MB_ICONERROR); return 1; }
    close_tray();
    if ((bad = stop_service(0)) || (bad = winfsp(&restart))
        || (bad = put(L"xtfs.exe", c_xtfs, c_xtfs_end)) || (bad = put(L"xtfs-tray.exe", c_tray, c_tray_end))
        || (bad = put(L"LICENSE.txt", c_license, c_license_end)) || (bad = put(L"WinFsp-License.txt", c_winfsp_license, c_winfsp_license_end))) { show(bad, MB_ICONERROR); return 1; }
    path_of(path, L"uninstall.exe");
    if (!GetModuleFileNameW(NULL, self, MAX_PATH) || (_wcsicmp(self, path) && !CopyFileW(self, path, FALSE))) { show(why(L"The program that removes XTFS couldn't be put in its folder", GetLastError()), MB_ICONERROR); return 1; }
    if ((bad = registered()) || (bad = start_service())) { show(bad, MB_ICONERROR); return 1; }
    /* The icon, for whoever is signed in: started by Explorer, so that it isn't an administrator's. */
    path_of(path, L"xtfs-tray.exe");
    if (GetWindowsDirectoryW(explorer, MAX_PATH)) { wcscat(explorer, L"\\explorer.exe"); swprintf(quoted, MAX_PATH + 40, L"\"%ls\"", path); ShellExecuteW(NULL, NULL, explorer, quoted, NULL, SW_SHOWNORMAL); }
    swprintf(said, 600, L"XTFS is on this computer now.\n\nPlug in an XTFS stick: it opens as a drive by itself. Before pulling it out, click the XTFS icon by the clock "
             L"(it may be behind the small arrow there) and close its drive.\n\nIf Windows offers to format an XTFS stick, say no: it would be erased.%ls",
             restart ? L"\n\nWindows has to be started again before the drives work." : L"");
    show(said, MB_ICONINFORMATION);
    return 0;
}

static int uninstall(void) {
    static const wchar_t *const files[] = {L"xtfs.exe", L"xtfs-tray.exe", L"LICENSE.txt", L"WinFsp-License.txt", L"winfsp.msi", L"xtfs.log", L"xtfs.old.log"};
    wchar_t path[MAX_PATH + 32], sys[MAX_PATH], cmd[MAX_PATH + 16], line[3 * MAX_PATH + 160];
    const wchar_t *bad;
    HKEY k;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    if (!quiet && MessageBoxW(NULL, L"Take XTFS off this computer?\n\nXTFS sticks won't open here any more. What's on them stays as it is.", L"XTFS", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return 1;
    close_tray();
    if ((bad = stop_service(1))) { show(bad, MB_ICONERROR); return 1; }
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, RUN_KEY, 0, KEY_SET_VALUE, &k)) { RegDeleteValueW(k, L"XTFS"); RegCloseKey(k); }
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
    for (unsigned i = 0; i < sizeof files / sizeof *files; ++i) { path_of(path, files[i]); DeleteFileW(path); }
    /* This program is in the folder too, and can't remove itself while it runs: Windows's command
     * line does it a moment later. Only this one file and the folder, if it's empty then. */
    show(L"XTFS is off this computer.\n\nWinFsp was left, since other programs may use it: it can be removed in Settings > Apps.", MB_ICONINFORMATION);
    path_of(path, L"uninstall.exe");
    if (GetSystemDirectoryW(sys, MAX_PATH)) {
        swprintf(cmd, MAX_PATH + 16, L"%ls\\cmd.exe", sys);
        swprintf(line, 3 * MAX_PATH + 160, L"cmd.exe /c ping -n 4 127.0.0.1 >nul & del /f /q \"%ls\" & rmdir \"%ls\"", path, dir);
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        /* (Started in Windows's folder: a folder that's somebody's current one can't be removed.) */
        if (CreateProcessW(cmd, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, sys, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE before, wchar_t *line, int how) {
    wchar_t exe[MAX_PATH];
    int n = 0, remove = 0;
    (void)self; (void)before; (void)how;
    wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; args && i < n; ++i) {
        if (!_wcsicmp(args[i], L"/uninstall")) remove = 1;
        else if (!_wcsicmp(args[i], L"/S")) quiet = 1;
        else { show(L"xtfs-setup [/uninstall] [/S]\n\n/uninstall: takes XTFS off the computer\n/S: without questions", MB_ICONINFORMATION); return 2; }
    }
    if (!elevated()) {                      /* Windows asks for an administrator's yes, and it's started again as one */
        SHELLEXECUTEINFOW again;
        DWORD code = 1;
        if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 1;
        memset(&again, 0, sizeof again);
        again.cbSize = sizeof again;
        again.fMask = SEE_MASK_NOCLOSEPROCESS;
        again.lpVerb = L"runas";
        again.lpFile = exe;
        again.lpParameters = line;
        again.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&again) || !again.hProcess) { show(L"XTFS can only be put on or taken off by an administrator of this computer.", MB_ICONERROR); return 1; }
        WaitForSingleObject(again.hProcess, INFINITE);
        GetExitCodeProcess(again.hProcess, &code);
        CloseHandle(again.hProcess);
        return (int)code;
    }
    const DWORD got = GetEnvironmentVariableW(L"ProgramW6432", dir, MAX_PATH - 40);
    if (!got || got >= MAX_PATH - 40 || dir[1] != L':') { show(L"Windows doesn't say where its programs are kept.", MB_ICONERROR); return 1; }
    wcscat(dir, L"\\XTFS");
    return remove ? uninstall() : install();
}
