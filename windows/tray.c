/* SPDX-License-Identifier: MIT
 * xtfs-tray: the icon by the clock. It lists the XTFS drives, and closes one so that its stick
 * can be pulled out (the service does that; this asks it). */
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <wchar.h>
#include "installed.h"

#define WM_TRAY (WM_APP + 1)
enum { ID_ABOUT = 100, ID_WINDOW, ID_HIDE, ID_CLOSE = 200 /* + 0 for A: to 25 for Z: */ };

static NOTIFYICONDATAW icon;
static UINT taskbar_made;
static wchar_t closing;                     /* the drive being closed, or 0 */
static int waited;

static void say(const wchar_t *title, const wchar_t *text) {
    icon.uFlags = NIF_INFO;
    icon.dwInfoFlags = NIIF_INFO;
    wcsncpy(icon.szInfoTitle, title, 63);
    wcsncpy(icon.szInfo, text, 255);
    Shell_NotifyIconW(NIM_MODIFY, &icon);
}

static void show(HWND w) {
    memset(&icon, 0, sizeof icon);
    icon.cbSize = sizeof icon;
    icon.hWnd = w;
    icon.uID = 1;
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    icon.uCallbackMessage = WM_TRAY;
    SHSTOCKICONINFO stock = {.cbSize = sizeof stock};
    icon.hIcon = SUCCEEDED(SHGetStockIconInfo(SIID_DRIVEREMOVE, SHGSI_ICON | SHGSI_SMALLICON, &stock)) ? stock.hIcon : LoadIconW(NULL, IDI_APPLICATION);
    wcscpy(icon.szTip, T(L"XTFS sticks", L"XTFS USB 메모리"));
    Shell_NotifyIconW(NIM_ADD, &icon);
}

/* The XTFS drives (bit 0: A), and the name of each. */
static DWORD drives(wchar_t names[26][64]) {
    const DWORD all = GetLogicalDrives();
    DWORD ours = 0;
    for (int k = 2; k < 26; ++k) {
        wchar_t root[] = L"X:\\", fs[32] = L"";
        root[0] = (wchar_t)(L'A' + k);
        if (!(all >> k & 1)) continue;
        const UINT kind = GetDriveTypeW(root);
        if (kind != DRIVE_FIXED && kind != DRIVE_REMOVABLE) continue;
        names[k][0] = 0;
        if (GetVolumeInformationW(root, names[k], 64, NULL, NULL, NULL, fs, 32) && !wcscmp(fs, L"XTFS")) ours |= 1u << k;
    }
    return ours;
}

static const wchar_t *ask_to_close(wchar_t letter) {
    static wchar_t said[160];
    SERVICE_STATUS s;
    const wchar_t *bad = NULL;
    const SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    const SC_HANDLE sv = m ? OpenServiceW(m, XTFS_SERVICE, SERVICE_USER_DEFINED_CONTROL) : NULL;
    if (!sv || !ControlService(sv, XTFS_CONTROL_CLOSE + (DWORD)(letter - L'A'), &s)) {
        const DWORD e = GetLastError();
        if (e == ERROR_SERVICE_NOT_ACTIVE || e == ERROR_SERVICE_DOES_NOT_EXIST) bad = T(L"XTFS's service isn't running. It was opened by hand: close it in its window with Ctrl+C.", L"XTFS 서비스가 실행 중이 아닙니다. 직접 연 드라이브입니다. 그 창에서 Ctrl+C로 닫으세요.");
        else { swprintf(said, 160, T(L"The service didn't take it (Windows error %lu).", L"서비스가 요청을 받지 않았습니다 (Windows 오류 %lu)."), e); bad = said; }
    }
    if (sv) CloseServiceHandle(sv);
    if (m) CloseServiceHandle(m);
    return bad;
}

static void about(HWND w) {
    MessageBoxW(w, T(L"XTFS " XTFS_VERSION L", the X Transfer File System, for Windows\n\n"
        L"A stick or card with XTFS on it opens as a drive when it's plugged in. Before pulling it out, "
        L"click this icon and close its drive.\n\n"
        L"To make a stick an XTFS one (everything on it is erased), check one, or name one: choose "
        L"\"Administrator window\" in this menu, and type xtfs for the commands.\n\n"
        L"If Windows offers to format an XTFS stick, say no: it would be erased.\n\n"
        L"Drives work through WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos, "
        L"https://github.com/winfsp/winfsp",
        L"Windows용 XTFS " XTFS_VERSION L" (X Transfer File System)\n\n"
        L"XTFS로 된 USB 메모리나 메모리 카드를 꽂으면 드라이브로 열립니다. 뽑기 전에 이 아이콘을 눌러 "
        L"드라이브를 닫으세요.\n\n"
        L"USB 메모리를 XTFS로 만들거나(안의 내용은 모두 지워집니다), 검사하거나, 이름을 바꾸려면 이 메뉴에서 "
        L"\"관리자 창\"을 고른 뒤 xtfs 를 입력해 명령을 확인하세요.\n\n"
        L"Windows가 XTFS USB 메모리를 포맷하겠냐고 물으면 아니요를 누르세요. 포맷하면 모두 지워집니다.\n\n"
        L"드라이브는 WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos 를 통해 동작합니다. "
        L"https://github.com/winfsp/winfsp"), L"XTFS", MB_OK | MB_ICONINFORMATION);
}

