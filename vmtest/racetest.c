/* SPDX-License-Identifier: MIT
 * Several processes at once on the same few names in a folder: made, written, mapped, renamed over
 * each other, listed, removed. It's for the locks: it ends, and what each of them reads is whole.
 *   racetest folder seconds
 * Or, for a disk that's pulled out meanwhile: folders made and renamed from one to another, and
 * looked up from inside, whatever comes of it. The kernel has to live through it.
 *   racetest -p folder seconds */
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { WHO = 6, NAMES = 5, DIRS = 3, SIZE = 70000 };
static unsigned long done;

/* Each byte of a file is the same: by the first, what the others are. */
static int odd(const unsigned char *p, ssize_t n) {
    for (ssize_t i = 1; i < n; ++i) if (p[i] != p[0]) return 1;
    return 0;
}

static void one(void) {
    static unsigned char buf[SIZE];
    char a[64], b[64];
    struct stat st;
    snprintf(a, sizeof a, "d%ld/%ld", random() % DIRS, random() % NAMES);
    snprintf(b, sizeof b, "d%ld/%ld", random() % DIRS, random() % NAMES);
    int fd;
    switch (random() % 9) {
    case 0: case 1:                                     /* a whole file, put in place by a rename */
        snprintf(a, sizeof a, "new%d", getpid());
        if ((fd = open(a, O_CREAT | O_TRUNC | O_RDWR, 0644)) < 0) { if (errno == ENOSPC) return; err(1, "open"); }
        memset(buf, 1 + (int)(random() % 255), SIZE);
        if (write(fd, buf, SIZE) != SIZE) { close(fd); unlink(a); return; }
        if (random() % 4 == 0 && fsync(fd) != 0) err(1, "fsync");
        close(fd);
        if (rename(a, b) != 0) { if (errno != EISDIR && errno != ENOENT) err(1, "rename to %s", b); unlink(a); }
        break;
    case 2: case 3:
        if ((fd = open(a, O_RDONLY)) < 0) break;
        const ssize_t n = read(fd, buf, SIZE);
        if (n < 0 && errno != EISDIR) err(1, "read %s", a);
        if (n > 0 && (n != SIZE || odd(buf, n))) errx(1, "%s: not what one of us wrote (%zd bytes)", a, n);
        if (n > 0) {
            unsigned char *m = mmap(NULL, SIZE, PROT_READ, MAP_SHARED, fd, 0);
            if (m == MAP_FAILED) err(1, "mmap");
            if (m[0] != buf[0] || odd(m, SIZE)) errx(1, "%s: mapped, it's another", a);
            munmap(m, SIZE);
        }
        close(fd);
        break;
    case 4: unlink(a); break;
    case 5: rename(a, b); break;
    case 6: if (random() % 2) mkdir(a, 0755); else rmdir(a); break;
    case 7: {
        a[2] = 0;
        DIR *d = opendir(a);
        if (!d) err(1, "opendir %s", a);
        while (readdir(d)) ;
        closedir(d);
        break;
    }
    case 8: stat(a, &st); snprintf(b, sizeof b, "%s/..", a); stat(b, &st); break;
    }
    ++done;
}

/* (New folders all the time: what was looked up before is found without asking the driver.) */
static void pulled(void) {
    char a[64], b[64], up[80];
    struct stat st;
    snprintf(a, sizeof a, "d%ld/%ld", random() % DIRS, random() % NAMES);
    snprintf(b, sizeof b, "d%ld/%ld", random() % DIRS, random() % NAMES);
    snprintf(up, sizeof up, "%s/..", a);
    if (random() % 2) mkdir(a, 0755);
    if (random() % 2) rename(a, b);
    stat(up, &st);
    if (random() % 4 == 0) rmdir(b);
}

int main(int argc, char **argv) {
    const int pull = argc == 4 && strcmp(argv[1], "-p") == 0;
    if (pull) { ++argv; --argc; }
    if (argc != 3 || chdir(argv[1]) != 0) err(2, "usage: racetest folder seconds");
    for (int i = 0; i < DIRS; ++i) { char d[8]; snprintf(d, sizeof d, "d%d", i); mkdir(d, 0755); }
    const time_t end = time(NULL) + atoi(argv[2]);
    for (int w = 0; w < WHO; ++w)
        if (fork() == 0) {
            srandom((unsigned)(w + 1) * 7919u);
            if (pull) { while (time(NULL) < end) pulled(); _exit(0); }
            while (time(NULL) < end) one();
            _exit(done < 100);                          /* (stuck, or nearly) */
        }
    int bad = 0, s;
    while (wait(&s) > 0) if (s) bad = 1;
    puts(bad ? "racetest: wrong" : "racetest: all right");
    return bad;
}
