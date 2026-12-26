# Linux's disks, read: the report (2026-12-23)

Branch `ext-files`. A disk from a Linux machine could not be read here: whoever
moved to CosmoOS had to copy everything over a network or a FAT stick first.

## What changed

- **`ext4`, `ext3` and `ext2`** (`kernel-services/filesystem/ext/ext.cee`), one
  reader under three names: extents and the older block lists, group descriptions
  of both sizes and in both places, nanosecond times, files with holes, links,
  devices, large directories, blocks of 1 to 64 KiB, disks with 4 KiB sectors. The
  reasons and the shape are in `docs/kernel-services/filesystem/ext/design.md`.
- **A journal that was left unfinished is read from where it lies.** Linux writes
  such changes to the disk before it mounts even a read-only volume; here the disk
  stays as it was.
- **`/proc/filesystems`** names the three, so `mount /dev/sda1 /mnt` finds the type.
- The host tests of `fat.cee` and `ext.cee` share what they are run on
  (`tests/host/fs_host.h`, `fs_files.h`).

## Defects found on the way

- A damaged directory whose `..` names a file led a path walk to call an operation
  that a file has not. `fuzz_ext` found it; a step up now has to come out in a
  directory. The FAT reader finds `..` another way and never had it.
- A directory that claims to be larger than its volume was read for as long as it
  claimed. It is refused.

## What it does not do

- Nothing is written to such a volume (backlog VFS-14).
- A volume with one of these is refused, or the file is: compressed or encrypted
  files, files kept whole in their inodes (`inline_data`), clusters of blocks
  (`bigalloc`), a journal on another device (read without it, and the log says so).
- A disk under LVM or LUKS.
- Metadata checksums are not looked at, so damage that leaves a volume possible is
  not noticed.
- It has read only volumes that e2fsprogs 1.47 made, none that a Linux kernel has
  written to.

## Validation

`test_ext`: seven large volumes read back whole by path and by listing, two of them with
changes in their journals alone; each read and each allocation failing in turn; a
journal damaged at each of 9,216 bytes in turn; 12,000 volumes damaged at random.
`fuzz_ext`: 820,000 mutations of four small volumes.

- Whole boots with four CPUs under QEMU: x86-64 268.9 s, ARM64 335.0 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test`, `make fuzz FUZZ_RUNS=50000` and the guide's pages against the release image on x86-64 pass.
- ARM64's first boot ran beside x86-64's on this host and failed one self-test that this change doesn't touch: `mutex-handoff` had its mutex one round later than it allows. Alone it passed, which is the time above.
- The analyser has nothing new to say on either architecture.
