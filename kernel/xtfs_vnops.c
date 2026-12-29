/* SPDX-License-Identifier: MIT
 * xtfs.ko: files and directories.
 *
 * A file's contents are cached in buffers, which mapped pages share. What's written goes to the
 * library at once, so a buffer is never dirty, and a full volume says so to who writes. */
#include "xtfs_kern.h"
#include "xtfs_ioctl.h"
#include <sys/bio.h>
#include <sys/buf.h>
#include <sys/dirent.h>
#include <sys/fcntl.h>
#include <sys/namei.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/stat.h>
#include <sys/ucred.h>
#include <sys/uio.h>
#include <sys/unistd.h>
#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/vm_extern.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>
#include <vm/vnode_pager.h>

enum { FLAGS = UF_READONLY | UF_HIDDEN | UF_SYSTEM };

static struct xm *enter(struct vnode *vp) { struct xm *xm = XM(vp->v_mount); sx_xlock(&xm->lock); return xm; }
static void leave(struct xm *xm) { sx_xunlock(&xm->lock); }

static void attr(struct vnode *vp, struct xtfs_attr *a) {
    struct xm *xm = enter(vp);
    xtfs_getattr(XN(vp)->n, a);
    leave(xm);
    if (xm->set_uid) a->uid = xm->uid;
    if (xm->set_gid) a->gid = xm->gid;
}

static int may(struct vnode *vp, accmode_t mode, struct ucred *cred) {
    struct xtfs_attr a;
    if ((mode & VMODIFY_PERMS) && (vp->v_mount->mnt_flag & MNT_RDONLY)) return EROFS;
    attr(vp, &a);
    return vaccess(vp->v_type, a.mode, a.uid, a.gid, mode, cred);
}

static int xv_access(struct vop_access_args *ap) { return may(ap->a_vp, ap->a_accmode, ap->a_cred); }

static int xv_open(struct vop_open_args *ap) {
    struct xtfs_attr a;
    attr(ap->a_vp, &a);
    if (ap->a_vp->v_type == VREG) vnode_create_vobject(ap->a_vp, (off_t)a.size, ap->a_td);
    return 0;
}

static struct timespec when(int64_t ns) {
    struct timespec t = {.tv_sec = ns / 1000000000, .tv_nsec = ns % 1000000000};
    if (t.tv_nsec < 0) { t.tv_nsec += 1000000000; --t.tv_sec; }
    return t;
}

static int xv_getattr(struct vop_getattr_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct vattr *va = ap->a_vap;
    struct xtfs_attr a;
    attr(vp, &a);
    va->va_type = vp->v_type;
    va->va_mode = a.mode;
    va->va_nlink = XN(vp)->gone ? 0 : 1;
    va->va_uid = a.uid;
    va->va_gid = a.gid;
    va->va_fsid = vp->v_mount->mnt_stat.f_fsid.val[0];
    va->va_fileid = a.id;
    va->va_size = a.size;
    va->va_blocksize = XTFS_BSIZE;
    va->va_atime = va->va_mtime = va->va_ctime = when(a.mtime);
    va->va_birthtime = when(a.btime);
    va->va_gen = 0;
    va->va_flags = (a.flags & XTFS_READONLY ? UF_READONLY : 0) | (a.flags & XTFS_HIDDEN ? UF_HIDDEN : 0)
                 | (a.flags & XTFS_SYSTEM ? UF_SYSTEM : 0);
    va->va_rdev = NODEV;
    va->va_bytes = a.blocks * XTFS_BLOCK;
    va->va_filerev = 0;
    return 0;
}

/* ── Contents ── */

/* What's in the cache after the end of the file is zeros: it may be in the file soon. */
static int clear_tail(struct vnode *vp, uint64_t size) {
    const int on = (int)(size % XTFS_BSIZE);
    struct buf *bp;
    if (!on) return 0;
    const int error = bread(vp, (daddr_t)(size / XTFS_BSIZE), XTFS_BSIZE, NOCRED, &bp);
    if (error) return error;
    bzero(bp->b_data + on, XTFS_BSIZE - on);
    bqrelse(bp);
    return 0;
}

static int resize(struct vnode *vp, uint64_t size) {
    struct xtfs_attr a;
    int error;
    attr(vp, &a);
    if (size == a.size) return 0;
    if (size > a.size && (error = clear_tail(vp, a.size))) return error;
    struct xm *xm = enter(vp);
    error = xtfs_errno(xtfs_truncate(XN(vp)->n, size));
    leave(xm);
    if (error) return error;
    if (size > a.size) { vnode_pager_setsize(vp, (off_t)size); return 0; }
    error = vtruncbuf(vp, (off_t)size, XTFS_BSIZE);
    return error ? error : clear_tail(vp, size);
}