/* A window of an administrator's in XTFS's folder, the disks listed in it. */
static void window(HWND w) {
    wchar_t dir[MAX_PATH], args[MAX_PATH + 64];
    const DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t *name = n && n < MAX_PATH ? wcsrchr(dir, L'\\') : NULL;
    if (!name) return;
    *name = 0;
    swprintf(args, MAX_PATH + 64, L"/k \"cd /d \"%ls\" && xtfs.exe list\"", dir);
    ShellExecuteW(w, L"runas", L"cmd.exe", args, dir, SW_SHOWNORMAL);
}

static void menu(HWND w) {
    static wchar_t names[26][64];
    wchar_t text[128];
    POINT at;
    const DWORD ours = drives(names);
    const HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int k = 0; k < 26; ++k) {
        if (!(ours >> k & 1)) continue;
        if (names[k][0]) swprintf(text, 128, T(L"Close %lc: (%.60ls), to pull it out", L"%lc: (%.60ls) 닫기 (뽑기 전에)"), (wchar_t)(L'A' + k), names[k]);
        else swprintf(text, 128, T(L"Close %lc:, to pull it out", L"%lc: 닫기 (뽑기 전에)"), (wchar_t)(L'A' + k));
        AppendMenuW(m, MF_STRING | (closing ? MF_GRAYED : 0), (UINT_PTR)(ID_CLOSE + k), text);
    }
    if (!ours) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, T(L"No XTFS stick is in", L"꽂혀 있는 XTFS USB 메모리가 없습니다"));
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_WINDOW, T(L"Administrator window (format, check, name)", L"관리자 창 (포맷, 검사, 이름)"));
    AppendMenuW(m, MF_STRING, ID_ABOUT, T(L"About XTFS", L"XTFS 정보"));
    AppendMenuW(m, MF_STRING, ID_HIDE, T(L"Hide this icon until I sign in again", L"다시 로그인할 때까지 이 아이콘 숨기기"));
    GetCursorPos(&at);
    SetForegroundWindow(w);                 /* (or the menu stays when one clicks elsewhere) */
    const int chosen = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, w, NULL);
    PostMessageW(w, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (chosen == ID_ABOUT) about(w);
    else if (chosen == ID_WINDOW) window(w);
    else if (chosen == ID_HIDE) DestroyWindow(w);
    else if (chosen >= ID_CLOSE && chosen < ID_CLOSE + 26 && !closing) {
        const wchar_t letter = (wchar_t)(L'A' + chosen - ID_CLOSE);
        const wchar_t *bad = ask_to_close(letter);
        if (bad) { say(T(L"It isn't closed", L"닫지 못했습니다"), bad); return; }
        closing = letter;
        waited = 0;
        SetTimer(w, 1, 250, NULL);
    }
}

static LRESULT CALLBACK proc(HWND w, UINT what, WPARAM a, LPARAM b) {
    wchar_t text[160];
    if (what == WM_TRAY) {
        if (LOWORD(b) == WM_LBUTTONUP || LOWORD(b) == WM_RBUTTONUP || LOWORD(b) == WM_CONTEXTMENU) menu(w);
        return 0;
    }
    if (what == WM_TIMER && a == 1 && closing) {
        if (!(GetLogicalDrives() >> (closing - L'A') & 1)) {
            swprintf(text, 160, T(L"Drive %lc: is closed. The stick can be pulled out now.", L"%lc: 드라이브를 닫았습니다. 이제 USB 메모리를 뽑아도 됩니다."), closing);
            say(T(L"Closed", L"닫았습니다"), text);
        } else if (++waited < 120) return 0;
        else {
            swprintf(text, 160, T(L"Drive %lc: is still open. Wait a little and look again; don't pull it out yet.", L"%lc: 드라이브가 아직 열려 있습니다. 조금 기다렸다가 다시 확인하세요. 아직 뽑지 마세요."), closing);
            say(T(L"It's taking long", L"오래 걸리고 있습니다"), text);
        }
        KillTimer(w, 1);
        closing = 0;
        return 0;
    }
    if (what == WM_TIMER && a == 2) {       /* Explorer hears here of what the service, which has no desktop, does */
        static DWORD seen;
        static int first = 1;
        const DWORD now = GetLogicalDrives(), other = first ? 0 : now ^ seen;
        for (int k = 0; k < 26; ++k) {
            wchar_t root[] = L"X:\\";
            root[0] = (wchar_t)(L'A' + k);
            if (other >> k & 1) SHChangeNotify(now >> k & 1 ? SHCNE_DRIVEADD : SHCNE_DRIVEREMOVED, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root, NULL);
        }
        seen = now;
        first = 0;
        return 0;
    }
    if (what == WM_DESTROY) { Shell_NotifyIconW(NIM_DELETE, &icon); PostQuitMessage(0); return 0; }
    if (what == taskbar_made && taskbar_made) { show(w); return 0; }      /* (Explorer started again) */
    return DefWindowProcW(w, what, a, b);
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE before, wchar_t *line, int how) {
    WNDCLASSW c;
    MSG m;
    (void)before; (void)line; (void)how;
    CreateMutexW(NULL, FALSE, L"Local\\XTFS-tray");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;                  /* one a person */
    SetErrorMode(SEM_FAILCRITICALERRORS);   /* (no "put a disk in" for an empty card reader) */
    memset(&c, 0, sizeof c);
    c.lpfnWndProc = proc;
    c.hInstance = self;
    c.lpszClassName = XTFS_TRAY_CLASS;
    if (!RegisterClassW(&c)) return 1;
    taskbar_made = RegisterWindowMessageW(L"TaskbarCreated");
    const HWND w = CreateWindowExW(0, XTFS_TRAY_CLASS, L"XTFS", WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL, self, NULL);
    if (!w) return 1;
    show(w);
    SetTimer(w, 2, 1000, NULL);
    while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
