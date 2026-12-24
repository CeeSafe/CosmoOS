# A transaction frees a bounded number of blocks, 2026-12-24

Backlog CFS-41: a file of more than 2 GiB that was deleted, cut or
written over in one transaction leaked every block past the 524,288th.
No format change.

## Finding

A block the open transaction stops naming waits in a list in memory
until the transaction's root is on disk (`pending_free`, 8 bytes a
block). The list grew by doubling with `krealloc`, and at 524,288
entries it is 4 MiB, the most `kmalloc` gives: the next doubling failed
and `cfs_free_block_deferred` leaked the block, with a line on the
console, and so every block after it. The kernel was not out of memory.

Seen when a virtual machine's disk of about 535,000 blocks was deleted
(Hyper-V, 4 GiB, 2026-12-24, the rehearsal of
`2026-12-23-cosmofs-file-map-report.md`): 10,926 lines, which with
524,288 are 535,214, the disk's blocks and their metadata. A check gives
the blocks back; until one runs, a host of virtual machines loses most
of every disk it deletes.

Three operations put that many frees in one transaction: a delete
(`cfs_evict` cut the whole file in one call), a truncate, and, since
format version 16, a file written over, because a transaction is every
dirty page of the mount (about 129,000 blocks with 4 GiB of memory; a
host with four times the memory would reach the limit by that
proportion, which was not measured).

## What changed

- **A bound.** `g_cosmofs_txn_frees`, 65536: a transaction that holds
  that many frees is committed by whoever finds it so (`cfs_txn_full`),
  where what it has changed is whole (CF36). The variable is read by no
  sysctl; it is a variable so that the self-test can lower it.
- **A write-back** commits after its page or record and the inode are
  stored (`relieve` in `cfs_writepage` and `cfs_writepages`).
- **A cut** frees in steps (`cutSteps` in `cfs_truncate` and
  `cfs_evict`): each takes the file down to the multiple of half the
  bound below the end of its map (`cfs_txn_cut`, 32768 blocks, in whole
  records; `cfs_map_end`), and when the steps have filled the
  transaction the inode is stored at that length and the transaction
  committed. A delete of 16 GiB is 128 steps and 64 commits. After its
  last step a cut or a delete commits a full transaction too, so that
  many small files deleted in a row are bounded as one large one is.
- **Who waits.** A truncate lets the tree lock go between two commits,
  and other work on the mount goes on. A delete keeps it throughout, as
  it did when it was one call: see "Review" below.
- **A mount** that finds on the orphan record an inode with more blocks
  than a step frees leaves it there in the replay, which commits
  nothing, and releases it in the same steps once the mount is live
  (`cfs_orphans_finish`). The mount waits for it.
- **The message.** A block the list has no memory for is still leaked;
  the console says so for the first and at each doubling of the count
  since boot, with the count.

A commit made for the bound that fails is not the operation's failure:
the transaction grows as it used to and the next sync reports it.

## What it costs

- A file's state reaches the disk at moments it did not before: a large
  file being written over is committed part of the way, as a periodic
  commit would have done; a truncate or a delete that the machine stops
  in the middle of leaves the file at a length between the old one and
  the one asked, or an inode on the orphan record that the next mount
  finishes.
- A mount that finds a large deleted file returns when it is released.
- A commit for every 65536 frees: for a delete, one for every 256 MiB.

## Review

A second reading of the change by a subagent, given the diff and not
the reasoning, found three things, each changed before this report:

- **The steps followed the file's length.** A length can be set far
  past any data (`ftruncate` to 2^62), and a step over a hole frees
  nothing, so the cut of such a file ran 2^35 steps under the lock with
  no commit, and a mount that found it unlinked would not have
  returned. The steps are now counted from the end of the map.
- **A delete let the lock go between steps.** The vnode being released
  is already out of the mount's table, so an unmount did not see it; it
  could take the lock between two steps, commit, and free the state the
  delete then locked again. Before the change the delete held the lock
  for all of its work, which is what made the unmount wait, and it does
  again. (The window between the vnode leaving the table and the delete
  taking the lock is older than this change and is not closed by it:
  backlog VFS-17, opened.)
- **Small deletes added up.** A file of one step or less was freed with
  no look at the transaction, so a directory of such files deleted
  quickly could still pass the list's limit. A cut's and a delete's
  last step now commit a full transaction.

## An error in this unit's own checks

The host tests were counted as passing through most of this unit's
work, and they had not been built. The command that ran them named
their binaries by a path `make` has no rule for, found the files an
earlier build had left under `out/`, and said there was nothing to do;
the 27 that "passed" were a day old and linked none of this change.
CI's host-test step failed on both architectures, which is how it was
found. Built for real, three did not link (`test_cfsfile`,
`test_cfscommit` and `test_cfscore` had no doubles for the five new
functions) and one failed (`test_cfsalloc`'s digest holds the leak
line, whose words changed).

What that cost and changed:

