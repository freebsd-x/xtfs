# XTFS, the X Transfer File System

A small file system for carrying files between computers on sticks, cards and external disks.
It's part of [FreeBSD-X](https://github.com/freebsd-x), and under the MIT licence.

Its one promise: pull the stick out or cut the power at any moment, and it opens again as it was
at the last commit or the one being made, whole. Nothing has to be repaired first.

It isn't compatible with FAT32 or exFAT: cameras, phones and TVs can't read it.

**It's new.** The format (`docs/xtfs.md`) is a draft and may still change. It has been tested on
image files, in virtual machines and on one real memory card in a USB reader, pulled out three
times by the tools and three by the kernel's driver while it was written to. Don't keep the only
copy of anything on it.

## What's here

- `docs/xtfs.md`: the format, byte by byte, and how a commit is ordered
- `lib/`: the file system in plain C, without an operating system in it
- `tools/`: `newfs_xtfs`, `fsck_xtfs`, `label_xtfs` (the volume's name, shown or changed, also while the driver has it mounted), and `mount_xtfs`, which mounts by FreeBSD's fusefs
- `kernel/`: `xtfs.ko`, the driver for FreeBSD's kernel
- `windows/`: `xtfs.exe`, which opens, checks and formats sticks on Windows, through WinFsp;
  `xtfs-setup.exe` installs it with a service that opens sticks when they're plugged in
- `tests/`, `vmtest/`: the tests

## Building (FreeBSD 15, amd64)

    cd tools && make                    # the tools
    sh kernel/build.sh /some/folder     # xtfs.ko, put in that folder (needs /usr/src)

## Using it

    newfs_xtfs -L Stick /dev/da0        # everything on it goes; it refuses if there's something
    mount_xtfs /dev/da0 /mnt            # by fusefs
    mount -t xtfs /dev/da0 /mnt         # or by the kernel, with xtfs.ko loaded
    fsck_xtfs /dev/da0                  # looks it over, unmounted

There are no symbolic or hard links, no set-user-id bits, and names that differ only in case are
different names.

## Windows

**Not yet run on Windows itself**: so far it's only tested on FreeBSD, with a stand-in for Windows
(`sh windows/test.sh`). Don't use it on a stick whose files you have nowhere else.

    sh windows/build.sh ZIG WINFSP-INC  # xtfs.exe; what the two are is told in the script
    sh windows/build-setup.sh ...       # xtfs-setup.exe, the installer (windows/SETUP.md)
                                        # windows/TEST.md: a first try, step by step

    xtfs list                           # as an administrator: the disks, and which are XTFS
    xtfs mount 1                        # disk 1 as a drive, until Ctrl+C
    xtfs check 1
    xtfs format 1 Stick                 # only USB sticks and memory cards; asks first

If Windows offers to format an XTFS stick, say no: it would be erased. How names that Windows
doesn't allow are shown is told in `docs/xtfs.md`, 5.

Drives work through WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos, which has
to be installed: https://github.com/winfsp/winfsp. Nothing of it is in this repository.

## Testing

    sh tests/run.sh                     # the library and tools, on image files; no root needed
    sh vmtest/prepare.sh                # the driver and real mounts, in virtual machines (bhyve)
    sudo sh tests/stick.sh              # a real USB stick; lists them, erases only when told to (-k: by xtfs.ko)

The tests cut the power at random points with what wasn't flushed lost, missing or torn, damage
volumes at random, and pull a virtual disk out while it's being written to.
