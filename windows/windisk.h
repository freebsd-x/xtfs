/* SPDX-License-Identifier: MIT
 * A disk, a partition or an image file on Windows, for libxtfs. */
#ifndef XTFS_WINDOWS_DISK_H
#define XTFS_WINDOWS_DISK_H
#include <windows.h>
#include "../lib/xtfs.h"

struct windisk {
    HANDLE h;
    uint64_t start, bytes;                  /* of the partition on its disk; an image: 0 and all */
    uint64_t divided;                       /* windisk_divide: the size of the disk whole */
    uint32_t sector;                        /* a disk's */
    int is_device, gone;                    /* gone: it was pulled out (by which Windows error it was seen) */
    HANDLE locked[16];                      /* Windows's own volumes on it, held shut */
    unsigned n_locked;
    struct { wchar_t letter, device[64]; } letters[16];  /* the letters Windows gave those, and what they lead to */
    unsigned n_letters;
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
/* For a format of a disk whole (`d` opened for it; else nothing is done): from here on `d` and `io`
 * are the one partition it's to have. And, once that's formatted: the table that says so is written,
 * and Windows told. Both: 0, or a message to show. */
const wchar_t *windisk_divide(struct windisk *d, struct xtfs_io *io);
const wchar_t *windisk_table(struct windisk *d);
/* Asks a disk whether it's still there (`gone` is set if not): one that's idle doesn't tell by itself. */
void windisk_ask(struct windisk *d);
/* Something about the disks and the cards in their readers, to compare: it changes when one comes or goes. */
unsigned long long windisk_mark(void);
/* The drive letters that aren't free (bit 0: A): those one sees, and those hidden here. */
uint32_t windisk_letters(void);
/* Windows gives a stick a letter though it can't read it: an empty drive that asks to be formatted.
 * It isn't shown while the stick is open as a drive of ours. Only the name goes, for now: Windows
 * itself goes on keeping that letter for it, and gives it again when the stick is plugged in again.
 * (Of use only to a program of Windows's own account, as the service is.) */
void windisk_hide(struct windisk *d);
void windisk_show(struct windisk *d);
/* What went wrong, with Windows's own number for it (looked up, it says more). When the
 * number says an administrator is needed and this window isn't one's: how to open one. */
const wchar_t *windisk_why(const wchar_t *what, unsigned long error);
/* The same for a refusal of WinFsp's (an NTSTATUS). */
const wchar_t *windisk_refused(const wchar_t *what, long status);
/* Explorer's open windows and its list of drives learn of a drive that came (`there`) or went:
 * they hear of real disks from Windows; of one started by an administrator's window, not always. */
void windisk_tell(wchar_t letter, int there);
#endif
