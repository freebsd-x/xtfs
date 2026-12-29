/* SPDX-License-Identifier: MIT
 * xtfs-setup: puts XTFS on a Windows computer, and takes it off again (/uninstall).
 *   - WinFsp, if it isn't there (its own installer, carried in here, run without questions)
 *   - xtfs.exe and xtfs-tray.exe in Program Files\XTFS
 *   - the service that opens XTFS sticks when they're plugged in; the icon by the clock at sign-in
 *   - an entry in Settings > Apps to remove it
 * /S: without questions (and without a word at the end). */
#include <windows.h>
#include <sddl.h>
#include <tlhelp32.h>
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

static int quiet, asked;                    /* asked: started again as an administrator by itself (/asked) */
static wchar_t dir[MAX_PATH];               /* ...\Program Files\XTFS */
static wchar_t said[600];

static void show(const wchar_t *text, UINT kind) { if (!quiet) MessageBoxW(NULL, text, L"XTFS", MB_OK | kind | MB_SETFOREGROUND); }
static const wchar_t *why(const wchar_t *what, DWORD e) { swprintf(said, 600, T(L"%ls (Windows error %lu).\n\nNothing else was changed after this.", L"%ls (Windows 오류 %lu).\n\n이 뒤로는 아무것도 바꾸지 않았습니다."), what, e); return said; }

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
        swprintf(said, 600, T(L"%ls can't be written (Windows error %lu).%ls", L"%ls 파일을 쓸 수 없습니다 (Windows 오류 %lu).%ls"), path, e, e == ERROR_SHARING_VIOLATION ? T(L"\n\nIt's in use: close the windows where xtfs runs, and start this again.", L"\n\n사용 중입니다. xtfs가 실행 중인 창을 닫고 다시 시작하세요.") : L"");
        return said;
    }
    const BOOL ok = WriteFile(h, from, (DWORD)(end - from), &done, NULL) && done == (DWORD)(end - from);
    const DWORD e = GetLastError();
    CloseHandle(h);
    return ok ? NULL : why(T(L"A file couldn't be written whole", L"파일을 끝까지 쓰지 못했습니다"), e);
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
    if (!GetSystemDirectoryW(exe, MAX_PATH)) return why(T(L"Windows doesn't say where it is", L"Windows 폴더의 위치를 알 수 없습니다"), GetLastError());
    wcscat(exe, L"\\msiexec.exe");
    swprintf(line, 2 * MAX_PATH + 80, L"msiexec.exe /i \"%ls\" /qn /norestart", msi);
    const DWORD code = run(exe, line, 0);
    DeleteFileW(msi);
    if (code == ERROR_SUCCESS_REBOOT_REQUIRED || code == ERROR_SUCCESS_REBOOT_INITIATED) *restart = 1;
    else if (code) {
        swprintf(said, 600, T(L"WinFsp, which XTFS needs for its drives, couldn't be installed (its installer said %lu).\n\n"
                   L"You can install it yourself from https://winfsp.dev and start this again.",
                   L"XTFS 드라이브에 필요한 WinFsp를 설치하지 못했습니다 (설치 프로그램의 응답: %lu).\n\n"
                   L"https://winfsp.dev 에서 직접 설치한 뒤 다시 시작할 수 있습니다."), code);
        return said;
    }
    return winfsp_there() ? NULL : T(L"WinFsp's installer said it went well, but WinFsp isn't there.", L"WinFsp 설치 프로그램은 잘 끝났다고 했지만 WinFsp가 없습니다.");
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
    if (!m) return why(T(L"Windows's list of services can't be opened", L"Windows의 서비스 목록을 열 수 없습니다"), GetLastError());
    const SC_HANDLE sv = OpenServiceW(m, XTFS_SERVICE, SERVICE_STOP | SERVICE_QUERY_STATUS | (gone ? DELETE : 0));
    if (!sv && GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) bad = why(T(L"XTFS's service can't be reached", L"XTFS 서비스에 접근할 수 없습니다"), GetLastError());
    memset(&s, 0, sizeof s);
    if (sv) {
        ControlService(sv, SERVICE_CONTROL_STOP, &s);
        for (int turn = 0; turn < 400 && QueryServiceStatus(sv, &s) && s.dwCurrentState != SERVICE_STOPPED; ++turn) Sleep(100);
        if (s.dwCurrentState != SERVICE_STOPPED) {              /* (it had 40 seconds; its drives close by themselves once it's gone) */
            SERVICE_STATUS_PROCESS p;
            DWORD got;
            const HANDLE h = QueryServiceStatusEx(sv, SC_STATUS_PROCESS_INFO, (BYTE *)&p, sizeof p, &got) && p.dwProcessId ? OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, p.dwProcessId) : NULL;
            if (h) { TerminateProcess(h, 1); WaitForSingleObject(h, 5000); CloseHandle(h); Sleep(3000); }
            for (int turn = 0; turn < 50 && QueryServiceStatus(sv, &s) && s.dwCurrentState != SERVICE_STOPPED; ++turn) Sleep(100);
        }
        if (gone && !DeleteService(sv) && GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE) bad = why(T(L"The service couldn't be removed", L"서비스를 제거하지 못했습니다"), GetLastError());
        CloseServiceHandle(sv);
    }
    CloseServiceHandle(m);
    return bad;
}

