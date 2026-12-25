/* SPDX-License-Identifier: MIT
 * libxtfs's own: what's on the disk (xtfs.md) and what's kept in memory. */
#ifndef XTFS_INTERNAL_H
#define XTFS_INTERNAL_H

#include "xtfs.h"

#ifdef _KERNEL
#include <sys/systm.h>
#else
#include <stdbool.h>
#include <string.h>
#endif

/* ── On the disk ── */
enum {
    HEAD = 32,                              /* a checksummed block's header */
    BODY = 4096 - HEAD,
    PER_MAP = BODY * 8,                     /* blocks a bitmap block covers */
    PER_EXT = BODY / 16,                    /* extents in a block */
    INLINE = 4,                             /* and in an entry */
    ENTRY = 128,                            /* an entry without its name */
    DEEPEST = 256,                          /* directories in each other, that we make */
    DIR_BLOCKS = 1 << 24,
    EXT_LEVELS = 3
};
#define SB_AT(generation) (((generation) & 1) ? UINT64_C(1) : UINT64_C(2048))
#define MAP_AT UINT64_C(2049)
#define SMALLEST UINT64_C(8192)
#define LARGEST (UINT64_C(1) << 44)
#define MAX_SIZE (UINT64_C(1) << 56)        /* a file's */

static inline uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) | (uint32_t)get16(p + 2) << 16; }
static inline uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32; }
static inline void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static inline void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

uint32_t xtfs_crc(const uint8_t *block, unsigned field);    /* the CRC's own four bytes taken as 0 */
void xtfs_seal(uint8_t *block, const char magic[4]);        /* magic and CRC written */
bool xtfs_sealed(const uint8_t *block, const char magic[4]);
bool xtfs_name_ok(const uint8_t *name, size_t len);

/* ── In memory ── */

/* One bitmap block's worth. Of the four, only `used` is on the disk; the others are there while
 * anything's in them. A block may be taken if it's in none of the first three. */
struct map {
    uint8_t *used;
    uint8_t *held;      /* freed by the last commit: the state before has it */
    uint8_t *freed;     /* freed since: the last commit's state has it */
    uint8_t *fresh;     /* taken since the last commit: may be written over */
    uint32_t longest;   /* no free run in it is longer than this */
    uint8_t slot;       /* the current one */
    bool dirty;
};

struct ext { uint64_t at, start; uint32_t count; };   /* at: in the file; start 0: a hole */

struct dirblock {
    uint8_t *data;
    uint16_t room;                          /* no free place in it is longer */
    bool dirty;
};

struct name { uint32_t hash, block; uint16_t offset; };    /* offset 0: never used; 1: gone */

struct xtfs_node {
    xtfs_volume *v;
    xtfs_node *parent;            /* (a reference) NULL: the root, or a file that's gone */
    xtfs_node *next_id;           /* the same place in the table */
    xtfs_node *next_dirty;        /* (a reference held while it's in the list) */
    xtfs_node *next_orphan;
    xtfs_node *next_ready;        /* (while committing: its children are stored) */
    uint32_t kids;                /* (and how many aren't yet) */
    uint32_t refs;
    struct xtfs_attr a;
    uint8_t name[XTFS_NAME_MAX];
    uint8_t name_len;
    uint8_t levels, tops;         /* its extents, as the entry had them */
    bool loaded;                  /* the extents are read */
    bool in_dirty, ext_dirty, orphan;
    uint8_t top[INLINE * 16];
    uint32_t block;               /* where its entry is in the parent */
    uint32_t offset;
    struct ext *ext;
    uint32_t n_ext, cap_ext;
    uint64_t *index;              /* its extent blocks */
    uint32_t n_index, cap_index;
    uint64_t need;                /* blocks its commit takes, at most */
    /* A directory's. */
    struct dirblock *dir;
    uint32_t n_dir, cap_dir, dirty_dir;
    bool dir_loaded;
    struct name *names;           /* of a large one: where each is, by hash. NULL: looked for one by one */
    uint32_t cap_names, n_names;  /* a power of two; those not free, gone ones too */
};

