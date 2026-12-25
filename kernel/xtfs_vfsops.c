/* SPDX-License-Identifier: MIT
 * xtfs.ko: mounting, and the device. */
#include "xtfs_kern.h"
#include <sys/bio.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/module.h>
#include <sys/namei.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/taskqueue.h>
#include <sys/time.h>
#include <vm/vm.h>
#include <vm/uma.h>
#include <geom/geom.h>
#include <geom/geom_vfs.h>

MALLOC_DEFINE(M_XTFS, "xtfs", "XTFS volumes");

static uma_zone_t io_zone;
static const char *opts[] = {"from", "uid", "gid", NULL};

int xtfs_errno(int e) {
    switch (e) {
    case 0: return 0;
    case XTFS_ENOMEM: return ENOMEM;
    case XTFS_EROFS: case XTFS_EFEATURE: return EROFS;
    case XTFS_ENOSPC: return ENOSPC;
    case XTFS_ENOENT: return ENOENT;
    case XTFS_EEXIST: return EEXIST;
    case XTFS_ENOTDIR: return ENOTDIR;
    case XTFS_EISDIR: return EISDIR;
    case XTFS_ENOTEMPTY: return ENOTEMPTY;
    case XTFS_ENAME: case XTFS_EINVAL: return EINVAL;
    case XTFS_EFBIG: return EFBIG;
    default: return EIO;
    }
}

/* ── The device, for the library ── */

/* By GEOM's own strategy function, which says no by itself once the device is gone. */
static int io(struct xm *xm, int cmd, off_t at, size_t left, char *data) {
    struct buf *bp = uma_zalloc(io_zone, M_WAITOK);
    int error = 0;
    pbgetbo(xm->bo, bp);
    do {
        const size_t n = MIN(left, xm->most);
        bp->b_flags &= ~B_DONE;
        if (cmd == BIO_FLUSH) bp->b_flags |= B_BARRIER;
        bp->b_ioflags = 0;
        bp->b_error = 0;
        bp->b_iocmd = cmd;
        bp->b_data = data;
        bp->b_iooffset = at;
        bp->b_blkno = btodb(at);
        bp->b_bcount = bp->b_bufsize = n;
        bp->b_resid = 0;
        bp->b_iodone = bdone;
        if (cmd == BIO_WRITE) bufobj_wref(xm->bo);      /* (bufdone drops it) */
        BO_STRATEGY(xm->bo, bp);
        bwait(bp, PVM, "xtfsio");
        if (bp->b_ioflags & BIO_ERROR) error = bp->b_error ? bp->b_error : EIO;
        else if (bp->b_resid) error = EIO;
        at += n;
        data += n;
        left -= n;
    } while (left && !error);
    bp->b_data = bp->b_kvabase;
    pbrelbo(bp);
    uma_zfree(io_zone, bp);
    return error;
}

