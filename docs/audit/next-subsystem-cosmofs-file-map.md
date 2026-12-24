# NEXT SUBSYSTEM — a file cosmofs cannot hold: a virtual machine's disk

> Constitution §68 report, 2026-12-23. This PR adds the report and the
> backlog's CFS-40 and CFS-41, and no code. The format change under
> "Design" and the edits under "Affected files" are planned work for an
> implementation PR, which the owner decides on after reading this. As
> committed here, a file's map holds at most 4096 runs.
>
> **Built, 2026-12-23** (format version 16, CF35). The code differs from
> this plan in three places, each for a reason found while writing it:
> leaves are not linked to each other, the shape of a map is read off the
> inode and not off a block, and a list becomes a tree at the old bound of
> 4096 runs, not below it, so CFS-36 and CFS-38 are not closed
> (`docs/kernel-services/filesystem/cosmofs/design.md`, "Format version
> 16: the map as a tree", "What differs from the plan"; report
> `2026-12-23-cosmofs-file-map-report.md`). What follows is the plan as
> it was written.

## Problem

A regular file's map is a list of runs, `struct cfs_extent` (16 bytes:
a first pool block, a count, a first logical block; `cosmofs_format.h`).
Ten sit in the inode and the rest in a chain of extent blocks of 253
each (`CFS_EXTENTS_PER_BLOCK`). The implementation loads the whole list
into one array for every question it has of it, and so bounds it:
`CFS_MAX_EXTENTS` is 4096, "a fragmentation bound, not a format limit".

Every page written back goes to a new block (copy on write), and its
old block is freed at the commit. A run is therefore broken wherever a
page in its middle is written again, and a file written in separate
pieces has a run for each piece. CF33 refuses the write that would take
a file past the bound, with `-EFBIG`.

Measured on `d910323a` (x86-64 under QEMU, 1 GiB of memory, a fresh
4 GiB pool, data that does not compress, a `sync` after every 500
writes):

| File | Writes | Refused |
|---|---|---|
| sparse: 4 KiB written at every 256 KiB | 6000 asked | the 4192nd |
| 46 MiB written in one piece, then 4 KiB overwritten at every 12 KiB | 6000 asked | the 2143rd |

The second file was whole and in few runs before the overwrites began:
each overwrite cuts a run in three. (The error each refused write got
was not recorded; by CF33 it is `-EFBIG`.)

This is what a virtual machine does to its disk. The file is sparse at
first (a 40 GiB disk of which the installed system fills two), and the
guest then overwrites it in small pieces all over, for as long as it
runs: a journal, an inode table, a database's pages. A guest passes the
bound within its first boot. CeeVM, the virtual machine manager for a
CosmoOS host, keeps a VM's files in a catalogue on cosmofs; its
rehearsal of a deployed Linux VM (CeeVM pull request 21, 2026-12-23)
did not get as far as starting the guest, because the template's disk,
a sparse file of 3.5 GiB written from a cloud image, could not be
written (CFS-41 below is how that ended).

## The implementation before this unit

- `extentsLoad` (`cosmofs_data.cee`) gathers the inode's ten runs and
  the chain's into one `kmalloc`ed array of up to 64 KiB, and stops at
  17 chain blocks. `extentsStore` writes the whole chain again.
- One page's write-back asks the map three times: `cfs_map_ext` in
  `writeOnePage` (`cosmofs_file.cee`), `nextBlockHint`'s `map`, and
  `setExtent`, which loads the list, builds a second array of two runs
  more, and stores it. The cost of a write-back grows with the file's
  runs: CFS-36 measured an append of 32 MiB at 3.2 s at a file's start
  and 14 to 18 s past 768 MiB.
- CF33 charges a write at the time its page is dirtied: the file's
  runs, two for each dirty page, and eight, must fit the bound. Past
  three quarters of the bound a record is written plain, as one run of
  eight blocks that merges with its neighbours (CFS-32, v1.0.14); the
  design says of a sparse file that its "records never touch; those
  files still meet the bound".
- What is set aside for a transaction's map blocks is sized for the
  chain (`CFS_PREP_MAX`, 18 blocks), and the check, the scrub and the
  reachability walk all bound a chain at the same length (CFS-38).