/* So much of the file, from the library: zeros after its end. */
static int fill(struct vnode *vp, uint64_t at, char *to, size_t len) {
    struct xtfs_attr a;
    struct xm *xm = enter(vp);
    int64_t n = xtfs_read(XN(vp)->n, at, to, len);
    xtfs_getattr(XN(vp)->n, &a);
    leave(xm);
    if (n < 0) return xtfs_errno((int)n);
    if ((size_t)n < len && at + (uint64_t)n < a.size) return EIO;       /* (short, but not for the file's end) */
    bzero(to + n, len - (size_t)n);
    return 0;
}

static int xv_read(struct vop_read_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct uio *uio = ap->a_uio;
    struct xtfs_attr a;
    struct buf *bp;
    int error = 0;
    if (vp->v_type != VREG) return vp->v_type == VDIR ? EISDIR : EINVAL;
    if (uio->uio_offset < 0) return EINVAL;
    attr(vp, &a);
    while (!error && uio->uio_resid > 0 && (uint64_t)uio->uio_offset < a.size) {
        const int on = (int)(uio->uio_offset % XTFS_BSIZE);
        const uint64_t left = MIN((uint64_t)uio->uio_resid, a.size - (uint64_t)uio->uio_offset);
        const int n = (int)MIN(left, (uint64_t)(XTFS_BSIZE - on));
        error = bread(vp, uio->uio_offset / XTFS_BSIZE, XTFS_BSIZE, NOCRED, &bp);
        if (error) break;
        error = vn_io_fault_uiomove(bp->b_data + on, n, uio);
        bqrelse(bp);
    }
    return error;
}

static int xv_write(struct vop_write_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct uio *uio = ap->a_uio;
    struct xtfs_attr a;
    struct buf *bp;
    ssize_t cut;
    if (vp->v_type != VREG) return vp->v_type == VDIR ? EISDIR : EINVAL;
    if (uio->uio_resid == 0) return 0;
    attr(vp, &a);
    if (ap->a_ioflag & IO_APPEND) uio->uio_offset = (off_t)a.size;
    if (uio->uio_offset < 0) return EINVAL;
    int error = vn_rlimit_fsizex(vp, uio, (off_t)1 << 56, &cut, uio->uio_td);
    if (error) { vn_rlimit_fsizex_res(uio, cut); return error; }
    const ssize_t resid = uio->uio_resid;
    uint64_t size = a.size;
    if ((uint64_t)uio->uio_offset > size) error = clear_tail(vp, size);
    while (!error && uio->uio_resid > 0) {
        const uint64_t at = (uint64_t)uio->uio_offset;
        const int on = (int)(at % XTFS_BSIZE);
        const int n = (int)MIN(uio->uio_resid, (ssize_t)(XTFS_BSIZE - on));
        const daddr_t block = (daddr_t)(at / XTFS_BSIZE);
        if (at + n > size) vnode_pager_setsize(vp, (off_t)(at + n));    /* (before there's a buffer) */
        if (on == 0 && (n == XTFS_BSIZE || at + n >= size)) {
            bp = getblk(vp, block, XTFS_BSIZE, 0, 0, 0);
            vfs_bio_clrbuf(bp);                         /* (nothing of another's is seen by a map) */
        } else if ((error = bread(vp, block, XTFS_BSIZE, ap->a_cred, &bp))) break;
        error = vn_io_fault_uiomove(bp->b_data + on, n, uio);
        const int have = (int)((uint64_t)uio->uio_offset - at);         /* (some, if it failed) */
        int64_t wrote = 0;
        if (have) {
            struct xm *xm = enter(vp);
            wrote = xtfs_write(XN(vp)->n, at, bp->b_data + on, (size_t)have);
            leave(xm);
            if (wrote < have) {
                if (!error) error = wrote < 0 ? xtfs_errno((int)wrote) : ENOSPC;
                if (wrote < 0) wrote = 0;
                uio->uio_offset -= have - wrote;
                uio->uio_resid += have - wrote;
            }
        }
        if (at + (uint64_t)wrote > size && wrote) size = at + (uint64_t)wrote;
        /* What wasn't written is put back as the file has it. (Not a mapped page: that stays changed,
         * and is written another time.) */
        if (error && uio->uio_segflg != UIO_NOCOPY
            && fill(vp, at + (uint64_t)wrote, bp->b_data + on + wrote, (size_t)(n - wrote)) != 0) {
            bp->b_flags |= B_INVAL | B_RELBUF | B_NOCACHE;
            brelse(bp);
        } else {
            bp->b_flags |= B_CACHE;
            bqrelse(bp);
        }
    }
    if (error) {
        vnode_pager_setsize(vp, (off_t)size);
        if (ap->a_ioflag & IO_UNIT) {                   /* all of it or nothing */
            if (size > a.size) (void)resize(vp, a.size);
            uio->uio_offset -= resid - uio->uio_resid;
            uio->uio_resid = resid;
        }
    } else if (ap->a_ioflag & IO_SYNC) error = xtfs_flush(vp->v_mount);
    vn_rlimit_fsizex_res(uio, cut);
    return error;
}

