/* SPDX-License-Identifier: MIT */
#include "disk.h"
#include <sys/disk.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static int d_read(void *c, uint64_t block, uint32_t count, void *to) {
    const struct disk *d = c;
    size_t left = (size_t)count * XTFS_BLOCK;
    off_t at = (off_t)(block * XTFS_BLOCK);
    char *p = to;
    while (left) {
        const ssize_t n = pread(d->fd, p, left, at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 1;
        p += n; at += n; left -= (size_t)n;
    }
    return 0;
}

static int d_write(void *c, uint64_t block, uint32_t count, const void *from) {
    const struct disk *d = c;
    size_t left = (size_t)count * XTFS_BLOCK;
    off_t at = (off_t)(block * XTFS_BLOCK);
    const char *p = from;
    while (left) {
        const ssize_t n = pwrite(d->fd, p, left, at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 1;
        p += n; at += n; left -= (size_t)n;
    }
    return 0;
}

static int d_flush(void *c) {
    const struct disk *d = c;
    if (!d->is_device) return fsync(d->fd) != 0;
    /* (Not every stick knows the command. One that doesn't has no cache it tells of.) */
    return ioctl(d->fd, DIOCGFLUSH) != 0 && errno != EOPNOTSUPP && errno != ENOTTY;
}

static void *d_alloc(void *c, size_t n) { (void)c; return malloc(n); }
static void d_release(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static int64_t d_now(void *c) {
    struct timespec t;
    (void)c;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void disk_open(struct disk *d, struct xtfs_io *io, const char *path, int write) {
    struct stat st;
    d->path = path;
    d->fd = open(path, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    if (d->fd < 0 || fstat(d->fd, &st) != 0) err(1, "%s", path);
    /* One that writes, or any that only read: two that write would ruin it. Held until it's closed. */
    if (flock(d->fd, (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0 && errno == EWOULDBLOCK)
        errx(1, "%s: in use by another XTFS program (mounted?)", path);
    d->is_device = S_ISCHR(st.st_mode);
    if (d->is_device) {
        off_t bytes;
        u_int sector;
        if (ioctl(d->fd, DIOCGMEDIASIZE, &bytes) != 0 || ioctl(d->fd, DIOCGSECTORSIZE, &sector) != 0) err(1, "%s: not a disk", path);
        if (sector == 0 || XTFS_BLOCK % sector) errx(1, "%s: its sectors of %u bytes are too large", path, sector);
        d->bytes = (uint64_t)bytes;
    } else if (S_ISREG(st.st_mode)) d->bytes = (uint64_t)st.st_size;
    else errx(1, "%s: neither a disk nor a file", path);
    *io = (struct xtfs_io){.ctx = d, .blocks = d->bytes / XTFS_BLOCK, .read = d_read, .write = d_write, .flush = d_flush,
                           .alloc = d_alloc, .release = d_release, .now = d_now};
}
