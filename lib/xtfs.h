/* SPDX-License-Identifier: MIT
 *
 * libxtfs: XTFS, the X Transfer File System (xtfs.md), without an operating system in it. What it needs of
 * one, reading and writing blocks, memory and the time, it's given in struct xtfs_io.
 *
 * Not safe for threads: one call at a time on a volume. Every call that can fail returns 0 (or
 * a count) or a negative XTFS_E number. */
#ifndef XTFS_H
#define XTFS_H

#ifdef _KERNEL
#include <sys/param.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

#define XTFS_BLOCK 4096u
#define XTFS_NAME_MAX 255u

enum {
    XTFS_EIO = -1,        /* the device said no */
    XTFS_ENOMEM = -2,
    XTFS_ECORRUPT = -3,   /* what's there isn't what should be */
    XTFS_ENOTXTFS = -4,   /* no XTFS volume here */
    XTFS_EFEATURE = -5,   /* a newer XTFS than this */
    XTFS_EROFS = -6,      /* read-only: asked for, or since an error */
    XTFS_ENOSPC = -7,
    XTFS_ENOENT = -8,
    XTFS_EEXIST = -9,
    XTFS_ENOTDIR = -10,
    XTFS_EISDIR = -11,
    XTFS_ENOTEMPTY = -12,
    XTFS_ENAME = -13,     /* a name XTFS doesn't allow, or too deep a folder */
    XTFS_EINVAL = -14,
    XTFS_EFBIG = -15
};

struct xtfs_io {
    void *ctx;
    uint64_t blocks;      /* the device's size, in blocks of 4096 bytes */
    int (*read)(void *ctx, uint64_t block, uint32_t count, void *to);          /* 0: done */
    int (*write)(void *ctx, uint64_t block, uint32_t count, const void *from);
    int (*flush)(void *ctx);                                                   /* the drive's cache too */
    void *(*alloc)(void *ctx, size_t bytes);                                   /* any contents; NULL: none */
    void (*release)(void *ctx, void *p, size_t bytes);
    int64_t (*now)(void *ctx);                                                 /* ns since 1970, UTC */
};

enum xtfs_kind { XTFS_FILE = 1, XTFS_DIR = 2 };
enum { XTFS_READONLY = 1, XTFS_HIDDEN = 2, XTFS_SYSTEM = 4 };                   /* flags */

struct xtfs_attr {
    uint64_t id, size, blocks;   /* blocks: those it takes on the volume, its extent blocks not counted */
    int64_t mtime, btime;
    uint32_t uid, gid, flags;
    uint16_t mode;               /* 0777 at most */
    uint8_t kind;
};

struct xtfs_volinfo {
    uint64_t total, free, generation;
    uint8_t uuid[16];
    char name[65];
    int read_only;               /* why it is, if it wasn't asked for: an XTFS_E number */
    int cut;                     /* it was cut while being written to, and has been tidied (or is to be) */
};

typedef struct xtfs_volume xtfs_volume;
typedef struct xtfs_node xtfs_node;

/* A new, empty volume over all of the device. */
struct xtfs_format {
    uint8_t uuid[16];
    const char *name;            /* 64 bytes of UTF-8 at most; may be NULL */
    uint32_t uid, gid;
    uint16_t mode;               /* the root directory's */
};
int xtfs_format(const struct xtfs_io *io, const struct xtfs_format *how);

enum { XTFS_MOUNT_RO = 1 };
int xtfs_mount(const struct xtfs_io *io, int flags, xtfs_volume **out);
/* Everything put back (nodes, directories read) is let go; what isn't committed is, first. The
 * volume is gone afterwards whatever this returns. */
int xtfs_unmount(xtfs_volume *v);
/* Without the last commit: for a device that's gone. */
void xtfs_abandon(xtfs_volume *v);
/* All that has changed is safe on the device once this returns 0. */
int xtfs_commit(xtfs_volume *v);
int xtfs_dirty(const xtfs_volume *v);
void xtfs_info(const xtfs_volume *v, struct xtfs_volinfo *out);
/* The volume's name from now on: 64 bytes of UTF-8 at most; NULL or "": none. On the device
 * at the next commit. */
int xtfs_set_name(xtfs_volume *v, const char *name);

/* Nodes: a file or directory in use. Each call that gives one gives a reference: xtfs_put it. A
 * file removed while in use can be read and written until the last is put. */
xtfs_node *xtfs_root(xtfs_volume *v);
xtfs_node *xtfs_ref(xtfs_node *n);
void xtfs_put(xtfs_node *n);
xtfs_node *xtfs_parent(xtfs_node *n);                                          /* the directory it is in; NULL: the root, or removed */
int xtfs_lookup(xtfs_node *dir, const char *name, size_t len, xtfs_node **out);
void xtfs_getattr(const xtfs_node *n, struct xtfs_attr *out);
enum { XTFS_SET_MODE = 1, XTFS_SET_OWNER = 2, XTFS_SET_TIME = 4, XTFS_SET_FLAGS = 8 };
int xtfs_setattr(xtfs_node *n, const struct xtfs_attr *a, unsigned which);

/* The next entry at or after `*where` (0 at first), which is moved past it. 1: there's one;
 * 0: no more. An entry keeps its place while it's there, whatever else comes and goes. */
struct xtfs_dirent {
    uint64_t id;
    uint8_t kind, name_len;
    char name[XTFS_NAME_MAX + 1];
};
int xtfs_readdir(xtfs_node *dir, uint64_t *where, struct xtfs_dirent *out);

int xtfs_create(xtfs_node *dir, const char *name, size_t len, enum xtfs_kind kind,
                uint16_t mode, uint32_t uid, uint32_t gid, xtfs_node **out);   /* out may be NULL */
int xtfs_remove(xtfs_node *dir, const char *name, size_t len);                 /* a file, or an empty directory */
/* What's at the new name goes, if it's of the same kind (a directory: if it's empty). */
int xtfs_rename(xtfs_node *from, const char *name, size_t len, xtfs_node *to, const char *as, size_t as_len);

int64_t xtfs_read(xtfs_node *n, uint64_t at, void *to, size_t len);            /* how much; 0 at the end */
int64_t xtfs_write(xtfs_node *n, uint64_t at, const void *from, size_t len);
int xtfs_truncate(xtfs_node *n, uint64_t size);

/* The whole volume looked over: every directory, extent and checksum, and the bitmap against
 * them. Each thing wrong is told to `say`. `fix`: the bitmap is put right (needs a mount to
 * write, or one that's read-only because of it). How many were wrong, or an error. */
int64_t xtfs_check(xtfs_volume *v, int fix, void (*say)(void *ctx, const char *what, uint64_t id), void *ctx);

const char *xtfs_error(int e);

#endif