static int xv_strategy(struct vop_strategy_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct buf *bp = ap->a_bp;
    /* (No buffer is dirty, so none is written.) */
    const int error = bp->b_iocmd != BIO_READ ? EIO
                    : fill(vp, (uint64_t)bp->b_lblkno * XTFS_BSIZE, bp->b_data, (size_t)bp->b_bcount);
    bp->b_resid = 0;
    if (error) {
        bp->b_error = error;
        bp->b_ioflags |= BIO_ERROR;
        bp->b_resid = bp->b_bcount;
    }
    bufdone(bp);
    return 0;
}

static daddr_t block_of(struct vnode *vp __unused, vm_ooffset_t off) { return off / XTFS_BSIZE; }
static int size_of(struct vnode *vp __unused, daddr_t b __unused, long *size) { *size = XTFS_BSIZE; return 0; }
static int xv_getpages(struct vop_getpages_args *ap) {
    return vfs_bio_getpages(ap->a_vp, ap->a_m, ap->a_count, ap->a_rbehind, ap->a_rahead, block_of, size_of);
}

/* Pages changed through a map. They're clean once the library has them: nobody else says so, as no
 * buffer is written. (They're busy, and can't be changed meanwhile.) */
static int xv_putpages(struct vop_putpages_args *ap) {
    struct vnode *vp = ap->a_vp;
    const int pages = (int)OFF_TO_IDX(ap->a_count);
    const off_t at = IDX_TO_OFF(ap->a_m[0]->pindex);
    struct xtfs_attr a;
    attr(vp, &a);
    const off_t left = (off_t)a.size > at ? (off_t)a.size - at : 0;
    const ssize_t len = (ssize_t)MIN((off_t)ap->a_count, left);
    for (int i = 0; i < pages; ++i) ap->a_rtvals[i] = IDX_TO_OFF(i) < len ? VM_PAGER_ERROR : VM_PAGER_BAD;
    if (len == 0) return ap->a_rtvals[0];
    struct iovec iov = {.iov_base = unmapped_buf, .iov_len = (size_t)len};
    struct uio uio = {.uio_iov = &iov, .uio_iovcnt = 1, .uio_offset = at, .uio_resid = len,
                      .uio_segflg = UIO_NOCOPY, .uio_rw = UIO_WRITE, .uio_td = curthread};
    const int error = VOP_WRITE(vp, &uio, vnode_pager_putpages_ioflags(ap->a_sync), curthread->td_ucred);
    const ssize_t done = len - uio.uio_resid;
    for (int i = 0; i < pages && IDX_TO_OFF(i) < done; ++i)
        if (done == len || IDX_TO_OFF(i + 1) <= done) {
            vm_page_undirty(ap->a_m[i]);
            ap->a_rtvals[i] = VM_PAGER_OK;
        }
    if (error) printf("xtfs: a mapped page of file %ju isn't written: error %d\n", (uintmax_t)a.id, error);
    return ap->a_rtvals[0];
}

static int xv_fsync(struct vop_fsync_args *ap) {
    return ap->a_waitfor == MNT_WAIT ? xtfs_flush(ap->a_vp->v_mount) : 0;
}
static int xv_fdatasync(struct vop_fdatasync_args *ap) { return xtfs_flush(ap->a_vp->v_mount); }

