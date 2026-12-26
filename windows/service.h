/* SPDX-License-Identifier: MIT
 * `xtfs service`: started by Windows, it opens XTFS sticks as drives when they're plugged in. */
#ifndef XTFS_WINDOWS_SERVICE_H
#define XTFS_WINDOWS_SERVICE_H
/* Until Windows stops it. Not 0: it wasn't Windows that started this. */
int service_run(void);
/* The running service is asked to look at the disks again. 0: it was. */
int service_poke(void);
#endif