static int d_read(void *c, uint64_t block, uint32_t count, void *to) {
    return io(c, BIO_READ, (off_t)(block * XTFS_BLOCK), (size_t)count * XTFS_BLOCK, to);
}
static int d_write(void *c, uint64_t block, uint32_t count, const void *from) {
    return io(c, BIO_WRITE, (off_t)(block * XTFS_BLOCK), (size_t)count * XTFS_BLOCK, __DECONST(char *, from));
}
/* (Not every stick knows the command. One that doesn't has no cache it tells of.) */
static int d_flush(void *c) {
    struct xm *xm = c;
    const int e = io(xm, BIO_FLUSH, xm->media, 0, NULL);
    return e == EOPNOTSUPP ? 0 : e;
}
static void *d_alloc(void *c __unused, size_t n) { return malloc(n, M_XTFS, M_WAITOK); }
static void d_release(void *c __unused, void *p, size_t n __unused) { free(p, M_XTFS); }
static int64_t d_now(void *c __unused) {
    struct timespec t;
    nanotime(&t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* ── Vnodes ── */

static int other(struct vnode *vp, void *id) { return XN(vp)->id != *(uint64_t *)id; }

static void put(struct xm *xm, xtfs_node *n) {
    sx_xlock(&xm->lock);
    xtfs_put(n);
    sx_xunlock(&xm->lock);
}

int xtfs_vnode(struct mount *mp, xtfs_node *n, int lkflags, struct vnode **vpp) {
    struct xm *xm = XM(mp);
    struct xtfs_attr a;
    struct vnode *vp;
    struct xn *x;
    sx_xlock(&xm->lock);
    xtfs_getattr(n, &a);
    sx_xunlock(&xm->lock);
    uint64_t id = a.id;
    int error = vfs_hash_get(mp, (u_int)id, lkflags, curthread, vpp, other, &id);
    if (error || *vpp) { put(xm, n); return error; }
    error = getnewvnode("xtfs", mp, &xtfs_vnodeops, &vp);
    if (error) { put(xm, n); return error; }
    x = malloc(sizeof *x, M_XTFS, M_WAITOK | M_ZERO);
    x->n = n;
    x->id = id;
    vp->v_data = x;
    vp->v_type = a.kind == XTFS_DIR ? VDIR : VREG;
    if (id == 1) vp->v_vflag |= VV_ROOT;
    lockmgr(vp->v_vnlock, LK_EXCLUSIVE | LK_NOWITNESS, NULL);   /* (new: nobody else has it) */
    VN_LOCK_ASHARE(vp);
    error = insmntque(vp, mp);                          /* (failed: the vnode is gone, without a reclaim of ours) */
    if (error) { free(x, M_XTFS); put(xm, n); return error; }
    error = vfs_hash_insert(vp, (u_int)id, lkflags, curthread, vpp, other, &id);
    if (error || *vpp) return error;                    /* (another was first; ours is reclaimed) */
    vn_set_state(vp, VSTATE_CONSTRUCTED);
    *vpp = vp;
    return 0;
}

/* ── Mounts ── */

int xtfs_flush(struct mount *mp) {
    struct xm *xm = XM(mp);
    sx_xlock(&xm->lock);
    const int e = xtfs_commit(xm->v);
    sx_xunlock(&xm->lock);
    return xtfs_errno(e);
}

/* Pulled out: it's unmounted, as nothing on it can be reached any more, and a stick put back in has
 * its place again. Looked for each second, as nobody tells a mount that's doing nothing. (UFS does
 * the same once a read or write says ENXIO.) */
static void look(void *arg, int pending __unused) {
    struct xm *xm = arg;
    struct mount *mp = xm->mp;
    /* (No covered vnode yet: it's being mounted still.) */
    if (atomic_load_ptr(&xm->dev->si_devsw) == NULL && mp->mnt_vnodecovered != NULL) {
        printf("xtfs: %s: gone, so it's unmounted\n", mp->mnt_stat.f_mntfromname);
        vfs_ref(mp);
        dounmount(mp, MNT_FORCE | MNT_RECURSE | MNT_DEFERRED, curthread);   /* (only queued here) */
        return;
    }
    taskqueue_enqueue_timeout(taskqueue_thread, &xm->look, hz);
}

static void close_dev(struct xm *xm) {
    while (taskqueue_cancel_timeout(taskqueue_thread, &xm->look, NULL) != 0)
        taskqueue_drain_timeout(taskqueue_thread, &xm->look);
    if (xm->cp) {
        vn_lock(xm->devvp, LK_EXCLUSIVE | LK_RETRY);
        g_topology_lock();
        g_vfs_close(xm->cp);
        g_topology_unlock();
        BO_LOCK(&xm->odevvp->v_bufobj);
        xm->odevvp->v_bufobj.bo_flag &= ~BO_NOBUFS;
        BO_UNLOCK(&xm->odevvp->v_bufobj);
    }
    atomic_store_rel_ptr((uintptr_t *)&xm->dev->si_mountpt, 0);
    mntfs_freevp(xm->devvp);
    dev_rel(xm->dev);
    sx_destroy(&xm->lock);
    free(xm, M_XTFS);
}

/* odevvp is locked, and unlocked here; a reference to it is kept if this returns 0. */
static int mount_dev(struct vnode *odevvp, struct mount *mp) {
    const bool ro = (mp->mnt_flag & MNT_RDONLY) != 0;
    struct vnode *devvp = mntfs_allocvp(mp, odevvp);    /* (unlocks odevvp, devvp is locked) */
    struct cdev *dev = devvp->v_rdev;
    if (!atomic_cmpset_acq_ptr((uintptr_t *)&dev->si_mountpt, 0, (uintptr_t)mp)) {
        mntfs_freevp(devvp);
        return EBUSY;
    }
    dev_ref(dev);
    struct xm *xm = malloc(sizeof *xm, M_XTFS, M_WAITOK | M_ZERO);
    sx_init(&xm->lock, "xtfs volume");         /* (vnodes' locks are called "xtfs") */
    TIMEOUT_TASK_INIT(taskqueue_thread, &xm->look, 0, look, xm);
    xm->mp = mp;
    xm->devvp = devvp;
    xm->odevvp = odevvp;
    xm->dev = dev;
    g_topology_lock();
    int error = g_vfs_open(devvp, &xm->cp, "xtfs", ro ? 0 : 1);
    g_topology_unlock();
    if (error) {
        xm->cp = NULL;
        close_dev(xm);
        return error;
    }
    BO_LOCK(&odevvp->v_bufobj);
    odevvp->v_bufobj.bo_flag |= BO_NOBUFS;
    BO_UNLOCK(&odevvp->v_bufobj);
    VOP_UNLOCK(devvp);
    xm->bo = &devvp->v_bufobj;
    xm->media = xm->cp->provider->mediasize;
    const u_int sector = xm->cp->provider->sectorsize;
    if (dev->si_iosize_max) mp->mnt_iosize_max = dev->si_iosize_max;
    if (mp->mnt_iosize_max > maxphys) mp->mnt_iosize_max = maxphys;
    xm->most = rounddown((size_t)mp->mnt_iosize_max, XTFS_BLOCK);
    if (sector == 0 || XTFS_BLOCK % sector || xm->most == 0) {
        vfs_mount_error(mp, "sectors of %u bytes aren't for XTFS", sector);
        close_dev(xm);
        return EINVAL;
    }
    int id;
    if (vfs_scanopt(mp->mnt_optnew, "uid", "%d", &id) == 1) { xm->set_uid = true; xm->uid = (uid_t)id; }
    if (vfs_scanopt(mp->mnt_optnew, "gid", "%d", &id) == 1) { xm->set_gid = true; xm->gid = (gid_t)id; }
    const struct xtfs_io how = {.ctx = xm, .blocks = (uint64_t)xm->media / XTFS_BLOCK, .read = d_read, .write = d_write,
                                .flush = d_flush, .alloc = d_alloc, .release = d_release, .now = d_now};
    sx_xlock(&xm->lock);
    const int e = xtfs_mount(&how, ro ? XTFS_MOUNT_RO : 0, &xm->v);
    sx_xunlock(&xm->lock);
    if (e) {
        vfs_mount_error(mp, "%s", xtfs_error(e));
        close_dev(xm);
        return e == XTFS_ENOTXTFS || e == XTFS_EFEATURE ? EINVAL : xtfs_errno(e);
    }
    struct xtfs_volinfo i;
    xtfs_info(xm->v, &i);
    mp->mnt_data = xm;
    mp->mnt_stat.f_fsid.val[0] = dev2udev(dev);
    mp->mnt_stat.f_fsid.val[1] = mp->mnt_vfc->vfc_typenum;
    mp->mnt_stat.f_iosize = XTFS_BSIZE;                 /* (a file's bufobj takes it from here) */
    MNT_ILOCK(mp);
    mp->mnt_flag |= MNT_LOCAL | (i.read_only ? MNT_RDONLY : 0);
    mp->mnt_kern_flag |= MNTK_USES_BCACHE | MNTK_LOOKUP_SHARED | MNTK_EXTENDED_SHARED;
    MNT_IUNLOCK(mp);
    if (i.read_only) printf("xtfs: %s: read-only: %s\n", devtoname(dev), xtfs_error(i.read_only));
    taskqueue_enqueue_timeout(taskqueue_thread, &xm->look, hz);
    return 0;
}

static int vfs_xtfs_mount(struct mount *mp) {
    struct thread *td = curthread;
    struct nameidata nd;
    char *from;
    if (vfs_filteropt(mp->mnt_optnew, opts)) return EINVAL;
    if (mp->mnt_flag & MNT_UPDATE) {
        /* From read-only to writable and back: by an unmount, for now. */
        if (((mp->mnt_flag & MNT_RDONLY) != 0) != (vfs_flagopt(mp->mnt_optnew, "ro", NULL, 0) != 0)) {
            vfs_mount_error(mp, "unmount it first");
            return EOPNOTSUPP;
        }
        return 0;
    }
    if (vfs_getopt(mp->mnt_optnew, "from", (void **)&from, NULL)) return EINVAL;
    NDINIT(&nd, LOOKUP, FOLLOW | LOCKLEAF, UIO_SYSSPACE, from);
    int error = namei(&nd);
    if (error) return error;
    struct vnode *devvp = nd.ni_vp;
    NDFREE_PNBUF(&nd);
    if (!vn_isdisk_error(devvp, &error)) { vput(devvp); return error; }
    error = VOP_ACCESS(devvp, VREAD | (mp->mnt_flag & MNT_RDONLY ? 0 : VWRITE), td->td_ucred, td);
    if (error) error = priv_check(td, PRIV_VFS_MOUNT_PERM);
    if (error) { vput(devvp); return error; }
    error = mount_dev(devvp, mp);
    if (error) { vrele(devvp); return error; }
    vfs_mountedfrom(mp, from);
    return 0;
}

static int vfs_xtfs_unmount(struct mount *mp, int how) {
    struct xm *xm = XM(mp);
    const bool force = (how & MNT_FORCE) != 0;
    int error = vflush(mp, 0, force ? FORCECLOSE : 0, curthread);
    if (error) return error;
    error = xtfs_flush(mp);
    if (error && !force) return error;                  /* (the last changes aren't on it: -f gives them up) */
    if (error) printf("xtfs: %s: the last changes aren't on it\n", mp->mnt_stat.f_mntfromname);
    sx_xlock(&xm->lock);
    xtfs_abandon(xm->v);
    sx_xunlock(&xm->lock);
    struct vnode *odevvp = xm->odevvp;
    close_dev(xm);
    vrele(odevvp);
    mp->mnt_data = NULL;
    return 0;
}

static int vfs_xtfs_root(struct mount *mp, int flags, struct vnode **vpp) {
    struct xm *xm = XM(mp);
    sx_xlock(&xm->lock);
    xtfs_node *n = xtfs_root(xm->v);
    sx_xunlock(&xm->lock);
    return xtfs_vnode(mp, n, flags, vpp);
}

static int vfs_xtfs_statfs(struct mount *mp, struct statfs *s) {
    struct xm *xm = XM(mp);
    struct xtfs_volinfo i;
    sx_xlock(&xm->lock);
    xtfs_info(xm->v, &i);
    sx_xunlock(&xm->lock);
    s->f_bsize = XTFS_BLOCK;
    s->f_iosize = XTFS_BSIZE;
    s->f_blocks = i.total;
    s->f_bfree = i.free;
    s->f_bavail = (int64_t)i.free;
    s->f_files = 0;
    s->f_ffree = 0;
    s->f_namemax = XTFS_NAME_MAX;
    return 0;
}

/* (Mapped pages have been written by the caller, and no file has a buffer that waits.) */
static int vfs_xtfs_sync(struct mount *mp, int waitfor __unused) {
    return mp->mnt_flag & MNT_RDONLY ? 0 : xtfs_flush(mp);
}

static int vfs_xtfs_init(struct vfsconf *c __unused) {
    io_zone = pbuf_zsecond_create("xtfspbuf", nswbuf / 4);
    return 0;
}
static int vfs_xtfs_uninit(struct vfsconf *c __unused) {
    uma_zdestroy(io_zone);
    return 0;
}

static struct vfsops xtfs_vfsops = {
    .vfs_init = vfs_xtfs_init,
    .vfs_uninit = vfs_xtfs_uninit,
    .vfs_mount = vfs_xtfs_mount,
    .vfs_unmount = vfs_xtfs_unmount,
    .vfs_root = vfs_cache_root,
    .vfs_cachedroot = vfs_xtfs_root,
    .vfs_statfs = vfs_xtfs_statfs,
    .vfs_sync = vfs_xtfs_sync,
};
VFS_SET(xtfs_vfsops, xtfs, 0);
MODULE_VERSION(xtfs, 1);