/* The volume's name, asked of its top folder (which isn't locked here). */
static int xv_ioctl(struct vop_ioctl_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct xtfs_volname *name = ap->a_data;
    struct xtfs_volinfo i;
    struct mount *mp;
    struct xm *xm;
    int error;
    if (ap->a_command != XTFSIOC_GETNAME && ap->a_command != XTFSIOC_SETNAME) return ENOTTY;
    if (ap->a_command == XTFSIOC_GETNAME) {
        if (vn_lock(vp, LK_SHARED)) return EBADF;               /* (unmounted meanwhile) */
        error = vp->v_vflag & VV_ROOT ? 0 : ENOTTY;
        if (!error) {
            xm = enter(vp);
            xtfs_info(xm->v, &i);
            leave(xm);
            bzero(name, sizeof *name);
            strlcpy(name->name, i.name, sizeof name->name);
        }
        VOP_UNLOCK(vp);
        return error;
    }
    if (strnlen(name->name, sizeof name->name) == sizeof name->name) return EINVAL;
    error = vn_start_write(vp, &mp, V_WAIT | V_PCATCH);
    if (error) return error;
    if (vn_lock(vp, LK_EXCLUSIVE)) { vn_finished_write(mp); return EBADF; }
    error = vp->v_vflag & VV_ROOT ? may(vp, VADMIN, ap->a_cred) : ENOTTY;
    if (!error) {
        xm = enter(vp);
        int e = xtfs_set_name(xm->v, name->name);
        if (!e) e = xtfs_commit(xm->v);
        leave(xm);
        error = xtfs_errno(e);
    }
    VOP_UNLOCK(vp);
    vn_finished_write(mp);
    return error;
}

static int xv_setattr(struct vop_setattr_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct vattr *va = ap->a_vap;
    struct ucred *cred = ap->a_cred;
    struct xtfs_attr a;
    unsigned which = 0;
    int error;
    if (va->va_type != VNON || va->va_nlink != (nlink_t)VNOVAL || va->va_fsid != (dev_t)VNOVAL
        || va->va_fileid != (ino_t)VNOVAL || va->va_blocksize != VNOVAL || va->va_rdev != (dev_t)VNOVAL
        || (int)va->va_bytes != VNOVAL || va->va_gen != VNOVAL) return EINVAL;
    if (vp->v_mount->mnt_flag & MNT_RDONLY) {
        if (va->va_flags != VNOVAL || va->va_uid != (uid_t)VNOVAL || va->va_gid != (gid_t)VNOVAL || va->va_mode != (mode_t)VNOVAL
            || va->va_mtime.tv_sec != VNOVAL || va->va_atime.tv_sec != VNOVAL || (vp->v_type == VREG && va->va_size != VNOVAL))
            return EROFS;
        return 0;
    }
    struct xm *xm = XM(vp->v_mount);
    attr(vp, &a);
    if (va->va_flags != VNOVAL) {
        if (va->va_flags & ~(u_long)(FLAGS | UF_ARCHIVE)) return EOPNOTSUPP;
        if ((error = VOP_ACCESS(vp, VADMIN, cred, curthread))) return error;
        a.flags = (va->va_flags & UF_READONLY ? XTFS_READONLY : 0) | (va->va_flags & UF_HIDDEN ? XTFS_HIDDEN : 0)
                | (va->va_flags & UF_SYSTEM ? XTFS_SYSTEM : 0);
        which |= XTFS_SET_FLAGS;
    }
    if (va->va_uid != (uid_t)VNOVAL || va->va_gid != (gid_t)VNOVAL) {
        const uid_t uid = va->va_uid == (uid_t)VNOVAL ? a.uid : va->va_uid;
        const gid_t gid = va->va_gid == (gid_t)VNOVAL ? a.gid : va->va_gid;
        if ((error = VOP_ACCESS(vp, VADMIN, cred, curthread))) return error;
        if ((uid != a.uid || (gid != a.gid && !groupmember(gid, cred))) && (error = priv_check_cred(cred, PRIV_VFS_CHOWN))) return error;
        if ((uid != a.uid || gid != a.gid) && (xm->set_uid || xm->set_gid)) return EPERM;   /* (said to be somebody's) */
        if (uid != a.uid || gid != a.gid) which |= XTFS_SET_OWNER;
        a.uid = uid;
        a.gid = gid;
    }
    if (va->va_size != VNOVAL) {
        if (vp->v_type == VDIR) return EISDIR;
        if (vp->v_type == VREG) {
            if ((error = vn_rlimit_trunc(va->va_size, curthread))) return error;
            if ((error = resize(vp, va->va_size))) return error;
        }
    }
    if (va->va_mtime.tv_sec != VNOVAL || va->va_atime.tv_sec != VNOVAL) {
        if ((error = vn_utimes_perm(vp, va, cred, curthread))) return error;
        if (va->va_mtime.tv_sec != VNOVAL) {            /* (the last use isn't kept) */
            if (va->va_mtime.tv_sec > INT64_MAX / 1000000000 || va->va_mtime.tv_sec < INT64_MIN / 1000000000 + 1) return EINVAL;
            a.mtime = (int64_t)va->va_mtime.tv_sec * 1000000000 + va->va_mtime.tv_nsec;
            which |= XTFS_SET_TIME;
        }
    }
    if (va->va_mode != (mode_t)VNOVAL) {
        if ((error = VOP_ACCESS(vp, VADMIN, cred, curthread))) return error;
        a.mode = va->va_mode & 0777;                    /* (no set-user-id, set-group-id or sticky bit) */
        which |= XTFS_SET_MODE;
    }
    if (!which) return 0;
    (void)enter(vp);
    error = xtfs_errno(xtfs_setattr(XN(vp)->n, &a, which));
    leave(xm);
    return error;
}

