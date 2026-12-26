# FAT and exFAT volumes: testing

- **`test_fat`** (host, ASan and UBSan). `tests/host/fat_images.py` makes
  four volumes with mtools: FAT12, FAT16 and FAT32 on 512-byte sectors and
  FAT32 on 4096-byte ones, and `exfat_images.py` two of exFAT, written from the
  format's description (`fsck.exfat` finds nothing wrong with them), in clusters
  of 4 KiB and of 128 KiB: with files in pieces, names in several scripts and
  of 255 characters, a directory of 120 files and one twelve deep. Each is
  walked by path and by listing, in one go and one entry at a time, and every
  file is read back whole, forwards and backwards. Then each read and each
  allocation fails in turn, and volumes made wrong by hand are refused or
  answered with an error.
- **`fuzz_fat`**. The input is a list of sectors, so that a FAT32 volume, a
  quarter of a megabyte of whose beginning is its table, is a few kilobytes
  of it. Its seeds are the same small tree on each kind of FAT volume, and a small
  exFAT one.
- **`lxext`**, part `card`, in every boot test: the small exFAT volume on the test
  disk ([ext](../ext/testing.md)).
- **`make test-net-login`, step m**: a USB stick with a master boot record
  and a FAT partition, mounted on the installed system without naming its
  type, a 3 MB file's SHA-256, writes refused, unmounted.

The partition table: `test_mbr`, and `test_part`'s "a stick after boot".
