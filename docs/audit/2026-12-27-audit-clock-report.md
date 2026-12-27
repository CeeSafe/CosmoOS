# Two processors at the audit log, 2026-12-27

Branch `audit-clock`. Backlog SEC-28 and TEST-46: what two runs of main's `stress` boots showed on 2026-12-27. The
first is a fault of the kernel, the second of a test.

## The kernel stopped at the audit log (SEC-28)

`KERNEL PANIC: ceesafe panic: integer overflow at kernel/process/audit.cee:164`, in `lxtest`'s `setresuid` on AArch64
(CI run 52120238559).

A record's time was read first and the log locked after it. When another processor made a record in between, the time
that the log had last put in was later than this one's, and `now - filled` went below zero: CeeSafe checks each
subtraction, and the kernel stopped. It takes two processes that change their uid, mount, or are refused something, at
the same moment on two processors; any program can do that, as often as it likes. The log is there since 2026-12-24.

The time is read with the log locked now, and the two differences end at 0, since the clocks of two processors may be
apart by a little. Every other subtraction from the time of day in the kernel's CeeSafe was looked at: all are guarded,
but for the wait of a control group that is at its limit, `cgroup_make_room`, which takes two times of one thread that
may move in between. It ends at 0 too.

## The weights of two control groups (TEST-46)

`lxcgroup: weights 100 and 300 got 2506753 and 3495783 us`, on x86-64 (CI run 52131725708). The weights hold where both
groups run, so the test places its 16 threads in turn, that each processor has as many of one group as of the other.
`test-chaos` moves threads from one processor to another every few ticks, and takes that away. With the threads placed
at random on four processors, 3 in 100 rounds of 16 fall outside the test's bounds; of 64, none in 20,000. The test has
64 threads now, and its bounds are as they were.

## Tests

- `test_audit`, "audit clocks": records of a time before the last one's.
- `tools/audit-clock-probe.py`: with `--old` the test ends with the same check as the kernel's panic.
- Whole boots with four CPUs under QEMU: x86-64 236.6 s, ARM64 303.1 s, beside
  CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the
  limits in the tree, which this does not change.

## Gaps

- The panic itself needs two processors within some hundred nanoseconds of each other, and was not made to happen again
  in a boot; the host test steps the clock instead.
