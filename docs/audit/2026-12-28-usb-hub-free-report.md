# A hub freed under its removal

2026-12-28, branch `usb-hub-free`. Backlog DRV-47.

## What was wrong

Found by reading, while the cause of TEST-45 was looked for in every place that wakes a queue.

A hub's `remove` doesn't wait for the hub's worker (U9). It told the worker by a flag (`released`)
that it may free the hub, and then woke it by `h->work`, a queue in the hub:

```c
__atomic_store_n(&h->released, true, __ATOMIC_RELEASE);
waitqueue_wake_all(&h->work);
```

A worker that sleeps is woken by the second line, and all is well. One that is awake, in the middle of a
port's change, can come to its last wait between the two, find the flag set and free the hub. The wake then
takes and gives up a lock in memory that is somebody else's by then: a zero is written there. The error path of
`probe` had the same two lines.

## The fix

`released` is a completion. `complete` keeps the completion's lock until its wake is done, and the
waiter takes that lock once before it returns, so the worker frees the hub only when `remove` has let go of it.
`remove` wakes the worker by `h->work` before that, for the wait that looks at `stopping`.

## Tests

- `usb-hub-unplug` pulls a hub out, as before.
- `tools/usb-hub-free-probe.py`: the boot test with a hub, whose worker looks for its orders each
  millisecond instead of sleeping, and a pause before `remove`'s last use of the hub. With the fix the hub is there
  after the pause; with `--old` it was freed.

## Validation

- `make test`, debug, four CPUs: PASS on x86-64 and AArch64.
- `tools/usb-hub-free-probe.py`: PASS on both, with and without `--old`.
- `make test` with `QEMU_KBD=hub`: `usb-hub-unplug` passes on both. Another self-test fails in such a boot, on main at
  `4eea3c5d` too: the self-tests begin while the hub's worker is still setting up the keyboard,
  and whichever runs at that moment finds one device, or some pages, more than before
  (`rlimit` on x86-64, `vmm` on AArch64). No job in CI has a hub. Backlog TEST-52.
