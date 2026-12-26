# The tests wait for the disks' nodes before they count

2026-12-26, branch `vnode-count`, on `loop-devices`. Backlog TEST-38.

## Before and after

Before: `cosmofs-replay` could fail with `vfs_vnode_count() == vnodes0`, though no vnode was
lost. After: it waits until `/dev` agrees with the disks before it counts, and so do the
three other tests that count vnodes.

## The fault

It failed once in a whole boot beside another machine, on a branch that changes the network
only. The test makes a disk in memory, `rama`, runs on it for 15 s, removes it, and
compares the number of vnodes with the one before.

Since [the disks are files](2026-12-23-disk-nodes-report.md) a disk has a node in
`/dev`, which is a vnode of `ramfs`. The thread `devnodes` makes and removes it a moment
after the disk has come or gone. A processor that is busy elsewhere makes that moment
longer than the way from the disk's removal to the count. In the other direction, the node
of the test before may still be there when this one starts to count.

## The fix

`disk_nodes_settle` returns once `/dev` has the disks that are registered now. The four
tests call it before each of the two counts. Nothing that runs outside the tests has changed.

## Tests

- `tools/vnode-count-probe.py`: with `devnodes` 200 ms slower the test passes; with `--old`,
  which takes its waits away, it fails, and no other test does.
- Whole boots with four CPUs under QEMU: x86-64 251.1 s, ARM64 311.6 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`; the probe on both, where `--old` fails `cosmofs-replay` and nothing else.
- The analyser has nothing new to say on either architecture.

## Gaps

- None known.
