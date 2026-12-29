/* SPDX-License-Identifier: MIT */
#include "gpt.h"
#include <string.h>

/* f355a792-b5bb-4611-9349-884e4cbbdacb (docs/xtfs.md), as a GPT has it: the first three parts turned round. */
static const uint8_t type[16] = {0x92, 0xa7, 0x55, 0xf3, 0xbb, 0xb5, 0x11, 0x46, 0x93, 0x49, 0x88, 0x4e, 0x4c, 0xbb, 0xda, 0xcb};

static void put32(uint8_t *p, uint32_t v) { for (int k = 0; k < 4; ++k) p[k] = (uint8_t)(v >> 8 * k); }
static void put64(uint8_t *p, uint64_t v) { for (int k = 0; k < 8; ++k) p[k] = (uint8_t)(v >> 8 * k); }

static uint32_t crc32(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

int gpt_plan(struct gpt *g, uint64_t disk_bytes, uint32_t sector) {
    if (sector < 512 || sector > 4096 || sector & (sector - 1)) return 1;
    disk_bytes -= disk_bytes % sector;
    if (disk_bytes < 3ull * GPT_FRONT) return 1;
    g->start = GPT_FRONT;
    g->back_bytes = GPT_ENTRIES + sector;
    g->back = disk_bytes - g->back_bytes;
    g->bytes = g->back / GPT_FRONT * GPT_FRONT - g->start;
    return 0;
}

static void header(uint8_t *h, uint64_t here, uint64_t other, uint64_t entries, uint64_t sectors, uint32_t sector, const uint8_t disk[16], uint32_t sum) {
    const uint32_t table = GPT_ENTRIES / sector;
    memcpy(h, "EFI PART", 8);
    put32(h + 8, 0x00010000);
    put32(h + 12, 92);
    put64(h + 24, here);
    put64(h + 32, other);
    put64(h + 40, 2 + table);               /* the first sector for partitions, and the last */
    put64(h + 48, sectors - 2 - table);
    memcpy(h + 56, disk, 16);
    put64(h + 72, entries);
    put32(h + 80, 128);
    put32(h + 84, 128);
    put32(h + 88, sum);
    put32(h + 16, crc32(h, 92));            /* (over itself with this as 0) */
}

static void random_id(uint8_t *to, const uint8_t from[16]) {
    memcpy(to, from, 16);
    to[7] = (uint8_t)((to[7] & 0x0f) | 0x40);
    to[8] = (uint8_t)((to[8] & 0x3f) | 0x80);
}

void gpt_make(const struct gpt *g, uint64_t disk_bytes, uint32_t sector, const uint8_t disk[16], const uint8_t part[16], uint8_t *front, uint8_t *back) {
    const uint64_t sectors = disk_bytes / sector, rest = sectors - 1;
    uint8_t id[16], *e = front + 2 * sector;
    memset(front, 0, GPT_FRONT);
    memset(back, 0, g->back_bytes);
    /* For who knows only the old kind of table: all of it is taken. */
    uint8_t *m = front + 446;
    m[2] = 2;
    m[4] = 0xEE;
    m[5] = m[6] = m[7] = 0xFF;
    put32(m + 8, 1);
    put32(m + 12, rest > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)rest);
    front[510] = 0x55;
    front[511] = 0xAA;
    memcpy(e, type, 16);
    random_id(e + 16, part);
    put64(e + 32, g->start / sector);
    put64(e + 40, (g->start + g->bytes) / sector - 1);
    for (int k = 0; k < 4; ++k) e[56 + 2 * k] = (uint8_t)"XTFS"[k];
    memcpy(back, e, GPT_ENTRIES);
    random_id(id, disk);
    const uint32_t sum = crc32(e, GPT_ENTRIES);
    header(front + sector, 1, sectors - 1, 2, sectors, sector, id, sum);
    header(back + GPT_ENTRIES, sectors - 1, 1, sectors - 1 - GPT_ENTRIES / sector, sectors, sector, id, sum);
}
