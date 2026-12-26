# Files as disks

2026-12-24, branch `loop-devices`.

## Before and after

| | Before | After |
|---|---|---|
| `mount -o loop debian.iso /mnt` | the option unknown to `mount`, and no loop device | the image's files under `/mnt`; no disk left after `umount /mnt` |
| `losetup -f -P disk.img` | no such command | the image's partitions as `/dev/loop0p1` and on |

## How it is done

[The design](../kernel-services/vfs/design.md#files-as-disks-loopdevcee). `loopdev.cee`
is new; `disknodes.cee` keeps a number's file in `/dev` while it is no disk. BusyBox's
`mount` takes `loop`, and `losetup` is in `/bin`.

A disk's numbers came from its file's inode alone; `stat`, `/sys` and `/proc/partitions`
now ask `disknodes.cee`, which gives loop devices the major that programs know them by.

## Defects that the tests found in it

- A disk that could not be registered let its thread end and its file go with the driver's
  lock held.

## Validation

`test_loopdev`, with the address and undefined-behaviour sanitizers; `test_disknodes`,
`test_vfs`, `test_procfs`, `test_sysfs`, `test_linux`, `test_swap`.

- Whole boots with four CPUs under QEMU: x86-64 260.6 s, ARM64 323.2 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`; the guide's commands on the installed system.
- The analyser has nothing new to say on either architecture.

## Gaps

- Only regular files, 64 disks, and no direct I/O: the bytes are in memory twice, as
  the file's and as those of what is mounted.
- `/sys/block/loop0/loop/` is not there; `losetup` asks the device itself.