- The doubles were written, and with them the tests the change should
  have had on the host from the start (testing.md, "The bound on what a
  transaction frees"): the steps and their commits, the lock a delete
  keeps and a truncate lets go, the mount's release, the replay's
  choice of what to leave owed, and `cfs_map_end` against the map
  test's model.
- `test_cfsalloc`'s and `test_cfscommit`'s digests were recorded again.
  With the old line put back and nothing else changed, each gave the
  digest of the C, so the line is the whole of the difference.
- Writing `test_cfsfile`'s doubles showed that a delete made its inode
  writable before it knew it had steps: an allocation, on every delete,
  that the delete of a small file never needed. It now asks the map
  first. `test_cfsfile`'s digest, recorded before this unit, holds
  again without being touched.
- The same command ran the host tests late in the unit before this one
  (CFS-40, pull request 633), so its last local runs may have been of
  older binaries as well. CI has run them on main since, with that
  change in it (`9f219724`, `176a45ec`): they pass.

## Proof

`tools/cosmofs-free-bound-probe.py` runs the boot self-test
`cosmofs-free-bound`, which was committed before the bound and reads
only the variable (the first commit adds it, read by nothing):

| | `cosmofs-free-bound` |
|---|---|
| `--old` (the commit with the test, before the bound) | `FAIL: check failed: 192 pages written over, each freeing a block, take at least 192 / FB_MOST commits` (434 ms) |
| fixed | `a transaction takes 32 frees here: 7 commits for 192 pages written over, 3 for a cut of 96, 3 for a delete of 96, 3 for six small files deleted, 5 at the mount that found 176 unlinked; the most frees seen held: 24`; `ok` (798 ms) |

Both on x86-64 under QEMU (TCG) in a debug build, 2026-12-24, and both
again with the same lines on the branch as it is merged. The test
lowers the bound to 32 on its own mount and counts commits and the
frees the open transaction holds (`cosmofs_stats`), so its expectations
are arithmetic on the bound and not what the code reports of itself.

### At the size that found it

CeeVM's deploy rehearsal under Hyper-V (a 16 GB cosmofs, 4 GiB of
memory, 2 processors): a template made of Ubuntu's cloud image, a
virtual machine made of it, booted twice, and deleted. The delete of
the machine's disk is the one that leaked.

