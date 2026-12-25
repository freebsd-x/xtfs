# xtfs.ko:  make MAKEOBJDIRPREFIX=/somewhere
.PATH: ${.CURDIR}/../lib
KMOD=	xtfs
SRCS=	vnode_if.h xtfs_vfsops.c xtfs_vnops.c map.c node.c dir.c volume.c check.c
CFLAGS+= -I${.CURDIR}/../lib
.include <bsd.kmod.mk>
