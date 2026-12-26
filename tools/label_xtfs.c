/* SPDX-License-Identifier: MIT
 * label_xtfs: an XTFS volume's name, shown or changed. The volume mustn't be in use.
 * Ends with 0: done; 1: it couldn't be. */
#include "disk.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3 || argv[1][0] == '-') {
        fprintf(stderr, "usage: label_xtfs device|file [name]\n  without a name: the name it has; \"\": none any more\n");
        return 2;
    }
    const char *path = argv[1];
    struct disk d;
    struct xtfs_io io;
    xtfs_volume *v;
    struct xtfs_volinfo i;
    disk_open(&d, &io, path, argc == 3);
    int e = xtfs_mount(&io, argc == 3 ? 0 : XTFS_MOUNT_RO, &v);
    if (e) { fprintf(stderr, "%s: %s\n", path, xtfs_error(e)); return 1; }
    if (argc == 2) {
        xtfs_info(v, &i);
        xtfs_abandon(v);
        printf("%s\n", i.name);
        return 0;
    }
    e = xtfs_set_name(v, argv[2]);
    if (e == XTFS_ENAME) fprintf(stderr, "%s: a name is 64 bytes of text at most\n", path);
    else if (e) fprintf(stderr, "%s: %s\n", path, xtfs_error(e));
    const int end = e ? (xtfs_abandon(v), 0) : xtfs_unmount(v);
    if (end) fprintf(stderr, "%s: %s\n", path, xtfs_error(end));
    return e || end ? 1 : 0;
}
