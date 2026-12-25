/* SPDX-License-Identifier: MIT
 * An XTFS volume given to the kernel by fusefs's protocol, over `fd`. */
#ifndef XTFS_SERVE_H
#define XTFS_SERVE_H
#include "../lib/xtfs.h"
#include <sys/types.h>
struct serve {
    int fd;
    xtfs_volume *v;
    int64_t uid, gid;                       /* who all of it is shown as; -1: as it says */
    unsigned commit_ms;                     /* so long after a change it's made safe */
    volatile int *stop;                     /* set by a signal: may be NULL */
    void (*stopping)(void *ctx);            /* what to do then */
    void *ctx;
    int debug;
    ssize_t (*send)(int fd, const void *p, size_t len);     /* NULL: write (a test's socket needs more) */
};
/* Until it's unmounted. 0, or an errno. The volume is left to the caller. */
int serve(struct serve *s);
#endif
