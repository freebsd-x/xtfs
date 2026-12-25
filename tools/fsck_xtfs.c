/* SPDX-License-Identifier: MIT
 * fsck_xtfs: an XTFS volume looked over. A cut leaves nothing to repair: this is for a stick
 * that's going bad, or a program that wrote it wrongly.
 * Ends with 0: all's well (or put right); 8: something's wrong still; 1: it couldn't be done. */
#include "disk.h"
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static long said;
static void say(void *ctx, const char *what, uint64_t id) {
    if (++said > 100) return;
    printf("%s: %s (%ju)\n", (const char *)ctx, what, (uintmax_t)id);
}

int main(int argc, char **argv) {
    int c, fix = 0;
    while ((c = getopt(argc, argv, "npyf")) != -1)
        switch (c) {
        case 'n': fix = 0; break;
        case 'p': case 'y': fix = 1; break;
        case 'f': break;
        default: fprintf(stderr, "usage: fsck_xtfs [-n | -y] device|file\n  -n  only look (as it does without)\n  -y  put the free-space map right\n"); return 2;
        }
    if (argc - optind != 1) { fprintf(stderr, "usage: fsck_xtfs [-n | -y] device|file\n"); return 2; }
    const char *path = argv[optind];
    struct disk d;
    struct xtfs_io io;
    xtfs_volume *v;
    struct xtfs_volinfo i;
    disk_open(&d, &io, path, fix);
    const int e = xtfs_mount(&io, fix ? 0 : XTFS_MOUNT_RO, &v);
    if (e) { printf("%s: %s\n", path, xtfs_error(e)); return e == XTFS_ECORRUPT || e == XTFS_ENOTXTFS ? 8 : 1; }
    xtfs_info(v, &i);
    if (i.cut) printf("%s: it was cut off while being written to: the last whole state is used\n", path);
    const int64_t n = xtfs_check(v, fix, say, (void *)(uintptr_t)path);
    if (said > 100) printf("%s: and %ld more\n", path, said - 100);
    int left = n > 0;
    if (n > 0 && fix) {                    /* (once more: is it well now?) */
        said = 0;
        const int64_t again = xtfs_check(v, 0, NULL, NULL);
        left = again != 0;
        if (!left) printf("%s: put right\n", path);
    }
    xtfs_info(v, &i);
    const int u = fix ? xtfs_unmount(v) : (xtfs_abandon(v), 0);
    if (n < 0) { printf("%s: %s\n", path, xtfs_error((int)n)); return n == XTFS_ECORRUPT ? 8 : 1; }
    if (u) { printf("%s: %s\n", path, xtfs_error(u)); return 1; }
    printf("%s: %s, %ju MB, %ju MB free\n", path, left ? "NOT well" : "well", (uintmax_t)(i.total >> 8), (uintmax_t)(i.free >> 8));
    return left ? 8 : 0;
}
