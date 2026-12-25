# FAT volumes: design

USB sticks, memory cards and a machine's EFI system partition hold FAT.
`kernel-services/filesystem/fat/fat.cee` reads FAT12, FAT16 and FAT32 with
long names, as the file system type `vfat`, so that what another computer
wrote can be read here. It writes nothing.

## Why read only

A FAT volume has no journal and no checksums: a writer that is stopped part
of the way leaves a volume that every other system then has to repair. A
reader is what the need is (files brought from somewhere else), it cannot
make a damaged volume worse, and it needs no lock: nothing it reads changes.
The mount is read-only whatever was asked (`MOUNT_RDONLY` is set at the
mount), so the VFS answers every write with `EROFS`.

`cosmo-upgrade` has a writer of its own for the EFI system partition, which
it writes unmounted.

## What is read

- **The description**, the volume's first sector. Every number in it is
  checked against the others and against the device before it is used: sizes
  that are powers of two, a table long enough for the clusters it describes,
  a volume no longer than its device. The number of clusters alone says
  whether the table's entries have 12, 16 or 32 bits.
- **The allocation table**, through one 4 KB window the mount keeps, under a
  lock: a file is usually in one piece, so the next entry is in the window.
- **Directories**, through a window the operation allocates. An entry of a
  directory is 32 bytes and never lies across two windows.
- **Files**, a page at a time into the page cache, straight from the device.
  A vnode remembers one cluster of its chain and its number there, in one
  word, so that reading a file from its beginning to its end follows the
  chain once. Any such pair is right, so readers may race for it.

A vnode's number is where its directory entry is on the disk, in units of an
entry; the root, which has none, is 1. Owner and mode are not on the volume:
everything is root's, 0755. Times are taken as UTC, which FAT does not say.

## Names

A long name is the UTF-16 in the entries before the short one, given in
UTF-8, and is taken only when its parts are all there, in order, and carry
the short name's checksum. Otherwise the short name is the name, with the
small letters its entry's flags ask for; a byte past ASCII in it, whose
meaning depends on a code page the volume does not name, is `_`.

`lookup` takes either form in either case. Only ASCII letters are folded.

## `..`

A directory's own `..` says where its parent begins, not where the parent's
entry is, so that entry is looked for in the grandparent (`parentOf`). On a
damaged volume those links can go in a circle, and a path walk climbs them
until it is at the root. Each directory's vnode therefore keeps how deep it
was found, and a step up must come out less deep, or at the root, or fail.

## A volume made wrong

The bytes are somebody else's, on a stick anyone can plug in. No number from
the disk is used unchecked, a chain is followed for as many steps as the
file's size asks and no more, a directory has at most 65,536 entries (FAT's
own limit), and an entry with nowhere to be is an error when it is opened.
`fuzz_fat` and `test_fat` are the evidence ([testing](testing.md)).
