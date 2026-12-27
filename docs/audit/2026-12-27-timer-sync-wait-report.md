# Two tests that a busy host failed

2026-12-27, branch `timer-sync-wait`, on `main`. Backlog TEST-41 and TEST-42.

## Before and after

Before: the self-test `timer-cancel-sync` could fail with `after.timer_sync_waits ==
before.timer_sync_waits + 1`, though the cancel was right, and `waitqueue` with
`!waitqueue_empty(&wt.wq)`, which then stopped the kernel. After: a busy host only makes the
tests longer.

## `timer-cancel-sync`

It failed once in a whole boot on x86-64 beside one on ARM64, on a branch that doesn't touch timers.
The test starts a timer on another processor whose callback runs for 20 ms, waits until it has
been entered, and cancels it. The cancel should wait for the callback, and a counter should say so.

When the host stops the cancelling processor for these 20 ms, the cancel comes after the
callback's end. It returns at once, as it should, and there is no wait to count. The checks before this
one hold in that case too, since they measure from the callback's entry
([the flakes' list](../testing/flakes.md)).

The counter is also the whole machine's, so the cancel of another timer could have made it two.

The callback runs for its 20 ms and then on until a cancel waits for it, 400 ms at most. `timer.c`
already tells a test that (`timer_test_cancel_spins`). The check asks for more waits than before, not for one more.

## `waitqueue`

It failed once, 20 s into a whole boot on x86-64 beside one on ARM64 and a build. The test makes two threads that wait,
sleeps for 5 ms, and wants to find them waiting. When the host lets neither start in that time, the queue is empty. The
test returned then, and its queue, on its stack, was gone when the first waiter came to it: `spinlock '?' re-acquired`.

The test now goes on once the state of both says that they wait, after 5 s at the latest, and so after the wake that
should change nothing. After the wake of one it waits until one has come through, and then sees that it was one.

Nothing that runs outside the tests has changed.

## Tests

- `tools/sync-lower-bound-probe.py --delay-ms 40` keeps the cancelling processor busy for 40 ms at
  that point: the test passes, and with `--no-hold`, which takes the new wait away, it fails on that
  check. Both on x86-64 and ARM64.
- Its `--old` had stopped at a comment that the test got later. It runs again, and the old
  measurement fails both tests.
- `tools/late-waiter-probe.py` lets each waiter come 60 ms late: the test passes, and the old one
  fails.
- Whole boots with four CPUs under QEMU on both architectures, beside CI, with the first of the
  two corrections; `waitqueue` had failed in one of them. The second is proven by its probe. CI
  boots both.
- A release image, which builds the tests' files too, on both architectures.

## Gaps

- A host that stops the processor for more than 420 ms there can still fail it.