| | the delete | free blocks before the machine, and after it |
|---|---|---|
| before (CFS-40's kernel, the night before) | one commit gave back 523,218 blocks; 10,926 `leaking block` lines | 3,668,979 and 3,657,455: 11,524 fewer |
| with the bound | seven commits gave back 82,528, 65,570, 97,060, 97,981, 65,601, 65,536 and 60,737 blocks: 535,013; no line | 3,669,391 and 3,669,294: 97 fewer |

`DEPLOY: PASS`, judged by CeeVM's `tools/test-cosmoos.py --deploy
--serial-log`. The most a commit gave back is under the bound and a
step, 98,304. The template's import deletes the image it copied in,
some 180,000 blocks, and that too went in three commits where it was
one.

The kernel of this run was the branch before the delete came to make
its inode writable only when it has steps (below); a file this size has
them either way.

The same again with the code as it is merged, beside main's kernel
(`df25f89f`) in a second VM with the same settings on the same PC at
the same time: both `DEPLOY: PASS`; with the bound no line and 24
blocks fewer free after the machine than before it (3,669,321 and
3,669,297), on main 10,944 lines and 11,653 fewer.

**Timer warnings in these runs, which are not this change's.** The
first run with the bound logged 222 lines `timer: cpu N: no tick for 1
to 5 s`, 210 of them while the template is copied into the machine's
disk and the guest first boots, where the run before it had none; a
control right after it, main's kernel (`9f219724`) under the same
harness, logged 2. One run each, on a PC whose load differed (70% of
its 12 processors busy with other work when measured during the first,
not measured during the second), does not separate the kernel from the
host, so the two were run at once, as above, with the host's processor
use sampled each minute (a mean of 80%, other work again):

| in the copy and the first boot | `no tick` | slow sleeps | `sched: stall` |
|---|---|---|---|
| with the bound | 77 | 75 | 50 |
| main | 89 | 90 | 85 |

Main's kernel has them when the PC is busy, as this one does. What
fits, read and not measured: `console_write_log` holds its lock with
interrupts off while the sinks write a line, the serial sink waits for
the port's transmitter with no limit (`serial_putc`), and Hyper-V's
COM1 is a pipe a process on the host reads. In the first run 205 of
the 222 stalls were on the three threads that write a line a second
(`reaper`, `busybox`, `syslogd`), one on the process that copies, and
in 190 the interrupts came back where the lock is let go. Recorded in
`docs/testing/flakes.md`, "Ticks lost under Hyper-V on a busy host".

## Validation

On the branch as it is merged, on main `84f5d69d` (six merges after
`df25f89f`, none of them in cosmofs), 2026-12-24 and the night after:

- `cee-gen --no-negative`, `cee-share --gate` and `check-docs`: as
  below.
- The 27 host tests, built from nothing: pass.
- `make ARCH=x86_64 test`: PASS, 546 self-tests in 203.3 s;
  `cosmofs-free-bound` 778 ms, `cosmofs-replay` 20.0 s.
- `make ARCH=aarch64 test`: PASS, 536 self-tests in 200.4 s;
  `cosmofs-free-bound` 677 ms, `cosmofs-replay` 20.5 s.
- CI's run of the branch on `df25f89f`: every job passed, the host
  tests among them.

With the same code on main `df25f89f`, 2026-12-24:

- `scripts/cee-gen.py --no-negative` with the pinned ceesafec 0.95.69:
  no error, no warning. `scripts/cee-share.py --gate origin/main`: no
  tree has more C than main (the header's four prototypes and the
  variable's declaration are paid for with comments set in fewer
  lines). `scripts/check-docs.py`: passes.
- The 27 cosmofs and page-cache host tests on the Mac under ASan and
  UBSan: pass. (Built from nothing, their binaries deleted first, on
  main `bb77470f`; built again by `make` after the rebase.) Above, "An
  error in this unit's own checks", for the runs before these.
- `make ARCH=x86_64 test` (debug, QEMU TCG, on the Mac): PASS, 544
  self-tests in 197.4 s; `cosmofs-free-bound` 973 ms, `cosmofs-replay`
  18.9 s.
- `make ARCH=aarch64 test` (debug, QEMU TCG, on the Mac): PASS, 534
  self-tests in 190.4 s; `cosmofs-free-bound` 624 ms, `cosmofs-replay`
  16.4 s.
- The boot of each before those failed one self-test of another
  subsystem while the Mac's load rose under other work, from 7 to 50
  and to 27: `net-firewall` "from B" on x86-64, a flake recorded twice
  before, and `sched-fair` on AArch64, where nice 19 was given no time
  in 800 ms. Every cosmofs test passed in both. Both are in
  `docs/testing/flakes.md` with this date.
- `make ARCH=x86_64 BUILD=release test-fsck`: PASS in 382.0 s.
- `tools/cosmofs-free-bound-probe.py`, `--old` and not: PASS both
  ways, with the lines of "Proof" (573 ms and 761 ms).
- CI's first run of this pull request failed its host-test step on
  both architectures (run 51572356631: `undefined reference to
  'cfs_map_end'` linking `test_cfscommit`), the error told above.

On main `bb77470f`, one merge earlier (`df25f89f` is a change to the
list form of a file's map, CFS-36), with the same code of this branch:
both boots passed, 544 in 217.4 s and 534 in 197.8 s.

Before the delete came to make its inode writable only for steps, and
before the host tests' doubles (the branch on main `9f219724`, the same
day):

- The same two on the test PC's Debian (WSL, a slower emulation): every
  self-test passed, 544 and 534, `cosmofs-free-bound` in 1656 ms and
  1837 ms, and both runs failed on the time budgets of tests this change
  does not touch: `cosmofs-replay` 43.9 s and 49.4 s of 40 s,
  `cosmofs-map-deep` 9.9 s and 19.1 s of 8 s, and on AArch64
  `mutex-wake-bench` and `epoll-close-bench`. Those budgets hold on the
  Mac and were not compared with main on that PC.
- Boots that are not evidence: the Mac was loaded by other work for
  much of the day (load averages of 40 to 109), and three boots there
  ended at the whole-boot timeout or at `cosmofs-replay`'s budget with
  no self-test failed; one earlier pair on the PC ran beside a Hyper-V
  guest and failed four timing tests (`timer`, `lockup-hard`,
  `signal-async`, `waitqueue`). Each was run again as above.
- `make ARCH=x86_64 BUILD=release test-fsck`: PASS in 688.9 s (the
  load average above 90). The run before it stopped at its thirteenth
  boot, in the firmware, before the kernel's first line
  (`docs/testing/flakes.md`, "The kernel stopped in the firmware's RNG
  call", the sighting of this date).
- The deploy rehearsal under Hyper-V (above, "At the size that found
  it"), which was run again with the code as it is merged.
- Not run: `test-large`, the static-analysis gate (CI's).

## What stays open

- **CFS-43** (opened): deleting a snapshot or a clone, a rollback and
  the check's repair still free in one transaction. A clone's unlinked
  inode is on no orphan record, so a stop in the middle of a large
  delete inside a clone leaves an inode only the check finds.
- **VFS-17** (opened): an unmount does not see a vnode that has left
  the mount's table and is not yet released. Found by reading, not
  traced to a failure.
- A read-only or a maintenance mount leaves a half-deleted inode on the
  record, as it leaves any orphan.
- The first sighting of the message (2026-12-23, an import that ended
  with an I/O error) was not reproduced; that import completes since
  CFS-40, and what freed so many blocks in one transaction there was not
  traced.
- Whether a file written over on a host with 16 GiB or more reached the
  limit was inferred from the 4 GiB measurement, not run.
