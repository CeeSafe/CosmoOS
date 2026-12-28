# Long files in memory: the report (2026-12-28)

Branch `memory-files`. Found by running Ubuntu's own programs with windows on CosmoOS's
desktop: `foot`, a terminal, stopped with `failed to set size of SHM backing memory file:
File too large`.

## The defect (VFS-24)

A program with windows draws them in memory that it shares with the desktop: a `memfd`.
`foot` makes one of 512 MiB, writes only the part that it shows, moves along in it as
lines scroll away, and punches a hole where they were. Three things were in its way.

- A file on a `ramfs` could not be made longer than 64 MiB with `ftruncate`, though `write`
  went further. The bound was there for the memory, which the length does not take.
- Every program's shared memory is on one mount that no path leads to, and that had the
  64 MiB budget of any other: two or three large windows.
- A read of a hole made a page for it, and nothing let that page go again. A punched hole
  was zeros written: no memory came back, and one where nothing was yet took more.

## What changed

- `ramfs.cee`: a file may be 2^47 bytes long, all that a program can map. Longer is still
  `EFBIG`.
- `bootfs.cee`: the shared memory's mount has half of the computer's memory, and never less
  than 64 MiB. That is what a `tmpfs` on Linux may take. `/tmp` and the other mounts keep
  their budgets, and a control group's limit counts these pages as before.
- `pagecache.cee`: `pagecache_read` gives zeros for a page that is not there on a mount
  whose store the cache is. `pagecache_punch` takes a range of pages out of every mapping
  and frees them.
- `vfs_dir.cee`: `vfs_punch` checks what a truncation and a write check (a seal, a running
  program) and leaves a virtual machine's memory alone.
- `lxcopy.cee`: `fallocate`'s `PUNCH_HOLE` and `ZERO_RANGE` use it for the whole pages of
  the range and write zeros over the rest. A file on a disk has zeros written, as before
  (LX-35).
- `vmm.c`: `vm_file_map_truncate` takes an end. A private mapping's own copies stay when a
  hole is made, and go when the file is made shorter.

## What did not change

A mapping's first touch of a hole makes a page, on Linux too. `/dev/shm` is on `/dev`'s
mount, with that mount's 64 MiB.

## Tests

- `lxtest`, `memory_file_tests`: a `memfd` of 512 MiB mapped and written every 4 MiB, a hole
  below the mapping, and a `tmpfs` of sixteen pages, where a page too many shows.
- `test_pagecache`, `holes`: the same on the host, with the mapping and the frames counted.
  The digest over random sessions moved, since reads of holes on the first of its three
  mounts make no page.
- `test_vfs`, `hole`: what `vfs_punch` refuses. `test_ramfs`: a file of 2^47 bytes, and one more
  byte refused; its digest is the one before when that length is told as the old one.
- The self-test `pagecache` asked for three pages after a read over a hole, and asks for
  one now.
- `tools/memory-files-probe.py`: the boot test with the fix, and with `--old`.

## Validation

- `make test`, debug, four CPUs: PASS on x86-64 and AArch64, `lxtest` with it.
- `make host-test`: PASS. `tools/memory-files-probe.py`: PASS on both, with and without `--old`.
- `foot` 1.16 of Ubuntu 24.04 in a chroot on x86-64: opened no window before; opens
  now, runs a shell and scrolls through 100000 lines.
