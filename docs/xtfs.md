# XTFS, the X Transfer File System: on-disk format, version 1 (draft)

Status: draft of 2026-12-25, roadmap item 12, step 1. The library and the tools are
built on it, but no volume is in use, so anything here can still change. Licence: MIT.

XTFS is for carrying files between computers on sticks, cards and external disks. It is as
simple as FAT, but isn't compatible with FAT32 or exFAT. Its one promise:

> Pull the stick out or cut the power at any moment, and it opens again as it was at the last
> commit or the one being made, whole. Nothing has to be repaired first.

That holds if the drive keeps two promises of its own: what was written before a cache flush is
there after it, and a write harms no block but those written. Some cheap sticks break the
second. The checksums notice that in XTFS's own structures, not in the contents of files.

## 1. Basics

- A **block** is 4096 bytes. Blocks are numbered from 0. All positions below are in blocks.
- Integers are little-endian and unsigned unless said. Times are signed 64-bit nanoseconds
  since 1970-01-01 00:00 UTC.
- **CRC** is CRC-32C (Castagnoli: reflected polynomial 0x82F63B78, initial value and final XOR
  0xFFFFFFFF; "123456789" gives 0xE3069283), over the whole 4096-byte block with the CRC field
  taken as 0.
- Reserved fields and unused bytes are written as 0 and ignored when read.
- The smallest volume is 8192 blocks (32 MiB); the largest version 1 allows is 2^44 blocks.
- GPT partition type: `f355a792-b5bb-4611-9349-884e4cbbdacb`. MBR partition type: 0x7F.

## 2. Layout

| Block | What |
|---|---|
| 0 | Not XTFS's: left for boot code. A format zeroes it, so no older file system is seen |
| 1 | Superblock slot 1 (odd generations) |
| 2048 | Superblock slot 0 (even generations) |
| 2049 … 2048+M | Bitmap, slot 0 |
| 2049+M … 2048+2M | Bitmap, slot 1 |
| 2 … 2047 and all others | Directories, extent blocks and files, anywhere |

M is the number of bitmap blocks: `total_blocks / 32512`, rounded up. The superblocks are 8 MiB
apart because a stick rewrites a few MiB at a time inside: pulled out then, it can lose what was
beside the block being written.

A 1 TB disk has 2 × 7,510 bitmap blocks, 61.5 MB in all.

## 3. Superblock

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | Magic `XTFSv1\0\0` |
| 8 | 4 | CRC |
| 12 | 4 | Block size: 4096 |
| 16 | 8 | Generation, from 1, one more at each commit |
| 24 | 8 | Total blocks |
| 32 | 8 | Free blocks (for showing; the bitmap is what counts) |
| 40 | 8 | Next id to give a file or directory |
| 48 | 4 | Features needed to read: any bit not known, don't mount |
| 52 | 4 | Features needed to write: any bit not known, mount read-only |
| 56 | 4 | Features that need nothing |
| 60 | 4 | Reserved |
| 64 | 16 | Volume UUID |
| 80 | 8 | Time formatted |
| 88 | 8 | Time of this commit |
| 96 | 64 | Volume name, UTF-8, ended by 0 if shorter |
| 160 | 128 | The root directory, as a directory entry with no name (section 5) |

A superblock is **valid** if its magic, CRC and block size are right, its generation is of its
slot (odd or even), and total blocks is at most the device's size and at least 8192. The
**current** one is the valid one with the higher generation. None valid: not mounted.

## 4. Bitmap

Bitmap block *i* covers blocks `i × 32512` to `i × 32512 + 32511`. It has a place in each slot.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic `XTBM` |
| 4 | 4 | CRC |
| 8 | 8 | *i* |
| 16 | 8 | Generation of the commit that wrote it |
| 24 | 8 | Reserved |
| 32 | 4064 | A bit a block, the lowest bit of byte 0 first; 1: in use |

Blocks 0, 1 and 2048, the bitmap's own and those past the end of the volume are always 1.

Of the two, the **current** one is the valid one with the higher generation *not above the
superblock's*. One above it is from a commit that was cut: it isn't used.

The bitmap can always be worked out again from the directories. If neither of a pair is valid,
the volume is mounted read-only until `fsck_xtfs` has done that.

## 5. Directory entry

