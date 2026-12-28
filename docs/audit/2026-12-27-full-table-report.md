# Two self-tests that a busy machine could fail

2026-12-27, branch `full-table`. Backlog TEST-49 and TEST-50. Tests alone change.

## `virtio-remove-inflight`: a full table, asked twice

A whole boot on ARM64, on a computer busy with other work, failed two self-tests:

    selftest: virtio-remove-inflight: 64 of 85 accepted bios never completed; their buffer stays allocated
    SELFTEST: virtio-remove-inflight ... FAIL: check failed: rm_outstanding(&s) > nr_slots
    SELFTEST: device-reset     ... FAIL: check failed: the disk did not survive an in-place reset

### The cause

`virtio-remove-inflight` removes a disk with requests in flight. To have some, it leaves the disk's completions on the ring (a
hold in the driver, for tests only) and waits until more bios are out than the driver's table holds. Then it counted a second
time, for its check.

The hold is asked before each bio that the handler takes. A bio that it took just before is still completed. Until then it is
out, although its place in the table is free again: 64 in the table and this one are more than 64. The wait ends, the handler
completes it, and the check counts 64. Usually the thread that submits has sent the next one by then. Here it had not.

The test then left the disk with a full ring that no interrupt would empty, and `device-reset`, which uses the same disk,
failed after it.

### The fix

What the wait saw is what the check uses.

`tools/full-table-probe.py` has the handler take a bio just before the hold and complete it as soon as the test has seen the full
table, with no other bio coming. With `--old` the test fails as above; with the fix it passes. Both on x86-64 and ARM64.

## `lxnet`: a network that was still held

CI's boot with one CPU under the stress load, on ARM64, in #770, which has nothing to do with it:

    lxnet: FAIL index_of("lxv1", 0) == 0 && index_of("lxv2", 0) == 0 (line 667)

### The cause

`lxnet` makes a container with a network of its own, whose link's other end is `lxv1`, and talks to a server in it. Then it ends
the container's processes and takes the bridge away, and wants `lxv1` gone within two seconds, since the last of a network's
holders takes its links with it. One holder can be a connection: TCP keeps a closed one until the other side has acknowledged
its end, and the network with it, as on Linux.

The server closes when it sees that the client has. In the log it does so only after the container's other processes had ended,
and the bridge goes at once after it. Its last packet had no way out any more, so the connection went on sending it again.

### The fix

Before it takes the way to the container, the test looks at the connections in the container's network, until none is left that
waits for something.

`tools/lxnet-settled-probe.py` makes the server close 300 ms late. The old test fails with the line above, and the new one
passes, on x86-64 and ARM64.
