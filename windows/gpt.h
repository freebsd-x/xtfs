/* SPDX-License-Identifier: MIT
 * A partition table (GPT) with one partition of XTFS's own type: Windows gives that no letter, and
 * doesn't ask whether to format it. Nothing of Windows is in it (gpttest.c tests it). */
#ifndef XTFS_WINDOWS_GPT_H
#define XTFS_WINDOWS_GPT_H
#include <stdint.h>

enum { GPT_FRONT = 1 << 20, GPT_ENTRIES = 128 * 128, GPT_BACK_MOST = GPT_ENTRIES + 4096 };

struct gpt {
    uint64_t start, bytes;                  /* the partition's */
    uint64_t back;                          /* where the table's second copy goes, up to the disk's end */
    uint32_t back_bytes;
};

/* Where all of it goes on a disk so large; 0, or 1: it's too small, or its sectors aren't usual. */
int gpt_plan(struct gpt *g, uint64_t disk_bytes, uint32_t sector);
/* The disk's first GPT_FRONT bytes, and its last g->back_bytes. `disk`, `part`: random numbers, 16 bytes each. */
void gpt_make(const struct gpt *g, uint64_t disk_bytes, uint32_t sector, const uint8_t disk[16], const uint8_t part[16], uint8_t *front, uint8_t *back);
#endif