/* Our own programs, by the files in XTFS's folder, that still run; with `end` they're ended. */
static unsigned ours_running(int end) {
    static const wchar_t *const names[] = {L"xtfs.exe", L"xtfs-tray.exe"};
    wchar_t mine[MAX_PATH + 32], is[MAX_PATH + 32];
    PROCESSENTRY32W p;
    unsigned n = 0;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return 0;
    p.dwSize = sizeof p;
    for (BOOL more = Process32FirstW(all, &p); more; more = Process32NextW(all, &p))
        for (int k = 0; k < 2; ++k) {
            DWORD size = MAX_PATH + 32;
            if (_wcsicmp(p.szExeFile, names[k])) continue;
            const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | (end ? PROCESS_TERMINATE : 0), FALSE, p.th32ProcessID);
            if (!h) continue;
            path_of(mine, names[k]);
            if (QueryFullProcessImageNameW(h, 0, is, &size) && !_wcsicmp(is, mine)) {
                ++n;
                if (end) { TerminateProcess(h, 1); WaitForSingleObject(h, 5000); }
            }
            CloseHandle(h);
        }
    CloseHandle(all);
    return n;
}

/* The service is stopped by now, and its drives close by themselves: they get a while. One that
 * hangs, or was opened by hand in a window, is ended only with a yes. 0: go on. */
static const wchar_t *end_ours(void) {
    for (int turn = 0; turn < 100; ++turn) { if (!ours_running(0)) return NULL; Sleep(100); }
    if (!quiet && MessageBoxW(NULL, T(L"An XTFS drive is still open and doesn't close by itself.\n\nClose the files and windows that use the stick. Then press OK, and XTFS is ended. What was written in the last seconds may be missing on the stick.",
                                     L"XTFS 드라이브가 아직 열려 있고 저절로 닫히지 않습니다.\n\nUSB 메모리를 쓰는 파일과 창을 닫은 뒤 확인을 누르면 XTFS를 끝냅니다. 마지막 몇 초 동안 쓴 내용은 USB 메모리에 없을 수 있습니다."),
                            L"XTFS", MB_OKCANCEL | MB_ICONWARNING | MB_SETFOREGROUND) != IDOK) return T(L"Nothing was changed: an XTFS drive is still open.", L"XTFS 드라이브가 아직 열려 있어 아무것도 바꾸지 않았습니다.");
    if (quiet) return L"";
    ours_running(1);
    return ours_running(0) ? T(L"XTFS can't be ended. Pull the stick out, start Windows again, and start this once more.", L"XTFS를 끝낼 수 없습니다. USB 메모리를 뽑고 Windows를 다시 시작한 뒤 이 프로그램을 다시 실행하세요.") : NULL;
}