/* ── Directories ── */

static bool dot(const struct componentname *c) { return c->cn_namelen == 1 && c->cn_nameptr[0] == '.'; }

/* The node of a name (a reference). */
static int look(struct vnode *dvp, const struct componentname *c, xtfs_node **n) {
    struct xm *xm = enter(dvp);
    const int e = xtfs_lookup(XN(dvp)->n, c->cn_nameptr, (size_t)c->cn_namelen, n);
    leave(xm);
    return xtfs_errno(e);
}

/* The directory a directory is in: as vn_vget_ino does it, dvp let go meanwhile. The mount is held
 * all that time, and nothing of the volume is kept past it: a stick pulled out is unmounted under
 * whoever waits here, and its volume freed. */
static int above(struct vnode *dvp, int lkflags, struct vnode **vpp) {
    struct mount *mp = dvp->v_mount;
    const int how = VOP_ISLOCKED(dvp);
    int error;
    if (vfs_busy(mp, MBF_NOWAIT) != 0) {
        vfs_ref(mp);
        VOP_UNLOCK(dvp);
        error = vfs_busy(mp, 0);
        vn_lock(dvp, how | LK_RETRY);
        vfs_rel(mp);
        if (error) return ENOENT;
        if (VN_IS_DOOMED(dvp)) { vfs_unbusy(mp); return ENOENT; }
    }
    struct xm *xm = enter(dvp);
    xtfs_node *p = xtfs_parent(XN(dvp)->n);
    leave(xm);
    VOP_UNLOCK(dvp);
    error = p ? xtfs_vnode(mp, p, lkflags, vpp) : ENOENT;
    vfs_unbusy(mp);
    if (error || *vpp != dvp) vn_lock(dvp, how | LK_RETRY);
    if (VN_IS_DOOMED(dvp)) {
        if (!error) { if (*vpp == dvp) vunref(dvp); else vput(*vpp); }
        *vpp = NULL;
        return ENOENT;
    }
    return error;
}

static int xv_lookup(struct vop_cachedlookup_args *ap) {
    struct vnode *dvp = ap->a_dvp;
    struct componentname *c = ap->a_cnp;
    const bool last = (c->cn_flags & ISLASTCN) != 0;
    xtfs_node *n;
    int error;
    *ap->a_vpp = NULL;
    if (dot(c)) {
        if (last && c->cn_nameiop == RENAME) return EISDIR;
        VREF(dvp);
        *ap->a_vpp = dvp;
        return 0;
    }
    if (c->cn_flags & ISDOTDOT) {
        error = above(dvp, c->cn_lkflags, ap->a_vpp);
        if (!error && (c->cn_flags & MAKEENTRY)) cache_enter(dvp, *ap->a_vpp, c);
        return error;
    }
    if (c->cn_namelen > XTFS_NAME_MAX) return ENAMETOOLONG;
    error = look(dvp, c, &n);
    if (error == ENOENT) {
        if (last && (c->cn_nameiop == CREATE || c->cn_nameiop == RENAME)) {
            error = VOP_ACCESS(dvp, VWRITE, c->cn_cred, curthread);
            return error ? error : EJUSTRETURN;
        }
        if (c->cn_flags & MAKEENTRY) cache_enter(dvp, NULL, c);
        return ENOENT;
    }
    if (error) return error;
    if (last && (c->cn_nameiop == DELETE || c->cn_nameiop == RENAME) && (error = VOP_ACCESS(dvp, VWRITE, c->cn_cred, curthread))) {
        struct xm *xm = enter(dvp);
        xtfs_put(n);
        leave(xm);
        return error;
    }
    error = xtfs_vnode(dvp->v_mount, n, c->cn_lkflags, ap->a_vpp);
    if (!error && (c->cn_flags & MAKEENTRY)) cache_enter(dvp, *ap->a_vpp, c);
    return error;
}

