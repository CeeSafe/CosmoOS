# FAT and exFAT volumes: design

USB sticks, memory cards and a machine's EFI system partition hold FAT; cards
and sticks of more than 32 GB hold exFAT.
`kernel-services/filesystem/fat/fat.cee` reads FAT12, FAT16 and FAT32 with
long names, as the file system type `vfat`, and exFAT, as `exfat`, so that
what another computer wrote can be read here. It writes nothing.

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

## exFAT

It is FAT's grandchild: the same clusters in a table of 32-bit entries, but
sizes of 64 bits, clusters of up to 32 MiB, and a directory entry that is a set
of them: the file's times, then its place and length, then its name in UTF-16,
with a checksum over all. A set that is not whole, or whose checksum is wrong,
is passed over. Two things are its own:

- A file whose clusters follow each other says so, and the table says nothing
  of them. Nearly every file is one.
- A file can have a length and be written only to a point before it. What lies
  past that point is zeros to a reader, whatever its clusters held before.

How much is free comes from the percentage in the description, which is a
hint; counting the bitmap would be a megabyte to read at a mount. The table of
capital letters is not read: here too only ASCII letters are folded, so a name
with others is found as it is written. A volume of one kind is `EINVAL` to the
other's name.

## `..`

FAT's own `..` says where the parent begins, not where the parent's entry is,
and exFAT has none. So the volume is not asked: a directory's vnode keeps the
directory it was found in, as much of it as a new vnode needs, and that one
keeps its own. On a damaged volume a directory can lie below itself, and a path
walk must not climb for ever: what a directory was found in was always there
before it, so the way up ends at the root.

## A volume made wrong

The bytes are somebody else's, on a stick anyone can plug in. No number from
the disk is used unchecked, a chain is followed for as many steps as the
file's size asks and no more, a directory has at most 65,536 entries, FAT's
own limit, or exFAT's 8,388,608, and an entry with nowhere to be is an error when it is opened.
`fuzz_fat` and `test_fat` are the evidence ([testing](testing.md)).
