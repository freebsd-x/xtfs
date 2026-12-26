/* SPDX-License-Identifier: MIT
 * What the service, the icon by the clock and the setup program have to agree on. */
#ifndef XTFS_WINDOWS_INSTALLED_H
#define XTFS_WINDOWS_INSTALLED_H
#include <windows.h>
#define XTFS_VERSION L"1.0"
#define XTFS_SERVICE L"XTFS"
#define XTFS_TRAY_CLASS L"XTFS-tray"
/* Asked of the service (ControlService); whoever sits at the computer may. */
#define XTFS_CONTROL_CLOSE 128u             /* + 0 for A: to 25 for Z: that drive is closed, to pull the stick out */
#define XTFS_CONTROL_LOOK 200u              /* look at the disks again (one was formatted) */

/* The words: Korean for whoever has Windows in Korean, English for everyone else. */
static inline int xtfs_korean(void) { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN; }
#define T(english, korean) (xtfs_korean() ? (korean) : (english))
#endif
