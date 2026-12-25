/* SPDX-License-Identifier: MIT
 * newfs_xtfs: a new, empty XTFS volume on a device or in an image file. */
#include "disk.h"
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libutil.h>

static void usage(void) {
    fprintf(stderr, "usage: newfs_xtfs [-fN] [-L name] [-u uid] [-g gid] [-m mode] [-s size] device|file\n"
                    "  -f  also over something that's there already\n"
                    "  -N  only say what would be done\n"
                    "  -s  make an image file of that size first (64m, 2g)\n");
    exit(2);
}

/* Anything in the first MB, where every file system has something? */
static int in_use(const struct xtfs_io *io) {
    static uint8_t b[256 * XTFS_BLOCK];
    const uint32_t n = io->blocks < 256 ? (uint32_t)io->blocks : 256;
    if (io->read(io->ctx, 0, n, b)) errx(1, "can't be read");
    for (size_t i = 0; i < (size_t)n * XTFS_BLOCK; ++i) if (b[i]) return 1;
    return 0;
}

static uint32_t number(const char *s, int base, uint32_t most) {
    char *end;
    const unsigned long v = strtoul(s, &end, base);
    if (!*s || *end || *s == '-' || v > most) errx(2, "%s: not a number that fits", s);
    return (uint32_t)v;
}

int main(int argc, char **argv) {
    struct xtfs_format f = {.mode = 0755, .uid = getuid(), .gid = getgid()};
    int c, force = 0, dry = 0;
    uint64_t size = 0;
    while ((c = getopt(argc, argv, "fNL:u:g:m:s:")) != -1)
        switch (c) {
        case 'f': force = 1; break;
        case 'N': dry = 1; break;
        case 'L': f.name = optarg; break;
        case 'u': f.uid = number(optarg, 10, UINT32_MAX); break;
        case 'g': f.gid = number(optarg, 10, UINT32_MAX); break;
        case 'm': f.mode = (uint16_t)number(optarg, 8, 0777); break;
        case 's': if (expand_number(optarg, &size) != 0) errx(2, "%s: not a size", optarg); break;
        default: usage();
        }
    if (argc - optind != 1) usage();
    const char *path = argv[optind];
    if (size) {
        if (dry) { printf("%s: an image of %ju bytes would be made\n", path, (uintmax_t)size); return 0; }
        const int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);       /* (never one that's there) */
        if (fd < 0 || ftruncate(fd, (off_t)size) != 0 || close(fd) != 0) err(1, "%s", path);
    }
    struct disk d;
    struct xtfs_io io;
    disk_open(&d, &io, path, !dry);
    if (!force && in_use(&io)) errx(1, "%s: there's something on it already. All of it would be lost: -f if that's meant", path);
    if (dry) { printf("%s: XTFS over %ju MB would be made\n", path, (uintmax_t)(d.bytes >> 20)); return 0; }
    arc4random_buf(f.uuid, sizeof f.uuid);
    f.uuid[6] = (uint8_t)((f.uuid[6] & 0x0f) | 0x40);
    f.uuid[8] = (uint8_t)((f.uuid[8] & 0x3f) | 0x80);
    const int e = xtfs_format(&io, &f);
    if (e == XTFS_ENOSPC) errx(1, "%s: too small (32 MB at least)", path);
    if (e) errx(1, "%s: %s", path, xtfs_error(e));
    /* Is it there? */
    xtfs_volume *v;
    struct xtfs_volinfo i;
    const int m = xtfs_mount(&io, XTFS_MOUNT_RO, &v);
    if (m) errx(1, "%s: written, but can't be opened: %s", path, xtfs_error(m));
    xtfs_info(v, &i);
    printf("%s: XTFS%s%s, %ju MB, %ju MB free\n", path, i.name[0] ? " " : "", i.name, (uintmax_t)(i.total >> 8), (uintmax_t)(i.free >> 8));
    xtfs_abandon(v);
    return 0;
}