A 128-byte header, the name, then zeros up to a multiple of 8.

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | Length of the whole entry |
| 2 | 1 | Kind: 0 empty space, 1 file, 2 directory. (3 is kept for symbolic links) |
| 3 | 1 | Length of the name in bytes, 1–255 (the root's: 0) |
| 4 | 2 | Permission bits, as in Unix (0777) |
| 6 | 1 | Depth: 0, the extents are here; 1–3, in extent blocks (section 6) |
| 7 | 1 | How many of the four places at 64 are used |
| 8 | 8 | Id, never given twice on a volume |
| 16 | 8 | Size in bytes (a directory's: its blocks × 4096) |
| 24 | 8 | Time its contents changed |
| 32 | 8 | Time it was made |
| 40 | 4 | Owner |
| 44 | 4 | Group |
| 48 | 4 | Flags: 1 read-only, 2 hidden, 4 system (for Windows; others keep them) |
| 52 | 12 | Reserved |
| 64 | 64 | Four extents, or four pointers to extent blocks |

A **directory** is a file made of directory blocks:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic `XTDR` |
| 4 | 4 | CRC |
| 8 | 8 | The directory's id |
| 16 | 8 | Which of its blocks this is, from 0 |
| 24 | 8 | Generation of the commit that wrote it |
| 32 | 4064 | Entries, one after another, filling it exactly; none goes over into the next block |

Free space in it is an entry of kind 0, whose length is at least 8 and a multiple of 8.
Entries are in no order. A directory has no gaps, and at least one block.

**Names** are valid UTF-8, without `/` or a zero byte, and not `.` or `..`. Two in a directory
are the same only if every byte is: `A.txt` and `a.txt` are different files. Programs that write
names should write them composed (NFC), as macOS otherwise wouldn't.

Where the system is less free with names, they're shown otherwise and stay as they are here:
- `" * : < > ? \ |`, the characters 1 to 31, and a space or dot at the end: as U+F000 + the
  character (as Cygwin and WSL do), and a name made with those is written with the real ones.
- Of names that differ only in case, where any case finds a file: the one with the lowest id as it
  is, the others as `name {id}.ext`, the id in hexadecimal.

There are no hard links: every id is in one entry. Programs shouldn't make directories more than
256 deep; moving one into another can still go past that, so nothing may rely on it.

## 6. Extents

An extent, 16 bytes: first block (8), number of blocks (4, not 0), reserved (4). They follow
each other in the file, without gaps. A first block of 0 is a hole: it reads as zeros and takes
no space. What's past the last extent, up to the size, is a hole too. Bytes past the size in the
last block are written as 0. No extent reaches past the block the size ends in.

A file with more than four has them in **extent blocks**:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic `XTEX` |
| 4 | 4 | CRC |
| 8 | 8 | The file's id |
| 16 | 8 | Which block of the file its first extent starts at |
| 24 | 2 | Depth: 0, it holds extents; otherwise pointers to blocks one less deep |
| 26 | 2 | How many, 1–254 |
| 28 | 4 | Reserved |
| 32 | 4064 | Extents or pointers |

A pointer, 16 bytes: the extent block (8), the block of the file it starts at (8), rising. An
entry of depth *d* points to extent blocks of depth *d − 1*. Three levels are 65 million extents.

## 7. Commits

What's on the disk changes from one whole state to the next. Between commits, changes are only
in memory and in blocks the current state doesn't use.

**Rule 1: nothing in use is written over.** New contents, and every directory and extent block
that changes, go to free blocks. A block that moved changes what points to it, so that is
written anew too, up to the superblock. Only superblocks and bitmap blocks have fixed places,
and of those only the slot that isn't current is written.

**Rule 2: a freed block waits.** One freed in generation *G* is used again only once *G + 1* is
committed. So both superblocks always have a whole state under them. After mounting: where the
current bitmap block is of the superblock's own generation, a block is free only if the other
slot, if valid, has it free too.

A format writes generations 1 and 2, the same, so there are two from the start.

A commit of generation *G + 1*:

1. Write the files' new contents, then the changed extent and directory blocks.
2. Write each changed bitmap block to its slot that isn't current, with generation *G + 1*.
3. Flush the drive's cache.
4. Write the superblock of *G + 1* to its slot.
5. Flush again. Now it's committed.

| Cut during | What's there afterwards |
|---|---|
| 1–3 | *G*. All that was written is in blocks *G* has free, or bitmap blocks above it |
| 4 | *G* if the superblock isn't there or is torn (its CRC is wrong), else *G + 1* |
| 5 | The same |
| after 5 | *G + 1* |

**Rule 3: tidy before writing.** Mounting to write, before anything else: every bitmap block that
isn't valid, or is above the superblock's generation, is written over with a copy of its current
one, and the cache is flushed. Otherwise the next commit, which is *G + 1* again, would make what
the cut one left count. A cut here does no harm: the current ones aren't touched. Mounting
read-only writes nothing.

When to commit: at unmount, when a program asks for its file to be safe (fsync commits all there
is), and some 5 seconds after a change otherwise.

**A full disk.** Changing a file needs room for the new part before the old is freed, and deleting
needs a few blocks for the directories. So 64 blocks, or 1 in 1024 if that's more, up to 4096, are
kept back from everything but deleting. If too little is free because freed blocks are waiting
(rule 2), two commits free them.

## 8. Reading a volume somebody else made

A stick can be made to do harm. Every position and count is checked before it's used:

- blocks are inside the volume and not one of the fixed ones; no arithmetic runs over;
- a block's magic, CRC, id and place in the file are those expected;
- entries fit in their block and names follow section 5;
- extent blocks are at most 3 deep, and a directory isn't inside itself.

What fails is an I/O error for that file or directory, never a guess, and the volume is read-only
from then on.

A CRC tells of accidents, not of tampering. Contents of files have none: that would need another
write for every change. A feature bit can add it later.

## 9. Changed from the first sketch

- A directory entry's header is 128 bytes, not 64: the fields listed for it and four extents
  don't fit in 64. Most files then need no extent block.
- The bitmap has two slots. With one, a cut while it was written would have lost it.
- Freed blocks wait a commit (rule 2), so the older superblock is worth having.
- The superblocks are 8 MiB apart, not side by side.

## 10. Open

- Whether 5 seconds is right for sticks that write slowly.

## 11. The model

`tests/model.py` runs section 7 on a small made-up disk and cuts the power at random points, with what
wasn't flushed there, missing or torn in any order. After each cut the state has to be exactly the
old or the new one, no block used twice, and the bitmap what's in use. It also spoils the newest
superblock, after which the state before has to be whole. Then it leaves out the first flush, the
waiting and the tidying in turn: each has to go wrong, or the test would prove nothing.

It tests the rules, not code: `libxtfs` gets the same test on images.
