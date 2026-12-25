/* SPDX-License-Identifier: MIT
 * An XTFS volume given to Windows through WinFsp. */
#ifndef XTFS_WINDOWS_FS_H
#define XTFS_WINDOWS_FS_H
#include "windisk.h"
/* Until `stop` is signalled or the disk is gone. 0, or a message to show. `letter`: 0: the first free. */
const wchar_t *winfs_serve(xtfs_volume *v, struct windisk *d, wchar_t letter, HANDLE stop, void (*ready)(wchar_t letter));
#endif
