# exFAT, read: the report (2026-12-23)

Branch `exfat-files`. A memory card or stick of more than 32 GB comes with exFAT, and
could not be read here.

## What changed

- **`exfat`**: `kernel-services/filesystem/fat/fat.cee` reads it beside FAT12, FAT16
  and FAT32: the same clusters and walks, another description and other directory
  entries. The reasons and the shape are in
  `docs/kernel-services/filesystem/fat/design.md`.
- **`..`, for FAT too**, is the directory that this one was found in, which its vnode
  keeps. FAT's own `..` had to be followed to the grandparent and searched for there,
  and exFAT has none.
- **`/proc/filesystems`** names it, so `mount /dev/sda1 /mnt` finds the type.

## Limits

- Nothing is written (backlog VFS-14).
- Names are matched in either case for ASCII letters only; the volume's own table of
  capitals is not read.
- How much is free is worked out from the volume's percentage in use, which other
  systems keep as a hint.
- A second table and bitmap (TexFAT) are followed only as far as the table in use.
- It has read volumes that `exfat_images.py` wrote from the format's description and
  that `fsck.exfat` (exfatprogs 1.2.2) finds clean, and none from a camera or from
  Windows.

## Validation

`test_fat`: two exFAT volumes, in clusters of 4 KiB on 512-byte sectors and of 128 KiB
on 4096-byte ones, read back whole by path and by listing, with each read and each
allocation failing in turn; and its nine other tests as before. `fuzz_fat`: 900,000
mutations of four small volumes, one of them exFAT.

- Whole boots with four CPUs under QEMU: x86-64 315.6 s, ARM64 418.4 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test`, `make fuzz FUZZ_RUNS=50000` and the guide's pages against the release image on x86-64 pass.
- The analyser has nothing new to say on either architecture.
