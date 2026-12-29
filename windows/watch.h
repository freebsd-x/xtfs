/* SPDX-License-Identifier: MIT
 * Which XTFS volumes the service holds open as drives, and what's to be done when the disks
 * change. Nothing of Windows is in it: service.c does what's decided here (watchtest.c tests it). */
#ifndef XTFS_WINDOWS_WATCH_H
#define XTFS_WINDOWS_WATCH_H
#include <stdint.h>

enum { WATCH_MAX = 24, WATCH_TRIES = 3 };

struct watch_id { unsigned disk, partition; };       /* partition 0: the disk whole */

enum watch_state {
    WATCH_FREE,
    WATCH_OPEN,                             /* a program of ours serves it */
    WATCH_ENDED,                            /* the program ended, and nobody asked it to */
    WATCH_SHUT                              /* closed by the person, or it failed too often: left alone until it's pulled out */
};

struct watch_slot {
    enum watch_state state;
    struct watch_id id;
    int letter;                             /* 'D' to 'Z' */
    unsigned tries;
    int asked;                              /* to close */
    void *program, *stop;                   /* the starter's */
};

struct watch_ops {
    void *ctx;
    int (*start)(void *ctx, struct watch_slot *s);       /* 0: it runs; `program` and `stop` are set */
    void (*ask)(void *ctx, struct watch_slot *s);        /* to close: it ends by itself soon */
    void (*drop)(void *ctx, struct watch_slot *s);       /* it ended: `program` and `stop` aren't needed */
};

struct watch { struct watch_slot s[WATCH_MAX]; };

/* Whether a disk may hold a volume as a whole, going by where its partitions start: only if it
 * has none. For one that has none Windows makes one up, from the disk's very start: the same
 * space again, not a volume of its own (opened twice, each would write over the other). And
 * where there are real ones, what looks like a volume of the whole disk is left from before them. */
int watch_whole(const uint64_t *starts, unsigned n);

/* The XTFS volumes there are now, and the drive letters in use (bit 0: A). */
void watch_seen(struct watch *w, const struct watch_id *there, unsigned n, uint32_t letters, const struct watch_ops *o);
/* A slot's program ended. Look at the disks again afterwards (watch_seen). */
void watch_ended(struct watch *w, struct watch_slot *s, const struct watch_ops *o);
/* The person closes a drive, to pull the stick out. 0: there's no such drive of ours. */
int watch_close(struct watch *w, int letter, const struct watch_ops *o);
/* Those left alone are forgotten: looked at afresh at the next watch_seen (one was formatted). */
void watch_afresh(struct watch *w);
/* Every drive is asked to close (the service stops). How many were. */
unsigned watch_close_all(struct watch *w, const struct watch_ops *o);
#endif
