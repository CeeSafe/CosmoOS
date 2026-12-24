# A file's map as a tree, 2026-12-23

Backlog CFS-40, planned in `next-subsystem-cosmofs-file-map.md`: a file
written in many separate pieces stopped at 4096 runs. Format version 16.

## Finding

A regular file's map was a list of runs: ten in the inode, the rest in a
chain of blocks of 253, at most `CFS_MAX_EXTENTS` (4096), loaded whole
and stored whole for every change. A page written away from its
neighbours is a run of its own, and cosmofs writes a changed block to a
new place, so a file written or overwritten in separate pieces reaches
the bound however small it is: the 4192nd separate 4 KiB write to a
sparse file was refused `-EFBIG`, and so was the 2143rd scattered
overwrite of a 46 MiB file written in one piece (measured for the plan).
A guest does that to a virtual machine's disk within its first boot.

## What changed

- **Two shapes.** A map of up to 4096 runs is the list it was, on every
  pool. A map that would pass them is made a tree: `inode.indirect` names
  an index block (`CFS_KIND_EXTIDX`, 253 entries of a child and the first
  logical block it covers), whose children are index blocks or, at level
  1, leaves; a leaf is the extent block a chain was made of, with no
  link. Which shape an inode has is read off the inode: on a pool of
  version 16, a first direct run that is empty beside an `indirect` that
  is not.
- **A change touches one leaf.** A lookup goes down one path. A change
  rewrites the leaf the logical block falls in; a leaf that overflows is
  split at a separator that is a multiple of eight blocks, so that a
  compressed record is in one leaf, and the entry goes into the parent,
  which may split in turn up to a new root; a leaf left empty is taken
  out with the index blocks that empties. Everything that can fail is
  done before the first block is changed, as for a list (CF16, CF17).
- **The pool is raised by the first file that needs it.** `mkfs` still
  writes version 11. `cfs_map_raise` takes a pool to 16 when a list would
  pass its runs, and says so on the console; a kernel that reads version
  15 at most then refuses the pool. A pool that cannot be raised (below
  version 11, or encrypted below 14) keeps the bound and `-EFBIG` at the
  write (CF33), and the write policy that keeps an ordinary compressible
  file inside a list is as it was, so a pool whose files never need a
  tree stays readable by the kernels that read it today.
- **The check, the scrub and the reachability walk** follow a tree, and
  the check names an index block or a leaf that is not what CF35 says
  (`dir_bad`). `tools/cosmofs-damage.py` reads one.

Three things are not as the plan had them, each for a reason found while
writing the code (`design.md`, "What differs from the plan"):

- Leaves are not linked to each other. A link would be a second thing to
  keep true at every split and removal, written to a neighbour the change
  otherwise leaves alone; nothing walks the leaves in order except
  through the index.
- The shape is told by the inode alone, not by the kind of the block
  `indirect` names: a list's first chain block and a tree's only leaf
  are the same kind.
- A list becomes a tree at 4096 runs, not at the ten the inode holds or
  at one block's worth. Lower, and every pool with a file of a few
  hundred runs would be raised to a version older kernels refuse. The
  price: a list of up to 4096 runs still costs a change the whole list
  (CFS-36, open), and the check still calls a long chain a cycle
  (CFS-38, open). Where the conversion point should be is a decision
  about compatibility against speed, and it is the owner's.

An index block's first entry does not record where its span starts: the
block's own span says. The first form of the code held the two equal,
which the removal of a first child broke one level down; the second let
the entry be anything above the span's start, which a later split below
it broke. A model test found the second (`map_first_entry`, added for
it).

## Proof

`tools/cosmofs-file-map-probe.py` runs the boot self-test
`cosmofs-map-tree`, which was committed before the tree and calls only
what was there before it:

| | `cosmofs-map-tree` |
|---|---|
| `--old` (the commit with the test, before the tree) | `FAIL: check failed: each of 1500 pages, a run of its own, is written and committed (a list holds 256 here)` (387 ms) |
| fixed | `a file of 1500 runs, past the 256 a list holds here: written over, read back after a remount, cut, grown and emptied`; `ok` (1881 ms) |

