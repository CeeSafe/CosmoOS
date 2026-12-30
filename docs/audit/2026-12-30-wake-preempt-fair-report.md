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

## Tests

- `sched-wake-fair`: a thread that always wants to run wakes one that slept, on its own processor, 50 times. 50 of 50
  ran before the wake returned; with the old rule none did.
- `tools/wake-fair-probe.py`, x86-64, two processors: the debug boot passes (565 self-tests, `sched-fair` and `sched-chain`
  among them); `--old`, `sched-wake-fair` alone fails.

**The C gate.** `policy_rr.c`'s accessor of one field is gone, for the declarations and the test's entry.

## Open

- A thread in a control group of its own weight: the run since its last charge, at most a tick, is weighed by its nice
  value alone when a wake looks. The charge itself is as it was.
- Two threads that wake each other after turns of more than 1 ms now switch at the wake, not at the tick.
