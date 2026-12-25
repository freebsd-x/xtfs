/* SPDX-License-Identifier: MIT
 * serve.c without a kernel: this is its other end.  servetest IMAGE (made by newfs_xtfs) */
#include "disk.h"
#include "serve.h"
#include "fuse_kernel.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fd;
static uint64_t unique_;
static uint8_t in[2 << 20];
static size_t in_len;
#define DIE(...) do { printf("WRONG at line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); exit(1); } while (0)
#define IS(e, want) do { const int e_ = (e); if (e_ != (want)) DIE("%s: %s, not %s", #e, strerror(e_), strerror(want)); } while (0)
#define OK(e) IS(e, 0)
#define OUT(t) ((t *)(in + sizeof(struct fuse_out_header)))

/* A request of up to three parts; its errno. */
static int ask(uint32_t op, uint64_t node, const void *a, size_t al, const void *b, size_t bl, const void *c, size_t cl) {
    static uint8_t m[300 << 10];
    struct fuse_in_header *h = (struct fuse_in_header *)m;
    *h = (struct fuse_in_header){.len = (uint32_t)(sizeof *h + al + bl + cl), .opcode = op, .unique = ++unique_, .nodeid = node, .uid = 1001, .gid = 1002};
    uint8_t *p = m + sizeof *h;
    if (al) memcpy(p, a, al);
    if (bl) memcpy(p + al, b, bl);
    if (cl) memcpy(p + al + bl, c, cl);
    if (send(fd, m, h->len, MSG_EOR) != (ssize_t)h->len) DIE("write: %s", strerror(errno));
    if (op == FUSE_FORGET || op == FUSE_BATCH_FORGET) return 0;
    const ssize_t r = read(fd, in, sizeof in);
    const struct fuse_out_header *o = (const struct fuse_out_header *)in;
    if (r < (ssize_t)sizeof *o || o->len != r || o->unique != unique_) DIE("an answer that isn't one");
    in_len = (size_t)r - sizeof *o;
    return -o->error;
}
static int named(uint32_t op, uint64_t dir, const char *s) { return ask(op, dir, s, strlen(s) + 1, NULL, 0, NULL, 0); }
static uint64_t made(uint32_t op, uint64_t dir, const char *s) {
    const struct fuse_mkdir_in d = {.mode = 0750}; const struct fuse_create_in c = {.mode = S_IFREG | 0640};
    OK(op == FUSE_MKDIR ? ask(op, dir, &d, sizeof d, s, strlen(s) + 1, NULL, 0) : ask(op, dir, &c, sizeof c, s, strlen(s) + 1, NULL, 0));
    return OUT(struct fuse_entry_out)->nodeid;
}
static int put_(uint64_t n, uint64_t at, const void *p, uint32_t len) {
    const struct fuse_write_in w = {.offset = at, .size = len};
    const int e = ask(FUSE_WRITE, n, &w, sizeof w, p, len, NULL, 0);
    if (!e && OUT(struct fuse_write_out)->size != len) DIE("written in part");
    return e;
}
static int get(uint64_t n, uint64_t at, uint32_t len) { const struct fuse_read_in r = {.offset = at, .size = len}; return ask(FUSE_READ, n, &r, sizeof r, NULL, 0, NULL, 0); }
static void forget(uint64_t n, uint64_t times) { const struct fuse_forget_in f = {.nlookup = times}; ask(FUSE_FORGET, n, &f, sizeof f, NULL, 0, NULL, 0); }
/* All the names, in reads of `size`. */
static int list(uint64_t dir, uint32_t size, int removing) {
    int n = 0; uint64_t off = 0;
    for (;;) {
        const struct fuse_read_in r = {.offset = off, .size = size};
        OK(ask(FUSE_READDIR, dir, &r, sizeof r, NULL, 0, NULL, 0));
        if (!in_len) return n;
        static uint8_t names[1 << 20]; const size_t len = in_len; memcpy(names, OUT(uint8_t), len);
        for (size_t at = 0; at < len;) {
            const struct fuse_dirent *d = (const struct fuse_dirent *)(names + at);
            char s[300]; memcpy(s, d->name, d->namelen); s[d->namelen] = 0;
            ++n; off = d->off; at += FUSE_DIRENT_SIZE(d);
            if (removing && strcmp(s, ".") && strcmp(s, "..")) OK(named(FUSE_UNLINK, dir, s));
        }
    }
}
/* (Without the end marked, the next would be joined to it.) */
static ssize_t whole(int s, const void *p, size_t len) { return send(s, p, len, MSG_EOR); }
static void *server(void *s) { return (void *)(intptr_t)serve(s); }

