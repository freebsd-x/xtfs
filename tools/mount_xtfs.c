/* SPDX-License-Identifier: MIT
 * mount_xtfs: an XTFS volume in the tree, by FreeBSD's fusefs (no libfuse). */
#include "disk.h"
#include "serve.h"
#include <sys/param.h>
#include <sys/linker.h>
#include <sys/mount.h>
#include <sys/uio.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

static volatile int stop;
static void on_signal(int n) { (void)n; stop = 1; }
static char where[PATH_MAX];
static void leave(void *ctx) { (void)ctx; if (unmount(where, 0) != 0) (void)unmount(where, MNT_FORCE); }

static void usage(void) {
    fprintf(stderr, "usage: mount_xtfs [-fd] [-o options] device|file directory\n"
                    "  options: ro, uid=, gid=, nosuid, noexec, noatime, commit=seconds\n"
                    "  -f  don't go to the background    -d  and say what's asked\n");
    exit(2);
}

static void add(struct iovec *iov, int *n, const char *name, const void *val, size_t len) {
    iov[*n].iov_base = (void *)(uintptr_t)name;
    iov[(*n)++].iov_len = strlen(name) + 1;
    iov[*n].iov_base = (void *)(uintptr_t)val;
    iov[(*n)++].iov_len = len;
}
#define STR(name, s) add(iov, &n, name, s, strlen(s) + 1)
#define FLAG(name) add(iov, &n, name, NULL, 0)

static int64_t id_of(const char *s, int group) {
    char *end;
    const unsigned long v = strtoul(s, &end, 10);
    if (*s && !*end && *s != '-' && v <= UINT32_MAX) return (int64_t)v;
    if (group) { const struct group *g = getgrnam(s); if (g) return g->gr_gid; }
    else { const struct passwd *p = getpwnam(s); if (p) return p->pw_uid; }
    errx(2, "%s: no such %s", s, group ? "group" : "user");
}

int main(int argc, char **argv) {
    struct serve s = {.uid = -1, .gid = -1, .commit_ms = 5000, .stop = &stop, .stopping = leave};
    int c, front = 0, flags = 0;
    while ((c = getopt(argc, argv, "fdo:")) != -1)
        switch (c) {
        case 'f': front = 1; break;
        case 'd': front = s.debug = 1; break;
        case 'o':
            for (char *o; (o = strsep(&optarg, ","));) {
                if (!strcmp(o, "ro") || !strcmp(o, "rdonly")) flags |= MNT_RDONLY;
                else if (!strcmp(o, "rw") || !*o) ;
                else if (!strcmp(o, "nosuid")) flags |= MNT_NOSUID;
                else if (!strcmp(o, "noexec")) flags |= MNT_NOEXEC;
                else if (!strcmp(o, "noatime")) flags |= MNT_NOATIME;
                else if (!strncmp(o, "uid=", 4)) s.uid = id_of(o + 4, 0);
                else if (!strncmp(o, "gid=", 4)) s.gid = id_of(o + 4, 1);
                else if (!strncmp(o, "commit=", 7) && atoi(o + 7) >= 1 && atoi(o + 7) <= 300) s.commit_ms = (unsigned)atoi(o + 7) * 1000;
                else errx(2, "%s: no such option", o);
            }
            break;
        default: usage();
        }
    if (argc - optind != 2) usage();
    const char *path = argv[optind];
    if (!realpath(argv[optind + 1], where)) err(1, "%s", argv[optind + 1]);
    struct disk d;
    struct xtfs_io io;
    struct xtfs_volinfo i;
    disk_open(&d, &io, path, !(flags & MNT_RDONLY));
    int e = xtfs_mount(&io, flags & MNT_RDONLY ? XTFS_MOUNT_RO : 0, &s.v);
    if (e) errx(1, "%s: %s", path, xtfs_error(e));
    xtfs_info(s.v, &i);
    if (i.read_only) { warnx("%s: read-only: %s", path, xtfs_error(i.read_only)); flags |= MNT_RDONLY; }

    s.fd = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (s.fd < 0 && errno == ENOENT && kldload("fusefs") >= 0) s.fd = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (s.fd < 0) err(1, "/dev/fuse (is the fusefs module loaded?)");
    char num[16], why[256] = "";
    struct iovec iov[24];
    int n = 0;
    snprintf(num, sizeof num, "%d", s.fd);
    STR("fstype", "fusefs");
    STR("fspath", where);
    STR("from", "/dev/fuse");
    STR("fd", num);
    STR("subtype=", "xtfs");
    STR("fsname=", path);
    FLAG("allow_other");                    /* the permission bits say who may (and the kernel looks at them) */
    FLAG("default_permissions");
    add(iov, &n, "errmsg", why, sizeof why);
    if (nmount(iov, (u_int)n, flags) != 0) err(1, "%s%s%s", where, why[0] ? ": " : "", why);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGHUP, SIG_IGN);
    if (!front && daemon(0, 0) != 0) { e = errno; leave(NULL); errc(1, e, "daemon"); }
    openlog("mount_xtfs", LOG_PID, LOG_DAEMON);
    e = serve(&s);
    if (e) syslog(LOG_ERR, "%s: %s", path, strerror(e));
    e = xtfs_unmount(s.v);                  /* what's changed since is made safe */
    if (e) syslog(LOG_ERR, "%s: %s: the last changes aren't on it", path, xtfs_error(e));
    return e != 0;
}
