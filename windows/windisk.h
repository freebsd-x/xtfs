/* SPDX-License-Identifier: MIT
 * A disk, a partition or an image file on Windows, for libxtfs. */
#ifndef XTFS_WINDOWS_DISK_H
#define XTFS_WINDOWS_DISK_H
#include <windows.h>
#include "../lib/xtfs.h"

struct windisk {
    HANDLE h;
    uint64_t start, bytes;                  /* of the partition on its disk; an image: 0 and all */
    int is_device, gone;                    /* gone: it was pulled out */
    HANDLE locked[16];                      /* Windows's own volumes on it, held shut */
    unsigned n_locked;
    wchar_t what[128];                      /* to tell the person which it is */
};

struct windisk_info {
    unsigned disk, partition;               /* partition 0: the disk whole */
    uint64_t start, bytes;
    int removable, system;                  /* a USB stick or card; the one Windows is on */
    int xtfs;
    char name[65];
    wchar_t model[96];
};

/* Every disk and partition; how many (at most `most` are given). */
unsigned windisk_list(struct windisk_info *out, unsigned most);
/* `which`: "1" (disk 1 whole), "1:2" (its second partition), or an image file's path.
 * 0, or a message to show. `for_format`: only a removable one, and never the system's. */
const wchar_t *windisk_open(struct windisk *d, struct xtfs_io *io, const wchar_t *which, int write, int for_format);
void windisk_close(struct windisk *d);
#endif