static int make(struct vnode *dvp, struct vnode **vpp, struct componentname *c, struct vattr *va, enum xtfs_kind kind) {
    struct xtfs_attr d;
    xtfs_node *n;
    struct xm *xm = enter(dvp);
    xtfs_getattr(XN(dvp)->n, &d);
    const int e = xtfs_create(XN(dvp)->n, c->cn_nameptr, (size_t)c->cn_namelen, kind, va->va_mode & 0777,
                              c->cn_cred->cr_uid, d.gid, &n);
    leave(xm);
    if (e) return xtfs_errno(e);
    const int error = xtfs_vnode(dvp->v_mount, n, LK_EXCLUSIVE, vpp);
    if (!error && (c->cn_flags & MAKEENTRY)) cache_enter(dvp, *vpp, c);
    return error;
}

static int xv_create(struct vop_create_args *ap) {
    if (ap->a_vap->va_type != VREG) return EOPNOTSUPP;
    return make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, XTFS_FILE);
}
static int xv_mkdir(struct vop_mkdir_args *ap) { return make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, XTFS_DIR); }

static int take_away(struct vnode *dvp, struct vnode *vp, struct componentname *c) {
    struct xm *xm = enter(dvp);
    const int e = xtfs_remove(XN(dvp)->n, c->cn_nameptr, (size_t)c->cn_namelen);
    leave(xm);
    if (!e) XN(vp)->gone = true;
    return xtfs_errno(e);
}

static int xv_remove(struct vop_remove_args *ap) {
    if (ap->a_vp->v_type == VDIR) return EPERM;
    return take_away(ap->a_dvp, ap->a_vp, ap->a_cnp);
}
static int xv_rmdir(struct vop_rmdir_args *ap) {
    const int error = take_away(ap->a_dvp, ap->a_vp, ap->a_cnp);
    if (!error) cache_vop_rmdir(ap->a_dvp, ap->a_vp);
    return error;
}

/* Both directories locked, and what's at both names now (as in tmpfs). If it fails, all four have
 * been let go. */
static int relock(struct vnode *fdvp, struct vnode **fvpp, struct vnode *tdvp, struct vnode **tvpp,
                  struct componentname *f, struct componentname *t) {
    struct mount *mp = fdvp->v_mount;
    struct vnode *vp;
    xtfs_node *n;
    int error;
    VOP_UNLOCK(tdvp);
    if (*tvpp && *tvpp != tdvp) VOP_UNLOCK(*tvpp);
again:
    if ((error = vn_lock(fdvp, LK_EXCLUSIVE))) goto out;
    if (vn_lock(tdvp, LK_EXCLUSIVE | LK_NOWAIT) != 0) {
        VOP_UNLOCK(fdvp);
        if ((error = vn_lock(tdvp, LK_EXCLUSIVE))) goto out;
        VOP_UNLOCK(tdvp);
        goto again;
    }
    error = f->cn_flags & ISDOTDOT || dot(f) ? EINVAL : look(fdvp, f, &n);
    if (error) goto unlock;
    error = xtfs_vnode(mp, n, LK_EXCLUSIVE | LK_NOWAIT, &vp);
    if (error) {
        VOP_UNLOCK(fdvp);
        VOP_UNLOCK(tdvp);
        if (error != EBUSY) goto out;
        /* Waited for, with nothing else locked. */
        if ((error = look(fdvp, f, &n)) || (error = xtfs_vnode(mp, n, LK_EXCLUSIVE, &vp))) goto out;
        VOP_UNLOCK(vp);
        if (vp == tdvp) { vrele(vp); error = EINVAL; goto out; }
        vrele(*fvpp);
        *fvpp = vp;
        goto again;
    }
    VOP_UNLOCK(vp);
    vrele(*fvpp);
    *fvpp = vp;
    if (*tvpp) { vrele(*tvpp); *tvpp = NULL; }
    error = look(tdvp, t, &n);
    if (error == ENOENT) return 0;
    if (error) goto unlock;
    error = xtfs_vnode(mp, n, LK_EXCLUSIVE | LK_NOWAIT, &vp);
    if (!error) { *tvpp = vp; return 0; }
    VOP_UNLOCK(fdvp);
    VOP_UNLOCK(tdvp);
    if (error != EBUSY) goto out;
    if ((error = look(tdvp, t, &n))) { if (error == ENOENT) goto again; goto out; }
    if ((error = xtfs_vnode(mp, n, LK_EXCLUSIVE, &vp))) goto out;
    VOP_UNLOCK(vp);
    if (vp == fdvp) { vrele(vp); error = ENOTEMPTY; goto out; }     /* (it has what's to be moved in it) */
    *tvpp = vp;
    goto again;
unlock:
    VOP_UNLOCK(fdvp);
    VOP_UNLOCK(tdvp);
out:
    vrele(fdvp);
    vrele(*fvpp);
    vrele(tdvp);
    if (*tvpp) vrele(*tvpp);
    return error;
}