The checksum of a file's data is not in its map. It is one entry for
each logical block in a tree of the inode's own (`csum_root`), which on
an encrypted pool holds the block's nonce and tag as well. That tree is
indexed by the logical block and is never loaded whole: it is the
precedent for what follows.

## Why it matters

A CosmoOS host with `/dev/vmm` runs virtual machines (roadmap 2.0),
and the fleet's center makes them on it without a person (CeeVM's
phase F4). Without a file that can be a disk, a VM's disk has to be a
partition somebody made by hand, as the laptop's Windows VM has one:
no VM is deployed from a template, cloned or snapshotted by the host.

A disk that is a copy-on-write file is also what makes the rest cheap
later: a snapshot of the dataset is a snapshot of every VM's disk, and
a clone of a template's disk shares its blocks.

## Design

**The map becomes a tree for the files that need one**, in format
version 16. Small files keep the list they have.

### The format

- A leaf is today's extent block: `CFS_KIND_EXTENT`, up to 253 runs
  sorted by logical block. Its `next` word stays, and links the leaves
  in order, for a walk from a position (truncate, the check).
- An index block is new, `CFS_KIND_EXTIDX`: up to 253 entries of
  16 bytes, `{ u64 child; u32 lblk; u32 pad }`, sorted by `lblk`, the
  first logical block of the child's first run. A child is a leaf or
  another index block; every leaf is at the same depth.
- The inode's `indirect` names the chain's head, as now, or the tree's
  root. Which it is, is read off the block's kind. The inode's ten
  direct runs are empty when the map is a tree.
- Depth is as the file needs: one index block over 253 leaves holds
  64,009 runs, two levels 16.2 million (about the blocks of today's
  largest pool member, 16.5 million), three levels 4,097 million (the
  largest file there can be has 4,295 million blocks).

### The operations

- **Look up** a logical block: from the root, the last entry whose
  `lblk` is not past it, down to a leaf, then the run in it. Blocks
  come from the buffer cache; nothing is allocated.
- **Set** a block or a record: change the one leaf. A run is replaced,
  cut in two or three, or merged with the run before or after it in
  the same leaf; a full leaf splits in two, and its parent takes an
  entry (and may split, up to a new root). A leaf left empty is freed
  and its entry removed. Merging across two leaves is not attempted:
  the cost is a leaf that is not full.
- **Truncate and delete**: walk the leaves from the position by their
  links, free the runs, then the blocks of the tree that hold nothing.
- All of it is metadata and copied on write: the path from a changed
  leaf to the root is written to new blocks once in a transaction and
  changed in place after that, as every other metadata block is.

### Which files, and when

A file's map is converted when a write would take the list past what
the chain holds comfortably (the conversion point is a constant below
the present bound, to be set by measuring; the list stays the cheaper
shape for a file of a few hundred runs). The conversion reads the list
once and writes leaves and one index block, in the transaction of the
write that caused it. The pool's version is raised to 16 then, by the
rule later versions already follow: a pool no file of which needed a
tree stays readable by an older kernel.

A tree is not converted back.

### What replaces the bound