enum { TABLE = 1024 };

struct xtfs_volume {
    struct xtfs_io io;
    uint64_t total, generation, next_id;
    uint64_t maps;                /* how many bitmap blocks */
    uint64_t free;                /* not in use */
    uint64_t usable;              /* and may be taken now */
    uint64_t need;                /* blocks a commit takes, at most */
    uint64_t reserve;
    uint64_t cursor;              /* where the next file goes */
    uint32_t features[3];
    uint8_t uuid[16];
    char name[65];
    int64_t made;
    struct map *map;
    xtfs_node *root, *dirty, *orphans;
    xtfs_node *table[TABLE];
    uint8_t *scratch;             /* a block */
    int failed;                   /* read-only since: why */
    bool read_only, was_cut, changed, no_map;
};

void *xtfs_new(xtfs_volume *v, size_t bytes);        /* zeroed */
void xtfs_del(xtfs_volume *v, void *p, size_t bytes);
int xtfs_fail(xtfs_volume *v, int why);
int xtfs_rd(xtfs_volume *v, uint64_t block, uint32_t count, void *to);
int xtfs_wr(xtfs_volume *v, uint64_t block, uint32_t count, const void *from);
bool xtfs_inside(const xtfs_volume *v, uint64_t start, uint64_t count);   /* a run of blocks a file may have */

/* map.c */
int xtfs_map_load(xtfs_volume *v, bool write);
void xtfs_map_drop(xtfs_volume *v);
int xtfs_take(xtfs_volume *v, uint64_t near, uint32_t want, uint64_t *start, uint32_t *got);
void xtfs_give(xtfs_volume *v, uint64_t start, uint64_t count);
void xtfs_orphan_blocks(xtfs_volume *v, uint64_t start, uint64_t count);
uint32_t xtfs_fresh_run(const xtfs_volume *v, uint64_t start, uint32_t count);
int xtfs_map_write(xtfs_volume *v, uint64_t generation);
void xtfs_map_committed(xtfs_volume *v);
bool xtfs_is_fixed(const xtfs_volume *v, uint64_t block);

/* node.c */
int xtfs_load_ext(xtfs_node *n);
int xtfs_splice_room(xtfs_node *n, uint64_t at);                          /* memory for the next: it can't fail then */
void xtfs_splice(xtfs_node *n, uint64_t at, uint32_t count, uint64_t start);
void xtfs_cut(xtfs_node *n, uint64_t at);                                 /* the extents from there on go */
void xtfs_map_at(const xtfs_node *n, uint64_t at, uint64_t *start, uint64_t *count);
void xtfs_need(xtfs_node *n);
void xtfs_touch(xtfs_node *n);
int xtfs_store_ext(xtfs_node *n);
int xtfs_writable(const xtfs_volume *v);
int xtfs_room(xtfs_node *n, xtfs_node *other, uint64_t blocks, bool deleting);
int xtfs_grow(xtfs_volume *v, void **p, uint32_t *cap, uint32_t want, size_t item);
void xtfs_detach(xtfs_node *n);                                           /* its entry's gone */
xtfs_node *xtfs_node_new(xtfs_volume *v);
void xtfs_node_kill(xtfs_node *n);
int xtfs_decode(xtfs_node *n, const uint8_t *e);
void xtfs_encode(const xtfs_node *n, uint8_t *e);
void xtfs_hash(xtfs_node *n);
int xtfs_commit_now(xtfs_volume *v);

/* dir.c */
int xtfs_load_dir(xtfs_node *n);
bool xtfs_find(xtfs_node *dir, const uint8_t *name, size_t len, uint32_t *block, uint32_t *offset);
int xtfs_store_dir(xtfs_node *n);
void xtfs_dir_dirty(xtfs_node *dir, uint32_t block);
int xtfs_entry_node(xtfs_node *dir, uint32_t block, uint32_t offset, xtfs_node **out);

#endif
