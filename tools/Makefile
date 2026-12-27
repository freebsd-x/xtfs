# XTFS's library, tools and tests. BSD make.
CFLAGS?=	-O2 -g
CFLAGS+=	-std=c11 -Wall -Wextra -D__BSD_VISIBLE=1
LIB=		../lib/map.c ../lib/node.c ../lib/dir.c ../lib/volume.c ../lib/check.c
HDR=		../lib/xtfs.h ../lib/internal.h ../lib/crc32c.h disk.h serve.h
B?=		.
all: ${B}/newfs_xtfs ${B}/fsck_xtfs ${B}/label_xtfs ${B}/mount_xtfs ${B}/servetest
${B}/newfs_xtfs: newfs_xtfs.c disk.c ${LIB} ${HDR}
	${CC} ${CFLAGS} -o $@ newfs_xtfs.c disk.c ${LIB} -lutil
${B}/fsck_xtfs: fsck_xtfs.c disk.c ${LIB} ${HDR}
	${CC} ${CFLAGS} -o $@ fsck_xtfs.c disk.c ${LIB}
${B}/label_xtfs: label_xtfs.c disk.c ../kernel/xtfs_ioctl.h ${LIB} ${HDR}
	${CC} ${CFLAGS} -o $@ label_xtfs.c disk.c ${LIB}
${B}/mount_xtfs: mount_xtfs.c serve.c disk.c ${LIB} ${HDR}
	${CC} ${CFLAGS} -o $@ mount_xtfs.c serve.c disk.c ${LIB}
${B}/servetest: servetest.c serve.c disk.c ${LIB} ${HDR}
	${CC} ${CFLAGS} -fsanitize=address,undefined -o $@ servetest.c serve.c disk.c ${LIB} -lpthread
