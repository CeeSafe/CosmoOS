# A completion's drain against a disk's removal, 2026-12-23

Found by an x86-64 `make test-chaos` of later work in this list of units; the
code is main's, unchanged since the block layer was written.

## Finding

`virtio-remove-inflight` panicked: a page fault, a kernel read at `0xc`, in
`virtq_add`, from `vblk_remove`'s last completions. The remove had already
freed the virtqueue.

The block layer keeps bios the driver had no room for on a pending queue, and
each completion gives the first of them to the driver (`drainPending`).
`blk_unregister` marks the device gone, waits for the submitters inside the
driver, which each count themselves in `submitting`, and fails whatever is
still queued. `drainPending` was not counted:

1. A completion on one CPU takes a bio off the queue and offers it to the
   driver.
2. On another, the unregister sees no submitter, empties the queue, and
   returns.
3. The driver refuses the bio (its ring was full again), and it goes back on
   the queue.
4. The remove frees the virtqueue and completes what was left in its slots.
   The first of those completions finds the bio and gives it to the driver.

Reading the other ways in showed two more of the same kind:

- `blk_reset` waits on the same count before the driver rebuilds its rings, so
  a completion could be inside the driver while it did.
- A flagged write's later steps (the write after `BIO_PREFLUSH`, the flush
  after `BIO_FUA`) are sent from a completion, and never looked at `gone`.

## What changed

`kernel/block/blk.cee`: `enter` counts a submitter and refuses it once the
device is gone; `leave` ends it. `blk_submit`, each round of `drainPending`
and a flagged write's later steps go through them. A bio that a completion
took off the queue is therefore in the driver, or back on the queue, before
the unregister empties it, and it completes with `-ENODEV`.

`blk_unregister`, `blk_reset` and the drivers are as they were.

## Proof

- `tests/host/test_blk.c`: `blk_drain_unregister` and `blk_drain_reset` start
  the removal, or the reset, from inside the driver's submit that a
  completion's drain made, and refuse the bio; `blk_sequence_unregister`
  removes a device whose flagged writes wait for a flush. All three fail on
  the code before. The recorded digest of 20,000 random rounds is unchanged.
- `tools/blk-drain-removal-probe.py` puts a device of its own through that
  order in a debug boot, on two CPUs:

| | the unregister returned with the submit inside | bios given to a driver that had gone | the three bios |
|---|---|---|---|
| `--old`, x86-64 and AArch64 | yes | 1 | 0, `-EIO`, `-EIO` |
| fixed, x86-64 and AArch64 | no | 0 | 0, `-EIO`, `-ENODEV` |

## Not done

- The timeout path sets `recovering` without waiting for submitters: a driver
  has to find an expired bio in its own table under its own lock (BLK-1 is the
  open case of that).

## Validation

On an x86-64 Linux host, QEMU's TCG, 2026-12-23:

- Both architectures build. `make host-test`: passed.
- `make test QEMU_SMP=4`, `make test-chaos` and `make test-harness-retry`: passed on
  both, 541 self-tests on x86-64 and 531 on AArch64. The first x86-64
  `test-chaos` failed `net-tcp-nagle-peer` (a median of 21.4 ms, limit 20 ms)
  with two builds running beside it; it passed alone.
- The probe above, four boots.
- `make check-docs`, and `scripts/cee-share.py --gate` against `f3364261` and
  `origin/main`: passed.