static int rename_held(struct vop_rename_args *ap) {
    struct vnode *fdvp = ap->a_fdvp, *fvp = ap->a_fvp, *tdvp = ap->a_tdvp, *tvp = ap->a_tvp;
    struct componentname *f = ap->a_fcnp, *t = ap->a_tcnp;
    bool locked = false;
    xtfs_node *n;
    int error = 0;
    if (fvp->v_mount != tdvp->v_mount || (tvp && fvp->v_mount != tvp->v_mount)) { error = EXDEV; goto out; }
    if (ap->a_flags & ~AT_RENAME_NOREPLACE) { error = EOPNOTSUPP; goto out; }
    if (fvp == tvp) goto out;
    if (fdvp != tdvp && fdvp != tvp) {
        if (vn_lock(fdvp, LK_EXCLUSIVE | LK_NOWAIT) != 0) {
            if ((error = relock(fdvp, &fvp, tdvp, &tvp, f, t))) return error;
            locked = true;
            if (tvp && (ap->a_flags & AT_RENAME_NOREPLACE)) { error = EEXIST; goto out; }
            if (fvp == tvp) goto out;
        }
        locked = true;
    }
    if (f->cn_flags & ISDOTDOT || t->cn_flags & ISDOTDOT || dot(f) || dot(t)) { error = EINVAL; goto out; }
    /* A directory that goes elsewhere has its ".." changed. */
    if (fvp->v_type == VDIR && fdvp != tdvp && (error = may(fvp, VWRITE, t->cn_cred))) goto out;
    /* Is it still what was found? (fdvp wasn't locked for a while.) */
    if ((error = look(fdvp, f, &n))) goto out;
    struct xm *xm = enter(fdvp);
    struct xtfs_attr a;
    xtfs_getattr(n, &a);
    xtfs_put(n);
    leave(xm);
    if (VN_IS_DOOMED(fvp) || a.id != XN(fvp)->id) { error = ENOENT; goto out; }
    if (tvp) vn_seqc_write_begin(tvp);
    vn_seqc_write_begin(tdvp);
    vn_seqc_write_begin(fvp);
    vn_seqc_write_begin(fdvp);
    (void)enter(fdvp);
    error = xtfs_errno(xtfs_rename(XN(fdvp)->n, f->cn_nameptr, (size_t)f->cn_namelen,
                                   XN(tdvp)->n, t->cn_nameptr, (size_t)t->cn_namelen));
    leave(xm);
    if (!error) {
        if (tvp) XN(tvp)->gone = true;
        cache_vop_rename(fdvp, fvp, tdvp, tvp, f, t);
    }
    if (tvp) vn_seqc_write_end(tvp);
    vn_seqc_write_end(tdvp);
    vn_seqc_write_end(fvp);
    vn_seqc_write_end(fdvp);
out:
    if (locked) VOP_UNLOCK(fdvp);
    if (tdvp == tvp) vrele(tdvp); else vput(tdvp);
    if (tvp) vput(tvp);
    vrele(fdvp);
    vrele(fvp);
    return error;
}

/* Only tdvp and tvp are locked: the mount is held, or a stick pulled out would be unmounted, and the
 * others' own parts freed, while they're looked at. Being unmounted now, it's tried again: it may
 * stay (files are in use), or be gone then. */
static int xv_rename(struct vop_rename_args *ap) {
    struct vnode *fdvp = ap->a_fdvp, *fvp = ap->a_fvp, *tdvp = ap->a_tdvp, *tvp = ap->a_tvp;
    struct mount *mp = tdvp->v_mount;
    if (vfs_busy(mp, MBF_NOWAIT) == 0) {
        const int error = rename_held(ap);
        vfs_unbusy(mp);
        return error;
    }
    if (tdvp == tvp) vrele(tdvp); else vput(tdvp);
    if (tvp) vput(tvp);
    vrele(fdvp);
    vrele(fvp);
    pause("xtfsren", MAX(hz / 50, 1));
    return ERELOOKUP;
}