Both on x86-64 under QEMU (TCG) in a debug build, 2026-12-23. The test
lowers the list's bound to 256 on its own mount with the seam CFS-32's
tests already had; the unit's first commit holds it alone.

## Validation

On the branch rebased on main `37d922ad`, 2026-12-23:

- `scripts/cee-gen.py --no-negative` with the pinned ceesafec 0.95.69:
  no error, no warning. `scripts/cee-share.py --gate origin/main`: no
  tree has more C than main (the five functions that tell a map's shape
  are `cosmofs_data.cee`'s, and `cfs_extent_blocks`, which only a host
  test called, is gone). `scripts/check-docs.py`: passes.
- The 26 cosmofs host tests pass. `test_cfsmap`: 120000 operations with
  six maps made trees, the deepest of five levels; 50000 at the format's
  own sizes; 100000 with failures injected (12566 refused or failed);
  thirteen kinds of damage, each refused by `treeFind`.
- `make ARCH=x86_64 test` (debug, QEMU TCG): PASS, 543 self-tests in
  217.8 s; `cosmofs-map-tree` 1799 ms, `cosmofs-map-deep` 3579 ms.
- `make ARCH=aarch64 test` (debug, QEMU TCG): PASS, 533 self-tests in
  281.1 s; `cosmofs-map-tree` 2131 ms, `cosmofs-map-deep` 4364 ms.
- `make ARCH=x86_64 BUILD=release test-fsck`: PASS in 273.9 s.
- `make ARCH=x86_64 BUILD=release test-large`: PASS in 4130.5 s. The
  published v1.0.13 installs itself and upgrades to this build, which
  writes compressible files past the list's bound; v1.0.13's kernel reads
  them back. A list's write policy is as it was, so these pools are not
  raised.
- CeeVM's deploy rehearsal under Hyper-V (2 CPUs, 4 GiB; a new 16 GiB
  pool): the import of Ubuntu's cloud image as a template, a 4 GiB disk
  written as a sparse file. On main it ended with an I/O error after
  330000 blocks, the kernel out of memory for its free list (CFS-41); it
  now completes, twice, with no error on the console.
  The pool was at format 14 afterwards and not 16: with no charge for
  the runs at the write, the page cache writes back in transactions of
  about 129000 blocks, whose runs merge, and this file stayed a list
  (design.md, "What a change costs"). The whole rehearsal then passed
  (2026-12-24, at `24982178`): a VM made of that template, its disk a
  copy of 533000 blocks; during the guest's first boot, where blocks are
  written over a few at a time, the console said `format version 14 ->
  16 (a file's map as a tree): a file passed the runs a list holds`; the
  guest finished its first boot (3233 s after the deploy began), shut
  down at its power button, started again to its login, was stopped and
  deleted. 303 transactions, no error until the delete, which leaked
  10926 blocks (CFS-41, below).

Not run here: `test-upgrade`, `test-mirror`, `test-snapshot`,
`test-encrypt` and the benchmarks; CI runs the first four.

## What stays open

- CFS-36 and CFS-38, as above.
- CFS-39, for the pools that keep the bound.
- CFS-42, new: a scattered write-back's metadata (a map leaf and the
  index blocks above it, beside the checksum leaf that was already so)
  comes out of the reserve and is not charged at the write (CF34).
- CFS-41: the kernel out of memory while a large sparse file was written
  under Hyper-V. Not seen while writing in the rehearsal runs above, but
  its lines came again when the VM's disk of about 535000 blocks was deleted,
  and that case is explained: one transaction's list of freed blocks
  cannot grow past 524288 (4 MiB, the largest `kmalloc`), and the blocks
  freed after that are leaked. It is not this unit's, and it is worse
  than its backlog entry said: a delete of any file over 2 GiB leaks the
  rest of it. The entry has the arithmetic and the fix; it should be the
  next unit before a host keeps virtual machines on cosmofs.
- No self-test fills the format's own list of 4096 runs in a kernel on
  every boot: that took 13 s of a debug boot. The host test does it
  (`map_full_size`), and the self-test in its first form, with no seam
  and 4400 pages, passed in a debug boot on x86-64 under QEMU on
  2026-12-23 (30.8 s, writing the file twice).
