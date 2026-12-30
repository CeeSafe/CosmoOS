# A woken thread waited for a tick beside an equal

2026-12-30, branch `sched-wake-preempt`. Backlog SMP-14.

Before: `sched_wake` interrupted the running thread only for one of a better level. At the default level, where every
user thread and most kernel workers run, a woken thread waited for the next tick, up to 4 ms, however far behind in
virtual time it was. Beside a thread that always wants to run, one that sleeps between short turns got one turn a tick.

After: at that level a wake interrupts the running thread when it is more than 1 ms of virtual time ahead of the woken
one, its run since the last charge included (`sched_wake_preempts`, `kernel/scheduler/preempt.cee`). The shares are
still those of the weights (S35): virtual time alone decides, and a sleeper's lead is at most 5 ms, as before. The other
63 levels are as they were.

## How it was found

Two CosmoOS hosts, and a virtual machine moved from one to the other while it runs. With two guests that computed
without end on a host of two processors, the copy of the machine's memory ran at about 1 MB/s: 1.4 of 3.7 GB in 25
minutes. With idle guests the same move took 94 seconds.

The same trial, with main (`c3819ea1`) and with this change on both hosts (two processors and 6 GB each, under Hyper-V;
three guests of 1 GB on the first host), and nothing else different:

| the move of a guest | main | this change |
|---|---|---|
| every guest idle | 278 s | 277 s |
| two guests compute without end | 534 MB in 603 s, then stopped (0.9 MB/s) | done in 278 s (11 MB/s) |

The guest stood still for 255 ms in the second, no SSH session lost anything, and no kernel complained. That both moves
take as long now says that something else sets the pace: they pause for half a minute at the same places in the data,
probably for the receiving host's disk. Not looked into.

That was the first version. The same trial with the version after the review (below): 293 s and 295 s, the guest still
for 244 ms, no session lost anything. One guest that already ran on the receiving host complained: its Linux found
that reading its HPET took 0.4 ms, more than the 0.1 ms it allows, marked its TSC unstable and went on with the HPET
as its clock. A read of the HPET leaves the guest: the one next to it, in the same check, took 0.17 ms. That a wake
now interrupts a guest at any moment can make such a delay likelier; it was seen in one of the two trials with this
change and in none of the one with main, which does not settle it. Backlog VIRT-25 has the likely cure,
IA32_TSC_ADJUST for guests, not tried.

## What an independent review found, and is changed here

- With an idle processor, the first version kept two threads that compute on one: the woken one ran, and the other, which
  had been interrupted, could not be moved (S26). Before, the idle processor took the woken thread from the queue. A wake
  now interrupts only when no idle processor could take the woken thread: `sched-wake-spread`.
- A thread woken before it had stopped was compared with itself.

## Tests

- `sched-wake-fair`: a thread that always wants to run wakes one that slept, on its own processor, 50 times. 50 of 50
  ran before the wake returned; with the old rule none did.
- `sched-wake-spread`: a thread that computes wakes another on its own processor while one is idle, 10 times. All 10 were
  left to the idle processor, in three boots with two processors, one with four and one on AArch64. Without the look for
  an idle processor none was, and that test alone fails (1 of 566).
- `tools/wake-fair-probe.py`, debug boots: x86-64 with two and four processors (566 self-tests) and AArch64 with two
  (548) pass.
- The same version: x86-64 with one processor, `make test-chaos`, release boots of both architectures, the host tests,
  and `analyze` for both pass. The rest of the matrix was not run by hand.
- With the old rule (`--old`) `sched-wake-fair` alone fails; run before `sched-wake-spread` was rewritten. That test's
  first form judged where the woken thread ended, which also hangs on whose tick comes first: 6 of 10 with two
  processors, just its limit.

**The C gate.** `policy_rr.c`'s accessor of one field is gone, for the declarations and the test's entry.

## Open

- A thread in a control group of its own weight: the run since its last charge, at most a tick, is weighed by its nice
  value alone when a wake looks. The charge itself is as it was.
- A thread that runs much less than its waker (the reader of small writes to a pipe) now runs at each wake, where it
  took a batch at the tick. What that costs such a pipe on one processor was not measured.
