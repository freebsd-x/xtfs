/* SPDX-License-Identifier: MIT
 * xtfs.ko: XTFS in FreeBSD's kernel, around libxtfs.
 *
 * Locks, in this order: vnode, buffer, xm->lock. The last is held for every call of the library
 * (one at a time on a volume) and while it reads and writes the device; nothing that may lock a
 * vnode or buffer, or fault on a user's page, is done with it held. */
#ifndef XTFS_KERN_H
#define XTFS_KERN_H

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/sx.h>
#include <sys/taskqueue.h>
#include <sys/vnode.h>

#include "xtfs.h"

MALLOC_DECLARE(M_XTFS);

#define XTFS_BSIZE 32768                /* a file's buffers */

struct g_consumer;

struct xm {                             /* a mount */
    struct mount *mp;
    struct sx lock;
    xtfs_volume *v;
    struct vnode *devvp, *odevvp;
    struct cdev *dev;
    struct g_consumer *cp;
    struct bufobj *bo;
    off_t media;
    size_t most;                        /* bytes the device takes at once */
    struct timeout_task look;           /* each second: is the device still there? */
    bool set_uid, set_gid;              /* -o uid=, gid=: whose everything is said to be */
    uid_t uid;
    gid_t gid;
};

struct xn {                             /* a vnode's */
    xtfs_node *n;                       /* (a reference) */
    uint64_t id;
    bool gone;                          /* removed; the vnode's lock */
};

#define XM(mp) ((struct xm *)(mp)->mnt_data)
#define XN(vp) ((struct xn *)(vp)->v_data)

int xtfs_errno(int e);
/* The vnode of a node, locked. Takes the reference, whatever it returns. */
int xtfs_vnode(struct mount *mp, xtfs_node *n, int lkflags, struct vnode **vpp);
int xtfs_flush(struct mount *mp);       /* a commit */

extern struct vop_vector xtfs_vnodeops;

#endif