int main(int argc, char **argv) {
    struct disk d; struct xtfs_io io; int sv[2]; pthread_t t; void *end; const int big = 1 << 20;
    struct serve s = {.uid = -1, .gid = -1, .commit_ms = 300, .send = whole};
    if (argc != 2) return 2;
    for (int round = 0; round < 2; ++round) {
        disk_open(&d, &io, argv[1], 1);
        if (xtfs_mount(&io, 0, &s.v)) DIE("mount");
        if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) DIE("socketpair");
        for (int i = 0; i < 2; ++i) if (setsockopt(sv[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof big) || setsockopt(sv[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof big)) DIE("the socket's size");
        const struct timeval tv = {.tv_sec = 5}; setsockopt(sv[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        s.fd = sv[0]; fd = sv[1];
        pthread_create(&t, NULL, server, &s);
        const struct fuse_init_in ii = {.major = 7, .minor = 35, .max_readahead = 65536};
        OK(ask(FUSE_INIT, 0, &ii, sizeof ii, NULL, 0, NULL, 0));
        static uint8_t b[128 << 10], c[128 << 10];
        for (size_t i = 0; i < sizeof b; ++i) b[i] = (uint8_t)(i * 7 + i / 4096);
        if (round == 0) {
            IS(named(FUSE_LOOKUP, 1, "none"), ENOENT);
            const uint64_t dir = made(FUSE_MKDIR, 1, "folder"), f = made(FUSE_CREATE, dir, "file \xed\x95\x9c\xea\xb8\x80.bin");
            if (OUT(struct fuse_entry_out)->attr.uid != 1001 || OUT(struct fuse_entry_out)->attr.mode != (S_IFREG | 0640)) DIE("owner or mode");
            for (int i = 0; i < 24; ++i) OK(put_(f, (uint64_t)i * sizeof b, b, sizeof b));
            OK(put_(f, 100, "hello", 5));
            for (int i = 0; i < 24; ++i) {
                OK(get(f, (uint64_t)i * sizeof b, sizeof b));
                memcpy(c, b, sizeof c); if (i == 0) memcpy(c + 100, "hello", 5);
                if (in_len != sizeof b || memcmp(OUT(uint8_t), c, sizeof c)) DIE("contents, part %d", i);
            }
            IS(named(FUSE_LOOKUP, dir, "FILE \xed\x95\x9c\xea\xb8\x80.bin"), ENOENT);       /* (large and small letters differ) */
            IS(ask(FUSE_MKDIR, dir, &(struct fuse_mkdir_in){.mode = 0700}, sizeof(struct fuse_mkdir_in), "bad\xff", 5, NULL, 0), EINVAL);
            IS(named(FUSE_RMDIR, 1, "folder"), ENOTEMPTY); IS(named(FUSE_UNLINK, 1, "folder"), EISDIR);
            IS(named(FUSE_RMDIR, dir, "file \xed\x95\x9c\xea\xb8\x80.bin"), ENOTDIR);
            const uint64_t many = made(FUSE_MKDIR, 1, "many"); char name[40];
            for (int i = 0; i < 3000; ++i) { snprintf(name, sizeof name, "photo %d.jpg", i); const uint64_t x = made(FUSE_CREATE, many, name); forget(x, 1); }
            if (list(many, 4096, 0) != 3002) DIE("names in a listing");
            if (list(many, 1000, 1) != 3002) DIE("names in a listing while they're removed");
            if (list(many, 4096, 0) != 2) DIE("names left");
            const struct fuse_rename_in rn = {.newdir = many};
            OK(ask(FUSE_RENAME, dir, &rn, sizeof rn, "file \xed\x95\x9c\xea\xb8\x80.bin", 16, "moved", 6));
            IS(ask(FUSE_RENAME, 1, &rn, sizeof rn, "many", 5, "inside", 7), EINVAL);
            struct fuse_setattr_in sa = {.valid = FATTR_SIZE | FATTR_MTIME | FATTR_MODE, .size = 2000000, .mtime = 1000, .mtimensec = 5, .mode = 0600};
            OK(ask(FUSE_SETATTR, f, &sa, sizeof sa, NULL, 0, NULL, 0));
            const struct fuse_attr *a = &OUT(struct fuse_attr_out)->attr;
            if (a->size != 2000000 || a->mtime != 1000 || a->mtimensec != 5 || (a->mode & 0777) != 0600) DIE("setattr");
            IS(ask(FUSE_SYMLINK, 1, "a\0b", 4, NULL, 0, NULL, 0), EOPNOTSUPP); IS(ask(99, 1, NULL, 0, NULL, 0, NULL, 0), ENOSYS);
            IS(ask(FUSE_WRITE, f, "x", 1, NULL, 0, NULL, 0), EINVAL); IS(ask(FUSE_LOOKUP, 1, "no end", 6, NULL, 0, NULL, 0), EINVAL); IS(get(777777, 0, 5), ESTALE);
            /* Removed while it's open: read and written until it's forgotten. */
            const uint64_t g = made(FUSE_CREATE, 1, "gone"); OK(put_(g, 0, b, 9000)); OK(named(FUSE_UNLINK, 1, "gone"));
            OK(put_(g, 5000, "still", 5)); OK(get(g, 5000, 5)); if (memcmp(OUT(uint8_t), "still", 5)) DIE("a removed file");
            forget(g, 1); IS(get(g, 0, 5), ESTALE);
            struct xtfs_volinfo i1, i2; xtfs_info(s.v, &i1); usleep(700000); xtfs_info(s.v, &i2);      /* (nobody asks: it's made safe by itself) */
            if (xtfs_dirty(s.v) || i2.generation == i1.generation) DIE("not made safe after a while");
            made(FUSE_CREATE, 1, "last");
            /* Until there's no more room; then some is made. */
            const uint64_t big_ = made(FUSE_CREATE, 1, "big"); uint64_t at = 0; int e;
            while (!(e = put_(big_, at, b, sizeof b))) at += sizeof b;
            IS(e, ENOSPC); OK(ask(FUSE_STATFS, 1, NULL, 0, NULL, 0, NULL, 0));
            printf("full after %ju MB, %ju KB said to be free\n", (uintmax_t)(at >> 20), (uintmax_t)OUT(struct fuse_statfs_out)->st.bavail * 4);
            forget(big_, 1); OK(named(FUSE_UNLINK, 1, "big"));
            const uint64_t after = made(FUSE_CREATE, 1, "after"); for (int i = 0; i < 40; ++i) OK(put_(after, (uint64_t)i * sizeof b, b, sizeof b));
            OK(ask(FUSE_FSYNC, after, &(struct fuse_fsync_in){0}, sizeof(struct fuse_fsync_in), NULL, 0, NULL, 0));
        } else {
            OK(named(FUSE_LOOKUP, 1, "last")); OK(named(FUSE_LOOKUP, 1, "many"));
            const uint64_t many = OUT(struct fuse_entry_out)->nodeid; OK(named(FUSE_LOOKUP, many, "moved"));
            const struct fuse_entry_out e = *OUT(struct fuse_entry_out);
            if (e.attr.size != 2000000 || e.attr.mtime != 1000 || (e.attr.mode & 0777) != 0600) DIE("not kept");
            OK(get(e.nodeid, 0, 200)); if (memcmp(OUT(uint8_t) + 100, "hello", 5) || OUT(uint8_t)[99] != b[99]) DIE("contents not kept");
            if (list(1, 4096, 0) != 6) DIE("names at the top: %d", list(1, 4096, 0));
        }
        OK(ask(FUSE_DESTROY, 0, NULL, 0, NULL, 0, NULL, 0));
        pthread_join(t, &end); if (end) DIE("serve: %s", strerror((int)(intptr_t)end));
        if (xtfs_unmount(s.v)) DIE("unmount");
        close(sv[0]); close(sv[1]); close(d.fd);
    }
    puts("servetest: all right");
    return 0;
}
