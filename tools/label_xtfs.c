/* SPDX-License-Identifier: MIT
 * label_xtfs: an XTFS volume's name, shown or changed. One that's mounted: by the kernel's
 * driver, which is asked to (mount_xtfs's can't be: unmount it first).
 * Ends with 0: done; 1: it couldn't be. */
#include "disk.h"
#include "../kernel/xtfs_ioctl.h"
#include <sys/param.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Where the driver has it mounted: `path` is its device or its folder. NULL: it hasn't. */
static const char *mounted(const char *path) {
    char real[PATH_MAX];
    struct statfs *m;
    const int n = getmntinfo(&m, MNT_NOWAIT);
    if (!realpath(path, real)) return NULL;
    for (int i = n - 1; i >= 0; --i)
        if (!strcmp(m[i].f_fstypename, "xtfs") && (!strcmp(m[i].f_mntfromname, real) || !strcmp(m[i].f_mntonname, real)))
            return m[i].f_mntonname;
    return NULL;
}

static int in_use(const char *path, const char *where, const char *name) {
    struct xtfs_volname n = {0};
    if (name && strlen(name) > 64) { fprintf(stderr, "%s: a name is 64 bytes of text at most\n", path); return 1; }
    if (name) memcpy(n.name, name, strlen(name));
    const int fd = open(where, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0 && ioctl(fd, name ? XTFSIOC_SETNAME : XTFSIOC_GETNAME, &n) == 0) {
        close(fd);
        if (!name) printf("%s\n", n.name);
        return 0;
    }
    if (errno == ENOTTY) fprintf(stderr, "%s: mounted by an older xtfs.ko: unmount it first\n", path);
    else if (errno == EINVAL) fprintf(stderr, "%s: a name is 64 bytes of text at most\n", path);
    else fprintf(stderr, "%s: %s\n", path, strerror(errno));
    if (fd >= 0) close(fd);
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3 || argv[1][0] == '-') {
        fprintf(stderr, "usage: label_xtfs device|file|folder [name]\n  without a name: the name it has; \"\": none any more\n");
        return 2;
    }
    const char *path = argv[1];
    const char *where = mounted(path);
    if (where) return in_use(path, where, argc == 3 ? argv[2] : NULL);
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
