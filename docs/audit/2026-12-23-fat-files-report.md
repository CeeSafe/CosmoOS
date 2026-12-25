# USB sticks and memory cards: the report (2026-12-23)

Branch `fat-files`. Nothing written by another computer could be read: the
one file system on disks was cosmofs, the one partition table a GPT, and a
stick plugged in while the system ran was not looked at (backlog BLK-5).

## What changed

- **`vfat`** (`kernel-services/filesystem/fat/fat.cee`): FAT12, FAT16 and
  FAT32 with long names, read only. The reasons and the shape are in
  `docs/kernel-services/filesystem/fat/design.md`.
- **The master boot record** (`kernel/block/mbr.cee`): primary partitions
  and those of an extended one, as devices like a GPT's.
- **A disk that comes later**: the USB driver has its partitions read when
  the disk registers, by the function that a PCIe slot's disks now share
  (`blk_part_scan_late`).
- **`/proc/filesystems`**: `mount /dev/sda1 /media` finds the type.

## Limits

- Nothing is written to a FAT volume. exFAT, NTFS, ext4 and ISO 9660 are not
  read.
- Names are matched in either case for ASCII letters only, and a short name
  with other letters in it shows `_` for them.
- Times are taken as UTC; FAT does not say what they are.
- Nothing mounts a stick by itself.

## Tests

- `test_fat` (host, ASan and UBSan): four volumes made by mtools, read back
  whole by path and by listing; each read and each allocation failing in
  turn; chains, directories and descriptions made wrong by hand.
- `fuzz_fat`: three seeds, one of each width.
- `test_mbr` (host): a stick's table, an extended partition's chain, volumes
  without a table, refused ones, and a million damaged tables.
- `test_part`: its digest as before, and a stick that comes after boot.
- `make test-net-login`, step m: a stick with a master boot record and a FAT
  partition, on the installed system.

- Whole boots with four CPUs under QEMU: x86-64 223.0 s, ARM64 286.4 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