static const wchar_t *start_service(void) {
    wchar_t exe[MAX_PATH + 32], line[MAX_PATH + 48];
    SERVICE_DESCRIPTIONW text = {T(L"Opens USB sticks and memory cards with XTFS (the X Transfer File System) on them as drives when they're plugged in.", L"XTFS(X Transfer File System)로 된 USB 메모리와 메모리 카드를 꽂으면 드라이브로 엽니다.")};
    PSECURITY_DESCRIPTOR rights = NULL;
    const wchar_t *bad = NULL;
    path_of(exe, L"xtfs.exe");
    swprintf(line, MAX_PATH + 48, L"\"%ls\" service", exe);
    const SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!m) return why(T(L"Windows's list of services can't be opened", L"Windows의 서비스 목록을 열 수 없습니다"), GetLastError());
    SC_HANDLE sv = OpenServiceW(m, XTFS_SERVICE, SERVICE_ALL_ACCESS);
    if (sv) {                               /* (from an earlier setup: put right, not made anew) */
        if (!ChangeServiceConfigW(sv, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, line, NULL, NULL, NULL, NULL, NULL, L"XTFS sticks"))
            bad = why(T(L"The service couldn't be changed", L"서비스를 바꾸지 못했습니다"), GetLastError());
    } else if (!(sv = CreateServiceW(m, XTFS_SERVICE, L"XTFS sticks", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, line, NULL, NULL, NULL, NULL, NULL)))
        bad = why(T(L"The service couldn't be made", L"서비스를 만들지 못했습니다"), GetLastError());
    if (sv && !bad) {
        ChangeServiceConfig2W(sv, SERVICE_CONFIG_DESCRIPTION, &text);
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(SERVICE_RIGHTS, SDDL_REVISION_1, &rights, NULL) || !SetServiceObjectSecurity(sv, DACL_SECURITY_INFORMATION, rights))
            bad = why(T(L"The service's permissions couldn't be set", L"서비스의 권한을 정하지 못했습니다"), GetLastError());
        if (rights) LocalFree(rights);
        if (!bad && !StartServiceW(sv, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) bad = why(T(L"The service is there but didn't start", L"서비스는 등록됐지만 시작되지 않았습니다"), GetLastError());
    }
    if (sv) CloseServiceHandle(sv);
    CloseServiceHandle(m);
    return bad;
}

/* A setup that couldn't go on: the service there was before runs again, so that its sticks open. */
static void resume_service(void) {
    const SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    const SC_HANDLE sv = m ? OpenServiceW(m, XTFS_SERVICE, SERVICE_START) : NULL;
    if (sv) { StartServiceW(sv, 0, NULL); CloseServiceHandle(sv); }
    if (m) CloseServiceHandle(m);
}

static void set_text(HKEY k, const wchar_t *name, const wchar_t *value) { RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)value, (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))); }
static void set_number(HKEY k, const wchar_t *name, DWORD value) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&value, sizeof value); }

static const wchar_t *registered(void) {
    wchar_t path[MAX_PATH + 32], line[MAX_PATH + 48];
    HKEY k;
    LONG e = RegCreateKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL);
    if (e) return why(T(L"The entry in Settings > Apps couldn't be made", L"설정 > 앱에 항목을 만들지 못했습니다"), (DWORD)e);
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
    if ((e = RegOpenKeyExW(HKEY_LOCAL_MACHINE, RUN_KEY, 0, KEY_SET_VALUE, &k))) return why(T(L"The icon couldn't be set to start at sign-in", L"로그인할 때 아이콘이 시작되도록 하지 못했습니다"), (DWORD)e);
    swprintf(line, MAX_PATH + 48, L"\"%ls\"", path);
    set_text(k, L"XTFS", line);
    RegCloseKey(k);
    return NULL;
}