CF33's charge goes for a file whose map is a tree: no number of runs
refuses a write. What must still hold is that write-back can store
every page that was dirtied, so the blocks a transaction's map changes
may need (a split for every so many new runs, and a path's copy) are
reserved with the page, as CF34 reserves the page's own block. A write
the pool cannot hold is refused with `-ENOSPC` at the write, never at
the commit.

### What it does not do

- **It does not stop the fragmenting.** A disk image that a guest has
  written for a year is in millions of runs, and reading it in order
  from a spinning disk is slow. Copy on write costs that everywhere it
  is used for this; what would mend it is a defragmenter, which is not
  planned here.
- **No preallocation.** There is no call that reserves a file's blocks
  ahead (`fallocate` is in neither personality), and none is added.
- **The other limits stay**: a pool member of 63 GiB at most (16.5
  million blocks), which is the room a host has for its VMs on one
  member, and the checksum tree's 125 GiB for a file on an encrypted
  pool.

## Affected files

- `cosmofs_format.h`: `CFS_VERSION` 16, `CFS_KIND_EXTIDX`, the index
  entry.
- `cosmofs_data.cee`: the map's lookup, set, truncate and free over
  either shape; the conversion. `cosmofs_file.cee`: CF33's charge and
  the reservation. `cosmofs_internal.h`: what a transaction sets aside.
- `cosmofs_check.cee`, `cosmofs_scrub.cee`, `cosmofs_reach.cee`: the
  walk of a tree, and CFS-38's rule replaced by one that tells a cycle
  (a block met twice) from a long map.
- Every other reader of the format, to be listed before the code: the
  loader if it reads a root's files, the host tools and the tests'
  model.
- `docs/kernel-services/filesystem/cosmofs/`: design, invariants (CF33
  rewritten; new ones for the tree's shape), testing.

## APIs

None new. `-EFBIG` stops being an answer to a write that fragments.

## Tests

Each decides what it expects without the code under test.

- A host test of the map alone against a model (a plain array of block
  numbers): some hundred thousand random sets, overwrites, truncates
  and look-ups, the two compared after each; with a lowered leaf size,
  so that depth three is reached.
- Self-tests at boot: the two files of the table above, 6000 writes
  each, read back by pattern after a remount (both fail on main, at the
  4192nd and the 2143rd write); a truncate in a tree's middle; a
  snapshot, more overwrites, and the snapshot still reading as it was;
  the crash replay at each commit point of a conversion and of a split.
- The check and the scrub on damaged trees (an entry out of order, a
  child of the wrong kind, a block named twice, a cycle): each found
  and named.
- A pool with a tree mounted by a kernel that knows version 15 at
  most: refused, and unchanged.
- `make test-large` with a disk's pattern beside its sequential file:
  2 GiB sparse, 100,000 writes of 4 KiB at random places.
- CeeVM's rehearsal under Hyper-V (`tools/cosmoos-image.py --deploy`):
  a Linux VM deployed from a cloud image, to `DEPLOY: PASS`.
- A probe, `tools/cosmofs-file-map-probe.py`, with `--old`.

## Benchmarks

- CFS-36's own: 32 MiB appended and synced at a file's start and past
  768 MiB. The second should come down to about the first.
- Scattered 4 KiB overwrites a second, of a file in 100 runs and in a
  million.
- A sequential write of 1 GiB, which must not get slower: the list is
  still what it uses until it is converted.

## Risks

- **A format change**, the first since version 15. A pool with one
  converted file is closed to older kernels; an upgrade's previous
  system (`\cosmo\prev`) can then not mount a root that holds such a
  file. A root does not get one unless something writes a file that
  way, but a rollback's promise needs saying in the guide.
- **The reservation.** Too little, and write-back meets a full pool
  with pages it promised to store; too much, and a pool refuses writes
  with room left. It needs the arithmetic written down and a test at a
  nearly full pool.
- **Size.** The map is in the path of every read and write of every
  file. The unit is large, and the model test above is the main guard.
- **CFS-41 is not this.** The rehearsal under Hyper-V ended with the
  kernel out of memory, not with CF33's refusal. Until that is
  understood, a larger map may only move the place where a big sparse
  file fails.

## Alternatives considered

- **Rewriting a file's blocks in place**, for a file marked so (what
  btrfs calls `nodatacow`). It keeps a disk image in the runs it was
  made in. It breaks what cosmofs is built on: V2 and V3 (a block a
  committed root names is never overwritten), the checksum entry that
  is stored before its block's mapping (CF16) and would no longer
  change with the data, the tag of a block on an encrypted pool, and
  the premise of snapshots and clones (a block the newer tree does not
  name is one that was freed). Such a file would have to be without
  checksums, outside encryption and outside every snapshot: a second
  file system inside the first.
- **A larger constant.** The list is still loaded and stored whole
  three times for a page: at 65,536 runs that is a megabyte and 259
  blocks a write-back, and a 40 GiB disk can need millions of runs.
- **A block pointer for every logical block**, as the checksum tree
  has an entry for each (and as ZFS maps a file). No merging, no
  splitting and a fixed depth; but eight bytes a block for every file
  that uses it however contiguous, and compressed records, which a run
  marks today, need a second way to be told. Worth a second look if
  the tree of runs proves hard to get right.
- **A volume beside the files**: a region of the pool given out whole
  and written in place, as a partition is. It needs no map, and gives
  up thin disks, snapshots and clones, which are the reason to keep a
  VM's disk in the pool at all.
- **In the application**: CeeVM could keep a disk as a folder of files
  of a few MiB, none of which can reach the bound. Every program that
  writes a large file in pieces (a database, a download that resumes)
  would need the same trick.
