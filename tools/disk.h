/* SPDX-License-Identifier: MIT
 * A device or an image file, for libxtfs. */
#ifndef XTFS_DISK_H
#define XTFS_DISK_H
#include "../lib/xtfs.h"
struct disk { int fd; int is_device; uint64_t bytes; const char *path; };
/* Says what's wrong and ends the program if it can't be opened. */
void disk_open(struct disk *d, struct xtfs_io *io, const char *path, int write);
#endif
