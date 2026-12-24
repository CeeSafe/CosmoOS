# Long files written at one speed: the report (2026-12-23)

Branch `large-writes`. Backlog CFS-36: a file cost more to append to the
longer it was. On a plain root 32 MiB appended and synced took 3 s at the
start of a file and 14 to 18 s past 768 MiB (x86-64 in QEMU, 2026-10-24).

## Cause

The backlog had ruled the map out, since the blocks a commit writes stay few.
The cost was in memory. `cfs_set_extent` read the inode's whole map, block
by block, changed one run and stored it all again, and `cfs_map` and the
checks before a write-back walked the chain to count its runs. That happened
for every record written, so a file's writing time grew with the square of
its number of runs.

## What changed

`kernel-services/filesystem/cosmofs/cosmofs_data.cee`:

- Each chain block's buffer remembers how many runs it holds, checked once
  when it is first used. `placeOf` walks those counts to the block that a
  file block belongs to, one step per 253 runs.
- `setExtentInBlock` changes that block's runs alone when it is already the
  transaction's own copy and the result fits. The rule that changes the runs
  (`changeRuns`) is the one the whole map goes through, and a tree's leaf
  (CFS-40), which came into `main` while this was reviewed.
- Everything else takes the old way, which stays the definition of the
  result.

The format on disk is the same, byte for byte, for the same writes.

## Tests

- `test_cfsdata`, "a long file" (host, ASan and UBSan): a file written for a
  long time with a commit every few dozen changes. Records and runs are added
  at its end, records, runs and single blocks written over, holes left and
  filled. An array says where each block is, and after each change the
  lookups, the blocks freed and the runs counted must agree with it. The code
  before passes it too.
- `test_cfsdata`'s recorded digest moved, because it also records each block
  read, and there are fewer. The other cosmofs tests' digests did not move.

## Measured

1 GiB appended in 32 pieces of 32 MiB, each synced, to a new pool on a disk of its own
(x86-64 in QEMU, 512 MiB of memory, debug builds, 2026-12-24). The two kernels ran in turn,
twice each, on a machine that ran other tests beside them.

| | Before | After |
|---|---|---|
| 1 GiB, first run | 200.5 s | 99.3 s |
| 1 GiB, second run | 162.6 s | 80.1 s |
| The first 32 MiB | 4.1 and 3.5 s | 3.2 and 2.7 s |
| The next 31, each | 4.6 to 7.5 s | 1.9 to 5.1 s |

The kernel before this one no longer shows the 14 to 18 s at the end of the file that the
backlog recorded in October, with other writes (4 MiB pieces) and another write policy: it
goes from 4 s to 5 or 7 within the first 100 MiB and stays there. What is certain here is that
the same file takes half the time.

## Validation

- Whole boots on four processors, all self-tests and the shell's script: pass on x86-64
  (188.7 s) and ARM64 (243.3 s).
- `make host-test`; `check-docs`; the C line count against `main` and v1.1.3: pass.