/* Offsets: 0 is ".", 1 "..", the rest the library's (32 at least). */
static int xv_readdir(struct vop_readdir_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct uio *uio = ap->a_uio;
    struct xtfs_dirent *e;
    struct dirent *d;
    int error = 0, end = 0;
    bool some = false;
    if (vp->v_type != VDIR) return ENOTDIR;
    if (ap->a_ncookies) return EOPNOTSUPP;              /* (NFS: not yet) */
    if (uio->uio_offset < 0) return EINVAL;
    e = malloc(sizeof *e, M_XTFS, M_WAITOK);
    d = malloc(sizeof *d, M_XTFS, M_WAITOK);
    while (!error && !end) {
        uint64_t next = (uint64_t)uio->uio_offset;
        bzero(d, sizeof *d);
        if (next < 2) {
            struct xm *xm = enter(vp);
            struct xtfs_attr a;
            xtfs_node *p = next ? xtfs_parent(XN(vp)->n) : NULL;
            xtfs_getattr(p ? p : XN(vp)->n, &a);
            if (p) xtfs_put(p);
            leave(xm);
            d->d_fileno = a.id;
            d->d_type = DT_DIR;
            d->d_namlen = (uint16_t)(next + 1);
            d->d_name[0] = d->d_name[1] = '.';
            ++next;
        } else {
            if (next == 2) next = 0;
            struct xm *xm = enter(vp);
            const int is = xtfs_readdir(XN(vp)->n, &next, e);
            leave(xm);
            if (is < 0) { error = xtfs_errno(is); break; }
            if (is == 0) { end = 1; break; }
            d->d_fileno = e->id;
            d->d_type = e->kind == XTFS_DIR ? DT_DIR : DT_REG;
            d->d_namlen = e->name_len;
            memcpy(d->d_name, e->name, e->name_len);
        }
        d->d_off = (off_t)next;
        d->d_reclen = GENERIC_DIRSIZ(d);
        dirent_terminate(d);
        if (d->d_reclen > uio->uio_resid) { if (!some) error = EINVAL; break; }
        error = uiomove(d, d->d_reclen, uio);
        uio->uio_offset = (off_t)next;
        some = true;
    }
    free(d, M_XTFS);
    free(e, M_XTFS);
    if (ap->a_eofflag) *ap->a_eofflag = end;
    return error;
}

/* ── The vnode itself ── */

static int xv_inactive(struct vop_inactive_args *ap) {
    if (XN(ap->a_vp)->gone) vrecycle(ap->a_vp);         /* (its blocks are free then) */
    return 0;
}

static int xv_reclaim(struct vop_reclaim_args *ap) {
    struct vnode *vp = ap->a_vp;
    struct xn *x = XN(vp);
    vfs_hash_remove(vp);
    vp->v_data = NULL;
    struct xm *xm = enter(vp);
    xtfs_put(x->n);
    leave(xm);
    free(x, M_XTFS);
    return 0;
}

static int xv_print(struct vop_print_args *ap) {
    printf("\txtfs: id %ju%s\n", (uintmax_t)XN(ap->a_vp)->id, XN(ap->a_vp)->gone ? ", removed" : "");
    return 0;
}

static int xv_pathconf(struct vop_pathconf_args *ap) {
    switch (ap->a_name) {
    case _PC_FILESIZEBITS: *ap->a_retval = 57; return 0;
    case _PC_LINK_MAX: case _PC_CHOWN_RESTRICTED: case _PC_NO_TRUNC: case _PC_HAS_HIDDENSYSTEM: *ap->a_retval = 1; return 0;
    case _PC_NAME_MAX: *ap->a_retval = XTFS_NAME_MAX; return 0;
    default: return vop_stdpathconf(ap);
    }
}

struct vop_vector xtfs_vnodeops = {
    .vop_default = &default_vnodeops,
    .vop_access = xv_access,
    .vop_cachedlookup = xv_lookup,
    .vop_create = xv_create,
    .vop_fdatasync = xv_fdatasync,
    .vop_fsync = xv_fsync,
    .vop_getattr = xv_getattr,
    .vop_getpages = xv_getpages,
    .vop_inactive = xv_inactive,
    .vop_ioctl = xv_ioctl,
    .vop_lookup = vfs_cache_lookup,
    .vop_mkdir = xv_mkdir,
    .vop_open = xv_open,
    .vop_pathconf = xv_pathconf,
    .vop_print = xv_print,
    .vop_putpages = xv_putpages,
    .vop_read = xv_read,
    .vop_readdir = xv_readdir,
    .vop_reclaim = xv_reclaim,
    .vop_remove = xv_remove,
    .vop_rename = xv_rename,
    .vop_rmdir = xv_rmdir,
    .vop_setattr = xv_setattr,
    .vop_strategy = xv_strategy,
    .vop_write = xv_write,
};
VFS_VOP_VECTOR_REGISTER(xtfs_vnodeops);
