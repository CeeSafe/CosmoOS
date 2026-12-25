# Disks as files in /dev

2026-12-23, branch `disk-nodes`. Backlog VFS-7 and MEM-14 narrowed.

## Before and after

| | Before | After |
|---|---|---|
| `/dev/vda` | a name that `mount` understood, and no file | a block device, read and written by root |
| `mkswap`, `swapon`, `swapoff`, `blockdev` | absent | BusyBox's; `swapon -a` at boot takes what `/etc/fstab` lists |
| `dd`, a Linux `mkfs`, `blkid` on a disk | `ENOENT` | they open it |
| `st_rdev`, `/sys/block/*/dev`, `/proc/partitions` | 0, a number of its own, absent | one number |

## How it is done

[The VFS design, "Disks as files"](../kernel-services/vfs/design.md). A thread
keeps `/dev` in step with the block layer, a node holds a name and an open file
holds the disk. Nothing is cached. A write to a disk that is mounted or swapped to
is refused, as `/dev/blkctl` refuses it.

`struct chrdev_ops` has two members more: `block`, which makes the node a
`VNODE_BLK` with a position and a size, and `sync`, which `fsync` calls.

## What it does not do

- No cache: many small writes are many requests to the disk.
- No `mknod` of a block device, and none for character devices either.
- `BLKDISCARD` and its like are refused; the block layer has no such request.
- `O_EXCL` does not claim the disk, as Linux's would.

## Validation

`test_disknodes` runs the file over a block layer and a `/dev` of its own. Five
faults put into it on purpose (a sector's tail not read before it is written, a
write to a mounted disk, another disk than the one named, a piece longer than its
buffer, a node never given back) each fail it.

The first whole boot on four processors found that the thread held each disk for
the moment it looked at it: the `blk-lifetime` self-test counted one holder too
many, and `blk_part_scan` could have answered that a partition was in use. It reads
names and sizes under the registry's lock now (`blk_nth_name`) and holds nothing;
`test_blk` checks that the call leaves the count alone.

Since a thread makes and removes the files, a test that takes a disk out can end
before its file is gone, and the next test's count of objects was one too high now
and then (`ahci-reset`, vnodes 798 to 799). The self-test runner waits for that
thread between two tests (`disk_nodes_settle`).

- Whole boots with four CPUs under QEMU: x86-64 270.1 s, ARM64 358.3 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test` passes, and so do the guide's pages against the release image on x86-64.
- The analyser has nothing new to say on either architecture.
