# A disk that is pulled out is missing, not broken

2026-12-27, branch `removed-errors`. Backlog BLK-15. The code is main's.

## How it was found

A check of pull request 762 (`mirror test (aarch64)`) pulled a disk of a mirror and waited 30 seconds for the pool's line
that says `MISSING`. What the machine said instead is lost: the test did not print it. Reading the pool showed the fault
below, which fits what was seen. With the old code 41 disks were pulled under a writer on the development machine, 19 of
them with a flush of a second under way, and each was `MISSING`.

Later that day the same check failed once more, in a pull request without this fix. 42 more disks were then pulled with the
old code on ARM64, their flushes taking up to 120 ms, as on a slow disk, and one of them was `FAULTED (-5)`. So this is the
fault that the check saw.

## The fault

A copy of a mirror whose disk is gone is `MISSING`, and is taken back when the disk returns. One that fails too often,
or fails one flush, is `FAULTED`: broken, and out until somebody replaces it. The pool told the two apart by the error
alone: the block layer answers `-ENODEV` for a device that is gone.

It does so for what had not reached the driver. What the driver still held when the disk was pulled comes back with the
driver's own error: virtio-blk and AHCI say `-EIO`. Under QEMU a request under way is mostly finished before the disk
goes, so the window is short. If the request in that window was the flush of a commit, the pulled disk was `FAULTED`. A
disk that was pulled by mistake and pushed back in was then not taken back.

## The fix

`outcome` in `kernel-services/storage/pool.cee`: any error of a device that is unregistered is `-ENODEV` to the pool, at a
read, a write and a flush. The block layer passes on what a driver says, as before: `virtio-remove-inflight` counts on it
to tell what the driver held from what it refused. (A first version changed it there, and that test failed.)

## Tests

- `test_pool`: a pulled disk whose driver answers `-EIO` to a read, a write and a flush, with three limits of
  `fs.fault_errors`, and the same answers of a disk that is there. Its digest over 200,000 random rounds is recorded anew,
  since disks go away in them.
- `pool-copy-states`, in the kernel: the same at a write and a flush.
- `tools/removed-disk-probe.py`: with `--old` the nine pulled disks of `test_pool` are not `MISSING`.
- `make test-mirror` prints the state that the pool gave the pulled disk, or the machine's last lines when it gave none.
- `make test-mirror` passes on both architectures.
- Whole boots with four CPUs under QEMU: x86-64 224.0 s, ARM64 284.3 s, both architectures beside each other: on that
  slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the
  tree, which this does not change.

## Gaps

- An error before the disk is unregistered is counted as before: a disk that answers with errors for a while and is then
  pulled can be `FAULTED`.
