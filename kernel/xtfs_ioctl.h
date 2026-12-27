/* SPDX-License-Identifier: MIT
 * What xtfs.ko can be asked about a volume in use: by ioctl(2) on its top folder. */
#ifndef XTFS_IOCTL_H
#define XTFS_IOCTL_H

#include <sys/ioccom.h>

struct xtfs_volname {
    char name[72];                      /* 64 bytes of UTF-8 at most, ended by 0 */
};

#define XTFSIOC_GETNAME _IOR('x', 64, struct xtfs_volname)
/* For the top folder's owner, and root. On the device when it returns 0. EINVAL: not a name. */
#define XTFSIOC_SETNAME _IOW('x', 65, struct xtfs_volname)

#endif
