# Data written over data waited for a sync

2026-12-31, branch `cosmofs-data-writeback`. Backlog CFS-47.

Before: cosmofs's write-back thread looked only at what the open transaction held. A page of file data is not in it
until it is written back, so data alone was never due, by its age or its amount. It stayed in memory until a sync, a
close, or the bound on dirty pages (an eighth of the memory: 768 MB on a host of 6 GB), and a power cut lost it however
old it was. `design.md` said that the loss after a crash is bounded by the interval, five seconds; for such data it was
not.

After: the data has a clock of its own, and is due at five seconds or 256 pages (CF38). The thread rests after a commit
for four times what the commit took, unless writers wait for it, and an interval after a failure. A pass over the dirty
files goes to each once (CF39).

## How it was found

A virtual machine moved between two CosmoOS hosts while it runs stopped for 15 to 31 seconds at a time. Inside a host,
`dd` wrote files; outside, Hyper-V counted what reached the disk. While `dd` wrote, almost nothing did, and the sync at
the end wrote all of it.

## What it changes, and what not

The same host (Hyper-V, 2 processors, 6 GB, an NVMe SSD below), 256 MB each, the kernel of pull request 809 and then
this one, one run each:

| | before | this change |
|---|---|---|
| a new file, fsync | 13.7 s | 12.7 s |
| a copy, fsync | 20.9 s | 22.4 s |
| over what is there, fsync | 31.5 s | 30.8 s |
| seconds at the start with almost no write: the three | 3, 10, 20 | 0, 1, 0 |
| written to the disk: the three | 266, 267, 267 MB | 268, 272, 278 MB |
| flushes: the three | 6, 6, 9 | 87, 270, 393 |

The time is the same within what one run can tell: it is the time of 65,000 writes of 4 KiB, one after the other, which
this leaves as it is. The commits cost up to 4% more bytes, and flushes that this SSD does not feel. A disk with slow
flushes was not measured; the rest is there for it.

A guest of 1 GB with a disk of 3 GB, moved while it runs from one such host to another, looked at every 15 seconds, once
in each case:

| | before | this change |
|---|---|---|
| the move, every guest idle | 293 s | 308 s |
| the move, two guests compute without end | 295 s | 278 s |
| times nothing arrived for 15 s or longer | 3 and 2, of 15 to 31 s | none |
| the guest stood still | 293 and 244 ms | 319 and 265 ms |

The pauses are gone, and the moves take as long as before. No guest's SSH session lost anything, and no kernel
complained.

## What an independent review found, and is changed here

- With one clock for both, a file synced often kept another's data from ever being due, since every commit sets the
  transaction's clock to 0. Hence the data's own.
- Two busy files of one bucket of the table of open files, each dirty again while the other is written, could keep a
  pass and its commit from ever ending. main has the same loop, and seldom went into it. Hence CF39.
- A device whose writes fail was tried again at every poll, 20 times a second.

## Tests

- `cosmofs-writeback-data`: data written over data in an open file, with no sync, is committed by the thread: on a mount
  with no thread yet, with one at rest, beside a file that is synced all the time.
- `test_cfscore`: `data_clock` (when the thread commits, and how often), `pass_ends` (CF39; with main's walk it fails);
  its digest is recorded anew, since the rounds see the new clock. `test_cfsfile`: `dirty_starts_thread`.
- `tools/cosmofs-data-writeback-probe.py`: with `--old` and with `--one-clock` that self-test alone fails.
- Pass: debug boots on x86-64 with one, two and four processors and on AArch64 with two; `test-chaos`; release boots of
  both architectures; the host tests; `analyze` for both; `test-fsck` and `test-fill` (debug); `test-mirror` and
  `test-encrypt` (release). The crash replay is in every debug boot.
- One of the five boots with one processor failed `net-pf-clear`, a test of the network. Main fails it too (CI at
  `caddfc37`): a packet that waited when the network workers' barrier returned. Its mend is a change of its own (branch
  `net-worker-order`, NET-43).
- After the review: `make fuzz` did not link, since the stand-in page cache had no `pagecache_dirty_over`; it has now,
  and passes. `make test-harness-retry` passes.
- AArch64 with one processor passes, main and this. With four, six boots by turns: this passed three of three (176,
  176 and 175 s of self-tests), main two of three (175, 176, and 231 s in the one that ran out of its 380 s). Before
  those, this had failed there twice and with one processor once, all by time, main passing its one boot with four:
  the computer was shared, and slower then. The self-tests of files took 50, 51 and 49 s, main's 50, 48 and, in the
  slow boot, 84.
- Not run: `make test-smp2`, and the matrix's other targets.

## Open

- The writes stay 4 KiB each and one after the other, the reads too: about 20 MB/s on a disk that does far more. That is
  the next change.
- A file's lock is held while it is written back, so its writer waits for that much. The passes are short now; one after
  a burst is as long as the burst.
