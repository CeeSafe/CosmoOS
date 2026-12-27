# A self-test asked twice whether the table was full

2026-12-27, branch `full-table`. Backlog TEST-49. A test alone changes.

## What was seen

A whole boot on ARM64, on a computer busy with other work, failed two self-tests:

    selftest: virtio-remove-inflight: 64 of 85 accepted bios never completed; their buffer stays allocated
    SELFTEST: virtio-remove-inflight ... FAIL: check failed: rm_outstanding(&s) > nr_slots
    SELFTEST: device-reset     ... FAIL: check failed: the disk did not survive an in-place reset

## The cause

`virtio-remove-inflight` removes a disk with requests in flight. To have some, it leaves the disk's completions on the ring (a
hold in the driver, for tests only) and waits until more bios are out than the driver's table holds. Then it counted a second
time, for its check.

The hold is asked before each bio that the handler takes. A bio that it took just before is still completed. Until then it is
out, although its place in the table is free again: 64 in the table and this one are more than 64. The wait ends, the handler
completes it, and the check counts 64. Usually the thread that submits has sent the next one by then. Here it had not.

The test then left the disk with a full ring that no interrupt would empty, and `device-reset`, which uses the same disk,
failed after it.

## The fix

What the wait saw is what the check uses.

## Tests

`tools/full-table-probe.py` has the handler take a bio just before the hold and complete it as soon as the test has seen the full
table, with no other bio coming. With `--old` the test fails as above; with the fix it passes. Both on x86-64 and ARM64.
