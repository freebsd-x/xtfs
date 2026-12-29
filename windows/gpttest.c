/* SPDX-License-Identifier: MIT
 * gpt.c by itself, for disks of many sizes. With a file and its sector size: the table is written
 * into that file, for another program to look at. */
#include "gpt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int done, bad;
#define CHECK(x) do { ++done; if (!(x)) { ++bad; printf("WRONG at line %d: %s\n", __LINE__, #x); } } while (0)

static uint8_t front[GPT_FRONT], back[GPT_BACK_MOST];
static uint64_t get(const uint8_t *p, int n) { uint64_t v = 0; while (n--) v = v << 8 | p[n]; return v; }

static void one(uint64_t bytes, uint32_t sector) {
    struct gpt g;
    uint8_t a[16], b[16];
    for (int k = 0; k < 16; ++k) { a[k] = (uint8_t)random(); b[k] = (uint8_t)random(); }
    if (gpt_plan(&g, bytes, sector)) { CHECK(bytes < 3 * (1 << 20) + sector); return; }
    gpt_make(&g, bytes, sector, a, b, front, back);
    const uint64_t n = bytes / sector, last = g.back / sector - 1;
    const uint8_t *h = front + sector, *h2 = back + GPT_ENTRIES, *e = front + 2 * sector;
    CHECK(g.start == 1 << 20 && !(g.bytes % (1 << 20)) && g.bytes);
    CHECK(g.start + g.bytes <= g.back && g.back - (g.start + g.bytes) < 1 << 20);
    CHECK(g.back + g.back_bytes == n * sector);
    CHECK(!memcmp(h, "EFI PART", 8) && !memcmp(h2, "EFI PART", 8));
    CHECK(get(h + 24, 8) == 1 && get(h + 32, 8) == n - 1 && get(h2 + 24, 8) == n - 1 && get(h2 + 32, 8) == 1);
    CHECK(get(h + 72, 8) == 2 && get(h2 + 72, 8) * sector == g.back);
    CHECK(get(h + 48, 8) == last && get(h2 + 48, 8) == last && get(h + 40, 8) * sector == 2 * sector + GPT_ENTRIES);
    CHECK(get(e + 32, 8) * sector == g.start && (get(e + 40, 8) + 1) * sector == g.start + g.bytes && get(e + 40, 8) <= last);
    CHECK(!memcmp(e, back, GPT_ENTRIES) && !memcmp(h + 56, h2 + 56, 16) && !memcmp(h + 88, h2 + 88, 4));
    CHECK(front[510] == 0x55 && front[511] == 0xAA && front[446 + 4] == 0xEE && get(front + 446 + 12, 4) == (n - 1 > 0xFFFFFFFF ? 0xFFFFFFFF : n - 1));
    for (uint32_t k = 2 * sector + GPT_ENTRIES; k < GPT_FRONT; ++k) if (front[k]) { CHECK(!"left over"); break; }
}

int main(int argc, char **argv) {
    if (argc == 3) {
        struct gpt g;
        const uint32_t sector = (uint32_t)atoi(argv[2]);
        FILE *f = fopen(argv[1], "r+b");
        if (!f || fseek(f, 0, SEEK_END)) return 1;
        const uint64_t bytes = (uint64_t)ftell(f);
        if (gpt_plan(&g, bytes, sector)) return 1;
        gpt_make(&g, bytes, sector, (const uint8_t *)"0123456789abcdef", (const uint8_t *)"fedcba9876543210", front, back);
        rewind(f);
        if (fwrite(front, GPT_FRONT, 1, f) != 1 || fseek(f, (long)g.back, SEEK_SET) || fwrite(back, g.back_bytes, 1, f) != 1) return 1;
        printf("%llu %llu\n", (unsigned long long)g.start, (unsigned long long)g.bytes);
        return fclose(f) != 0;
    }
    struct gpt g;
    CHECK(gpt_plan(&g, 1 << 30, 0) && gpt_plan(&g, 1 << 30, 520) && gpt_plan(&g, 1 << 30, 8192) && gpt_plan(&g, 0, 512) && gpt_plan(&g, 1 << 20, 512));
    one(15931539456, 512);                  /* a stick of 16 GB */
    one(8ull << 40, 512);
    srandom(1);
    for (int k = 0; k < 400; ++k) {
        const uint32_t sector = 512u << random() % 4;
        one(((uint64_t)random() << 14 ^ (uint64_t)random()) >> random() % 24, sector);
    }
    printf("%s: %d checks, %d wrong\n", bad ? "WRONG" : "gpt ok", done, bad);
    return bad != 0;
}
