# ext2, ext3 and ext4 volumes: design

A Linux machine's disk holds ext4, or one of the two it grew from.
`kernel-services/filesystem/ext/ext.cee` reads all three, so that the files
on such a disk can be brought here. It writes nothing, for the reasons that
[FAT volumes](../fat/design.md) give, and one more: a writer would have to
keep a journal that Linux can then replay. It was written from the published
description of the layout.

## What is read

- **The description**, 1024 bytes in. Every number in it is checked against
  the others and against the device. A volume with an incompatible feature
  that the reader does not know is refused, as the format asks; one with a
  feature that only a writer must know is read.
- **Group descriptions**, of 32 or 64 bytes, after the volume's or among the
  groups (`meta_bg`).
- **Inodes**, of 128 bytes or more; with the larger ones, times to the
  nanosecond and past 2038.
- **A file's map**: extents, or the older lists of block numbers three levels
  deep. A tree is followed for as many levels as its root says, five at most,
  and each level must say one less, so a tree that points at itself ends.
- **Directories**, from their beginning to their end. A large one has an
  index, in blocks that a reader who does not know of it takes for empty, so
  it is right to ignore it; a lookup in a directory of ten thousand files
  reads all of it.
- **Files**, a page at a time into the page cache, straight from the device.
  A hole, and space set aside and never written, is zeros.

The mount keeps one 4 KB window for maps, under a lock: a file's next piece is
usually in it. A directory operation has windows of its own.

## The journal

A volume that was not unmounted has its last changes in its journal, and not
yet in their places. Linux writes them there before it mounts even a
read-only volume. This reader does not write, so it reads the journal once,
at the mount, and keeps a table of the blocks that it has newer copies of:
where each belongs, and where in the journal its last copy is. From then on
such a block is read from there. The volume stays as it was, and Linux finds
its journal as it left it.

What counts is what Linux counts: transactions in order from the first, each
whole, with the checksums it should have (versions 2 and 3); the first that
is not is the end. A block that a later transaction gave up is not taken from
an earlier one. A copy whose first bytes looked like the journal's own mark
had them taken out, and gets them back.

A device error in the journal refuses the mount: older contents would be
shown for newer ones otherwise. The table has at most 262,144 entries, 1 GiB
of changed blocks; Linux's journals are at most that long unless asked.

A journal on another device is not read, and the log says so. A volume that
has no journal and was not unmounted is read as it stands, and the log says
that too.

## Owners, modes and devices

They are the volume's, by number. A file's set-user-ID and set-group-ID bits
are left out: a program on a disk from elsewhere makes nobody somebody else.
A device file is there to be seen, and cannot be opened.

## `..`, and a volume made wrong

As with FAT, each directory's vnode keeps how deep it was found, and a step up
must come out in a directory less deep, or at the root, or fail. A directory
says how long it is, and one longer than the volume is refused. The bytes are
somebody else's: `test_ext` and `fuzz_ext` are the evidence that none of them
is trusted ([testing](testing.md)). Metadata checksums are not looked at, so
damage that leaves a volume possible is not noticed.
