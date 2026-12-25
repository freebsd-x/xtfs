/* SPDX-License-Identifier: MIT
 * XTFS's names as Windows has them (docs/xtfs.md, 5): any case finds a file, and what Windows
 * doesn't allow in a name is shown by a stand-in. No Windows in here, so it's tested anywhere.
 *
 * - `" * : < > ? \ |`, the characters 1 to 31, and a space or dot at the end are shown as
 *   U+F000 + the character, as Cygwin and WSL do. A name made with those has the real ones.
 * - Of names that differ only in case, the oldest (the lowest id) is shown as it is, and the
 *   others as `name {id}.ext`, the id in hexadecimal. On the volume nothing's changed. */
#ifndef XTFS_WINDOWS_NAMES_H
#define XTFS_WINDOWS_NAMES_H
#include "../lib/xtfs.h"

#define WN_MAX 255u                         /* UTF-16 units in a name */

struct wn_entry {
    struct wn_entry *next;
    uint64_t id;
    uint32_t hash;
    uint8_t kind, len;
    char name[];                            /* as it is on the volume; ended by 0 */
};
struct wn_dir;                              /* a directory's names, read once and kept up to date */
struct wn {
    uint16_t (*upper)(uint16_t c);          /* as the system does it */
    struct wn_dir *first;                   /* the last used first */
    unsigned count;
};

/* The directory's names. It's good until the next wn_open, wn_forget or wn_end. */
int wn_open(struct wn *w, xtfs_node *dir, struct wn_dir **out);
void wn_forget(struct wn *w, uint64_t dir_id);                                /* it's removed */
void wn_end(struct wn *w);

const struct wn_entry *wn_find(const struct wn_dir *d, const uint16_t *name, size_t len);
const struct wn_entry *wn_next(const struct wn_dir *d, size_t *where, const struct wn_entry *e);   /* NULL, 0: the first */
size_t wn_shown(const struct wn_dir *d, const struct wn_entry *e, uint16_t out[WN_MAX]);
/* What was done on the volume, told here too. */
int wn_add(struct wn_dir *d, const char *name, size_t len, uint64_t id, uint8_t kind);
void wn_remove(struct wn_dir *d, uint64_t id, const char *name, size_t len);

/* The name for the volume, ended by 0: its length, or XTFS_ENAME. */
int wn_real(const uint16_t *name, size_t len, char out[XTFS_NAME_MAX + 1]);
#endif