static int install(void) {
    wchar_t self[MAX_PATH], path[MAX_PATH + 32], explorer[MAX_PATH + 16], quoted[MAX_PATH + 40];
    const wchar_t *bad;
    int restart = 0;
    if (!quiet && MessageBoxW(NULL, T(L"This puts XTFS " XTFS_VERSION L", the X Transfer File System, on this computer:\n\n"
            L"  \x2022  USB sticks and memory cards with XTFS on them open as drives when they're plugged in\n"
            L"  \x2022  an icon by the clock closes a drive, so that the stick can be pulled out\n"
            L"  \x2022  WinFsp, which Windows needs for such drives, is installed too if it isn't there\n\n"
            L"It can be removed again in Settings > Apps. Go on?",
            L"이 컴퓨터에 XTFS " XTFS_VERSION L"(X Transfer File System)을 설치합니다.\n\n"
            L"  \x2022  XTFS로 된 USB 메모리와 메모리 카드를 꽂으면 드라이브로 열립니다\n"
            L"  \x2022  시계 옆 아이콘으로 드라이브를 닫은 뒤 USB 메모리를 뽑을 수 있습니다\n"
            L"  \x2022  이런 드라이브에 필요한 WinFsp가 없으면 함께 설치합니다\n\n"
            L"설정 > 앱에서 다시 제거할 수 있습니다. 계속할까요?"), L"XTFS", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return 1;
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { show(why(T(L"The folder for XTFS couldn't be made", L"XTFS 폴더를 만들지 못했습니다"), GetLastError()), MB_ICONERROR); return 1; }
    close_tray();
    if ((bad = stop_service(0)) || (bad = end_ours()) || (bad = winfsp(&restart))
        || (bad = put(L"xtfs.exe", c_xtfs, c_xtfs_end)) || (bad = put(L"xtfs-tray.exe", c_tray, c_tray_end))
        || (bad = put(L"LICENSE.txt", c_license, c_license_end)) || (bad = put(L"WinFsp-License.txt", c_winfsp_license, c_winfsp_license_end))) { resume_service(); show(bad, MB_ICONERROR); return 1; }
    path_of(path, L"uninstall.exe");
    if (!GetModuleFileNameW(NULL, self, MAX_PATH) || (_wcsicmp(self, path) && !CopyFileW(self, path, FALSE))) { const DWORD e = GetLastError(); resume_service(); SetLastError(e); show(why(T(L"The program that removes XTFS couldn't be put in its folder", L"XTFS를 제거하는 프로그램을 폴더에 넣지 못했습니다"), GetLastError()), MB_ICONERROR); return 1; }
    if ((bad = registered()) || (bad = start_service())) { resume_service(); show(bad, MB_ICONERROR); return 1; }
    /* The icon, for whoever is signed in: started by Explorer, so that it isn't an administrator's.
     * (Asked for by a program of the person's own, that one starts it: the administrator who
     * said yes may be somebody else.) */
    path_of(path, L"xtfs-tray.exe");
    if (!asked && GetWindowsDirectoryW(explorer, MAX_PATH)) { wcscat(explorer, L"\\explorer.exe"); swprintf(quoted, MAX_PATH + 40, L"\"%ls\"", path); ShellExecuteW(NULL, NULL, explorer, quoted, NULL, SW_SHOWNORMAL); }
    swprintf(said, 600, T(L"XTFS is on this computer now.\n\nPlug in an XTFS stick: it opens as a drive by itself. Before pulling it out, click the XTFS icon by the clock "
             L"(it may be behind the small arrow there) and close its drive.\n\nIf Windows offers to format an XTFS stick, say no: it would be erased.%ls",
             L"XTFS를 이 컴퓨터에 설치했습니다.\n\nXTFS USB 메모리를 꽂으면 저절로 드라이브로 열립니다. 뽑기 전에 시계 옆의 XTFS 아이콘"
             L"(작은 화살표 뒤에 있을 수 있습니다)을 눌러 드라이브를 닫으세요.\n\nWindows가 XTFS USB 메모리를 포맷하겠냐고 물으면 아니요를 누르세요. 포맷하면 모두 지워집니다.%ls"),
             restart ? T(L"\n\nWindows has to be started again before the drives work.", L"\n\nWindows를 다시 시작해야 드라이브가 동작합니다.") : L"");
    show(said, MB_ICONINFORMATION);
    return 0;
}

/* Taking it off: the same, before the service's entry goes, so that a "no" leaves all as it was. */
static const wchar_t *end_ours_first(void) {
    const wchar_t *bad = stop_service(0);
    if (!bad && (bad = end_ours())) resume_service();
    return bad;
}

static int uninstall(void) {
    static const wchar_t *const files[] = {L"xtfs.exe", L"xtfs-tray.exe", L"LICENSE.txt", L"WinFsp-License.txt", L"winfsp.msi", L"xtfs.log", L"xtfs.old.log"};
    wchar_t path[MAX_PATH + 32], sys[MAX_PATH], cmd[MAX_PATH + 16], line[3 * MAX_PATH + 160];
    const wchar_t *bad;
    HKEY k;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    if (!quiet && MessageBoxW(NULL, T(L"Take XTFS off this computer?\n\nXTFS sticks won't open here any more. What's on them stays as it is.", L"이 컴퓨터에서 XTFS를 제거할까요?\n\n이 컴퓨터에서는 XTFS USB 메모리가 더 이상 열리지 않습니다. 그 안의 파일은 그대로 남습니다."), L"XTFS", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) != IDOK) return 1;
    close_tray();
    if ((bad = end_ours_first()) || (bad = stop_service(1))) { show(bad, MB_ICONERROR); return 1; }
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, RUN_KEY, 0, KEY_SET_VALUE, &k)) { RegDeleteValueW(k, L"XTFS"); RegCloseKey(k); }
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
    for (unsigned i = 0; i < sizeof files / sizeof *files; ++i) { path_of(path, files[i]); if (!DeleteFileW(path) && GetLastError() != ERROR_FILE_NOT_FOUND) MoveFileExW(path, NULL, MOVEFILE_DELAY_UNTIL_REBOOT); }   /* (in use still: gone when Windows starts next) */
    /* This program is in the folder too, and can't remove itself while it runs: Windows's command
     * line does it a moment later. Only this one file and the folder, if it's empty then. */
    show(T(L"XTFS is off this computer.\n\nWinFsp was left, since other programs may use it: it can be removed in Settings > Apps.", L"XTFS를 이 컴퓨터에서 제거했습니다.\n\n다른 프로그램이 쓸 수 있어서 WinFsp는 남겨 두었습니다. 설정 > 앱에서 제거할 수 있습니다."), MB_ICONINFORMATION);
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
    wchar_t exe[MAX_PATH], again_line[200];
    int n = 0, remove = 0;
    (void)self; (void)before; (void)line; (void)how;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);  /* (it's run from Downloads: nothing that lies beside it is loaded) */
    wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; args && i < n; ++i) {
        if (!_wcsicmp(args[i], L"/uninstall")) remove = 1;
        else if (!_wcsicmp(args[i], L"/S")) quiet = 1;
        else if (!_wcsicmp(args[i], L"/asked")) asked = 1;
        else { show(T(L"xtfs-setup [/uninstall] [/S]\n\n/uninstall: takes XTFS off the computer\n/S: without questions", L"xtfs-setup [/uninstall] [/S]\n\n/uninstall: 컴퓨터에서 XTFS를 제거합니다\n/S: 묻지 않고 진행합니다"), MB_ICONINFORMATION); return 2; }
    }
    const DWORD got = GetEnvironmentVariableW(L"ProgramW6432", dir, MAX_PATH - 40);
    if (!got || got >= MAX_PATH - 40 || dir[1] != L':') { show(T(L"Windows doesn't say where its programs are kept.", L"Windows의 프로그램 폴더 위치를 알 수 없습니다."), MB_ICONERROR); return 1; }
    wcscat(dir, L"\\XTFS");
    if (!elevated()) {                      /* Windows asks for an administrator's yes, and it's started again as one */
        SHELLEXECUTEINFOW again;
        DWORD code = 1;
        if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return 1;
        memset(&again, 0, sizeof again);
        again.cbSize = sizeof again;
        again.fMask = SEE_MASK_NOCLOSEPROCESS;
        again.lpVerb = L"runas";
        again.lpFile = exe;
        swprintf(again_line, 200, L"%ls%ls/asked", remove ? L"/uninstall " : L"", quiet ? L"/S " : L"");
        again.lpParameters = again_line;
        again.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&again) || !again.hProcess) { show(T(L"XTFS can only be put on or taken off by an administrator of this computer.", L"XTFS는 이 컴퓨터의 관리자만 설치하거나 제거할 수 있습니다."), MB_ICONERROR); return 1; }
        WaitForSingleObject(again.hProcess, INFINITE);
        GetExitCodeProcess(again.hProcess, &code);
        CloseHandle(again.hProcess);
        if (!code && !remove && dir[0]) { wchar_t tray[MAX_PATH + 32]; path_of(tray, L"xtfs-tray.exe"); ShellExecuteW(NULL, NULL, tray, NULL, NULL, SW_SHOWNORMAL); }
        return (int)code;
    }
    return remove ? uninstall() : install();
}
